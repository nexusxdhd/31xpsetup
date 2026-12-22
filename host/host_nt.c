/*
 * Native NT host (subsystem NATIVE, ntdll only).
 *
 * Runs as \SystemRoot\System32\smss.exe during XP text-mode setup, where the
 * kernel starts it as the first user process. It does USETUP's job itself:
 * setupdd.sys (vanilla) runs on a thread of ours, in the background, while
 * Win 3.1 runs in the emulator with XPSETUP.EXE as its shell, the front end
 * for setupdd's screens. The CD's own smss.exe (USETUP) is kept as
 * USETUP.EXE: setupdd reads its message table from that image.
 *
 *   video     IOPL for the VGA ports and \Device\PhysicalMemory at A0000.
 *             The real VGA stays in mode 12h with the emulator's planes and
 *             palette (changed rows only); setupdd's text lands off-screen.
 *   input     the 8042 is polled once setupdd's i8042prt is up; keys for
 *             setupdd are fed back to it (see "the 8042, shared").
 *   bridge    trap FE 38 F0: the front end reads setupdd's screen, sends keys.
 *   files     C:\ is \SystemRoot\WIN31 on the CD (System32 when an upgrade
 *             boots from the hard disk), read-only; writes go to an
 *             in-memory overlay.
 *   console   for the Recovery Console all of this ends: setupdd gets its own
 *             text screen and the 8042 back (see back_to_text).
 *   log       COM1 (115200 8N1).
 */
#include <stdio.h>
#include <string.h>
#include "../emu/pc.h"

/* ------------------------------------------------------------------ */
/* minimal NT declarations                                             */

typedef long NTSTATUS;
typedef unsigned short WCHAR;
typedef void *HANDLE;
typedef unsigned long ULONG;
typedef unsigned char BOOLEAN;
typedef unsigned char UCHAR;
typedef struct { __int64 QuadPart; } LARGE_INTEGER;
typedef struct { unsigned short Length, MaximumLength; WCHAR *Buffer; } UNICODE_STRING;
typedef struct {
    ULONG Length; HANDLE RootDirectory; UNICODE_STRING *ObjectName;
    ULONG Attributes; void *SecurityDescriptor; void *SecurityQualityOfService;
} OBJECT_ATTRIBUTES;
typedef struct { NTSTATUS Status; ULONG Information; } IO_STATUS_BLOCK;
typedef struct { short Year, Month, Day, Hour, Minute, Second, Milliseconds, Weekday; } TIME_FIELDS;
typedef struct {
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime, AllocationSize, EndOfFile;
    ULONG FileAttributes;
} FILE_NETWORK_OPEN_INFORMATION;
typedef struct {
    LARGE_INTEGER AllocationSize, EndOfFile;
    ULONG NumberOfLinks; BOOLEAN DeletePending, Directory;
} FILE_STANDARD_INFORMATION;
typedef struct {
    ULONG NextEntryOffset, FileIndex;
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime, EndOfFile, AllocationSize;
    ULONG FileAttributes, FileNameLength, EaSize;
    char ShortNameLength;
    WCHAR ShortName[12];
    WCHAR FileName[1];
} FILE_BOTH_DIR_INFORMATION;

#define NTAPI __stdcall
#define NTIMP __declspec(dllimport)
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define NtCurrentProcess() ((HANDLE)-1)

NTIMP NTSTATUS NTAPI NtCreateFile(HANDLE *, ULONG, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, LARGE_INTEGER *,
                                  ULONG, ULONG, ULONG, ULONG, void *, ULONG);
NTIMP NTSTATUS NTAPI NtReadFile(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, void *, ULONG,
                                LARGE_INTEGER *, ULONG *);
NTIMP NTSTATUS NTAPI NtClose(HANDLE);
NTIMP NTSTATUS NTAPI NtQueryInformationFile(HANDLE, IO_STATUS_BLOCK *, void *, ULONG, int);
NTIMP NTSTATUS NTAPI NtQueryDirectoryFile(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, void *, ULONG,
                                          int, BOOLEAN, UNICODE_STRING *, BOOLEAN);
NTIMP NTSTATUS NTAPI NtQueryFullAttributesFile(OBJECT_ATTRIBUTES *, FILE_NETWORK_OPEN_INFORMATION *);
NTIMP NTSTATUS NTAPI NtAllocateVirtualMemory(HANDLE, void **, ULONG, ULONG *, ULONG, ULONG);
NTIMP NTSTATUS NTAPI NtOpenSection(HANDLE *, ULONG, OBJECT_ATTRIBUTES *);
NTIMP NTSTATUS NTAPI NtMapViewOfSection(HANDLE, HANDLE, void **, ULONG, ULONG, LARGE_INTEGER *, ULONG *,
                                        int, ULONG, ULONG);
NTIMP NTSTATUS NTAPI NtSetInformationProcess(HANDLE, int, void *, ULONG);
NTIMP NTSTATUS NTAPI NtDelayExecution(BOOLEAN, LARGE_INTEGER *);
NTIMP NTSTATUS NTAPI NtQueryPerformanceCounter(LARGE_INTEGER *, LARGE_INTEGER *);
NTIMP NTSTATUS NTAPI NtQuerySystemTime(LARGE_INTEGER *);
NTIMP NTSTATUS NTAPI NtDisplayString(UNICODE_STRING *);
NTIMP NTSTATUS NTAPI NtTerminateProcess(HANDLE, NTSTATUS);
NTIMP NTSTATUS NTAPI RtlAdjustPrivilege(ULONG, BOOLEAN, BOOLEAN, BOOLEAN *);
NTIMP void     NTAPI RtlTimeToTimeFields(LARGE_INTEGER *, TIME_FIELDS *);
NTIMP NTSTATUS NTAPI RtlCreateProcessParameters(void **, UNICODE_STRING *, UNICODE_STRING *, UNICODE_STRING *,
                                                UNICODE_STRING *, void *, UNICODE_STRING *, UNICODE_STRING *,
                                                UNICODE_STRING *, UNICODE_STRING *);
NTIMP NTSTATUS NTAPI RtlCreateUserProcess(UNICODE_STRING *, ULONG, void *, void *, void *, HANDLE, BOOLEAN,
                                          HANDLE, HANDLE, void *);
NTIMP NTSTATUS NTAPI NtResumeThread(HANDLE, ULONG *);
NTIMP NTSTATUS NTAPI RtlDestroyProcessParameters(void *);
NTIMP NTSTATUS NTAPI NtTerminateThread(HANDLE, NTSTATUS);
NTIMP NTSTATUS NTAPI NtCreateSection(HANDLE *, ULONG, OBJECT_ATTRIBUTES *, LARGE_INTEGER *, ULONG, ULONG, HANDLE);
NTIMP NTSTATUS NTAPI NtInitializeRegistry(unsigned short);
NTIMP NTSTATUS NTAPI NtCreateEvent(HANDLE *, ULONG, OBJECT_ATTRIBUTES *, int, BOOLEAN);
NTIMP NTSTATUS NTAPI NtSetEvent(HANDLE, long *);
NTIMP NTSTATUS NTAPI NtDeviceIoControlFile(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, ULONG, void *, ULONG, void *, ULONG);
NTIMP NTSTATUS NTAPI NtFsControlFile(HANDLE, HANDLE, void *, void *, IO_STATUS_BLOCK *, ULONG, void *, ULONG, void *, ULONG);
NTIMP NTSTATUS NTAPI NtQuerySystemInformation(int, void *, ULONG, ULONG *);
NTIMP NTSTATUS NTAPI NtQueryDirectoryObject(HANDLE, void *, ULONG, BOOLEAN, BOOLEAN, ULONG *, ULONG *);
NTIMP NTSTATUS NTAPI NtFlushVirtualMemory(HANDLE, void **, ULONG *, IO_STATUS_BLOCK *);
NTIMP NTSTATUS NTAPI NtShutdownSystem(int);
NTIMP NTSTATUS NTAPI NtOpenKey(HANDLE *, ULONG, OBJECT_ATTRIBUTES *);
NTIMP NTSTATUS NTAPI NtDeleteKey(HANDLE);
NTIMP NTSTATUS NTAPI NtOpenSymbolicLinkObject(HANDLE *, ULONG, OBJECT_ATTRIBUTES *);
NTIMP NTSTATUS NTAPI NtQuerySymbolicLinkObject(HANDLE, UNICODE_STRING *, ULONG *);
NTIMP NTSTATUS NTAPI NtFreeVirtualMemory(HANDLE, void **, ULONG *, ULONG);
NTIMP NTSTATUS NTAPI NtOpenFile(HANDLE *, ULONG, OBJECT_ATTRIBUTES *, IO_STATUS_BLOCK *, ULONG, ULONG);
NTIMP NTSTATUS NTAPI NtSetSecurityObject(HANDLE, ULONG, void *);
NTIMP NTSTATUS NTAPI NtCreatePagingFile(UNICODE_STRING *, LARGE_INTEGER *, LARGE_INTEGER *, ULONG);
NTIMP NTSTATUS NTAPI LdrLoadDll(WCHAR *, ULONG *, UNICODE_STRING *, void **);
NTIMP NTSTATUS NTAPI LdrGetProcedureAddress(void *, void *, ULONG, void **);
NTIMP NTSTATUS NTAPI LdrUnloadDll(void *);
NTIMP ULONG    NTAPI RtlGetFullPathName_U(WCHAR *, ULONG, WCHAR *, WCHAR **);
NTIMP NTSTATUS NTAPI RtlAllocateAndInitializeSid(void *, UCHAR, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, void **);
NTIMP NTSTATUS NTAPI RtlCreateAcl(void *, ULONG, ULONG);
NTIMP NTSTATUS NTAPI RtlAddAccessAllowedAce(void *, ULONG, ULONG, void *);
NTIMP NTSTATUS NTAPI RtlCreateSecurityDescriptor(void *, ULONG);
NTIMP NTSTATUS NTAPI RtlSetDaclSecurityDescriptor(void *, BOOLEAN, void *, BOOLEAN);
NTIMP NTSTATUS NTAPI RtlSetOwnerSecurityDescriptor(void *, void *, BOOLEAN);
NTIMP NTSTATUS NTAPI RtlCreateUserThread(HANDLE, void *, BOOLEAN, ULONG, ULONG, ULONG, void (__stdcall *)(void *),
                                         void *, HANDLE *, ULONG *);
NTIMP NTSTATUS NTAPI NtQueryInformationProcess(HANDLE, int, void *, ULONG, ULONG *);
NTIMP NTSTATUS NTAPI NtWaitForSingleObject(HANDLE, BOOLEAN, LARGE_INTEGER *);

#define FILE_READ_DATA          0x0001
#define FILE_LIST_DIRECTORY     0x0001
#define FILE_READ_ATTRIBUTES    0x0080
#define SYNCHRONIZE             0x00100000
#define FILE_SHARE_READ         1
#define FILE_SHARE_WRITE        2
#define FILE_OPEN               1
#define FILE_DIRECTORY_FILE     0x00000001
#define FILE_SYNCHRONOUS_IO_NONALERT 0x00000020
#define FILE_NON_DIRECTORY_FILE 0x00000040
#define OBJ_CASE_INSENSITIVE    0x40
#define FileBothDirectoryInformation 3
#define FileStandardInformation 5
#define ProcessUserModeIOPL     16
#define SE_TCB_PRIVILEGE        7
#define FILE_ATTRIBUTE_DIRECTORY 0x10

/* C runtime shims: the WDK's Libcntpr expects these from the kernel's CRT */
unsigned int __security_cookie = 0xBB40E64E;
void __fastcall __security_check_cookie(unsigned int c) { (void)c; }
extern void _ftol2(void);
__declspec(naked) void _ftol2_sse(void) { __asm jmp _ftol2 }

/* ------------------------------------------------------------------ */
/* ports                                                               */

static u8 inb(u16 p) { u8 v; __asm { mov dx, p } __asm { in al, dx } __asm { mov v, al } return v; }
static void outb(u16 p, u8 v) { __asm { mov dx, p } __asm { mov al, v } __asm { out dx, al } }

static void sleep_ms(int ms)
{
    LARGE_INTEGER t;
    t.QuadPart = -(__int64)ms * 10000;
    NtDelayExecution(0, &t);
}

static void wstr(UNICODE_STRING *u, WCHAR *buf, const char *s)
{
    int n = 0;
    while (s[n] && n < 255) { buf[n] = (WCHAR)(u8)s[n]; n++; }
    buf[n] = 0;
    u->Buffer = buf; u->Length = (unsigned short)(n * 2); u->MaximumLength = (unsigned short)(n * 2 + 2);
}

static void say(const char *s)              /* text console, before graphics */
{
    UNICODE_STRING u;
    WCHAR b[256];
    wstr(&u, b, s);
    NtDisplayString(&u);
}

/* ------------------------------------------------------------------ */
/* log: COM1                                                           */

static int s_com;

static void com_init(void)
{
    outb(0x3F9, 0x00); outb(0x3FB, 0x80); outb(0x3F8, 0x01); outb(0x3F9, 0x00);
    outb(0x3FB, 0x03); outb(0x3FA, 0xC7); outb(0x3FC, 0x03);
    s_com = inb(0x3FD) != 0xFF;
}

void host_log(const char *s)
{
    if (!s_com) return;
    for (; *s; s++) {
        int n = 100000;
        if (*s == '\n') { while (!(inb(0x3FD) & 0x20) && n--) ; outb(0x3F8, '\r'); n = 100000; }
        while (!(inb(0x3FD) & 0x20) && n--) ;
        outb(0x3F8, (u8)*s);
    }
}

static void fatal(const char *what, NTSTATUS st)
{
    char b[160];
    sprintf(b, "\nnt31: %s failed (status %08lX)\n", what, (unsigned long)st);
    say(b);
    host_log(b);
    for (;;) sleep_ms(1000);
}

/* ------------------------------------------------------------------ */
/* memory and time                                                     */

void *host_alloc(u32 size)
{
    void *p = NULL;
    ULONG sz = size;
    if (!NT_SUCCESS(NtAllocateVirtualMemory(NtCurrentProcess(), &p, 0, &sz, 0x3000, 0x04))) return NULL;
    return p;
}

static void nt_to_fields(LARGE_INTEGER *t, TIME_FIELDS *f) { RtlTimeToTimeFields(t, f); }

void host_time(int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    LARGE_INTEGER t;
    TIME_FIELDS f;
    NtQuerySystemTime(&t);
    nt_to_fields(&t, &f);
    *y = f.Year; *mo = f.Month; *d = f.Day; *h = f.Hour; *mi = f.Minute; *s = f.Second;
}

static void dos_stamp(LARGE_INTEGER *t, u16 *dt, u16 *dd)
{
    TIME_FIELDS f;
    nt_to_fields(t, &f);
    if (f.Year < 1980) f.Year = 1980;
    *dt = (u16)((f.Hour << 11) | (f.Minute << 5) | (f.Second / 2));
    *dd = (u16)(((f.Year - 1980) << 9) | (f.Month << 5) | f.Day);
}

/* ------------------------------------------------------------------ */
/* files: the CD, read-only, plus an in-memory overlay for writes      */

/* C:\: on the CD a folder of its own; an upgrade started from Windows (winnt32) can
   only put its boot files in $WIN_NT$.~BT\system32, so there it is that one */
static const char *s_root = "\\SystemRoot\\WIN31";

typedef struct OVF {
    char name[96];              /* upper-case, "\DIR\FILE.EXT" */
    u8  *data;
    u32  size, cap;
    int  used, deleted, isdir;
} OVF;
static OVF s_ov[96];

typedef struct HF { int used; HANDLE nt; OVF *ov; u32 pos, size; } HF;
static HF s_hf[64];

static void upcase(char *d, const char *s, int max)
{
    int i;
    for (i = 0; s[i] && i < max - 1; i++) d[i] = (char)((s[i] >= 'a' && s[i] <= 'z') ? s[i] - 32 : s[i]);
    d[i] = 0;
}

static OVF *ov_find(const char *path)
{
    char n[96];
    int i;
    upcase(n, path, sizeof(n));
    for (i = 0; i < 96; i++) if (s_ov[i].used && !strcmp(s_ov[i].name, n)) return &s_ov[i];
    return NULL;
}

static OVF *ov_new(const char *path)
{
    int i;
    OVF *o = ov_find(path);
    if (o) return o;
    for (i = 0; i < 96; i++) if (!s_ov[i].used) break;
    if (i == 96) return NULL;
    o = &s_ov[i];
    memset(o, 0, sizeof(*o));
    upcase(o->name, path, sizeof(o->name));
    o->used = 1;
    return o;
}

static void ov_reserve(OVF *o, u32 need)
{
    u8 *n;
    u32 cap;
    if (need <= o->cap) return;
    cap = o->cap ? o->cap : 4096;
    while (cap < need) cap *= 2;
    n = (u8 *)host_alloc(cap);                  /* old buffers are not freed: files are few and small */
    if (!n) return;
    if (o->size) memcpy(n, o->data, o->size);
    o->data = n; o->cap = cap;
}

static void nt_path(OBJECT_ATTRIBUTES *oa, UNICODE_STRING *u, WCHAR *buf, const char *path)
{
    char full[300];
    sprintf(full, "%s%s", s_root, path);
    if (full[strlen(full) - 1] == '\\' && strlen(full) > 1) full[strlen(full) - 1] = 0;
    wstr(u, buf, full);
    memset(oa, 0, sizeof(*oa));
    oa->Length = sizeof(*oa);
    oa->ObjectName = u;
    oa->Attributes = OBJ_CASE_INSENSITIVE;
}

static HANDLE cd_open(const char *path, int dir)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING u;
    WCHAR b[300];
    IO_STATUS_BLOCK io;
    HANDLE h;
    nt_path(&oa, &u, b, path);
    if (!NT_SUCCESS(NtCreateFile(&h, (dir ? FILE_LIST_DIRECTORY : FILE_READ_DATA) | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                                 &oa, &io, NULL, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                                 FILE_SYNCHRONOUS_IO_NONALERT | (dir ? FILE_DIRECTORY_FILE : FILE_NON_DIRECTORY_FILE),
                                 NULL, 0)))
        return NULL;
    return h;
}

static u32 cd_size(HANDLE h)
{
    IO_STATUS_BLOCK io;
    FILE_STANDARD_INFORMATION si;
    if (!NT_SUCCESS(NtQueryInformationFile(h, &io, &si, sizeof(si), FileStandardInformation))) return 0;
    return (u32)si.EndOfFile.QuadPart;
}

static int cd_read(HANDLE h, u32 pos, void *buf, u32 n)
{
    IO_STATUS_BLOCK io;
    LARGE_INTEGER off;
    NTSTATUS st;
    off.QuadPart = pos;
    st = NtReadFile(h, NULL, NULL, NULL, &io, buf, n, &off, NULL);
    if (st == (NTSTATUS)0xC0000011) return 0;  /* end of file */
    if (!NT_SUCCESS(st)) return -1;
    return (int)io.Information;
}

static int new_handle(void)
{
    int i;
    for (i = 1; i < 64; i++) if (!s_hf[i].used) { memset(&s_hf[i], 0, sizeof(s_hf[i])); s_hf[i].used = 1; return i; }
    return -1;
}

int host_open(const char *path, int mode, int create)
{
    OVF *o = ov_find(path);
    int h;
    if (create) {
        o = ov_new(path);
        if (!o) return -1;
        o->size = 0; o->deleted = 0; o->isdir = 0;
    } else if (o) {
        if (o->deleted || o->isdir) return -1;
    } else {
        HANDLE nt = cd_open(path, 0);
        if (!nt) return -1;
        /* Every file goes into memory whole when it is first opened, read or written: Win 3.1
           loads code and resources from its files as it goes, and the CD may be out by then. */
        o = ov_new(path);
        if (!o) { NtClose(nt); return -1; }
        o->size = 0;
        {
            u32 n = cd_size(nt);
            ov_reserve(o, n + 1);
            o->size = o->cap > n && cd_read(nt, 0, o->data, n) == (int)n ? n : 0;
            if (n && !o->size) { o->deleted = 1; NtClose(nt); return -1; }
        }
        NtClose(nt);
    }
    h = new_handle();
    if (h < 0) return -1;
    s_hf[h].ov = o;
    return h;
}

int host_read(int h, void *buf, u32 n)
{
    HF *f = &s_hf[h];
    int got;
    if (h <= 0 || h >= 64 || !f->used) return -1;
    if (f->ov) {
        if (f->pos >= f->ov->size) return 0;
        if (n > f->ov->size - f->pos) n = f->ov->size - f->pos;
        memcpy(buf, f->ov->data + f->pos, n);
        f->pos += n;
        return (int)n;
    }
    got = cd_read(f->nt, f->pos, buf, n);
    if (got > 0) f->pos += got;
    return got;
}

int host_write(int h, const void *buf, u32 n)
{
    HF *f = &s_hf[h];
    if (h <= 0 || h >= 64 || !f->used || !f->ov) return -1;
    ov_reserve(f->ov, f->pos + n);
    if (f->ov->cap < f->pos + n) return -1;
    if (f->pos > f->ov->size) memset(f->ov->data + f->ov->size, 0, f->pos - f->ov->size);
    memcpy(f->ov->data + f->pos, buf, n);
    f->pos += n;
    if (f->pos > f->ov->size) f->ov->size = f->pos;
    return (int)n;
}

s32 host_seek(int h, s32 off, int whence)
{
    HF *f = &s_hf[h];
    s32 base;
    if (h <= 0 || h >= 64 || !f->used) return -1;
    base = whence == 0 ? 0 : whence == 1 ? (s32)f->pos : (s32)(f->ov ? f->ov->size : f->size);
    if (base + off < 0) return -1;
    f->pos = (u32)(base + off);
    return (s32)f->pos;
}

void host_close(int h)
{
    if (h <= 0 || h >= 64 || !s_hf[h].used) return;
    if (s_hf[h].nt) NtClose(s_hf[h].nt);
    s_hf[h].used = 0;
}

int host_stat(const char *path, u32 *size, int *isdir, u16 *dt, u16 *dd)
{
    OVF *o = ov_find(path);
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING u;
    WCHAR b[300];
    FILE_NETWORK_OPEN_INFORMATION ni;
    if (o) {
        LARGE_INTEGER t;
        if (o->deleted) return -1;
        *size = o->size; *isdir = o->isdir;
        NtQuerySystemTime(&t);
        dos_stamp(&t, dt, dd);
        return 0;
    }
    if (!strcmp(path, "\\") || !path[0]) { *size = 0; *isdir = 1; *dt = 0; *dd = (u16)(18 << 9 | 1 << 5 | 1); return 0; }
    nt_path(&oa, &u, b, path);
    if (!NT_SUCCESS(NtQueryFullAttributesFile(&oa, &ni))) return -1;
    *size = (u32)ni.EndOfFile.QuadPart;
    *isdir = (ni.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    dos_stamp(&ni.LastWriteTime, dt, dd);
    return 0;
}

/* does overlay entry o live directly in directory dir (upper-case, no trailing \) */
static const char *in_dir(const OVF *o, const char *dir)
{
    int n = (int)strlen(dir);
    const char *rest;
    if (strncmp(o->name, dir, n) != 0 || o->name[n] != '\\') return NULL;
    rest = o->name + n + 1;
    return strchr(rest, '\\') ? NULL : rest;
}

int host_dir(const char *dirpath, int index, char *name, u32 *size, int *isdir, u16 *dt, u16 *dd)
{
    char dir[96];
    int i = 0, k;
    HANDLE h;
    static u8 buf[8192];
    upcase(dir, dirpath, sizeof(dir));
    if (dir[0] && dir[strlen(dir) - 1] == '\\') dir[strlen(dir) - 1] = 0;

    h = cd_open(dirpath, 1);
    if (h) {
        IO_STATUS_BLOCK io;
        BOOLEAN restart = 1;
        while (NT_SUCCESS(NtQueryDirectoryFile(h, NULL, NULL, NULL, &io, buf, sizeof(buf),
                                               FileBothDirectoryInformation, 0, NULL, restart))) {
            FILE_BOTH_DIR_INFORMATION *e = (FILE_BOTH_DIR_INFORMATION *)buf;
            restart = 0;
            for (;;) {
                char n[96], full[200];
                const WCHAR *w = e->ShortNameLength ? e->ShortName : e->FileName;
                int len = (e->ShortNameLength ? e->ShortNameLength : (int)e->FileNameLength) / 2, j;
                if (len > 95) len = 95;
                for (j = 0; j < len; j++) n[j] = (char)((w[j] >= 'a' && w[j] <= 'z') ? w[j] - 32 : w[j]);
                n[len] = 0;
                sprintf(full, "%s\\%s", dir, n);
                if (!ov_find(full)) {
                    if (i++ == index) {
                        strcpy(name, n);
                        *size = (u32)e->EndOfFile.QuadPart;
                        *isdir = (e->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                        dos_stamp(&e->LastWriteTime, dt, dd);
                        NtClose(h);
                        return 0;
                    }
                }
                if (!e->NextEntryOffset) break;
                e = (FILE_BOTH_DIR_INFORMATION *)((u8 *)e + e->NextEntryOffset);
            }
        }
        NtClose(h);
    }
    for (k = 0; k < 96; k++) {
        const char *n;
        if (!s_ov[k].used || s_ov[k].deleted || !(n = in_dir(&s_ov[k], dir))) continue;
        if (i++ == index) {
            LARGE_INTEGER t;
            strcpy(name, n);
            *size = s_ov[k].size; *isdir = s_ov[k].isdir;
            NtQuerySystemTime(&t);
            dos_stamp(&t, dt, dd);
            return 0;
        }
    }
    return -1;
}

int host_delete(const char *p)
{
    u32 sz; int d; u16 t, dd;
    OVF *o;
    if (host_stat(p, &sz, &d, &t, &dd) || d) return -1;
    o = ov_new(p);
    if (!o) return -1;
    o->deleted = 1; o->size = 0;
    return 0;
}

int host_mkdir(const char *p)
{
    OVF *o = ov_new(p);
    if (!o) return -1;
    o->isdir = 1; o->deleted = 0;
    return 0;
}

int host_rmdir(const char *p)
{
    OVF *o = ov_new(p);
    if (!o) return -1;
    o->deleted = 1;
    return 0;
}

int host_rename(const char *a, const char *b)
{
    int from = host_open(a, 2, 0), to;
    static u8 tmp[4096];
    int n;
    if (from < 0) return -1;
    to = host_open(b, 1, 1);
    if (to < 0) { host_close(from); return -1; }
    while ((n = host_read(from, tmp, sizeof(tmp))) > 0) host_write(to, tmp, (u32)n);
    host_close(from); host_close(to);
    return host_delete(a);
}

/* ------------------------------------------------------------------ */
/* real VGA: mode 12h, then copy planes and palette                     */

static volatile u8 *s_vram;
static u8 s_shadow[4][38400];
static u8 s_shown_pal[16][3];
static int s_pal_valid, s_cleared;

/* The graphics controller's window register, without disturbing setupdd: it may be
   between writing an index and its data, so interrupts stay off (we have IOPL) and the
   index is put back. */
static u8 vga_window(void)
{
    u8 i, v;
    __asm cli
    i = inb(0x3CE);
    outb(0x3CE, 6); v = inb(0x3CF);
    outb(0x3CE, i);
    __asm sti
    return v;
}

static void vga_hw_mode12(void)
{
    static const u8 seq[5] = { 0x03, 0x01, 0x0F, 0x00, 0x06 };
    static const u8 crtc[25] = { 0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0x0B, 0x3E, 0x00, 0x40, 0x00, 0x00,
                                 0x00, 0x00, 0x00, 0x00, 0xEA, 0x8C, 0xDF, 0x28, 0x00, 0xE7, 0x04, 0xE3, 0xFF };
    static const u8 gc[9] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x0F, 0xFF };  /* A0000-BFFFF */
    int i;
    outb(0x3C4, 0); outb(0x3C5, 0x01);          /* synchronous reset */
    outb(0x3C2, 0xE3);
    for (i = 1; i < 5; i++) { outb(0x3C4, (u8)i); outb(0x3C5, seq[i]); }
    outb(0x3C4, 0); outb(0x3C5, 0x03);
    outb(0x3D4, 0x11); outb(0x3D5, (u8)(inb(0x3D5) & 0x7F));
    for (i = 0; i < 25; i++) { outb(0x3D4, (u8)i); outb(0x3D5, crtc[i]); }
    for (i = 0; i < 9; i++) { outb(0x3CE, (u8)i); outb(0x3CF, gc[i]); }
    inb(0x3DA);
    for (i = 0; i < 16; i++) { outb(0x3C0, (u8)i); outb(0x3C0, (u8)i); }
    outb(0x3C0, 0x10); outb(0x3C0, 0x01);
    outb(0x3C0, 0x11); outb(0x3C0, 0x00);
    outb(0x3C0, 0x12); outb(0x3C0, 0x0F);
    outb(0x3C0, 0x13); outb(0x3C0, 0x00);
    outb(0x3C0, 0x14); outb(0x3C0, 0x00);
    outb(0x3C0, 0x20);
    /* black palette until the guest draws */
    outb(0x3C8, 0);
    for (i = 0; i < 48; i++) outb(0x3C9, 0);
    outb(0x3C4, 2); outb(0x3C5, 0x0F);
    for (i = 0; i < 38400; i++) s_vram[i] = 0;
}

static void present(void)
{
    const u8 *planes[4];
    u32 start, pitch;
    int w, h, p, y, band;
    u8 pal[16][3];
    if (!vga_planar(planes, &start, &pitch, &w, &h, pal)) {
        if (!s_cleared) {                       /* text mode or 256 colours: show black */
            outb(0x3C4, 2); outb(0x3C5, 0x0F);
            for (y = 0; y < 38400; y++) s_vram[y] = 0;
            memset(s_shadow, 0, sizeof(s_shadow));
            s_cleared = 1;
        }
        return;
    }
    s_cleared = 0;
    if (!s_pal_valid || memcmp(pal, s_shown_pal, sizeof(pal))) {
        int i;
        outb(0x3C8, 0);
        for (i = 0; i < 16; i++) { outb(0x3C9, pal[i][0]); outb(0x3C9, pal[i][1]); outb(0x3C9, pal[i][2]); }
        memcpy(s_shown_pal, pal, sizeof(pal));
        s_pal_valid = 1;
    }
    if (w > 640) w = 640;
    if (h > 480) h = 480;
    /* A few rows at a time through all four planes: going plane by plane over the whole
       screen, a changing dot shows for a moment in a colour that is neither old nor new. */
    for (band = 0; band < h; band += 8) {
        for (p = 0; p < 4; p++) {
            int selected = 0;
            for (y = band; y < band + 8 && y < h; y++) {
                u32 src = (start + (u32)y * pitch) & 0xFFFF;
                u8 *sh = &s_shadow[p][y * 80];
                int n = w / 8;
                if (src + n > 0x10000) continue;
                if (!memcmp(sh, planes[p] + src, n)) continue;
                if (!selected) {
                    if (vga_window() != 0x01) return;       /* setupdd just switched modes */
                    outb(0x3C4, 2); outb(0x3C5, (u8)(1 << p)); selected = 1;
                }
                memcpy((u8 *)s_vram + y * 80, planes[p] + src, n);
                memcpy(sh, planes[p] + src, n);
            }
        }
    }
    outb(0x3C4, 2); outb(0x3C5, 0x0F);          /* stray writes (setupdd's text) reach every plane */
}

/* ------------------------------------------------------------------ */
/* 8042, polled                                                         */

static u8 s_mpk[3];
static int s_mpn;

static void kbc_wait_in(void) { int n = 100000; while ((inb(0x64) & 2) && n--) ; }
static int kbc_read(void)
{
    int n = 200000;
    while (!(inb(0x64) & 1)) if (!n--) return -1;
    return inb(0x60);
}
static void kbc_cmd(u8 c) { kbc_wait_in(); outb(0x64, c); }
static void kbc_data(u8 d) { kbc_wait_in(); outb(0x60, d); }

static void kbc_init(void)
{
    int cb, n = 64;
    while ((inb(0x64) & 1) && n--) inb(0x60);
    kbc_cmd(0x20);
    cb = kbc_read();
    if (cb < 0) cb = 0x45;
    cb = (cb & ~0x33) | 0x40;                   /* no IRQs, both clocks on, set-1 translation */
    kbc_cmd(0x60); kbc_data((u8)cb);
    kbc_cmd(0xA8);
    kbc_cmd(0xD4); kbc_data(0xF6); kbc_read();
    kbc_cmd(0xD4); kbc_data(0xF4); kbc_read();
    n = 64;
    while ((inb(0x64) & 1) && n--) inb(0x60);
    emu_log("nt31: 8042 command byte %02X\n", cb);
}

static void poll_input(void)
{
    int n = 32;
    u8 st;
    while (((st = inb(0x64)) & 1) && n--) {
        u8 d = inb(0x60);
        if (st & 0x20) {
            if (s_mpn == 0 && !(d & 0x08)) continue;   /* resync on the first byte */
            s_mpk[s_mpn++] = d;
            if (s_mpn == 3) {
                int dx = s_mpk[1] - ((s_mpk[0] << 4) & 0x100);
                int dy = s_mpk[2] - ((s_mpk[0] << 3) & 0x100);
                s_mpn = 0;
                if (s_mpk[0] & 0xC0) dx = dy = 0;       /* overflow */
                ps2_mouse_move(dx, -dy, s_mpk[0] & 3);
            }
        } else {
            kbd_scancode(d);
        }
    }
}


/* ------------------------------------------------------------------ */
/* setupdd in the background                                            */
/*
 * The CD's own smss.exe (kept as USETUP.EXE) is started as a child; it opens
 * \Device\Setup and setupdd runs the whole text-mode setup. setupdd programs
 * the VGA for text mode and writes its screen at B8000. We keep putting the
 * VGA back in mode 12h with a 128K window, so its text writes land in plane
 * memory at offset 0x18000 where we can read them, and the screen keeps
 * showing Win 3.1. Keys reach setupdd through the 8042 "write keyboard
 * output buffer" command (D2), which i8042prt sees as a real key.
 */
static HANDLE s_usetup;                 /* the setup IOCTL thread: non-NULL once setupdd runs */

/*
 * USETUP's side of \Device\Setup, done here. IOCTL 0x220000 runs the whole
 * of text-mode setup inside setupdd, in the calling thread. setupdd asks
 * user mode for help through a shared area: it writes a request code and its
 * arguments, signals s_ev_req, and waits for s_ev_done; the code slot gets the
 * NTSTATUS back. Request codes and arguments as XP's USETUP implements them.
 */
#pragma pack(push, 4)
static struct {
    ULONG code;                                 /* request in, NTSTATUS out */
    union {
        struct { WCHAR *image, *cmdline; ULONG exitcode; } run;            /* 1 */
        struct { HANDLE dir; ULONG ctx; ULONG restart; UCHAR buf[0x400]; } qdir; /* 2 */
        struct { void *base; ULONG size; } flush;                           /* 3 */
        struct { HANDLE root; WCHAR *name; } delkey;                        /* 5 */
        struct { ULONG result; WCHAR name[1]; } dll;                        /* 6 */
        struct { HANDLE vol; } fs;                                          /* 7, 8, 9 */
        struct { WCHAR path[1]; } sec;                                      /* 10 */
        struct { ULONG access; WCHAR path[1]; } open;                       /* 11 */
        struct { LARGE_INTEGER min, max; WCHAR name[1]; } page;             /* 12 */
        struct { WCHAR *full; WCHAR path[1]; } full;                        /* 13 */
        UCHAR raw[0x804];
    } u;
} s_comm;
#pragma pack(pop)
static HANDLE s_ev_req, s_ev_done, s_setup_dev;
static void *s_usetup_image;


volatile int g_ssd_state;                       /* 0 idle, 1 running, 2 setupdd returned */
volatile ULONG g_ssd_requests;

static ULONG wlen(const WCHAR *w) { ULONG n = 0; while (w[n]) n++; return n; }
static void ustr(UNICODE_STRING *u, WCHAR *w)
{
    u->Buffer = w;
    u->Length = (unsigned short)(w ? wlen(w) * 2 : 0);
    u->MaximumLength = (unsigned short)(u->Length + 2);
}
static void oattr(OBJECT_ATTRIBUTES *oa, HANDLE root, UNICODE_STRING *name)
{
    memset(oa, 0, sizeof(*oa));
    oa->Length = sizeof(*oa); oa->RootDirectory = root; oa->ObjectName = name;
    oa->Attributes = OBJ_CASE_INSENSITIVE;
}

/* setupdd takes every string it shows from the message table of the image
   that started it, so map the CD's own USETUP.EXE and hand over its base. */
static NTSTATUS map_usetup_image(void)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    WCHAR b[64];
    HANDLE f, sec;
    ULONG size = 0;
    NTSTATUS st;
    wstr(&u, b, "\\SystemRoot\\System32\\usetup.exe");
    oattr(&oa, NULL, &u);
    st = NtOpenFile(&f, 0x00100021, &oa, &io, FILE_SHARE_READ, 0x20 | 0x40);   /* execute|read|sync */
    if (!NT_SUCCESS(st)) return st;
    st = NtCreateSection(&sec, 0x000F001F, NULL, NULL, 0x10, 0x01000000, f);   /* PAGE_EXECUTE, SEC_IMAGE */
    NtClose(f);
    if (!NT_SUCCESS(st)) return st;
    st = NtMapViewOfSection(sec, NtCurrentProcess(), &s_usetup_image, 0, 0, NULL, &size, 1, 0, 0x04);
    NtClose(sec);
    return st;
}

static NTSTATUS svc_run(void)
{
    UNICODE_STRING img, cmd, cwd;
    WCHAR root[2] = { '\\', 0 };
    static WCHAR env[2];
    void *params = NULL;
    ULONG info[0x44 / 4];
    NTSTATUS st;
    ustr(&img, s_comm.u.run.image);
    ustr(&cmd, s_comm.u.run.cmdline);
    ustr(&cwd, root);
    st = RtlCreateProcessParameters(&params, &img, NULL, &cwd, &cmd, env, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(st)) return st;
    ((ULONG *)params)[3] = 0;
    memset(info, 0, sizeof(info));
    info[0] = sizeof(info);
    st = RtlCreateUserProcess(&img, OBJ_CASE_INSENSITIVE, params, NULL, NULL, NULL, 0, NULL, NULL, info);
    RtlDestroyProcessParameters(params);
    if (!NT_SUCCESS(st)) return st;
    if (info[9] != 1) {                         /* SubSystemType: native only */
        NtTerminateProcess((HANDLE)info[1], 0xC000007B);
        NtWaitForSingleObject((HANDLE)info[2], 0, NULL);
        st = 0xC000007B;
    } else {
        ULONG pbi[6];
        NtResumeThread((HANDLE)info[2], NULL);
        NtWaitForSingleObject((HANDLE)info[1], 0, NULL);
        st = NtQueryInformationProcess((HANDLE)info[1], 0, pbi, sizeof(pbi), NULL);
        if (NT_SUCCESS(st)) s_comm.u.run.exitcode = pbi[0];
    }
    NtClose((HANDLE)info[2]);
    NtClose((HANDLE)info[1]);
    return st;
}

static NTSTATUS svc_set_security(void)
{
    static UCHAR sd[20], acl[256];
    static void *everyone, *system;
    static int built;
    static const UCHAR world[6] = { 0, 0, 0, 0, 0, 1 }, nt[6] = { 0, 0, 0, 0, 0, 5 };
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    NTSTATUS st;
    int pass;
    if (!built) {
        if (!NT_SUCCESS(RtlAllocateAndInitializeSid((void *)world, 1, 0, 0, 0, 0, 0, 0, 0, 0, &everyone)) ||
            !NT_SUCCESS(RtlAllocateAndInitializeSid((void *)nt, 1, 18, 0, 0, 0, 0, 0, 0, 0, &system)) ||
            !NT_SUCCESS(RtlCreateAcl(acl, sizeof(acl), 2)) ||
            !NT_SUCCESS(RtlAddAccessAllowedAce(acl, 2, 0x10000000, everyone)) ||
            !NT_SUCCESS(RtlCreateSecurityDescriptor(sd, 1)) ||
            !NT_SUCCESS(RtlSetDaclSecurityDescriptor(sd, 1, acl, 0)) ||
            !NT_SUCCESS(RtlSetOwnerSecurityDescriptor(sd, system, 0)))
            return 0xC0000001;
        built = 1;
    }
    for (pass = 0; pass < 2; pass++) {
        ULONG info = pass ? 1 : 4;              /* DACL, then owner */
        ULONG access = pass ? 0x80000 : 0x40000;
        ustr(&u, s_comm.u.sec.path);
        oattr(&oa, NULL, &u);
        st = NtOpenFile(&h, access, &oa, &io, 7, 0);
        if (!NT_SUCCESS(st)) return st;
        st = NtSetSecurityObject(h, info, sd);
        NtClose(h);
        if (!NT_SUCCESS(st)) return st;
    }
    return 0;
}

static NTSTATUS ssd_service(ULONG code)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    NTSTATUS st;
    switch (code) {
    case 1: return svc_run();
    case 2:
        return NtQueryDirectoryObject(s_comm.u.qdir.dir, s_comm.u.qdir.buf, sizeof(s_comm.u.qdir.buf), 1,
                                      (BOOLEAN)s_comm.u.qdir.restart, &s_comm.u.qdir.ctx, NULL);
    case 3:
        return NtFlushVirtualMemory(NtCurrentProcess(), &s_comm.u.flush.base, &s_comm.u.flush.size, &io);
    case 4:
        emu_log("nt31: setupdd asks for a restart\n");
        return NtShutdownSystem(1);
    case 5:
        ustr(&u, s_comm.u.delkey.name);
        oattr(&oa, s_comm.u.delkey.root, &u);
        st = NtOpenKey(&h, 0xF003F, &oa);
        if (!NT_SUCCESS(st)) return st;
        st = NtDeleteKey(h);
        NtClose(h);
        return st;
    case 6: {
        void *mod, *fn;
        ustr(&u, s_comm.u.dll.name);
        st = LdrLoadDll(NULL, NULL, &u, &mod);
        if (!NT_SUCCESS(st)) return st;
        st = LdrGetProcedureAddress(mod, NULL, 1, &fn);
        if (!NT_SUCCESS(st)) { LdrUnloadDll(mod); return st; }
        s_comm.u.dll.result = ((ULONG (__stdcall *)(void))fn)();
        return st;
    }
    case 7: case 8: case 9:
        return NtFsControlFile(s_comm.u.fs.vol, NULL, NULL, NULL, &io,
                               code == 7 ? 0x90018 : code == 8 ? 0x9001C : 0x90020, NULL, 0, NULL, 0);
    case 10: return svc_set_security();
    case 11:
        ustr(&u, s_comm.u.open.path);
        oattr(&oa, NULL, &u);
        st = NtOpenFile(&h, s_comm.u.open.access, &oa, &io, 0, 0x20);
        if (NT_SUCCESS(st)) NtClose(h);
        return st;
    case 12:
        ustr(&u, s_comm.u.page.name);
        return NtCreatePagingFile(&u, &s_comm.u.page.min, &s_comm.u.page.max, 0);
    case 13: {
        ULONG n = wlen(s_comm.u.full.path);
        WCHAR *out = s_comm.u.full.path + n + 1;
        s_comm.u.full.full = out;
        return RtlGetFullPathName_U(s_comm.u.full.path, (0x3FD - n) * 2, out, NULL) ? 0 : 0xC0000001;
    }
    }
    return 0xC000000D;
}

static void __stdcall ssd_service_thread(void *arg)
{
    (void)arg;
    while (NT_SUCCESS(NtWaitForSingleObject(s_ev_req, 0, NULL))) {
        ULONG code = s_comm.code;
        NTSTATUS st;
        if (code == 0) break;
        g_ssd_requests++;
        st = ssd_service(code);
        if (code != 2) emu_log("nt31: setupdd request %lu -> %08lX\n", code, st);
        s_comm.code = (ULONG)st;
        if (!NT_SUCCESS(NtSetEvent(s_ev_done, NULL))) break;
    }
    NtTerminateThread((HANDLE)-2, 0);
}

static void __stdcall ssd_setup_thread(void *arg)
{
    struct { HANDLE req, done; void *imagebase; ULONG sbi[11]; void *comm; } in;   /* 0x3C bytes */
    IO_STATUS_BLOCK io;
    NTSTATUS st;
    (void)arg;
    in.req = s_ev_req; in.done = s_ev_done;
    in.imagebase = s_usetup_image;            /* setupdd reads its message table from here */
    NtQuerySystemInformation(0, in.sbi, sizeof(in.sbi), NULL);
    in.comm = &s_comm;
    emu_log("nt31: starting setupdd\n");
    st = NtDeviceIoControlFile(s_setup_dev, NULL, NULL, NULL, &io, 0x220000, &in, sizeof(in), NULL, 0);
    emu_log("nt31: setupdd returned %08lX\n", st);
    g_ssd_state = 2;
    NtTerminateThread((HANDLE)-2, 0);
}

/* Do what USETUP does before setup starts, then run setupdd on its own thread. */
static int ssd_start(void)
{
    UNICODE_STRING u;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    WCHAR b[32];
    BOOLEAN was;
    HANDLE th;
    ULONG cid[2];
    NTSTATUS st;
    RtlAdjustPrivilege(17, 1, 0, &was);        /* backup, restore, shutdown, take ownership */
    RtlAdjustPrivilege(18, 1, 0, &was);
    RtlAdjustPrivilege(19, 1, 0, &was);
    RtlAdjustPrivilege(9, 1, 0, &was);
    st = map_usetup_image();
    emu_log("nt31: usetup.exe image at %p (%08lX)\n", s_usetup_image, st);
    if (!NT_SUCCESS(st)) return -1;
    st = NtInitializeRegistry(1);
    if (!NT_SUCCESS(st)) { emu_log("nt31: NtInitializeRegistry %08lX\n", st); return -1; }
    if (!NT_SUCCESS(st = NtCreateEvent(&s_ev_req, 0x1F0003, NULL, 1, 0)) ||
        !NT_SUCCESS(st = NtCreateEvent(&s_ev_done, 0x1F0003, NULL, 1, 0))) {
        emu_log("nt31: events %08lX\n", st); return -1;
    }
    wstr(&u, b, "\\Device\\Setup");
    oattr(&oa, NULL, &u);
    st = NtCreateFile(&s_setup_dev, 0x1F01FF, &oa, &io, NULL, 0, 0, 1, 0x20, NULL, 0);
    if (!NT_SUCCESS(st)) { emu_log("nt31: open \\Device\\Setup %08lX\n", st); return -1; }
    st = RtlCreateUserThread(NtCurrentProcess(), NULL, 0, 0, 0, 0, ssd_service_thread, NULL, &th, cid);
    if (!NT_SUCCESS(st)) { emu_log("nt31: service thread %08lX\n", st); return -1; }
    NtClose(th);
    st = RtlCreateUserThread(NtCurrentProcess(), NULL, 0, 0, 0, 0, ssd_setup_thread, NULL, &s_usetup, cid);
    if (!NT_SUCCESS(st)) { emu_log("nt31: setup thread %08lX\n", st); return -1; }
    g_ssd_state = 1;
    return 0;
}

/* setupdd changed the video mode: take the VGA back. What it drew in text
   mode (odd/even: chars at even offsets of plane 0, attributes at the same
   offsets of plane 1) is moved to where its later writes will land. */
static u8 s_ssd_save[8000];
/* An upgrade is setupdd's own show: it goes into 640x480 graphics and draws XP's
   16-colour setup screen itself. While it does, the VGA is all its; Win 3.1 runs on
   unseen, and is back when setupdd returns to text to ask something. */
static int s_ssd_graphics;

/* 1: the VGA is in our mode, ours to draw on and to read setupdd's text from */
#define SSD_ROWS 33                             /* setupdd's screen; its footer is the last row */
/* setupdd's text mode as it set it up: registers, font and colours. Mode 12h uses the same
   memory, so this is what puts the text screen back when Win 3.1 quits. */
static struct {
    int valid;
    u8 misc, pel, seq[5], crtc[25], gc[9], att[21], dac[768];
} s_txt;
static u8 s_txt_font[65536];                    /* plane 2 */

static void text_save(void)
{
    int i;
    s_txt.misc = inb(0x3CC);
    s_txt.pel = inb(0x3C6);
    for (i = 0; i < 5; i++) { outb(0x3C4, (u8)i); s_txt.seq[i] = inb(0x3C5); }
    for (i = 0; i < 25; i++) { outb(0x3D4, (u8)i); s_txt.crtc[i] = inb(0x3D5); }
    for (i = 0; i < 9; i++) { outb(0x3CE, (u8)i); s_txt.gc[i] = inb(0x3CF); }
    for (i = 0; i < 21; i++) { inb(0x3DA); outb(0x3C0, (u8)i); s_txt.att[i] = inb(0x3C1); }
    inb(0x3DA); outb(0x3C0, 0x20);
    outb(0x3C7, 0);
    for (i = 0; i < 768; i++) s_txt.dac[i] = inb(0x3C9);
    outb(0x3C4, 4); outb(0x3C5, 0x06);          /* the font, from plane 2 */
    outb(0x3CE, 5); outb(0x3CF, 0x00);
    outb(0x3CE, 6); outb(0x3CF, 0x05);
    outb(0x3CE, 4); outb(0x3CF, 2);
    for (i = 0; i < 65536; i++) s_txt_font[i] = s_vram[i];
    s_txt.valid = 1;
}

/* Back to it, with what setupdd's screen says now. Interrupts stay off, so setupdd cannot
   write half of something in the old layout and half in the new. */
static void text_restore(void)
{
    static u8 now[8000];
    int i, b;
    /* a page fault with interrupts off is a blue screen: have everything in memory first */
    for (i = 0; i < 65536; i += 1024) ((volatile u8 *)s_txt_font)[i] = s_txt_font[i];
    ((volatile u8 *)s_txt_font)[65535] = s_txt_font[65535];
    memset(now, 0, sizeof(now));
    *(volatile u8 *)&s_txt.dac[767] = s_txt.dac[767];
    {
        extern const u8 __ImageBase[];
        const u8 *base = __ImageBase, *nt = base + *(const u32 *)(base + 0x3C);
        const u8 *code = base + *(const u32 *)(nt + 0x2C);      /* BaseOfCode, SizeOfCode */
        volatile u8 sum = 0;
        for (b = 0; b < (int)*(const u32 *)(nt + 0x1C); b += 1024) sum += code[b];
    }
    __asm cli
    outb(0x3C4, 1); outb(0x3C5, (u8)(inb(0x3C5) | 0x20));       /* screen off meanwhile */
    outb(0x3CE, 5); outb(0x3CF, 0x00);
    outb(0x3CE, 4); outb(0x3CF, 0);
    for (i = 0; i < 8000; i++)
        now[i] = i < SSD_ROWS * 160 ? s_vram[0x18000 + i] : (i & 1) ? 0x07 : ' ';
    for (i = 0; i < 9; i++) { outb(0x3CE, (u8)i); outb(0x3CF, (u8)(i == 6 ? 0x05 : i == 8 ? 0xFF : 0)); }
    outb(0x3C4, 4); outb(0x3C5, 0x06);
    outb(0x3C4, 2); outb(0x3C5, 0x04);
    for (b = 0; b < 65536; b += 8192) {         /* the font sets that have anything in them */
        for (i = 0; i < 8192 && !s_txt_font[b + i]; i++) ;
        if (i < 8192) for (i = 0; i < 8192; i++) s_vram[b + i] = s_txt_font[b + i];
    }
    outb(0x3C4, 0); outb(0x3C5, 0x01);
    outb(0x3C2, s_txt.misc);
    for (i = 1; i < 5; i++) { outb(0x3C4, (u8)i); outb(0x3C5, (u8)(s_txt.seq[i] | (i == 1 ? 0x20 : 0))); }
    outb(0x3C4, 0); outb(0x3C5, 0x03);
    outb(0x3D4, 0x11); outb(0x3D5, (u8)(s_txt.crtc[0x11] & 0x7F));
    for (i = 0; i < 25; i++) { outb(0x3D4, (u8)i); outb(0x3D5, s_txt.crtc[i]); }
    for (i = 0; i < 9; i++) { outb(0x3CE, (u8)i); outb(0x3CF, s_txt.gc[i]); }
    for (i = 0; i < 21; i++) { inb(0x3DA); outb(0x3C0, (u8)i); outb(0x3C0, s_txt.att[i]); }
    inb(0x3DA); outb(0x3C0, 0x20);
    outb(0x3C6, s_txt.pel);
    outb(0x3C8, 0);
    for (i = 0; i < 768; i++) outb(0x3C9, s_txt.dac[i]);
    for (i = 0; i < 8000; i++) s_vram[0x18000 + i] = now[i];
    outb(0x3C4, 1); outb(0x3C5, s_txt.seq[1]);
    __asm sti
}

static int ssd_check_mode(void)
{
    static int seen;
    u8 gc6 = vga_window();
    int i;
    if (s_ssd_graphics) {
        if ((gc6 & 0x0F) != 0x0E) return 0;
        s_ssd_graphics = 0;
        emu_log("nt31: setupdd is back in text\n");
    }
    if (gc6 == 0x01) { seen = 0; return 1; }
    if (gc6 == 0x05) {                          /* A0000, graphics: let it settle, then stand back */
        if (++seen == 3) { seen = 0; s_ssd_graphics = 1; emu_log("nt31: setupdd draws its own graphics\n"); }
        return 0;
    }
    if ((gc6 & 0x0F) != 0x0E) { seen = 0; return 0; }       /* half-way through a mode switch */
    if (++seen < 4) { sleep_ms(5); return 0; }              /* let it load its font, too */
    seen = 0;
    text_save();
    outb(0x3C4, 4); outb(0x3C5, 0x06);          /* plain planar addressing */
    outb(0x3CE, 5); outb(0x3CF, 0x00);
    outb(0x3CE, 6); outb(0x3CF, 0x05);
    outb(0x3CE, 4); outb(0x3CF, 0);
    for (i = 0; i < 4000; i++) s_ssd_save[i * 2] = s_vram[i * 2];
    outb(0x3CE, 4); outb(0x3CF, 1);
    for (i = 0; i < 4000; i++) s_ssd_save[i * 2 + 1] = s_vram[i * 2];
    vga_hw_mode12();
    outb(0x3C4, 2); outb(0x3C5, 0x0F);
    for (i = 0; i < 8000; i++) s_vram[0x18000 + i] = s_ssd_save[i];
    memset(s_shadow, 0, sizeof(s_shadow));
    s_pal_valid = 0;
    emu_log("nt31: setupdd set a video mode (GC6=%02X), took the VGA back\n", gc6);
    return 1;
}

/* setupdd's screen, as the front end sees it: published once it has stopped
   changing for a few frames, so it never gets a half-drawn screen */
static u8 s_ssd_cur[8000], s_ssd_pub[8000];
static u32 s_ssd_curhash, s_ssd_texthash, s_ssd_serial;
static int s_ssd_still;

static void ssd_log_screen(void)
{
    char line[81];
    int r, c, e;
    emu_log("nt31: setupdd screen %lu:\n", (unsigned long)s_ssd_serial);
    for (r = 0; r < 50; r++) {
        for (c = 0; c < 80; c++) {
            u8 ch = s_ssd_pub[(r * 80 + c) * 2];
            line[c] = (char)(ch >= 0x20 && ch < 0x7F ? ch : ' ');
        }
        for (e = 79; e >= 0 && line[e] == ' '; e--) ;
        line[e + 1] = 0;
        if (e >= 0) emu_log("  %02d|%s\n", r, line);
    }
    /* the first few gauges, cell by cell (char/attr runs), to see how setupdd draws them */
    {
        static int dumps;
        int gauge = 0;
        for (r = 0; r < 50 * 80; r++) if (s_ssd_pub[r * 2] == '%') gauge = 1;
        if (!gauge || dumps >= 4) return;
        dumps++;
        for (r = 0; r < 50; r++) {
            int odd = 0;
            for (c = 0; c < 80; c++) {
                u8 ch = s_ssd_pub[(r * 80 + c) * 2];
                if ((ch >= 0xB0 && ch <= 0xDF) || ch == '%') odd = 1;
            }
            if (!odd) continue;
            emu_log("  %02d#", r);
            for (c = 0; c < 80; c = e) {
                u8 ch = s_ssd_pub[(r * 80 + c) * 2], at = s_ssd_pub[(r * 80 + c) * 2 + 1];
                for (e = c + 1; e < 80 && s_ssd_pub[(r * 80 + e) * 2] == ch && s_ssd_pub[(r * 80 + e) * 2 + 1] == at; e++) ;
                emu_log(" %02X/%02X*%d", ch, at, e - c);
            }
            emu_log("\n");
        }
    }
}

static void ssd_read_screen(void)
{
    volatile u8 *t = s_vram + 0x18000;
    u32 h = 0, th = 0;
    int i;
    outb(0x3CE, 4); outb(0x3CF, 0);             /* read plane 0 */
    for (i = 0; i < 8000; i++) {
        /* setupdd's screen is 33 rows, footer last; below it lies whatever the VGA had there */
        u8 b = i < SSD_ROWS * 160 ? t[i] : (i & 1) ? 0x17 : ' ';
        s_ssd_cur[i] = b;
        h = h * 31 + b;
        if (!(i & 1) && (b < '0' || b > '9')) th = th * 31 + b;   /* text, ignoring numbers */
    }
    if (h != s_ssd_curhash) { s_ssd_curhash = h; s_ssd_still = 0; return; }
    if (++s_ssd_still != 4) return;
    if (!memcmp(s_ssd_cur, s_ssd_pub, sizeof(s_ssd_pub))) return;
    memcpy(s_ssd_pub, s_ssd_cur, sizeof(s_ssd_pub));
    s_ssd_serial++;
    if (th != s_ssd_texthash) { s_ssd_texthash = th; ssd_log_screen(); }
}

static int ssd_find(const char *str)
{
    int r, c, n = (int)strlen(str);
    for (r = 0; r < 50; r++)
        for (c = 0; c + n <= 80; c++) {
            int k;
            for (k = 0; k < n && s_ssd_pub[(r * 80 + c + k) * 2] == (u8)str[k]; k++) ;
            if (k == n) return 1;
        }
    return 0;
}

/* ------------------------------------------------------------------ */
/* the 8042, shared with setupdd's i8042prt                             */
/*
 * Until setupdd shows its first screen that asks for keys, its keyboard
 * driver owns the 8042 (it is still initializing it).
 * Then we turn the controller's interrupts off and poll it for Win 3.1;
 * a key for setupdd is put in the output buffer with command D2 while the
 * keyboard interrupt is briefly on, so i8042prt reads it like a real key.
 */
static int s_kbc_ours;                          /* 1 once we poll the 8042 */
static u16 s_keyq[64];
static int s_keyq_r, s_keyq_w;

static void kbc_drain(void)
{
    int n = 64;
    while ((inb(0x64) & 1) && n--) { sleep_ms(1); inb(0x60); }
}

/* a command to the mouse, which answers FA and then `rest` more bytes: 1 if all of it came */
static int mouse_cmd(u8 c, int rest, int ms)
{
    int n, ack = 0;
    kbc_cmd(0xD4); kbc_data(c);
    for (n = 0; n < ms && !(ack && rest <= 0); ) {
        u8 st = inb(0x64), d;
        if (!(st & 1)) { sleep_ms(1); n++; continue; }
        d = inb(0x60);
        if (!(st & 0x20)) continue;             /* a key */
        if (ack) rest--;
        else if (d == 0xFA) ack = 1;
    }
    return ack && rest <= 0;
}

static u8 s_kbc_was;                            /* i8042prt's command byte */

static void kbc_take_over(void)
{
    int n = 100000, reset = 0, on = 0;
    __asm cli                                   /* or i8042prt's interrupt takes the answer */
    kbc_cmd(0x20);
    while (!(inb(0x64) & 1) && n--) ;
    s_kbc_was = inb(0x60);
    __asm sti
    for (n = 0; n < 3 && !on; n++) {
        kbc_cmd(0x60); kbc_data(0x44);          /* no IRQs, clocks on, translation */
        kbc_cmd(0xA8);
        kbc_drain();
        reset = mouse_cmd(0xFF, 2, 1000);       /* reset: plain 3-byte packets; ACK, AA, 00 */
        on = mouse_cmd(0xF4, 0, 60);
    }
    kbc_drain();
    s_mpn = 0;
    emu_log("nt31: 8042 command byte was %02X; mouse reset %s, on %s, %d tries\n", s_kbc_was,
            reset ? "ok" : "no answer", on ? "ok" : "no answer", n);
    s_kbc_ours = 1;
    emu_log("nt31: polling the 8042 for Win 3.1 from now on\n");
}

static void kbc_inject(u8 code)
{
    int n;
    for (n = 0; n < 50 && (inb(0x64) & 1); n++) poll_input();
    kbc_cmd(0x60); kbc_data(0x45);              /* keyboard IRQ on */
    kbc_cmd(0xD2); kbc_data(code);
    for (n = 0; n < 100 && (inb(0x64) & 1); n++) sleep_ms(1);   /* i8042prt reads it */
    kbc_cmd(0x60); kbc_data(0x44);
}

/* the whole controller back to setupdd's keyboard driver, with nothing left in its buffer:
   a byte nobody read would keep it from ever interrupting again */
static void kbc_give_back(void)
{
    u8 cb = (u8)(s_kbc_was & 0x40 ? (s_kbc_was | 0x01) & ~0x10 : 0x45);
    int n;
    kbc_cmd(0xD4); kbc_data(0xF5);              /* mouse off */
    sleep_ms(20);
    kbc_cmd(0xAD);                              /* the keyboard waits */
    kbc_drain();
    kbc_cmd(0x60); kbc_data(cb);                /* this lets it go on */
    kbc_cmd(0xAE);
    for (n = 0; n < 20 && (inb(0x64) & 1); n++) sleep_ms(1);
    if (inb(0x64) & 1) inb(0x60);
    s_kbc_ours = 0;
    emu_log("nt31: 8042 back to i8042prt, command byte %02X (was %02X), status %02X\n", cb, s_kbc_was, inb(0x64));
}

static int s_console;                           /* the Recovery Console was asked for */

static void ssd_send_keys(void)
{
    while (s_kbc_ours && s_keyq_r != s_keyq_w) {
        u16 k = s_keyq[s_keyq_r];
        s_keyq_r = (s_keyq_r + 1) & 63;
        if (k == 0x13 && ssd_find("Recovery Console")) s_console = 1;       /* R, on the screen that offers it */
        if (k & 0x100) kbc_inject(0xE0);
        kbc_inject((u8)k);
        sleep_ms(10);
        if (k & 0x100) kbc_inject(0xE0);
        kbc_inject((u8)(k | 0x80));
        sleep_ms(10);
    }
}

static void ssd_queue_key(u16 k)
{
    int w = (s_keyq_w + 1) & 63;
    if (w == s_keyq_r) return;
    s_keyq[s_keyq_w] = k;
    s_keyq_w = w;
}

/* ------------------------------------------------------------------ */
/* the bridge: FE 38 F0 from the Win 3.1 front end                     */
/*
 *   AX=0  probe          -> AX='S1' (5331h)
 *   AX=1  status         -> AX=state (0 not started, 1 running, 2 setupdd returned)
 *                           BX=screen serial, CX=requests served
 *   AX=2  screen         ES:DI <- 8000 bytes, char/attribute pairs, 80x50
 *   AX=3  key            BL=set-1 make code, BH bit 0 = E0 prefix
 */
/* Is there a disc in the drive setup runs from? (Always, if that is a hard disk.) Asks the
   device, not the file system, which would remember the old disc or complain about it. */
static int cd_present(void)
{
    static WCHAR dev[64];
    static int cd = -1;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING u, t;
    WCHAR b[300], to[300];
    IO_STATUS_BLOCK io;
    HANDLE h;
    NTSTATUS st;
    int i, n;
    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa); oa.ObjectName = &u; oa.Attributes = OBJ_CASE_INSENSITIVE;
    if (cd < 0) {                               /* \SystemRoot -> \ArcName\...cdrom()\I386 -> \Device\CdRom0 */
        cd = 0;
        wstr(&u, b, "\\SystemRoot");
        for (i = 0; i < 4; i++) {
            if (!NT_SUCCESS(NtOpenSymbolicLinkObject(&h, 1, &oa))) break;
            t.Buffer = to; t.Length = 0; t.MaximumLength = sizeof(to) - 2;
            st = NtQuerySymbolicLinkObject(h, &t, NULL);
            NtClose(h);
            if (!NT_SUCCESS(st)) break;
            /* two components are the device or the ARC name; the rest is a path on it */
            for (n = 1; n < t.Length / 2 && to[n] != '\\'; n++) ;
            for (n++; n < t.Length / 2 && to[n] != '\\'; n++) ;
            if (n > t.Length / 2) n = t.Length / 2;
            memcpy(b, to, n * 2); b[n] = 0;
            u.Buffer = b; u.Length = (u16)(n * 2); u.MaximumLength = (u16)(n * 2 + 2);
        }
        if (u.Length >= 28 && u.Length < 126 && b[8] == 'C' && b[9] == 'd') { memcpy(dev, b, u.Length + 2); cd = 1; }
        emu_log("nt31: setup runs from %s %S\n", cd ? "a CD," : "a disk,", b);
    }
    if (!cd) return 1;
    u.Buffer = dev;
    for (n = 0; dev[n]; n++) ;
    u.Length = (u16)(n * 2); u.MaximumLength = (u16)(n * 2 + 2);
    st = NtOpenFile(&h, FILE_READ_ATTRIBUTES | SYNCHRONIZE, &oa, &io, 7, FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(st)) { emu_log("nt31: CD drive open -> %08X\n", st); return 1; }
    st = NtDeviceIoControlFile(h, NULL, NULL, NULL, &io, 0x2D0800, NULL, 0, NULL, 0);    /* STORAGE_CHECK_VERIFY2 */
    NtClose(h);
    emu_log("nt31: disc check -> %08X\n", st);
    return NT_SUCCESS(st) || st == (NTSTATUS)0x80000016;     /* that one: changed, but there */
}

static int s_fe_up;                     /* the front end has started polling */

void host_bridge(void)
{
    switch (AX) {
    case 0: AX = 0x5331; break;
    case 1: s_fe_up = 1; AX = (u16)g_ssd_state; BX = (u16)s_ssd_serial; CX = (u16)g_ssd_requests; break;
    case 2: {
        u32 base = cpu.sr[S_ES].base + DI;
        int i;
        for (i = 0; i < 8000; i++) mem_wb(base + i, s_ssd_pub[i]);
        break;
    }
    case 3: ssd_queue_key((u16)(BL | ((BH & 1) << 8))); break;
    case 6: AX = (u16)cd_present(); break;
    case 5: AX = s_root[12] == 'S'; break;      /* 1: an upgrade, booted from $WIN_NT$.~BT */
    case 4: {   /* real milliseconds: Win 3.1's own clock falls behind while setupdd is busy */
        LARGE_INTEGER t, f;
        u32 ms;
        NtQueryPerformanceCounter(&t, &f);
        ms = (u32)(t.QuadPart / (f.QuadPart / 1000));
        AX = (u16)ms; DX = (u16)(ms >> 16);
        break;
    }
    default: AX = 0xFFFF;
    }
}


/* ------------------------------------------------------------------ */

static void map_vga(void)
{
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING u;
    WCHAR b[64];
    HANDLE sec;
    LARGE_INTEGER off;
    ULONG size = 0x20000;
    void *base = NULL;
    NTSTATUS st;
    wstr(&u, b, "\\Device\\PhysicalMemory");
    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa); oa.ObjectName = &u; oa.Attributes = OBJ_CASE_INSENSITIVE;
    st = NtOpenSection(&sec, 0x0006, &oa);      /* SECTION_MAP_READ | SECTION_MAP_WRITE */
    if (!NT_SUCCESS(st)) fatal("open \\Device\\PhysicalMemory", st);
    off.QuadPart = 0xA0000;
    st = NtMapViewOfSection(sec, NtCurrentProcess(), &base, 0, size, &off, &size, 1, 0, 0x204);
    if (!NT_SUCCESS(st)) fatal("map A0000", st);
    s_vram = (volatile u8 *)base;
}

/* The Recovery Console is a text console and setupdd's own. Win 3.1 is ended, not hidden:
   screen, keyboard and memory go back, and only the thread that serves setupdd's requests
   (it still runs programs and restarts the computer through us) stays. */
static void back_to_text(void)
{
    void *ram = g_ram;
    ULONG size = 0;
    g_running = 0;
    if (s_kbc_ours) kbc_give_back();
    text_restore();
    NtFreeVirtualMemory(NtCurrentProcess(), &ram, &size, 0x8000);       /* MEM_RELEASE */
    emu_log("nt31: Recovery Console: Win 3.1 ended, the text screen is setupdd's\n");
    for (;;) sleep_ms(60000);
}

void __stdcall NtProcessStartup(void *peb)
{
    BOOLEAN was;
    NTSTATUS st;
    LARGE_INTEGER t0, f, now;
    double freq;
    u64 last_frame = 0;
    (void)peb;

    say("\nnt31: native host starting\n");
    RtlAdjustPrivilege(SE_TCB_PRIVILEGE, 1, 0, &was);
    st = NtSetInformationProcess(NtCurrentProcess(), ProcessUserModeIOPL, NULL, 0);
    if (!NT_SUCCESS(st)) fatal("IOPL", st);
    com_init();
    emu_log("nt31: native host, IOPL ok\n");
    map_vga();
    {
        u32 sz; int d; u16 a, b;
        if (host_stat("\\DOSX.EXE", &sz, &d, &a, &b)) s_root = "\\SystemRoot\\System32";
        if (host_stat("\\DOSX.EXE", &sz, &d, &a, &b)) fatal("find DOSX.EXE", 0);
        emu_log("nt31: C:\\ is %s\n", s_root);
    }
    vga_hw_mode12();
    pc_init();
    if (dos_exec_shell("C:\\DOSX.EXE", "")) fatal("start DOSX.EXE", 0);
    if (ssd_start()) fatal("start setupdd", 0);

    NtQueryPerformanceCounter(&t0, &f);
    freq = (double)f.QuadPart;
    for (;;) {
        u64 target;
        int slices = 0, ours;
        if (s_kbc_ours) poll_input();
        NtQueryPerformanceCounter(&now, NULL);
        target = (u64)((double)(now.QuadPart - t0.QuadPart) * 1e9 / freq);
        /* While setupdd works Win 3.1 gets too little CPU to keep up with the clock. Drop the
           time it has missed, once its shell is up, so its timers go by real time. */
        if (s_fe_up && target > g_vtime + 60000000) g_vtime = target - 60000000;
        /* setupdd shares the CPU: at most ~half of it goes to Win 3.1 */
        while (g_running && g_vtime < target && slices++ < 25) {
            pc_run_slice(20000);
            if ((slices & 7) == 0 && s_kbc_ours) poll_input();
        }
        ours = ssd_check_mode();
        if (target - last_frame >= 33000000 || target < last_frame) {
            if (ours) ssd_read_screen();
            if (!s_kbc_ours && ssd_find("=")) kbc_take_over();   /* setupdd waits for keys: i8042prt is up */
            ssd_send_keys();
            if (ssd_find("Recovery Console") && !ssd_find("=")) s_console = 1;     /* started straight into it */
            if (s_console && ours && s_txt.valid) back_to_text();
            if (g_running && ours) present();
            last_frame = target;
        }
        if (!g_running) {
            static int said;
            if (!said++) emu_log("nt31: Win 3.1 stopped\n");
        }
        sleep_ms(g_vtime >= target ? 5 : 2);
    }
}

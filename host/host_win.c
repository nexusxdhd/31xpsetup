/* Desktop host. Drive C: is a folder on disk.
 *
 *   nt31 [-root DIR] [-trace] [-shot FILE.bmp -secs N] [-key SECS:SC ...] [-mouse SECS:DX,DY,BTN ...]
 *        PROGRAM [ARGS]
 *
 * Without -shot it opens a window (keyboard and mouse go to the guest).
 * With -shot it runs N virtual seconds headless, then writes the screen. */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "../emu/pc.h"

extern int g_trace_dos;

static char  s_root[MAX_PATH];
static FILE *s_logf;
static HANDLE s_files[256];

/* ------------------------------------------------------------------ */
/* host services                                                       */

void host_log(const char *s)
{
    fputs(s, stdout);
    if (s_logf) { fputs(s, s_logf); fflush(s_logf); }
}

void *host_alloc(u32 size)
{
    void *p = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    return p;
}

void host_time(int *y, int *mo, int *d, int *h, int *mi, int *s)
{
    SYSTEMTIME t;
    GetLocalTime(&t);
    *y = t.wYear; *mo = t.wMonth; *d = t.wDay; *h = t.wHour; *mi = t.wMinute; *s = t.wSecond;
}

static void full(const char *path, char *out)
{
    _snprintf(out, MAX_PATH - 1, "%s%s", s_root, path);
    out[MAX_PATH - 1] = 0;
}

int host_open(const char *path, int mode, int create)
{
    char f[MAX_PATH];
    HANDLE h;
    int i;
    DWORD acc = mode == 0 ? GENERIC_READ : mode == 1 ? GENERIC_WRITE : GENERIC_READ | GENERIC_WRITE;
    full(path, f);
    for (i = 1; i < 256; i++) if (!s_files[i]) break;
    if (i == 256) return -1;
    h = CreateFileA(f, acc, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    create ? CREATE_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE && mode == 2 && !create)
        h = CreateFileA(f, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    s_files[i] = h;
    return i;
}

int host_read(int h, void *buf, u32 n)
{
    DWORD got;
    if (!ReadFile(s_files[h], buf, n, &got, NULL)) return -1;
    return (int)got;
}

int host_write(int h, const void *buf, u32 n)
{
    DWORD put;
    if (!WriteFile(s_files[h], buf, n, &put, NULL)) return -1;
    return (int)put;
}

s32 host_seek(int h, s32 off, int whence)
{
    return (s32)SetFilePointer(s_files[h], off, NULL,
                               whence == 0 ? FILE_BEGIN : whence == 1 ? FILE_CURRENT : FILE_END);
}

void host_close(int h)
{
    if (h > 0 && h < 256 && s_files[h]) { CloseHandle(s_files[h]); s_files[h] = 0; }
}

static void ft_dos(const FILETIME *ft, u16 *dt, u16 *dd)
{
    FILETIME lt;
    WORD d = 0, t = 0;
    FileTimeToLocalFileTime(ft, &lt);
    FileTimeToDosDateTime(&lt, &d, &t);
    *dt = t; *dd = d;
}

int host_stat(const char *path, u32 *size, int *isdir, u16 *dt, u16 *dd)
{
    char f[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA a;
    full(path, f);
    if (!GetFileAttributesExA(f, GetFileExInfoStandard, &a)) return -1;
    *size = a.nFileSizeLow;
    *isdir = (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    ft_dos(&a.ftLastWriteTime, dt, dd);
    return 0;
}

int host_dir(const char *dir, int index, char *name, u32 *size, int *isdir, u16 *dt, u16 *dd)
{
    char f[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    int i = 0;
    full(dir, f);
    if (f[strlen(f) - 1] != '\\') strcat(f, "\\");
    strcat(f, "*");
    h = FindFirstFileA(f, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (i++ == index) {
            const char *n = fd.cAlternateFileName[0] ? fd.cAlternateFileName : fd.cFileName;
            strncpy(name, n, 259); name[259] = 0;
            *size = fd.nFileSizeLow;
            *isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            ft_dos(&fd.ftLastWriteTime, dt, dd);
            FindClose(h);
            return 0;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return -1;
}

int host_delete(const char *p) { char f[MAX_PATH]; full(p, f); return DeleteFileA(f) ? 0 : -1; }
int host_mkdir(const char *p) { char f[MAX_PATH]; full(p, f); return CreateDirectoryA(f, NULL) ? 0 : -1; }
int host_rmdir(const char *p) { char f[MAX_PATH]; full(p, f); return RemoveDirectoryA(f) ? 0 : -1; }
int host_rename(const char *a, const char *b)
{
    char f[MAX_PATH], g[MAX_PATH];
    full(a, f); full(b, g);
    return MoveFileA(f, g) ? 0 : -1;
}

/* ------------------------------------------------------------------ */
/* screen                                                              */

static u32 s_fb[640 * 480];
static int s_fbw, s_fbh;

static void write_bmp(const char *file)
{
    FILE *f = fopen(file, "wb");
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    int y, w = s_fbw ? s_fbw : 640, h = s_fbh ? s_fbh : 480;
    if (!f) return;
    memset(&fh, 0, sizeof(fh)); memset(&ih, 0, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + w * h * 4;
    ih.biSize = sizeof(ih); ih.biWidth = w; ih.biHeight = h; ih.biPlanes = 1; ih.biBitCount = 32;
    fwrite(&fh, sizeof(fh), 1, f);
    fwrite(&ih, sizeof(ih), 1, f);
    for (y = h - 1; y >= 0; y--) fwrite(s_fb + y * w, 4, w, f);
    fclose(f);
}

static void render(void)
{
    if (!vga_render(s_fb, 640, 480, &s_fbw, &s_fbh)) {
        memset(s_fb, 0, sizeof(s_fb));
        s_fbw = 640; s_fbh = 480;
    }
}

/* ------------------------------------------------------------------ */
/* window                                                              */

static HWND s_wnd;
static int s_mx = -1, s_my = -1, s_buttons;

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_DESTROY: PostQuitMessage(0); return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        u8 sc = (u8)((lp >> 16) & 0xFF);
        if (lp & (1 << 24)) kbd_scancode(0xE0);
        kbd_scancode((u8)(sc | ((m == WM_KEYUP || m == WM_SYSKEYUP) ? 0x80 : 0)));
        return 0;
    }
    case WM_MOUSEMOVE: case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP: {
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        int b = ((wp & MK_LBUTTON) ? 1 : 0) | ((wp & MK_RBUTTON) ? 2 : 0);
        if (s_mx < 0) { s_mx = x; s_my = y; }
        ps2_mouse_move(x - s_mx, y - s_my, b);
        s_mx = x; s_my = y; s_buttons = b;
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BITMAPINFO bi;
        HDC dc = BeginPaint(w, &ps);
        memset(&bi, 0, sizeof(bi));
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = s_fbw; bi.bmiHeader.biHeight = -s_fbh;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
        StretchDIBits(dc, 0, 0, 640, 480, 0, 0, s_fbw, s_fbh, s_fb, &bi, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(w, &ps);
        return 0;
    }
    }
    return DefWindowProcA(w, m, wp, lp);
}

static void run_window(void)
{
    WNDCLASSA wc;
    RECT r = { 0, 0, 640, 480 };
    MSG msg;
    DWORD start = GetTickCount();
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "nt31";
    RegisterClassA(&wc);
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    s_wnd = CreateWindowA("nt31", "Windows 3.1 (emulated)", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                          CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                          NULL, NULL, wc.hInstance, NULL);
    for (;;) {
        u64 target;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        /* keep virtual time at (or behind) real time */
        target = (u64)(GetTickCount() - start) * 1000000;
        while (g_running && g_vtime < target) {
            pc_run_slice(20000);
            if (GetTickCount() - start > target / 1000000 + 50) break;
        }
        render();
        InvalidateRect(s_wnd, NULL, FALSE);
        Sleep(10);
    }
}

/* ------------------------------------------------------------------ */

typedef struct KEYEV { double at; int sc, dx, dy, b; } KEYEV;   /* sc < 0: mouse */

int main(int argc, char **argv)
{
    const char *shot = NULL, *prog = NULL;
    char tail[128] = "";
    double secs = 20;
    KEYEV keys[64];
    int nkeys = 0, ki = 0, i;

    GetModuleFileNameA(NULL, s_root, MAX_PATH);
    *strrchr(s_root, '\\') = 0;
    strcat(s_root, "\\..\\mini");
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-root") && i + 1 < argc) strcpy(s_root, argv[++i]);
        else if (!strcmp(argv[i], "-trace")) g_trace_dos = 1;
        else if (!strcmp(argv[i], "-watch") && i + 1 < argc) {
            extern u32 g_watch_lo, g_watch_hi;
            g_watch_lo = strtoul(argv[++i], NULL, 16); g_watch_hi = g_watch_lo + 4;
        }
        else if (!strcmp(argv[i], "-shot") && i + 1 < argc) shot = argv[++i];
        else if (!strcmp(argv[i], "-secs") && i + 1 < argc) secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "-key") && i + 1 < argc && nkeys < 64) {
            char *c = strchr(argv[++i], ':');
            if (c) { keys[nkeys].at = atof(argv[i]); keys[nkeys].sc = (int)strtol(c + 1, NULL, 16); nkeys++; }
        }
        else if (!strcmp(argv[i], "-mouse") && i + 1 < argc && nkeys < 64) {   /* SECS:dx,dy,buttons */
            KEYEV *k = &keys[nkeys];
            char *c = strchr(argv[++i], ':');
            if (c && sscanf(c + 1, "%d,%d,%d", &k->dx, &k->dy, &k->b) == 3) { k->at = atof(argv[i]); k->sc = -1; nkeys++; }
        }
        else if (!prog) prog = argv[i];
        else { if (tail[0]) strcat(tail, " "); strncat(tail, argv[i], sizeof(tail) - strlen(tail) - 2); }
    }
    if (!prog) prog = "C:\\DOSX.EXE";
    if (tail[0]) { memmove(tail + 1, tail, strlen(tail) + 1); tail[0] = ' '; }
    {
        char lp[MAX_PATH];
        GetModuleFileNameA(NULL, lp, MAX_PATH);
        *strrchr(lp, '\\') = 0;
        strcat(lp, "\\nt31.log");
        s_logf = fopen(lp, "w");
    }

    pc_init();
    if (dos_exec_shell(prog, tail)) { emu_log("cannot start %s\n", prog); return 1; }

    if (!shot) { run_window(); return 0; }

    while (g_running && g_vtime < (u64)(secs * 1e9)) {
        while (ki < nkeys && g_vtime >= (u64)(keys[ki].at * 1e9)) {
            KEYEV *k = &keys[ki++];
            if (k->sc < 0) ps2_mouse_move(k->dx, k->dy, k->b);
            else kbd_scancode((u8)k->sc);
        }
        pc_run_slice(20000);
    }
    emu_log("\n-- stopped at %.2f s virtual, %I64u instructions, CS:IP=%04X:%08X %s mode%s\n",
            (double)g_vtime / 1e9, cpu.icount, cpu.sr[S_CS].sel, cpu.eip,
            PMODE ? "protected" : "real", cpu.halted ? ", halted" : "");
    vga_text_dump();
    render();
    { extern void vga_dump_regs(void); vga_dump_regs(); cpu_dump_trace(); }
    write_bmp(shot);
    return 0;
}

/* ------------------------------------------------------------------ */
/* the front end's bridge, with a stand-in for setupdd                   */
/*
 * Replays setupdd screens captured from a real run (sim\screens.txt, one
 * "=== name" block of 34 rows each) with setupdd's colours, a movable
 * highlight on list screens, and timed percentages, so the front end can be
 * tried on the desktop. Same calls as host_nt.c.
 */
#define SIM_ROWS 34
typedef struct { char name[16]; char row[SIM_ROWS][81]; } SIMSCR;
static SIMSCR s_sim[16];
static int s_nsim, s_cur = -1, s_hl, s_pct;
static u16 s_serial;
static u64 s_t0;
static u8 s_simbuf[8000];

static int sim_find(const char *n)
{
    int i;
    for (i = 0; i < s_nsim; i++) if (!strcmp(s_sim[i].name, n)) return i;
    return -1;
}

static void sim_load(void)
{
    FILE *f;
    char line[256];
    int r = 0;
    char path[MAX_PATH], *e;
    GetModuleFileName(NULL, path, sizeof(path));
    e = strrchr(path, '\\');
    strcpy(e ? e + 1 : path, "..\\sim\\screens.txt");
    f = fopen(path, "r");
    if (!f) { emu_log("sim: no %s\n", path); return; }
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (!strncmp(line, "=== ", 4) && s_nsim < 16) {
            strncpy(s_sim[s_nsim].name, line + 4, 15);
            s_nsim++; r = 0;
        } else if (s_nsim && r < SIM_ROWS) {
            strncpy(s_sim[s_nsim - 1].row[r++], line, 80);
        }
    }
    fclose(f);
}

/* list rows of the screens that have one */
static int sim_list(int *lo, int *hi)
{
    const char *n = s_cur >= 0 ? s_sim[s_cur].name : "";
    if (!strcmp(n, "parts")) { *lo = 18; *hi = 18; return 1; }
    if (!strcmp(n, "format")) { *lo = 17; *hi = 20; return 1; }
    return 0;
}

static int sim_pct_row(void)
{
    const char *n = s_sim[s_cur].name;
    if (!strcmp(n, "formatting")) return 24;
    if (!strcmp(n, "examine") || !strcmp(n, "copy")) return 17;
    return -1;
}

static void sim_go(const char *n)
{
    int i = sim_find(n), lo, hi;
    if (i < 0) return;
    s_cur = i;
    s_pct = 0;
    s_t0 = g_vtime;
    s_hl = sim_list(&lo, &hi) ? lo : -1;
}

static void sim_render(void)
{
    int r, c, lo = 0, hi = -1, pr;
    const SIMSCR *sc = &s_sim[s_cur];
    char pct[8];
    memset(s_simbuf, 0, sizeof(s_simbuf));
    for (r = 0; r < SIM_ROWS; r++)
        for (c = 0; c < 80; c++) {
            char ch = sc->row[r][c] ? sc->row[r][c] : ' ';
            int k = (r * 80 + c) * 2;
            if (c > 0 && !sc->row[r][c - 1]) ch = ' ';
            if (c > (int)strlen(sc->row[r])) ch = ' ';
            s_simbuf[k] = (u8)ch;
            s_simbuf[k + 1] = (u8)(r == 32 ? 0x70 : 0x1F);
        }
    if (!strcmp(sc->name, "parts")) {          /* setupdd's frame around the list */
        for (c = 1; c < 79; c++) { s_simbuf[(15 * 80 + c) * 2] = 0xC4; s_simbuf[(19 * 80 + c) * 2] = 0xC4; }
        s_simbuf[(15 * 80 + 1) * 2] = 0xDA; s_simbuf[(15 * 80 + 78) * 2] = 0xBF;
        s_simbuf[(19 * 80 + 1) * 2] = 0xC0; s_simbuf[(19 * 80 + 78) * 2] = 0xD9;
        for (r = 16; r <= 18; r++) { s_simbuf[(r * 80 + 1) * 2] = 0xB3; s_simbuf[(r * 80 + 78) * 2] = 0xB3; }
    }
    if (sim_list(&lo, &hi) && s_hl >= 0)
        for (c = 2; c < 78; c++) s_simbuf[(s_hl * 80 + c) * 2 + 1] = 0x71;
    if ((pr = sim_pct_row()) >= 0) {
        for (c = 0; c < 80; c++) s_simbuf[(pr * 80 + c) * 2] = ' ';
        sprintf(pct, "%d%%", s_pct);
        for (c = 0; pct[c]; c++) s_simbuf[(pr * 80 + 37 + c) * 2] = (u8)pct[c];
    }
    s_serial++;
}

static void sim_tick(void)
{
    int pr;
    if (s_cur < 0) {
        sim_load();
        if (!s_nsim) return;
        sim_go("welcome");
        sim_render();
        return;
    }
    if ((pr = sim_pct_row()) >= 0) {
        int p = (int)((g_vtime - s_t0) / 100000000ull);   /* 10% a virtual second */
        if (p > 100) p = 100;
        if (p != s_pct) {
            s_pct = p;
            if (p >= 50 && getenv("SIM_ERROR") && !strcmp(s_sim[s_cur].name, "copy") && sim_find("copyerr") >= 0) {
                sim_go("copyerr");
                sim_render();
                return;
            }
            if (p == 100) {
                const char *n = s_sim[s_cur].name;
                sim_go(!strcmp(n, "formatting") ? "examine" : !strcmp(n, "examine") ? "copy" : "done");
            }
            sim_render();
        }
    }
}

static void sim_key(int k)
{
    const char *n = s_sim[s_cur].name;
    int lo, hi;
    if (k == 0x150 || k == 0x148) {
        if (sim_list(&lo, &hi)) {
            s_hl += k == 0x150 ? 1 : -1;
            if (s_hl < lo) s_hl = lo;
            if (s_hl > hi) s_hl = hi;
        }
    } else if (!strcmp(n, "welcome") && k == 0x1C) sim_go("eula");
    else if (!strcmp(n, "eula") && k == 0x42) sim_go("parts");
    else if (!strcmp(n, "parts") && k == 0x1C) sim_go("format");
    else if (!strcmp(n, "format") && k == 0x1C) sim_go("formatting");
    else if (!strcmp(n, "format") && k == 0x01) sim_go("parts");
    else if (!strcmp(n, "copyerr") && (k == 0x1C || k == 0x01)) sim_go("copy");
    else return;
    emu_log("sim: key %03X -> %s\n", k, s_sim[s_cur].name);
    sim_render();
}

void host_bridge(void)
{
    sim_tick();
    switch (AX) {
    case 0: AX = 0x5331; break;
    case 1: AX = 1; BX = s_serial; CX = 0; break;
    case 2: {
        u32 base = cpu.sr[S_ES].base + DI;
        int i;
        for (i = 0; i < 8000; i++) mem_wb(base + i, s_simbuf[i]);
        break;
    }
    case 3: if (s_cur >= 0) sim_key(BL | ((BH & 1) << 8)); break;
    case 6: AX = !(getenv("SIM_ERROR") && !strcmp(getenv("SIM_ERROR"), "nodisc")); break;
    case 5: AX = 0; break;                      /* not an upgrade */
    case 4: {   /* milliseconds, on the simulated setupdd's clock (virtual time) */
        u32 ms = (u32)(g_vtime / 1000000);
        AX = (u16)ms; DX = (u16)(ms >> 16);
        break;
    }
    default: AX = 0xFFFF;
    }
}

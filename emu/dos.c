/* MS-DOS 5.0 in native code. Drive C: is a host directory. The structures
 * the Windows kernel reads directly (List of Lists, SFT, CDS, PSP/JFT, MCB
 * chain, swappable data area) are kept in guest memory in DOS layout. */
#include <string.h>
#include <stdio.h>
#include "pc.h"

int g_trace_dos;

#define DOSSEG      0x0060
#define SDA_OFF     0x0000
#define LOL_OFF     0x0102
#define DEV_OFF     0x0180
#define RETF_OFF    0x01F0
#define DPB_OFF     0x0200
#define CDS_OFF     0x0240
#define CDS_SIZE    0x58
#define NDRIVES     5
#define SWAP_OFF    0x0400
#define DBUF_OFF    0x0420
#define FCBT_OFF    0x0440
#define UCASE_OFF   0x0460
#define FTERM_OFF   0x04E4
#define COLL_OFF    0x0500
#define DBCS_OFF    0x0610
#define CINFO_OFF   0x0620
#define SFT_OFF     0x0700
#define NSFT        40
#define SFTE        0x3B
#define FIRST_MCB   0x0170
#define MEM_TOP     0xA000

#define D(off)      (((u32)DOSSEG << 4) + (off))
#define SDA(o)      D(SDA_OFF + (o))
#define SFT(i, o)   D(SFT_OFF + 6 + (i) * SFTE + (o))
#define CDS(d, o)   D(CDS_OFF + (d) * CDS_SIZE + (o))

enum { DEV_NONE, DEV_FILE, DEV_CON, DEV_NUL, DEV_AUX, DEV_PRN };
static int  s_host[NSFT];
static int  s_devtype[NSFT];
static u16  s_retcode;
static u16  s_root_psp;
static u16  s_exec_ret_stub;
static u16  s_iret_stub;
static char s_search[32][128];
static int  s_search_next;

static u32 lin(u16 seg, u16 off) { return ((u32)seg << 4) + off; }

static u16 cur_psp(void) { return mem_rw(SDA(0x10)); }
static void set_psp(u16 p) { mem_ww(SDA(0x10), p); }
static u32 dta(void) { return lin(mem_rw(SDA(0x0E)), mem_rw(SDA(0x0C))); }

static void get_asciz(u32 a, char *buf, int max)
{
    int i;
    for (i = 0; i < max - 1; i++) { buf[i] = (char)mem_rb(a + i); if (!buf[i]) break; }
    buf[i] = 0;
}
static void put_asciz(u32 a, const char *s)
{
    do mem_wb(a++, (u8)*s); while (*s++);
}
static char upc(char c) { return (char)(c >= 'a' && c <= 'z' ? c - 32 : c); }

static void ok(void) { iret_cf(0); }
static void err(u16 code)
{
    AX = code;
    mem_ww(SDA(4), code);
    mem_wb(SDA(6), 1);
    mem_wb(SDA(7), 1);
    iret_cf(1);
}

/* ------------------------------------------------------------------ */
/* memory arena                                                        */

#define MCB(s)  ((u32)(s) << 4)

static int mcb_ok(u16 m) { u8 t = mem_rb(MCB(m)); return t == 'M' || t == 'Z'; }

static void mcb_merge(void)
{
    u16 m = FIRST_MCB;
    while (mcb_ok(m) && mem_rb(MCB(m)) == 'M') {
        u16 n = (u16)(m + 1 + mem_rw(MCB(m) + 3));
        if (!mcb_ok(n)) break;
        if (mem_rw(MCB(m) + 1) == 0 && mem_rw(MCB(n) + 1) == 0) {
            mem_ww(MCB(m) + 3, (u16)(mem_rw(MCB(m) + 3) + 1 + mem_rw(MCB(n) + 3)));
            mem_wb(MCB(m), mem_rb(MCB(n)));
            continue;
        }
        m = n;
    }
}

static int mcb_alloc(u16 paras, u16 owner, u16 *seg, u16 *largest)
{
    u16 m = FIRST_MCB, best = 0;
    mcb_merge();
    *largest = 0;
    for (;;) {
        u16 sz;
        if (!mcb_ok(m)) { emu_log("dos: memory arena damaged at %04X\n", m); return 7; }
        sz = mem_rw(MCB(m) + 3);
        if (mem_rw(MCB(m) + 1) == 0) {
            if (sz > *largest) *largest = sz;
            if (!best && sz >= paras) best = m;
        }
        if (mem_rb(MCB(m)) == 'Z') break;
        m = (u16)(m + 1 + sz);
    }
    if (!best) return 8;
    {
        u16 sz = mem_rw(MCB(best) + 3);
        if (sz > paras) {
            u16 n = (u16)(best + 1 + paras);
            mem_wb(MCB(n), mem_rb(MCB(best)));
            mem_ww(MCB(n) + 1, 0);
            mem_ww(MCB(n) + 3, (u16)(sz - paras - 1));
            mem_wb(MCB(best), 'M');
            mem_ww(MCB(best) + 3, paras);
        }
        mem_ww(MCB(best) + 1, owner);
        *seg = (u16)(best + 1);
    }
    return 0;
}

static int mcb_free(u16 seg)
{
    u16 m = (u16)(seg - 1);
    if (!mcb_ok(m)) return 9;
    mem_ww(MCB(m) + 1, 0);
    return 0;
}

static int mcb_resize(u16 seg, u16 paras, u16 *maxp)
{
    u16 m = (u16)(seg - 1), sz, n, avail;
    if (!mcb_ok(m)) return 9;
    mcb_merge();
    sz = mem_rw(MCB(m) + 3);
    if (paras <= sz) {
        if (paras < sz) {
            n = (u16)(m + 1 + paras);
            mem_wb(MCB(n), mem_rb(MCB(m)));
            mem_ww(MCB(n) + 1, 0);
            mem_ww(MCB(n) + 3, (u16)(sz - paras - 1));
            mem_wb(MCB(m), 'M');
            mem_ww(MCB(m) + 3, paras);
            mcb_merge();
        }
        return 0;
    }
    avail = sz;
    n = (u16)(m + 1 + sz);
    if (mem_rb(MCB(m)) == 'M' && mcb_ok(n) && mem_rw(MCB(n) + 1) == 0)
        avail = (u16)(sz + 1 + mem_rw(MCB(n) + 3));
    if (paras > avail) { *maxp = avail; return 8; }
    {   /* absorb the next free block, then trim */
        u8 t = mem_rb(MCB(n));
        mem_ww(MCB(m) + 3, avail);
        mem_wb(MCB(m), t);
        if (paras < avail) {
            u16 k = (u16)(m + 1 + paras);
            mem_wb(MCB(k), t);
            mem_ww(MCB(k) + 1, 0);
            mem_ww(MCB(k) + 3, (u16)(avail - paras - 1));
            mem_wb(MCB(m), 'M');
            mem_ww(MCB(m) + 3, paras);
        }
    }
    return 0;
}

static void mcb_set_name(u16 seg, const char *name)
{
    int i;
    for (i = 0; i < 8; i++) mem_wb(MCB(seg - 1) + 8 + i, (u8)(*name && *name != '.' ? *name++ : 0));
}

static void mcb_free_owner(u16 psp)
{
    u16 m = FIRST_MCB;
    while (mcb_ok(m)) {
        if (mem_rw(MCB(m) + 1) == psp) mem_ww(MCB(m) + 1, 0);
        if (mem_rb(MCB(m)) == 'Z') break;
        m = (u16)(m + 1 + mem_rw(MCB(m) + 3));
    }
    mcb_merge();
}

/* ------------------------------------------------------------------ */
/* paths                                                               */

static int cur_drive(void) { return mem_rb(SDA(0x16)); }

static const char *s_devnames[] = { "CON", "NUL", "AUX", "PRN", "CLOCK$", "COM1", "LPT1", 0 };

/* DOS path -> canonical "C:\DIR\FILE.EXT". Returns 0 or a DOS error. */
static int resolve(const char *src, char *out, int *dev)
{
    char tmp[260], comp[16];
    int drive, n, i;
    const char *p = src;
    *dev = 0;
    if (p[0] && p[1] == ':') { drive = upc(p[0]) - 'A'; p += 2; }
    else drive = cur_drive();
    if (drive < 0 || drive >= NDRIVES || !(mem_rw(CDS(drive, 0x43)) & 0x4000)) return 15;
    if (*p == '\\' || *p == '/') { tmp[0] = 0; }
    else {
        get_asciz(CDS(drive, 0), tmp, sizeof(tmp));
        memmove(tmp, tmp + 2, strlen(tmp + 2) + 1);    /* drop "C:" */
        if (tmp[0] == '\\' && !tmp[1]) tmp[0] = 0;
    }
    n = (int)strlen(tmp);
    while (*p) {
        int ci = 0, ext = -1, base = 0;
        while (*p == '\\' || *p == '/') p++;
        if (!*p) break;
        while (*p && *p != '\\' && *p != '/') {
            char c = upc(*p++);
            if (ci < 15) comp[ci++] = c;
        }
        comp[ci] = 0;
        if (!strcmp(comp, ".")) continue;
        if (!strcmp(comp, "..")) {
            while (n > 0 && tmp[n - 1] != '\\') n--;
            if (n > 0) n--;
            tmp[n] = 0;
            continue;
        }
        /* truncate to 8.3 */
        {
            char b[16];
            int bi = 0, j;
            for (j = 0; comp[j]; j++) if (comp[j] == '.') { ext = j; }
            for (j = 0; comp[j] && j != ext && base < 8; j++, base++) b[bi++] = comp[j];
            if (ext >= 0) {
                int k = 0;
                b[bi++] = '.';
                for (j = ext + 1; comp[j] && k < 3; j++, k++) b[bi++] = comp[j];
            }
            b[bi] = 0;
            if (n + 1 + bi >= 250) return 3;
            tmp[n++] = '\\';
            strcpy(tmp + n, b);
            n += bi;
        }
    }
    if (!n) { tmp[0] = '\\'; tmp[1] = 0; }
    out[0] = (char)('A' + drive); out[1] = ':';
    strcpy(out + 2, tmp);
    /* device names in any directory */
    {
        const char *last = strrchr(out, '\\');
        char b[16];
        last = last ? last + 1 : out;
        for (i = 0; last[i] && last[i] != '.' && i < 15; i++) b[i] = last[i];
        b[i] = 0;
        for (i = 0; s_devnames[i]; i++) if (!strcmp(b, s_devnames[i])) { *dev = i + 1; break; }
    }
    return 0;
}

static int resolve_guest(u32 a, char *out, int *dev)
{
    char src[260];
    get_asciz(a, src, sizeof(src));
    return resolve(src, out, dev);
}

/* "NAME.EXT" -> 11-char FCB form, '*' expanded to '?' */
static void to_fcb(const char *name, char *f)
{
    int i = 0;
    memset(f, ' ', 11);
    while (*name && *name != '.' && i < 8) {
        if (*name == '*') { while (i < 8) f[i++] = '?'; name++; break; }
        f[i++] = upc(*name++);
    }
    while (*name && *name != '.') name++;
    if (*name == '.') {
        name++;
        i = 8;
        while (*name && i < 11) {
            if (*name == '*') { while (i < 11) f[i++] = '?'; break; }
            f[i++] = upc(*name++);
        }
    }
}

static int fcb_match(const char *pat, const char *f)
{
    int i;
    for (i = 0; i < 11; i++) if (pat[i] != '?' && pat[i] != f[i]) return 0;
    return 1;
}

static int is83(const char *n)
{
    int base = 0, ext = -1, i;
    for (i = 0; n[i]; i++) {
        if (n[i] == '.') { if (ext >= 0) return 0; ext = 0; continue; }
        if (n[i] == ' ' || n[i] == '+' || n[i] == ',' || n[i] == ';' || n[i] == '=' || n[i] == '[' || n[i] == ']') return 0;
        if (ext >= 0) { if (++ext > 3) return 0; } else if (++base > 8) return 0;
    }
    return base > 0 || !strcmp(n, ".") || !strcmp(n, "..");
}

/* ------------------------------------------------------------------ */
/* SFT / JFT                                                           */

static u32 jft(u16 psp, int *count)
{
    u32 p = MCB(psp);
    *count = mem_rw(p + 0x32);
    return lin(mem_rw(p + 0x36), mem_rw(p + 0x34));
}

static int sft_of(u16 h)
{
    int count, s;
    u32 j = jft(cur_psp(), &count);
    if (h >= count) return -1;
    s = mem_rb(j + h);
    if (s == 0xFF || s >= NSFT || mem_rw(SFT(s, 0)) == 0) return -1;
    return s;
}

static int sft_new(void)
{
    int i;
    for (i = 0; i < NSFT; i++) if (mem_rw(SFT(i, 0)) == 0) return i;
    return -1;
}

static int jft_new(void)
{
    int count, i;
    u32 j = jft(cur_psp(), &count);
    for (i = 0; i < count; i++) if (mem_rb(j + i) == 0xFF) return i;
    return -1;
}

static void sft_fill(int s, const char *path, int devtype, u16 mode, u32 size, u16 dtime, u16 ddate)
{
    char f[11];
    const char *last = strrchr(path, '\\');
    int i;
    for (i = 0; i < SFTE; i++) mem_wb(SFT(s, i), 0);
    mem_ww(SFT(s, 0), 1);
    mem_ww(SFT(s, 2), mode);
    mem_wb(SFT(s, 4), 0x20);
    switch (devtype) {
    case DEV_CON: mem_ww(SFT(s, 5), 0x80D3); break;
    case DEV_NUL: mem_ww(SFT(s, 5), 0x80C4); break;
    case DEV_FILE: mem_ww(SFT(s, 5), (u16)(path[0] - 'A')); break;
    default: mem_ww(SFT(s, 5), 0x80C0); break;
    }
    mem_ww(SFT(s, 7), DPB_OFF); mem_ww(SFT(s, 9), DOSSEG);
    mem_ww(SFT(s, 0x0D), dtime);
    mem_ww(SFT(s, 0x0F), ddate);
    mem_wd(SFT(s, 0x11), size);
    to_fcb(last ? last + 1 : path, f);
    for (i = 0; i < 11; i++) mem_wb(SFT(s, 0x20 + i), (u8)f[i]);
    mem_ww(SFT(s, 0x31), cur_psp());
    s_devtype[s] = devtype;
}

static void sft_release(int s)
{
    u16 rc = mem_rw(SFT(s, 0));
    if (!rc) return;
    if (--rc == 0) {
        if (s_devtype[s] == DEV_FILE && s_host[s] >= 0) host_close(s_host[s]);
        s_host[s] = -1;
        s_devtype[s] = DEV_NONE;
    }
    mem_ww(SFT(s, 0), rc);
}

/* open/create returning a new DOS handle in AX */
static void do_open(u32 name_addr, u16 mode, int create, int must_not_exist, int truncate)
{
    char path[260];
    int dev, e, s, h, hh = -1, devtype;
    u32 size = 0;
    u16 dt = 0, dd = 0;
    int isdir;
    e = resolve_guest(name_addr, path, &dev);
    if (e) { err(3); return; }
    if (g_trace_dos) emu_log("dos: open %s mode %X%s\n", path, mode, create ? " create" : "");
    s = sft_new();
    h = jft_new();
    if (s < 0 || h < 0) { err(4); return; }
    if (dev) {
        devtype = dev == 1 ? DEV_CON : dev == 2 ? DEV_NUL : dev == 3 || dev == 6 ? DEV_AUX : DEV_PRN;
        if (dev == 5) devtype = DEV_NUL;
    } else {
        int exists = host_stat(path + 2, &size, &isdir, &dt, &dd) == 0;
        if (exists && isdir) { err(5); return; }
        if (must_not_exist && exists) { err(80); return; }
        if (!create && !exists) { err(2); return; }
        hh = host_open(path + 2, create || truncate ? 2 : (mode & 3), create || truncate);
        if (hh < 0) { err(create ? 5 : 2); return; }
        if (create || truncate) size = 0;
        devtype = DEV_FILE;
    }
    sft_fill(s, path, devtype, mode, size, dt, dd);
    s_host[s] = hh;
    {
        int count;
        u32 j = jft(cur_psp(), &count);
        mem_wb(j + h, (u8)s);
    }
    AX = (u16)h;
    ok();
}

static void do_close(u16 h)
{
    int count, s = sft_of(h);
    u32 j;
    if (s < 0) { err(6); return; }
    j = jft(cur_psp(), &count);
    mem_wb(j + h, 0xFF);
    sft_release(s);
    ok();
}

static u8 s_iobuf[65536];

static void do_read(u16 h, u16 count, u32 buf)
{
    int s = sft_of(h), n = 0, i;
    if (s < 0) { err(6); return; }
    if ((mem_rw(SFT(s, 2)) & 3) == 1) { err(5); return; }
    switch (s_devtype[s]) {
    case DEV_FILE: {
        u32 pos = mem_rd(SFT(s, 0x15));
        host_seek(s_host[s], (s32)pos, 0);
        n = host_read(s_host[s], s_iobuf, count);
        if (n < 0) { err(5); return; }
        for (i = 0; i < n; i++) mem_wb(buf + i, s_iobuf[i]);
        mem_wd(SFT(s, 0x15), pos + n);
        break;
    }
    default: n = 0;
    }
    AX = (u16)n;
    ok();
}

static void do_write(u16 h, u16 count, u32 buf)
{
    int s = sft_of(h), n, i;
    if (s < 0) { err(6); return; }
    if ((mem_rw(SFT(s, 2)) & 3) == 0 && s_devtype[s] == DEV_FILE) { err(5); return; }
    for (i = 0; i < count; i++) s_iobuf[i] = mem_rb(buf + i);
    switch (s_devtype[s]) {
    case DEV_FILE: {
        u32 pos = mem_rd(SFT(s, 0x15)), size;
        if (!count) { AX = 0; ok(); return; }        /* truncate: not supported, ignore */
        host_seek(s_host[s], (s32)pos, 0);
        n = host_write(s_host[s], s_iobuf, count);
        if (n < 0) { err(5); return; }
        pos += n;
        mem_wd(SFT(s, 0x15), pos);
        size = mem_rd(SFT(s, 0x11));
        if (pos > size) mem_wd(SFT(s, 0x11), pos);
        AX = (u16)n;
        break;
    }
    case DEV_CON: case DEV_AUX: case DEV_PRN: {
        char t[257];
        int k = 0;
        for (i = 0; i < count; i++) {
            t[k++] = (char)s_iobuf[i];
            if (k == 256) { t[k] = 0; host_log(t); k = 0; }
        }
        t[k] = 0;
        host_log(t);
        AX = count;
        break;
    }
    default: AX = count;
    }
    ok();
}

/* ------------------------------------------------------------------ */
/* find first / next                                                   */

static int find_from(u32 d)
{
    char pat[12], dir[128], name[260], f[11];
    int idx = mem_rw(d + 0x0D), slot = mem_rb(d + 0x0F);
    u8 attr = mem_rb(d + 0x0C);
    int i, isdir;
    u32 size;
    u16 dt, dd;
    for (i = 0; i < 11; i++) pat[i] = (char)mem_rb(d + 1 + i);
    strcpy(dir, s_search[slot & 31]);
    for (;;) {
        if (host_dir(dir, idx, name, &size, &isdir, &dt, &dd) != 0) return 18;
        idx++;
        for (i = 0; name[i]; i++) name[i] = upc(name[i]);
        if (!is83(name)) continue;
        if (!strcmp(name, ".") || !strcmp(name, "..")) {
            if (!dir[1]) continue;              /* root has no . or .. */
            memset(f, ' ', 11);
            f[0] = '.'; if (name[1]) f[1] = '.';
        } else to_fcb(name, f);
        if (isdir && !(attr & 0x10)) continue;
        if (!fcb_match(pat, f)) continue;
        mem_ww(d + 0x0D, (u16)idx);
        mem_wb(d + 0x15, (u8)(isdir ? 0x10 : 0x20));
        mem_ww(d + 0x16, dt);
        mem_ww(d + 0x18, dd);
        mem_wd(d + 0x1A, isdir ? 0 : size);
        put_asciz(d + 0x1E, name);
        return 0;
    }
}

static void do_findfirst(u32 name_addr, u8 attr)
{
    char path[260], *last;
    int dev, e, slot, i;
    u32 d = dta();
    char f[11];
    e = resolve_guest(name_addr, path, &dev);
    if (e) { err(3); return; }
    if (g_trace_dos) emu_log("dos: findfirst %s attr %02X\n", path, attr);
    if (attr == 0x08) { err(18); return; }      /* volume label only */
    last = strrchr(path, '\\');
    to_fcb(last + 1, f);
    slot = s_search_next++ & 31;
    *last = 0;
    strcpy(s_search[slot], path[2] ? path + 2 : "\\");
    if (!s_search[slot][0]) strcpy(s_search[slot], "\\");
    mem_wb(d, (u8)(path[0] - 'A' + 1));
    for (i = 0; i < 11; i++) mem_wb(d + 1 + i, (u8)f[i]);
    mem_wb(d + 0x0C, attr);
    mem_ww(d + 0x0D, 0);
    mem_wb(d + 0x0F, (u8)slot);
    e = find_from(d);
    if (e) { err(e == 18 ? 2 : (u16)e); return; }
    ok();
}

/* ------------------------------------------------------------------ */
/* processes                                                           */

static void build_psp(u16 psp, u16 parent, u16 env, u16 top, u32 tail, int inherit)
{
    u32 p = MCB(psp);
    int i, count;
    for (i = 0; i < 0x100; i++) mem_wb(p + i, 0);
    mem_wb(p + 0, 0xCD); mem_wb(p + 1, 0x20);
    mem_ww(p + 2, top);
    mem_wb(p + 5, 0x9A); mem_ww(p + 6, 0xFEF0); mem_ww(p + 8, 0xF01D);
    mem_ww(p + 0x0A, s_exec_ret_stub); mem_ww(p + 0x0C, 0xF000);
    mem_wd(p + 0x0E, mem_rd(0x23 * 4));
    mem_wd(p + 0x12, mem_rd(0x24 * 4));
    mem_ww(p + 0x16, parent);
    for (i = 0; i < 20; i++) mem_wb(p + 0x18 + i, 0xFF);
    if (inherit && parent) {
        u32 pj = jft(parent, &count);
        for (i = 0; i < 20 && i < count; i++) {
            u8 s = mem_rb(pj + i);
            if (s != 0xFF && s < NSFT && mem_rw(SFT(s, 0)) && !(mem_rw(SFT(s, 2)) & 0x80)) {
                mem_wb(p + 0x18 + i, s);
                mem_ww(SFT(s, 0), (u16)(mem_rw(SFT(s, 0)) + 1));
            }
        }
    }
    mem_ww(p + 0x2C, env);
    mem_ww(p + 0x32, 20);
    mem_ww(p + 0x34, 0x18); mem_ww(p + 0x36, psp);
    mem_wd(p + 0x38, 0xFFFFFFFF);
    mem_ww(p + 0x40, 0x0005);
    mem_wb(p + 0x50, 0xCD); mem_wb(p + 0x51, 0x21); mem_wb(p + 0x52, 0xCB);
    for (i = 0; i < 11; i++) { mem_wb(p + 0x5D + i, ' '); mem_wb(p + 0x6D + i, ' '); }
    if (tail) {
        int n = mem_rb(tail);
        if (n > 126) n = 126;
        for (i = 0; i <= n; i++) mem_wb(p + 0x80 + i, mem_rb(tail + i));
        mem_wb(p + 0x81 + n, 0x0D);
    } else { mem_wb(p + 0x80, 0); mem_wb(p + 0x81, 0x0D); }
}

/* mode 0 load+run, 1 load only, 3 overlay. Returns 0 or a DOS error. */
static int exec_program(const char *path, u16 envseg, u32 tail, u32 pblk, int mode)
{
    u8 hdr[0x1C];
    int fh, isexe, i;
    u32 fsize, imgsize, hdrsize = 0;
    u16 minalloc = 0, maxalloc = 0xFFFF, envblk = 0, psp, loadseg, largest, block;
    int loadhigh = 0;
    u16 envsize;
    u32 dummy;
    int isdir;
    u16 dt, dd;
    const char *base;
    if (host_stat(path + 2, &fsize, &isdir, &dt, &dd) || isdir) return 2;
    fh = host_open(path + 2, 0, 0);
    if (fh < 0) return 2;
    if (g_trace_dos || mode != 3) emu_log("dos: exec %s (mode %d)\n", path, mode);
    for (i = 0; i < 0x1C; i++) hdr[i] = 0;
    host_read(fh, hdr, 0x1C);
    isexe = (hdr[0] == 'M' && hdr[1] == 'Z') || (hdr[0] == 'Z' && hdr[1] == 'M');
    if (isexe) {
        u16 pages = (u16)(hdr[4] | (hdr[5] << 8)), last = (u16)(hdr[2] | (hdr[3] << 8));
        hdrsize = (u32)(hdr[8] | (hdr[9] << 8)) * 16;
        imgsize = (u32)pages * 512 - (last ? 512 - last : 0) - hdrsize;
        if (imgsize > fsize - hdrsize) imgsize = fsize - hdrsize;
        minalloc = (u16)(hdr[0x0A] | (hdr[0x0B] << 8));
        maxalloc = (u16)(hdr[0x0C] | (hdr[0x0D] << 8));
    } else imgsize = fsize;

    if (mode == 3) {
        u16 seg = mem_rw(pblk), reloc = mem_rw(pblk + 2);
        host_seek(fh, (s32)hdrsize, 0);
        host_read(fh, s_iobuf, imgsize > 65536 ? 65536 : imgsize);   /* overlays are small */
        for (dummy = 0; dummy < imgsize && dummy < 65536; dummy++) mem_wb(MCB(seg) + dummy, s_iobuf[dummy]);
        if (isexe) {
            u16 nrel = (u16)(hdr[6] | (hdr[7] << 8)), roff = (u16)(hdr[0x18] | (hdr[0x19] << 8));
            u8 r[4];
            host_seek(fh, roff, 0);
            for (i = 0; i < nrel; i++) {
                u32 a;
                host_read(fh, r, 4);
                a = MCB(seg + (r[2] | (r[3] << 8))) + (r[0] | (r[1] << 8));
                mem_ww(a, (u16)(mem_rw(a) + reloc));
            }
        }
        host_close(fh);
        return 0;
    }

    /* environment: copy, then add the program name */
    {
        u16 src = envseg ? envseg : mem_rw(MCB(cur_psp()) + 0x2C);
        u32 n = 0;
        u16 e;
        while (n < 32000 && (mem_rb(MCB(src) + n) || mem_rb(MCB(src) + n + 1))) n++;
        n += 2;
        envsize = (u16)((n + 2 + strlen(path) + 1 + 15) / 16);
        e = mcb_alloc(envsize, 0x0008, &envblk, &largest);
        if (e) { host_close(fh); return e; }
        for (dummy = 0; dummy < n; dummy++) mem_wb(MCB(envblk) + dummy, mem_rb(MCB(src) + dummy));
        mem_ww(MCB(envblk) + n, 1);
        put_asciz(MCB(envblk) + n + 2, path);
    }

    /* program block */
    {
        u32 need = (imgsize + 15) / 16 + 0x10 + minalloc;
        u32 want = (imgsize + 15) / 16 + 0x10 + (u32)maxalloc;
        u16 e;
        mcb_alloc(0xFFFF, 0, &block, &largest);
        if (largest < need) { mcb_free(envblk); host_close(fh); return 8; }
        if (want > largest || !isexe) want = largest;
        if (isexe && minalloc == 0 && maxalloc == 0) { want = largest; loadhigh = 1; }
        e = mcb_alloc((u16)want, 0x0008, &block, &largest);
        if (e) { mcb_free(envblk); host_close(fh); return e; }
    }
    psp = block;
    loadseg = (u16)(psp + 0x10);
    if (loadhigh) loadseg = (u16)(psp + mem_rw(MCB(psp - 1) + 3) - (imgsize + 15) / 16);
    host_seek(fh, (s32)hdrsize, 0);
    {
        u32 left = imgsize, at = MCB(loadseg);
        while (left) {
            u32 chunk = left > 65536 ? 65536 : left;
            int got = host_read(fh, s_iobuf, chunk);
            if (got <= 0) break;
            for (dummy = 0; dummy < (u32)got; dummy++) mem_wb(at + dummy, s_iobuf[dummy]);
            at += got; left -= got;
        }
    }
    if (isexe) {
        u16 nrel = (u16)(hdr[6] | (hdr[7] << 8)), roff = (u16)(hdr[0x18] | (hdr[0x19] << 8));
        u8 r[4];
        host_seek(fh, roff, 0);
        for (i = 0; i < nrel; i++) {
            u32 a;
            host_read(fh, r, 4);
            a = MCB(loadseg + (r[2] | (r[3] << 8))) + (r[0] | (r[1] << 8));
            mem_ww(a, (u16)(mem_rw(a) + loadseg));
        }
    }
    host_close(fh);

    build_psp(psp, cur_psp(), envblk, (u16)(psp + mem_rw(MCB(psp - 1) + 3)), tail, 1);
    mem_ww(MCB(envblk - 1) + 1, psp);
    mem_ww(MCB(psp - 1) + 1, psp);
    base = strrchr(path, '\\');
    mcb_set_name(psp, base ? base + 1 : path);
    if (pblk) {
        for (i = 0; i < 16; i++) mem_wb(MCB(psp) + 0x5C + i, mem_rb(lin(mem_rw(pblk + 8), mem_rw(pblk + 6)) + i));
        for (i = 0; i < 16; i++) mem_wb(MCB(psp) + 0x6C + i, mem_rb(lin(mem_rw(pblk + 0x0C), mem_rw(pblk + 0x0A)) + i));
    }

    {
        u16 ss, sp, cs, ip;
        if (isexe) {
            ss = (u16)(loadseg + (hdr[0x0E] | (hdr[0x0F] << 8)));
            sp = (u16)(hdr[0x10] | (hdr[0x11] << 8));
            ip = (u16)(hdr[0x14] | (hdr[0x15] << 8));
            cs = (u16)(loadseg + (hdr[0x16] | (hdr[0x17] << 8)));
        } else {
            /* .COM: shift the image to PSP:0100 */
            u32 k;
            for (k = imgsize; k-- > 0; ) mem_wb(MCB(psp) + 0x100 + k, mem_rb(MCB(loadseg) + k));
            ss = psp; sp = 0xFFFE; cs = psp; ip = 0x100;
            mem_ww(MCB(psp) + 0xFFFE, 0);
        }
        if (mode == 1) {
            mem_ww(pblk + 0x0E, (u16)(sp - 2)); mem_ww(pblk + 0x10, ss);
            mem_ww(pblk + 0x12, ip); mem_ww(pblk + 0x14, cs);
            mem_ww(MCB(ss) + (u16)(sp - 2), 0);
            set_psp(psp);
            mem_ww(SDA(0x0C), 0x80); mem_ww(SDA(0x0E), psp);
            return 0;
        }
        /* save the parent's stack (pointing at its INT 21h frame) and run */
        mem_ww(MCB(cur_psp()) + 0x2E, SP);
        mem_ww(MCB(cur_psp()) + 0x30, cpu.sr[S_SS].sel);
        set_psp(psp);
        mem_ww(SDA(0x0C), 0x80); mem_ww(SDA(0x0E), psp);
        cpu_load_seg_real(S_SS, ss); cpu.reg[R_ESP] = sp;
        cpu_load_seg_real(S_DS, psp); cpu_load_seg_real(S_ES, psp);
        cpu_load_seg_real(S_CS, cs); cpu.eip = ip;
        cpu.reg[R_EAX] = 0; cpu.reg[R_EBX] = 0; cpu.reg[R_ECX] = 0xFF;
        cpu.reg[R_EDX] = psp; cpu.reg[R_ESI] = ip; cpu.reg[R_EDI] = sp; cpu.reg[R_EBP] = 0x91C;
        cpu.eflags = (cpu.eflags & ~0xFFFu) | F_IF | 2;
    }
    return 0;
}

static void terminate(u8 code, int tsr, u16 keep)
{
    u16 psp = cur_psp(), parent = mem_rw(MCB(psp) + 0x16);
    int i, count;
    u32 j;
    if (psp == s_root_psp || parent == psp || !parent) {
        emu_log("dos: shell program exited with code %d\n", code);
        g_running = 0;
        cpu.halted = 1;
        return;
    }
    if (g_trace_dos) emu_log("dos: terminate psp %04X code %d%s\n", psp, code, tsr ? " (TSR)" : "");
    if (tsr) {
        u16 mx;
        mcb_resize(psp, keep < 6 ? 6 : keep, &mx);
    } else {
        j = jft(psp, &count);
        for (i = 0; i < count; i++) {
            u8 s = mem_rb(j + i);
            if (s != 0xFF && s < NSFT) sft_release(s);
            mem_wb(j + i, 0xFF);
        }
        mcb_free_owner(psp);
    }
    s_retcode = (u16)(code | (tsr ? 0x300 : 0));
    mem_wd(0x22 * 4, mem_rd(MCB(psp) + 0x0A));
    mem_wd(0x23 * 4, mem_rd(MCB(psp) + 0x0E));
    mem_wd(0x24 * 4, mem_rd(MCB(psp) + 0x12));
    set_psp(parent);
    mem_ww(SDA(0x0C), 0x80); mem_ww(SDA(0x0E), parent);
    cpu_load_seg_real(S_SS, mem_rw(MCB(parent) + 0x30));
    cpu.reg[R_ESP] = mem_rw(MCB(parent) + 0x2E);
    cpu_load_seg_real(S_CS, mem_rw(MCB(psp) + 0x0C));
    cpu.eip = mem_rw(MCB(psp) + 0x0A);
}

/* default terminate address: back into the parent's INT 21h frame */
static void h_exec_return(void)
{
    iret_cf(0);
    AX = 0;
}

/* ------------------------------------------------------------------ */
/* FCB filename parse (AH=29h)                                         */

static void parse_fcb(void)
{
    u32 s = cpu.sr[S_DS].base + SI, f = cpu.sr[S_ES].base + DI;
    u8 fl = AL;
    int wild = 0, i;
    char c;
    if (fl & 1) while (strchr(":.;,=+ \t", (char)mem_rb(s))) s++;
    else while (mem_rb(s) == ' ' || mem_rb(s) == '\t') s++;
    if (mem_rb(s) && mem_rb(s + 1) == ':') {
        int d = upc((char)mem_rb(s)) - 'A';
        mem_wb(f, (u8)(d + 1));
        s += 2;
        if (d < 0 || d >= NDRIVES) { AL = 0xFF; SI = (u16)(s - cpu.sr[S_DS].base); return; }
    } else if (!(fl & 2)) mem_wb(f, 0);
    c = (char)mem_rb(s);
    if (!strchr(".\"/\\[]:|<>+=;, \t\r", c) && c) {
        for (i = 0; i < 8; i++) mem_wb(f + 1 + i, ' ');
        for (i = 0; ; s++) {
            c = upc((char)mem_rb(s));
            if (!c || strchr(".\"/\\[]:|<>+=;, \t\r", c)) break;
            if (c == '*') { while (i < 8) mem_wb(f + 1 + i++, '?'); wild = 1; continue; }
            if (c == '?') wild = 1;
            if (i < 8) mem_wb(f + 1 + i++, (u8)c);
        }
    } else if (!(fl & 4)) for (i = 0; i < 8; i++) mem_wb(f + 1 + i, ' ');
    if (mem_rb(s) == '.') {
        s++;
        for (i = 0; i < 3; i++) mem_wb(f + 9 + i, ' ');
        for (i = 0; ; s++) {
            c = upc((char)mem_rb(s));
            if (!c || strchr(".\"/\\[]:|<>+=;, \t\r", c)) break;
            if (c == '*') { while (i < 3) mem_wb(f + 9 + i++, '?'); wild = 1; continue; }
            if (c == '?') wild = 1;
            if (i < 3) mem_wb(f + 9 + i++, (u8)c);
        }
    } else if (!(fl & 8)) for (i = 0; i < 3; i++) mem_wb(f + 9 + i, ' ');
    AL = (u8)wild;
    SI = (u16)(s - cpu.sr[S_DS].base);
}

/* ------------------------------------------------------------------ */
/* INT 21h                                                             */

static void h_int21(void)
{
    u32 dsdx = cpu.sr[S_DS].base + DX;
    char path[260];
    int dev, e;
    u16 seg, largest;

    if (g_trace_dos && AH != 0x2C && AH != 0x0B)
        emu_log("dos: AX=%04X BX=%04X CX=%04X DX=%04X DS=%04X ES=%04X\n", AX, BX, CX, DX,
                cpu.sr[S_DS].sel, cpu.sr[S_ES].sel);
    switch (AH) {
    case 0x00: terminate(0, 0, 0); return;
    case 0x01: case 0x07: case 0x08: AL = 0x0D; return;
    case 0x02: { char s[2]; s[0] = (char)DL; s[1] = 0; host_log(s); AL = DL; return; }
    case 0x06:
        if (DL == 0xFF) { AL = 0; iret_zf(1); }
        else { char s[2]; s[0] = (char)DL; s[1] = 0; host_log(s); }
        return;
    case 0x09: {
        char t[512];
        int i;
        for (i = 0; i < 511; i++) { t[i] = (char)mem_rb(dsdx + i); if (t[i] == '$') break; }
        t[i] = 0;
        host_log(t);
        AL = '$';
        return;
    }
    case 0x0A: mem_wb(dsdx + 1, 0); mem_wb(dsdx + 2, 0x0D); return;
    case 0x0B: AL = 0; return;
    case 0x0C: AL = 0; return;
    case 0x0D: return;
    case 0x0E: if (DL < NDRIVES && (mem_rw(CDS(DL, 0x43)) & 0x4000)) mem_wb(SDA(0x16), DL); AL = NDRIVES; return;
    case 0x19: AL = (u8)cur_drive(); return;
    case 0x1A: mem_ww(SDA(0x0C), DX); mem_ww(SDA(0x0E), cpu.sr[S_DS].sel); return;
    case 0x1B: case 0x1C: AL = 8; CX = 512; DX = 0xFFFF; cpu_load_seg_real(S_DS, DOSSEG); BX = DPB_OFF + 0x16; return;
    case 0x1F: case 0x32:
        if (AH == 0x32 && DL && DL - 1 != 2) { AL = 0xFF; return; }
        AL = 0; cpu_load_seg_real(S_DS, DOSSEG); BX = DPB_OFF; return;
    case 0x25: mem_ww(AL * 4, DX); mem_ww(AL * 4 + 2, cpu.sr[S_DS].sel); return;
    case 0x26: build_psp(DX, cur_psp(), mem_rw(MCB(cur_psp()) + 0x2C), mem_rw(MCB(cur_psp()) + 2), 0, 0); return;
    case 0x29: parse_fcb(); return;
    case 0x2A: { int y, mo, d, h, mi, s; host_time(&y, &mo, &d, &h, &mi, &s); CX = (u16)y; DH = (u8)mo; DL = (u8)d; AL = 0; return; }
    case 0x2B: case 0x2D: AL = 0; return;
    case 0x2C: { int y, mo, d, h, mi, s; host_time(&y, &mo, &d, &h, &mi, &s); CH = (u8)h; CL = (u8)mi; DH = (u8)s; DL = 0; return; }
    case 0x2E: return;
    case 0x2F: BX = mem_rw(SDA(0x0C)); cpu_load_seg_real(S_ES, mem_rw(SDA(0x0E))); return;
    case 0x30:
        if (AL == 1) BH = 0; else BH = 0xFF;
        AL = 5; AH = 0; BL = 0; CX = 0;
        return;
    case 0x31: terminate(AL, 1, DX); return;
    case 0x33:
        switch (AL) {
        case 0x00: DL = mem_rb(SDA(0x17)); break;
        case 0x01: mem_wb(SDA(0x17), (u8)(DL & 1)); break;
        case 0x05: DL = 3; break;
        case 0x06: BX = 0x0005; DX = 0; break;
        default: AL = 0xFF;
        }
        return;
    case 0x34: cpu_load_seg_real(S_ES, DOSSEG); BX = SDA_OFF + 1; return;
    case 0x35: BX = mem_rw(AL * 4); cpu_load_seg_real(S_ES, mem_rw(AL * 4 + 2)); return;
    case 0x36: {
        int d = DL ? DL - 1 : cur_drive();
        if (d >= NDRIVES || !(mem_rw(CDS(d, 0x43)) & 0x4000)) { AX = 0xFFFF; return; }
        AX = 64; BX = 0x7FFF; CX = 512; DX = 0xFFFF;
        return;
    }
    case 0x37: if (AL == 0) { AL = 0; DL = '/'; } else AL = 0; return;
    case 0x38: {
        int i;
        if (AL != 0 && AL != 1) { BX = 1; ok(); return; }
        for (i = 0; i < 34; i++) mem_wb(dsdx + i, mem_rb(D(CINFO_OFF + 7 + i)));
        BX = 1;
        ok();
        return;
    }
    case 0x39: case 0x3A: case 0x41:
        e = resolve_guest(dsdx, path, &dev);
        if (e || dev) { err(3); return; }
        if (g_trace_dos) emu_log("dos: %s %s\n", AH == 0x39 ? "mkdir" : AH == 0x3A ? "rmdir" : "delete", path);
        e = AH == 0x39 ? host_mkdir(path + 2) : AH == 0x3A ? host_rmdir(path + 2) : host_delete(path + 2);
        if (e) { err(AH == 0x41 ? 2 : 5); return; }
        ok();
        return;
    case 0x3B: {
        u32 size; int isdir; u16 dt, dd;
        e = resolve_guest(dsdx, path, &dev);
        if (e) { err(3); return; }
        if (path[3] && (host_stat(path + 2, &size, &isdir, &dt, &dd) || !isdir)) { err(3); return; }
        put_asciz(CDS(path[0] - 'A', 0), path);
        ok();
        return;
    }
    case 0x3C: do_open(dsdx, 2, 1, 0, 1); return;
    case 0x3D: do_open(dsdx, AL, 0, 0, 0); return;
    case 0x3E: do_close(BX); return;
    case 0x3F: do_read(BX, CX, dsdx); return;
    case 0x40: do_write(BX, CX, dsdx); return;
    case 0x42: {
        int s = sft_of(BX);
        s32 off = (s32)(((u32)CX << 16) | DX), pos;
        if (s < 0) { err(6); return; }
        if (AL > 2) { err(1); return; }
        if (s_devtype[s] != DEV_FILE) { AX = 0; DX = 0; ok(); return; }
        pos = AL == 0 ? off : AL == 1 ? (s32)mem_rd(SFT(s, 0x15)) + off : (s32)mem_rd(SFT(s, 0x11)) + off;
        mem_wd(SFT(s, 0x15), (u32)pos);
        AX = (u16)pos; DX = (u16)((u32)pos >> 16);
        ok();
        return;
    }
    case 0x43: {
        u32 size; int isdir; u16 dt, dd;
        e = resolve_guest(dsdx, path, &dev);
        if (e) { err(3); return; }
        if (AL == 0) {
            if (dev) { CX = 0; ok(); return; }
            if (!path[3]) { CX = 0x10; ok(); return; }
            if (host_stat(path + 2, &size, &isdir, &dt, &dd)) { err(2); return; }
            CX = (u16)(isdir ? 0x10 : 0x20);
        }
        ok();
        return;
    }
    case 0x44: {
        int s;
        switch (AL) {
        case 0x00: s = sft_of(BX); if (s < 0) { err(6); return; } DX = mem_rw(SFT(s, 5)); ok(); return;
        case 0x01: ok(); return;
        case 0x06: case 0x07: s = sft_of(BX); if (s < 0) { err(6); return; } AL = 0xFF; ok(); return;
        case 0x08: { int d = BL ? BL - 1 : cur_drive(); if (d != 2) { err(15); return; } AX = 1; ok(); return; }
        case 0x09: { int d = BL ? BL - 1 : cur_drive(); if (d != 2) { err(15); return; } DX = 0x0000; ok(); return; }
        case 0x0A: DX = 0; ok(); return;
        case 0x0B: ok(); return;
        case 0x0E: AL = 0; ok(); return;
        default: err(1); return;
        }
    }
    case 0x45: case 0x46: {
        int s = sft_of(BX), count, h;
        u32 j;
        if (s < 0) { err(6); return; }
        j = jft(cur_psp(), &count);
        if (AH == 0x45) { h = jft_new(); if (h < 0) { err(4); return; } }
        else {
            h = CX;
            if (h >= count) { err(6); return; }
            if (mem_rb(j + h) != 0xFF) { u8 o = mem_rb(j + h); mem_wb(j + h, 0xFF); if (o < NSFT) sft_release(o); }
        }
        mem_wb(j + h, (u8)s);
        mem_ww(SFT(s, 0), (u16)(mem_rw(SFT(s, 0)) + 1));
        if (AH == 0x45) AX = (u16)h;
        ok();
        return;
    }
    case 0x47: {
        int d = DL ? DL - 1 : cur_drive();
        char cds[80];
        if (d >= NDRIVES || !(mem_rw(CDS(d, 0x43)) & 0x4000)) { err(15); return; }
        get_asciz(CDS(d, 0), cds, sizeof(cds));
        put_asciz(cpu.sr[S_DS].base + SI, cds + 3);
        AX = 0x0100;
        ok();
        return;
    }
    case 0x48:
        e = mcb_alloc(BX, cur_psp(), &seg, &largest);
        if (e) { BX = largest; err((u16)e); return; }
        AX = seg;
        ok();
        return;
    case 0x49:
        e = mcb_free(cpu.sr[S_ES].sel);
        if (e) { err((u16)e); return; }
        mcb_merge();
        ok();
        return;
    case 0x4A:
        e = mcb_resize(cpu.sr[S_ES].sel, BX, &largest);
        if (e) { BX = largest; err((u16)e); return; }
        ok();
        return;
    case 0x4B: {
        u32 pb = cpu.sr[S_ES].base + BX;
        e = resolve_guest(dsdx, path, &dev);
        if (e || dev) { err(2); return; }
        if (AL == 3) { e = exec_program(path, 0, 0, pb, 3); if (e) err((u16)e); else ok(); return; }
        if (AL != 0 && AL != 1) { err(1); return; }
        e = exec_program(path, mem_rw(pb), lin(mem_rw(pb + 4), mem_rw(pb + 2)), pb, AL);
        if (e) { err((u16)e); return; }
        if (AL == 1) ok();
        return;
    }
    case 0x4C: terminate(AL, 0, 0); return;
    case 0x4D: AX = s_retcode; s_retcode = 0; return;
    case 0x4E: do_findfirst(dsdx, (u8)CX); return;
    case 0x4F: e = find_from(dta()); if (e) err((u16)e); else ok(); return;
    case 0x50: set_psp(BX); return;
    case 0x51: case 0x62: BX = cur_psp(); return;
    case 0x52: cpu_load_seg_real(S_ES, DOSSEG); BX = LOL_OFF; return;
    case 0x55: {
        u32 dst = MCB(DX), src = MCB(cur_psp());
        int i;
        for (i = 0; i < 0x100; i++) mem_wb(dst + i, mem_rb(src + i));
        mem_ww(dst + 2, SI);
        mem_ww(dst + 0x16, cur_psp());
        mem_ww(dst + 0x34, 0x18); mem_ww(dst + 0x36, DX);
        set_psp(DX);
        return;
    }
    case 0x56: {
        char to[260];
        e = resolve_guest(dsdx, path, &dev);
        if (!e) e = resolve_guest(cpu.sr[S_ES].base + DI, to, &dev);
        if (e) { err(3); return; }
        if (host_rename(path + 2, to + 2)) { err(5); return; }
        ok();
        return;
    }
    case 0x57: {
        int s = sft_of(BX);
        if (s < 0) { err(6); return; }
        if (AL == 0) { CX = mem_rw(SFT(s, 0x0D)); DX = mem_rw(SFT(s, 0x0F)); }
        ok();
        return;
    }
    case 0x58:
        if (AL == 0) AX = 0; else if (AL == 2) AL = 0;
        ok();
        return;
    case 0x59:
        AX = mem_rw(SDA(4)); BH = mem_rb(SDA(7)); BL = mem_rb(SDA(6)); CH = 1;
        return;
    case 0x5A: {
        char base[260], name[16];
        int i, n;
        get_asciz(dsdx, base, sizeof(base));
        n = (int)strlen(base);
        for (i = 0; i < 1000; i++) {
            u32 size; int isdir; u16 dt, dd;
            sprintf(name, "TMP%05d.$$$", i);
            strcpy(base + n, name);
            if (resolve(base, path, &dev)) { err(3); return; }
            if (host_stat(path + 2, &size, &isdir, &dt, &dd)) break;
        }
        put_asciz(dsdx, base);
        do_open(dsdx, 2, 1, 1, 1);
        return;
    }
    case 0x5B: do_open(dsdx, 2, 1, 1, 1); return;
    case 0x5C: ok(); return;
    case 0x5D:
        if (AL == 0x06) { cpu_load_seg_real(S_DS, DOSSEG); SI = SDA_OFF; CX = 0x80; DX = 0x18; ok(); return; }
        if (AL == 0x0B) { cpu_load_seg_real(S_DS, DOSSEG); SI = SWAP_OFF; ok(); return; }
        if (AL == 0x0A) { ok(); return; }
        err(1);
        return;
    case 0x5E: CH = 0; err(1); return;
    case 0x5F: err(AL == 0x02 ? 18 : 1); return;
    case 0x60:
        e = resolve_guest(cpu.sr[S_DS].base + SI, path, &dev);
        if (e) { err(3); return; }
        put_asciz(cpu.sr[S_ES].base + DI, path);
        ok();
        return;
    case 0x63: cpu_load_seg_real(S_DS, DOSSEG); SI = DBCS_OFF + 2; AL = 0; return;
    case 0x65: {
        u32 out = cpu.sr[S_ES].base + DI;
        int i;
        switch (AL) {
        case 0x01:
            for (i = 0; i < 41 && i < CX; i++) mem_wb(out + i, mem_rb(D(CINFO_OFF) + i));
            CX = 41; BX = 437; DX = 1;
            ok();
            return;
        case 0x02: case 0x04: case 0x05: case 0x06: case 0x07: {
            u16 o = AL == 0x05 ? FTERM_OFF : AL == 0x06 ? COLL_OFF : AL == 0x07 ? DBCS_OFF : UCASE_OFF;
            mem_wb(out, AL); mem_ww(out + 1, o); mem_ww(out + 3, DOSSEG);
            CX = 5;
            ok();
            return;
        }
        case 0x20: DL = (u8)upc((char)DL); ok(); return;
        case 0x21: for (i = 0; i < CX; i++) mem_wb(cpu.sr[S_DS].base + DX + i, (u8)upc((char)mem_rb(cpu.sr[S_DS].base + DX + i))); ok(); return;
        case 0x22: for (i = 0; mem_rb(dsdx + i); i++) mem_wb(dsdx + i, (u8)upc((char)mem_rb(dsdx + i))); ok(); return;
        }
        err(1);
        return;
    }
    case 0x66: BX = 437; DX = 437; ok(); return;
    case 0x67: {
        u16 n = BX, psp = cur_psp(), newjft;
        int count, i;
        u32 j = jft(psp, &count);
        if (n <= 20) { ok(); return; }
        if (n <= count) { ok(); return; }
        e = mcb_alloc((u16)((n + 15) / 16), psp, &newjft, &largest);
        if (e) { err(8); return; }
        for (i = 0; i < n; i++) mem_wb(MCB(newjft) + i, (u8)(i < count ? mem_rb(j + i) : 0xFF));
        mem_ww(MCB(psp) + 0x32, n);
        mem_ww(MCB(psp) + 0x34, 0); mem_ww(MCB(psp) + 0x36, newjft);
        ok();
        return;
    }
    case 0x68: case 0x6A: ok(); return;
    case 0x69: err(1); return;
    case 0x6C: {
        u32 nm = cpu.sr[S_DS].base + SI;
        u8 act = DL;
        u32 size; int isdir; u16 dt, dd;
        int exists;
        e = resolve_guest(nm, path, &dev);
        if (e) { err(3); return; }
        exists = dev || host_stat(path + 2, &size, &isdir, &dt, &dd) == 0;
        if (exists) {
            if ((act & 0x0F) == 0) { err(80); return; }
            do_open(nm, BX & 0xFF, 0, 0, (act & 0x0F) == 2);
            CX = (u16)((act & 0x0F) == 2 ? 3 : 1);
        } else {
            if (!(act & 0x10)) { err(2); return; }
            do_open(nm, BX & 0xFF, 1, 0, 1);
            CX = 2;
        }
        return;
    }
    case 0x71: AX = 0x7100; iret_cf(1); return;
    case 0x73: AX = 0x7300; iret_cf(1); return;
    }
    emu_log("dos: unsupported INT 21h AX=%04X\n", AX);
    err(1);
}

static void h_shell_exit(void)
{
    emu_log("dos: shell program exited with code %d\n", s_retcode & 0xFF);
    g_running = 0;
    cpu.halted = 1;
}

static void h_int20(void) { terminate(0, 0, 0); }
static void h_int27(void) { terminate(0, 1, (u16)((DX + 15) / 16)); }
static void h_int24(void) { AL = 3; }

static void h_int2f(void)
{
    switch (AX) {
    case 0x1600: AL = 0; return;
    case 0x1605: return;
    case 0x1606: case 0x1607: case 0x1608: case 0x1609: return;
    case 0x1680: AL = 0; return;
    case 0x4300: AL = 0x80; return;
    case 0x4310: { u32 e = xms_entry(); cpu_load_seg_real(S_ES, (u16)(e >> 16)); BX = (u16)e; return; }
    case 0x4A01: BX = 0; cpu_load_seg_real(S_ES, 0xFFFF); DI = 0xFFFF; return;
    case 0x1100: case 0x1A00: case 0xB700: case 0x1000: case 0x0800: AL = 0; return;
    case 0x1220: {   /* JFT entry for handle BX */
        int count;
        u32 j = jft(cur_psp(), &count);
        if (BX >= count) { AX = 6; iret_cf(1); return; }
        cpu_load_seg_real(S_ES, (u16)(j >> 4)); DI = (u16)(j & 15);
        iret_cf(0);
        return;
    }
    case 0x1216:     /* SFT entry BX */
        if (BX >= NSFT) { iret_cf(1); return; }
        cpu_load_seg_real(S_ES, DOSSEG); DI = (u16)(SFT_OFF + 6 + BX * SFTE);
        iret_cf(0);
        return;
    }
    if (g_trace_dos) emu_log("dos: INT 2Fh AX=%04X (ignored)\n", AX);
}

/* ------------------------------------------------------------------ */

static void put_dev(u16 off, u16 next, u16 attr, const char *name)
{
    u32 a = D(off);
    int i;
    mem_ww(a, next); mem_ww(a + 2, next == 0xFFFF ? 0xFFFF : DOSSEG);
    mem_ww(a + 4, attr);
    mem_ww(a + 6, RETF_OFF); mem_ww(a + 8, RETF_OFF);
    for (i = 0; i < 8; i++) mem_wb(a + 10 + i, (u8)(*name ? *name++ : ' '));
}

void dos_init(void)
{
    u16 stub;
    int i;
    u8 c[4];
    u32 lol = D(LOL_OFF);

    for (i = 0; i < 0x1100; i++) mem_wb(D(0) + i, 0);
    for (i = 0; i < NSFT; i++) { s_host[i] = -1; s_devtype[i] = DEV_NONE; }

    /* SDA */
    mem_wb(SDA(0x16), 2);                       /* current drive C: */

    /* devices: NUL (in LOL) -> CON -> AUX -> PRN -> CLOCK$ -> COM1 -> LPT1 */
    mem_wb(D(RETF_OFF), 0xCB);
    put_dev(LOL_OFF + 0x22, DEV_OFF, 0x8004, "NUL");
    put_dev(DEV_OFF + 0x00, DEV_OFF + 0x12, 0x8013, "CON");
    put_dev(DEV_OFF + 0x12, DEV_OFF + 0x24, 0x8000, "AUX");
    put_dev(DEV_OFF + 0x24, DEV_OFF + 0x36, 0xA0C0, "PRN");
    put_dev(DEV_OFF + 0x36, DEV_OFF + 0x48, 0x8008, "CLOCK$");
    put_dev(DEV_OFF + 0x48, DEV_OFF + 0x5A, 0x8000, "COM1");
    put_dev(DEV_OFF + 0x5A, 0xFFFF, 0xA0C0, "LPT1");

    /* List of Lists */
    mem_ww(lol - 2, FIRST_MCB);
    mem_ww(lol + 0x00, DPB_OFF); mem_ww(lol + 0x02, DOSSEG);
    mem_ww(lol + 0x04, SFT_OFF); mem_ww(lol + 0x06, DOSSEG);
    mem_ww(lol + 0x08, DEV_OFF + 0x36); mem_ww(lol + 0x0A, DOSSEG);
    mem_ww(lol + 0x0C, DEV_OFF); mem_ww(lol + 0x0E, DOSSEG);
    mem_ww(lol + 0x10, 512);
    mem_ww(lol + 0x12, DBUF_OFF); mem_ww(lol + 0x14, DOSSEG);
    mem_ww(lol + 0x16, CDS_OFF); mem_ww(lol + 0x18, DOSSEG);
    mem_ww(lol + 0x1A, FCBT_OFF); mem_ww(lol + 0x1C, DOSSEG);
    mem_wb(lol + 0x20, 1);
    mem_wb(lol + 0x21, NDRIVES);
    mem_wb(lol + 0x43, 3);
    mem_wb(lol + 0x44, 1);
    mem_ww(lol + 0x45, (u16)((RAM_SIZE >> 10) - 1024));

    /* DPB for C: */
    mem_wb(D(DPB_OFF), 2); mem_wb(D(DPB_OFF) + 1, 0);
    mem_ww(D(DPB_OFF) + 2, 512); mem_wb(D(DPB_OFF) + 4, 63);
    mem_wb(D(DPB_OFF) + 0x16, 0xF8);
    mem_wd(D(DPB_OFF) + 0x19, 0xFFFFFFFF);

    /* CDS: only C: is valid */
    for (i = 0; i < NDRIVES; i++) {
        char p[4];
        p[0] = (char)('A' + i); p[1] = ':'; p[2] = '\\'; p[3] = 0;
        put_asciz(CDS(i, 0), p);
        mem_ww(CDS(i, 0x43), (u16)(i == 2 ? 0x4000 : 0));
        mem_ww(CDS(i, 0x45), DPB_OFF); mem_ww(CDS(i, 0x47), DOSSEG);
        mem_ww(CDS(i, 0x49), 0xFFFF); mem_ww(CDS(i, 0x4B), 0xFFFF);
        mem_ww(CDS(i, 0x4D), 0xFFFF);
        mem_ww(CDS(i, 0x4F), 2);
    }

    /* swappable areas list (5D0Bh): one area, the SDA */
    mem_ww(D(SWAP_OFF), 1);
    mem_ww(D(SWAP_OFF) + 2, SDA_OFF); mem_ww(D(SWAP_OFF) + 4, DOSSEG);
    mem_ww(D(SWAP_OFF) + 6, 0x8080);
    mem_wd(D(FCBT_OFF), 0xFFFFFFFF);

    /* country tables */
    mem_ww(D(UCASE_OFF), 128);
    for (i = 0; i < 128; i++) mem_wb(D(UCASE_OFF) + 2 + i, (u8)(0x80 + i));
    mem_ww(D(FTERM_OFF), 0x16);
    mem_ww(D(COLL_OFF), 256);
    for (i = 0; i < 256; i++) mem_wb(D(COLL_OFF) + 2 + i, (u8)upc((char)i));
    mem_ww(D(DBCS_OFF), 0); mem_ww(D(DBCS_OFF) + 2, 0);
    {   /* 65h/01h buffer: id, size, country, code page, then the 38h data */
        u32 ci = D(CINFO_OFF);
        mem_wb(ci, 1); mem_ww(ci + 1, 38); mem_ww(ci + 3, 1); mem_ww(ci + 5, 437);
        mem_ww(ci + 7, 0);                       /* date format: USA */
        mem_wb(ci + 9, '$');
        mem_wb(ci + 0x0E, ','); mem_wb(ci + 0x10, '.'); mem_wb(ci + 0x12, '-');
        mem_wb(ci + 0x14, ':'); mem_wb(ci + 0x16, 0); mem_wb(ci + 0x17, 2); mem_wb(ci + 0x18, 0);
        mem_ww(ci + 0x19, RETF_OFF); mem_ww(ci + 0x1B, DOSSEG);
        mem_wb(ci + 0x1D, ',');
    }

    /* SFT: header, then CON (stdin/out/err), AUX, PRN */
    mem_wd(D(SFT_OFF), 0xFFFFFFFF);
    mem_ww(D(SFT_OFF) + 4, NSFT);
    sft_fill(0, "CON", DEV_CON, 2, 0, 0, 0); mem_ww(SFT(0, 0), 3);
    sft_fill(1, "AUX", DEV_AUX, 2, 0, 0, 0);
    sft_fill(2, "PRN", DEV_PRN, 1, 0, 0, 0);

    /* memory arena: one free block up to 640 KB */
    mem_wb(MCB(FIRST_MCB), 'Z');
    mem_ww(MCB(FIRST_MCB) + 1, 0);
    mem_ww(MCB(FIRST_MCB) + 3, (u16)(MEM_TOP - FIRST_MCB - 1));

    /* vectors */
    c[0] = 0xFE; c[1] = 0x38; c[2] = (u8)hle_register(h_int21); c[3] = 0xCF;
    set_ivt(0x21, 0xF000, stub_emit(c, 4));
    c[2] = (u8)hle_register(h_int20); set_ivt(0x20, 0xF000, stub_emit(c, 4));
    c[2] = (u8)hle_register(h_int27); set_ivt(0x27, 0xF000, stub_emit(c, 4));
    c[2] = (u8)hle_register(h_int24); set_ivt(0x24, 0xF000, stub_emit(c, 4));
    c[2] = (u8)hle_register(h_int2f); set_ivt(0x2F, 0xF000, stub_emit(c, 4));
    c[2] = (u8)hle_register(h_exec_return); s_exec_ret_stub = stub_emit(c, 4);
    c[0] = 0xCF; s_iret_stub = stub_emit(c, 1);
    set_ivt(0x23, 0xF000, s_iret_stub);
    set_ivt(0x22, 0xF000, s_exec_ret_stub);
    stub = s_iret_stub;
    set_ivt(0x28, 0xF000, stub);
    set_ivt(0x33, 0xF000, stub);
    set_ivt(0x67, 0xF000, stub);
}

/* Start a program as if typed at the prompt of a resident shell. */
int dos_exec_shell(const char *program, const char *tail)
{
    static const char env[] = "COMSPEC=C:\\COMMAND.COM\0PATH=C:\\\0TEMP=C:\\\0PROMPT=$P$G\0\0";
    u16 envseg, psp, largest;
    char path[260];
    int dev, e, i, n;
    u32 t;

    /* shell environment and PSP */
    mcb_alloc((u16)((sizeof(env) + 15) / 16), 0x0008, &envseg, &largest);
    for (i = 0; i < (int)sizeof(env); i++) mem_wb(MCB(envseg) + i, (u8)env[i]);
    mcb_alloc(0x10 + 0x20, 0x0008, &psp, &largest);
    build_psp(psp, psp, envseg, (u16)(psp + 0x30), 0, 0);
    mem_ww(MCB(envseg - 1) + 1, psp);
    mem_ww(MCB(psp - 1) + 1, psp);
    mcb_set_name(psp, "COMMAND");
    {   /* stdin/out/err -> CON, stdaux, stdprn */
        u32 p = MCB(psp);
        mem_wb(p + 0x18, 0); mem_wb(p + 0x19, 0); mem_wb(p + 0x1A, 0);
        mem_wb(p + 0x1B, 1); mem_wb(p + 0x1C, 2);
    }
    s_root_psp = psp;
    set_psp(psp);
    mem_ww(SDA(0x0C), 0x80); mem_ww(SDA(0x0E), psp);

    /* the shell's stack holds a fake INT 21h frame that ends the session */
    cpu_load_seg_real(S_SS, psp);
    cpu.reg[R_ESP] = 0x2F0;
    {
        u8 c[3];
        c[0] = 0xFE; c[1] = 0x38; c[2] = (u8)hle_register(h_shell_exit);
        mem_ww(MCB(psp) + 0x2F0, stub_emit(c, 3));  /* IP */
    }
    mem_ww(MCB(psp) + 0x2F2, 0xF000);           /* CS */
    mem_ww(MCB(psp) + 0x2F4, 0x0202);           /* FLAGS */

    /* command tail at shell PSP:0x200 */
    n = (int)strlen(tail);
    t = MCB(psp) + 0x200;
    mem_wb(t, (u8)n);
    for (i = 0; i < n; i++) mem_wb(t + 1 + i, (u8)tail[i]);
    mem_wb(t + 1 + n, 0x0D);

    e = resolve(program, path, &dev);
    if (e) return e;
    return exec_program(path, 0, t, 0, 0);
}

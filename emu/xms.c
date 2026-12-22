/* XMS 3.0 driver (what HIMEM.SYS provides): A20 control and extended
 * memory blocks above the HMA. */
#include "pc.h"

#define XMS_BASE_KB 1088            /* 1 MB + 64 KB HMA */
#define NHANDLES    64

typedef struct EMB { u32 start_kb, size_kb; int used, locks; } EMB;
static EMB s_emb[NHANDLES];
static int s_a20_local;
static u16 s_entry;

static u32 total_kb(void) { return (RAM_SIZE >> 10) - XMS_BASE_KB; }

/* free space: walk sorted used blocks */
static int find_gap(u32 need, u32 *at, u32 *largest, u32 *free_total)
{
    u32 pos = XMS_BASE_KB, end = RAM_SIZE >> 10;
    int found = 0, i;
    *largest = 0; *free_total = 0;
    for (;;) {
        u32 next = end;
        int ni = -1;
        for (i = 0; i < NHANDLES; i++)
            if (s_emb[i].used && s_emb[i].start_kb >= pos && s_emb[i].start_kb < next) { next = s_emb[i].start_kb; ni = i; }
        if (next - pos > *largest) *largest = next - pos;
        *free_total += next - pos;
        if (!found && next - pos >= need) { *at = pos; found = 1; }
        if (ni < 0) break;
        pos = s_emb[ni].start_kb + s_emb[ni].size_kb;
    }
    return found;
}

static int new_handle(void)
{
    int i;
    for (i = 1; i < NHANDLES; i++) if (!s_emb[i].used) return i;
    return -1;
}

static int valid(u32 h) { return h > 0 && h < NHANDLES && s_emb[h].used; }

static u32 emb_addr(u32 h, u32 off)
{
    if (h == 0) return ((off >> 16) << 4) + (off & 0xFFFF);   /* seg:off */
    return s_emb[h].start_kb * 1024 + off;
}

static void fail(u8 code) { AX = 0; BL = code; }

static void h_xms(void)
{
    u32 at, largest, freekb;
    int h;
    if (AH != 0x0B && AH != 0x03 && AH != 0x04 && AH != 0x05 && AH != 0x06 && AH != 0x07)
        emu_log("xms: AH=%02X BX=%04X DX=%04X\n", AH, BX, DX);
    switch (AH) {
    case 0x00: AX = 0x0300; BX = 0x0350; DX = 1; return;
    case 0x01: AX = 1; BL = 0; return;
    case 0x02: AX = 1; BL = 0; return;
    case 0x03: a20_set(1); AX = 1; BL = 0; return;
    case 0x04: if (!s_a20_local) a20_set(0); AX = 1; BL = 0; return;
    case 0x05: s_a20_local++; a20_set(1); AX = 1; BL = 0; return;
    case 0x06: if (s_a20_local) s_a20_local--; if (!s_a20_local) a20_set(0); AX = 1; BL = 0; return;
    case 0x07: AX = (u16)a20_enabled(); BL = 0; return;
    case 0x08:
        find_gap(0xFFFFFFFF, &at, &largest, &freekb);
        AX = (u16)(largest > 0xFFFF ? 0xFFFF : largest);
        DX = (u16)(freekb > 0xFFFF ? 0xFFFF : freekb);
        BL = 0;
        return;
    case 0x88:
        find_gap(0xFFFFFFFF, &at, &largest, &freekb);
        cpu.reg[R_EAX] = largest; cpu.reg[R_EDX] = freekb;
        cpu.reg[R_ECX] = RAM_SIZE - 1; BL = 0;
        return;
    case 0x09: case 0x89: {
        u32 kb = AH == 0x89 ? cpu.reg[R_EDX] : DX;
        h = new_handle();
        if (h < 0) { fail(0xA1); return; }
        if (!find_gap(kb, &at, &largest, &freekb)) { fail(0xA0); return; }
        s_emb[h].used = 1; s_emb[h].start_kb = at; s_emb[h].size_kb = kb; s_emb[h].locks = 0;
        AX = 1; DX = (u16)h; BL = 0;
        return;
    }
    case 0x0A:
        if (!valid(DX)) { fail(0xA2); return; }
        if (s_emb[DX].locks) { fail(0xAB); return; }
        s_emb[DX].used = 0;
        AX = 1; BL = 0;
        return;
    case 0x0B: {
        u32 p = cpu.sr[S_DS].base + SI;
        u32 len = mem_rd(p);
        u32 sh = mem_rw(p + 4), so = mem_rd(p + 6), dh = mem_rw(p + 10), dof = mem_rd(p + 12);
        u32 src, dst, i;
        if ((sh && !valid(sh)) || (dh && !valid(dh))) { fail(0xA3); return; }
        src = emb_addr(sh, so); dst = emb_addr(dh, dof);
        {
            u32 save = g_a20_mask;
            g_a20_mask = 0xFFFFFFFF;            /* moves ignore the A20 gate */
            if (src < dst && dst < src + len) for (i = len; i-- > 0; ) mem_wb(dst + i, mem_rb(src + i));
            else for (i = 0; i < len; i++) mem_wb(dst + i, mem_rb(src + i));
            g_a20_mask = save;
        }
        AX = 1; BL = 0;
        return;
        if (src < dst && dst < src + len) for (i = len; i-- > 0; ) mem_wb(dst + i, mem_rb(src + i));
        else for (i = 0; i < len; i++) mem_wb(dst + i, mem_rb(src + i));
        AX = 1; BL = 0;
        return;
    }
    case 0x0C: {
        u32 a;
        if (!valid(DX)) { fail(0xA2); return; }
        s_emb[DX].locks++;
        a = s_emb[DX].start_kb * 1024;
        DX = (u16)(a >> 16); BX = (u16)a; AX = 1;
        return;
    }
    case 0x0D:
        if (!valid(DX)) { fail(0xA2); return; }
        if (s_emb[DX].locks) s_emb[DX].locks--;
        AX = 1; BL = 0;
        return;
    case 0x0E: case 0x8E: {
        int freeh = 0, i;
        if (!valid(DX)) { fail(0xA2); return; }
        for (i = 1; i < NHANDLES; i++) if (!s_emb[i].used) freeh++;
        BH = (u8)s_emb[DX].locks;
        if (AH == 0x8E) { CX = (u16)freeh; cpu.reg[R_EDX] = s_emb[DX].size_kb; }
        else { BL = (u8)freeh; DX = (u16)s_emb[DX].size_kb; }
        AX = 1;
        return;
    }
    case 0x0F: case 0x8F: {
        u32 kb = AH == 0x8F ? cpu.reg[R_EBX] : BX;
        u32 old;
        if (!valid(DX)) { fail(0xA2); return; }
        if (s_emb[DX].locks) { fail(0xAB); return; }
        old = s_emb[DX].size_kb;
        if (kb <= old) { s_emb[DX].size_kb = kb; AX = 1; BL = 0; return; }
        /* grow in place if the space after is free, else move */
        s_emb[DX].used = 0;
        if (find_gap(kb, &at, &largest, &freekb)) {
            u32 i;
            u32 from = s_emb[DX].start_kb * 1024, to = at * 1024;
            if (to != from) {
                u32 save = g_a20_mask;
                g_a20_mask = 0xFFFFFFFF;
                for (i = 0; i < old * 1024; i++) mem_wb(to + i, mem_rb(from + i));
                g_a20_mask = save;
            }
            s_emb[DX].start_kb = at; s_emb[DX].size_kb = kb; s_emb[DX].used = 1;
            AX = 1; BL = 0;
        } else { s_emb[DX].used = 1; fail(0xA0); }
        return;
    }
    case 0x10: case 0x11: case 0x12:
        AX = 0; BL = 0xB1; DX = 0;
        return;
    }
    emu_log("xms: unsupported function %02X\n", AH);
    fail(0x80);
}

u32 xms_entry(void) { return (0xF000u << 16) | s_entry; }

void xms_init(void)
{
    u8 c[9];
    c[0] = 0xEB; c[1] = 0x03; c[2] = 0x90; c[3] = 0x90; c[4] = 0x90;   /* hookable entry */
    c[5] = 0xFE; c[6] = 0x38; c[7] = (u8)hle_register(h_xms); c[8] = 0xCB;
    s_entry = stub_emit(c, 9);
    (void)total_kb;
}

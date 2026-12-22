/* VGA: planar memory, sequencer, graphics controller, attribute controller,
 * DAC, CRTC. Graphics modes are emulated exactly; text mode is kept as a
 * plain character/attribute buffer (it is only used for messages). */
#include <stdio.h>
#include "pc.h"

static u8 s_vram[4][65536];
static u8 s_text[32768];
static u8 s_seq[8], s_gc[16], s_crtc[32], s_att[32], s_misc = 0x67;
static u8 s_seq_i, s_gc_i, s_crtc_i, s_att_i, s_att_flip;
static u8 s_dac[256][3], s_dac_w, s_dac_r, s_dac_c, s_dac_state, s_pel_mask = 0xFF;
static u8 s_latch[4];
static u8 s_status_toggle;

static int graphics(void) { return s_gc[6] & 1; }

static int window(u32 addr, u32 *off)
{
    u32 base, size;
    switch ((s_gc[6] >> 2) & 3) {
    case 0: base = 0xA0000; size = 0x20000; break;
    case 1: base = 0xA0000; size = 0x10000; break;
    case 2: base = 0xB0000; size = 0x8000; break;
    default: base = 0xB8000; size = 0x8000; break;
    }
    if (addr < base || addr >= base + size) return 0;
    *off = addr - base;
    return 1;
}

u8 vga_mem_read(u32 addr)
{
    u32 off;
    int p;
    if (!window(addr, &off)) return 0xFF;
    if (!graphics()) return s_text[off & 0x7FFF];
    if (s_seq[4] & 8) {                         /* chain-4 (mode 13h) */
        return s_vram[off & 3][(off >> 2) & 0xFFFF];
    }
    off &= 0xFFFF;
    for (p = 0; p < 4; p++) s_latch[p] = s_vram[p][off];
    if (s_gc[5] & 8) {                          /* read mode 1: colour compare */
        u8 r = 0xFF;
        for (p = 0; p < 4; p++) {
            if (!(s_gc[7] & (1 << p))) continue;
            r &= (u8)((s_gc[2] & (1 << p)) ? s_latch[p] : ~s_latch[p]);
        }
        return r;
    }
    return s_latch[s_gc[4] & 3];
}

static u8 alu_op(u8 d, u8 latch)
{
    switch ((s_gc[3] >> 3) & 3) {
    case 1: return (u8)(d & latch);
    case 2: return (u8)(d | latch);
    case 3: return (u8)(d ^ latch);
    }
    return d;
}

void vga_mem_write(u32 addr, u8 v)
{
    u32 off;
    int p, rot;
    u8 mask = s_gc[8];
    if (!window(addr, &off)) return;
    if (!graphics()) { s_text[off & 0x7FFF] = v; return; }
    if (s_seq[4] & 8) {
        if (s_seq[2] & (1 << (off & 3))) s_vram[off & 3][(off >> 2) & 0xFFFF] = v;
        return;
    }
    off &= 0xFFFF;
    rot = s_gc[3] & 7;
    for (p = 0; p < 4; p++) {
        u8 d, r;
        if (!(s_seq[2] & (1 << p))) continue;
        switch (s_gc[5] & 3) {
        case 0:
            d = (u8)((v >> rot) | (v << (8 - rot)));
            if (s_gc[1] & (1 << p)) d = (s_gc[0] & (1 << p)) ? 0xFF : 0x00;
            d = alu_op(d, s_latch[p]);
            r = (u8)((d & mask) | (s_latch[p] & ~mask));
            break;
        case 1:
            r = s_latch[p];
            break;
        case 2:
            d = (v & (1 << p)) ? 0xFF : 0x00;
            d = alu_op(d, s_latch[p]);
            r = (u8)((d & mask) | (s_latch[p] & ~mask));
            break;
        default: {
            u8 m = (u8)(((v >> rot) | (v << (8 - rot))) & mask);
            d = (s_gc[0] & (1 << p)) ? 0xFF : 0x00;
            d = alu_op(d, s_latch[p]);
            r = (u8)((d & m) | (s_latch[p] & ~m));
        }
        }
        s_vram[p][off] = r;
    }
}

u8 vga_port_in(u16 port)
{
    switch (port) {
    case 0x3C0: return s_att_i;
    case 0x3C1: return s_att[s_att_i & 0x1F];
    case 0x3C2: return 0x10;
    case 0x3C4: return s_seq_i;
    case 0x3C5: return s_seq[s_seq_i & 7];
    case 0x3C6: return s_pel_mask;
    case 0x3C7: return s_dac_state;
    case 0x3C8: return s_dac_w;
    case 0x3C9: {
        u8 v = s_dac[s_dac_r][s_dac_c];
        if (++s_dac_c == 3) { s_dac_c = 0; s_dac_r++; }
        return v;
    }
    case 0x3CA: return 0;
    case 0x3CC: return s_misc;
    case 0x3CE: return s_gc_i;
    case 0x3CF: return s_gc[s_gc_i & 15];
    case 0x3B4: case 0x3D4: return s_crtc_i;
    case 0x3B5: case 0x3D5: return s_crtc[s_crtc_i & 31];
    case 0x3BA: case 0x3DA:
        s_att_flip = 0;
        s_status_toggle++;
        return (u8)((s_status_toggle & 1) ? 0x09 : 0x00);
    }
    return 0xFF;
}

void vga_port_out(u16 port, u8 v)
{
    switch (port) {
    case 0x3C0:
        if (!s_att_flip) s_att_i = v;
        else s_att[s_att_i & 0x1F] = v;
        s_att_flip ^= 1;
        return;
    case 0x3C2: s_misc = v; return;
    case 0x3C4: s_seq_i = v; return;
    case 0x3C5: s_seq[s_seq_i & 7] = v; return;
    case 0x3C6: s_pel_mask = v; return;
    case 0x3C7: s_dac_r = v; s_dac_c = 0; s_dac_state = 0; return;
    case 0x3C8: s_dac_w = v; s_dac_c = 0; s_dac_state = 3; return;
    case 0x3C9:
        s_dac[s_dac_w][s_dac_c] = (u8)(v & 0x3F);
        if (++s_dac_c == 3) { s_dac_c = 0; s_dac_w++; }
        return;
    case 0x3CE: s_gc_i = v; return;
    case 0x3CF: s_gc[s_gc_i & 15] = v; return;
    case 0x3B4: case 0x3D4: s_crtc_i = v; return;
    case 0x3B5: case 0x3D5: s_crtc[s_crtc_i & 31] = v; return;
    }
}

/* ------------------------------------------------------------------ */
/* BIOS mode tables                                                    */

static const u8 m3_seq[5]   = { 0x03, 0x00, 0x03, 0x00, 0x02 };
static const u8 m3_crtc[25] = { 0x5F,0x4F,0x50,0x82,0x55,0x81,0xBF,0x1F,0x00,0x4F,0x0D,0x0E,0x00,0x00,0x00,0x00,
                                0x9C,0x8E,0x8F,0x28,0x1F,0x96,0xB9,0xA3,0xFF };
static const u8 m3_gc[9]    = { 0x00,0x00,0x00,0x00,0x00,0x10,0x0E,0x00,0xFF };
static const u8 m3_att[21]  = { 0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
                                0x0C,0x00,0x0F,0x08,0x00 };
static const u8 m12_seq[5]   = { 0x03, 0x01, 0x0F, 0x00, 0x06 };
static const u8 m12_crtc[25] = { 0x5F,0x4F,0x50,0x82,0x54,0x80,0x0B,0x3E,0x00,0x40,0x00,0x00,0x00,0x00,0x00,0x00,
                                 0xEA,0x8C,0xDF,0x28,0x00,0xE7,0x04,0xE3,0xFF };
static const u8 m12_gc[9]    = { 0x00,0x00,0x00,0x00,0x00,0x00,0x05,0x0F,0xFF };
static const u8 m12_att[21]  = { 0x00,0x01,0x02,0x03,0x04,0x05,0x14,0x07,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
                                 0x01,0x00,0x0F,0x00,0x00 };

static void dac_default(void)
{
    int i;
    for (i = 0; i < 64; i++) {
        s_dac[i][0] = (u8)(((i >> 2) & 1) * 0x2A + ((i >> 5) & 1) * 0x15);
        s_dac[i][1] = (u8)(((i >> 1) & 1) * 0x2A + ((i >> 4) & 1) * 0x15);
        s_dac[i][2] = (u8)((i & 1) * 0x2A + ((i >> 3) & 1) * 0x15);
    }
    for (i = 64; i < 256; i++) s_dac[i][0] = s_dac[i][1] = s_dac[i][2] = (u8)((i & 63));
}

void vga_set_mode(int mode, int clear)
{
    const u8 *seq, *crtc, *gc, *att;
    int i;
    if (mode == 0x12 || mode == 0x11 || mode == 0x10 || mode == 0x0D || mode == 0x0E) {
        seq = m12_seq; crtc = m12_crtc; gc = m12_gc; att = m12_att; s_misc = 0xE3; mode = 0x12;
    } else {
        seq = m3_seq; crtc = m3_crtc; gc = m3_gc; att = m3_att; s_misc = 0x67; mode = 3;
    }
    for (i = 0; i < 5; i++) s_seq[i] = seq[i];
    for (i = 0; i < 25; i++) s_crtc[i] = crtc[i];
    for (i = 0; i < 9; i++) s_gc[i] = gc[i];
    for (i = 0; i < 21; i++) s_att[i] = att[i];
    s_pel_mask = 0xFF;
    dac_default();
    if (clear) {
        int p;
        for (p = 0; p < 4; p++) for (i = 0; i < 65536; i++) s_vram[p][i] = 0;
        for (i = 0; i < 32768; i += 2) { s_text[i] = ' '; s_text[i + 1] = 7; }
    }
    /* BIOS data area */
    mem_wb(0x449, (u8)mode);
    mem_ww(0x44A, 80);
    mem_ww(0x44C, (u16)(mode == 3 ? 4096 : 38400));
    mem_ww(0x44E, 0);
    mem_ww(0x450, 0);
    mem_ww(0x463, 0x3D4);
    mem_wb(0x484, (u8)(mode == 3 ? 24 : 29));
    mem_ww(0x485, 16);
    mem_wb(0x487, 0x60);
    mem_wb(0x488, 0x09);
    mem_wb(0x489, 0x11);
}

void vga_init(void)
{
    vga_set_mode(3, 1);
}

/* ------------------------------------------------------------------ */

int vga_render(u32 *rgb, int maxw, int maxh, int *pw, int *ph)
{
    int w, h, x, y, row, start;
    u32 pal[16];
    int i;
    if (!graphics()) { *pw = 0; *ph = 0; return 0; }
    w = (s_crtc[1] + 1) * 8;
    h = (s_crtc[0x12] | ((s_crtc[7] & 2) << 7) | ((s_crtc[7] & 0x40) << 3)) + 1;
    if (s_crtc[9] & 0x80) h /= 2;
    if (s_seq[4] & 8) w /= 2;                   /* mode 13h: 320 wide */
    if (w > maxw) w = maxw;
    if (h > maxh) h = maxh;
    row = s_crtc[0x13] * 2;
    start = (s_crtc[0x0C] << 8) | s_crtc[0x0D];
    for (i = 0; i < 16; i++) {
        u8 a = s_att[i];
        int idx = (s_att[0x10] & 0x80) ? ((s_att[0x14] & 0x0F) << 4) | (a & 0x0F)
                                       : ((s_att[0x14] & 0x0C) << 4) | (a & 0x3F);
        idx &= s_pel_mask;
        pal[i] = ((u32)(s_dac[idx][0] * 255 / 63) << 16) | ((u32)(s_dac[idx][1] * 255 / 63) << 8) |
                 (u32)(s_dac[idx][2] * 255 / 63);
    }
    for (y = 0; y < h; y++) {
        u32 *out = rgb + y * w;
        if (s_seq[4] & 8) {
            for (x = 0; x < w; x++) {
                u32 a = (u32)(start * 4 + y * row * 4 + x);
                u8 c = s_vram[a & 3][(a >> 2) & 0xFFFF];
                out[x] = ((u32)(s_dac[c][0] * 255 / 63) << 16) | ((u32)(s_dac[c][1] * 255 / 63) << 8) |
                         (u32)(s_dac[c][2] * 255 / 63);
            }
            continue;
        }
        for (x = 0; x < w; x += 8) {
            u32 a = (u32)(start + y * row + x / 8) & 0xFFFF;
            u8 p0 = s_vram[0][a], p1 = s_vram[1][a], p2 = s_vram[2][a], p3 = s_vram[3][a];
            int b;
            for (b = 0; b < 8; b++) {
                int sh = 7 - b;
                int c = ((p0 >> sh) & 1) | (((p1 >> sh) & 1) << 1) | (((p2 >> sh) & 1) << 2) | (((p3 >> sh) & 1) << 3);
                out[x + b] = pal[c & s_att[0x12]];
            }
        }
    }
    *pw = w; *ph = h;
    return 1;
}

void vga_text_dump(void)
{
    char line[82];
    int r, c, any = 0;
    if (graphics()) return;
    for (r = 0; r < 25; r++) {
        int n = 0;
        for (c = 0; c < 80; c++) {
            u8 ch = s_text[(r * 80 + c) * 2];
            line[c] = (char)(ch >= 32 && ch < 127 ? ch : ' ');
            if (line[c] != ' ') n = c + 1;
        }
        line[n] = '\n'; line[n + 1] = 0;
        if (n || any) { host_log(line); any = 1; }
    }
}

void vga_dump_regs(void)
{
    int i;
    emu_log("vga: att:");
    for (i = 0; i < 0x15; i++) emu_log(" %02X", s_att[i]);
    emu_log("\nvga: dac0-15:");
    for (i = 0; i < 16; i++) emu_log(" %02X%02X%02X", s_dac[i][0], s_dac[i][1], s_dac[i][2]);
    emu_log("\nvga: dac56-63:");
    for (i = 56; i < 64; i++) emu_log(" %02X%02X%02X", s_dac[i][0], s_dac[i][1], s_dac[i][2]);
    emu_log("\nvga: seq:");
    for (i = 0; i < 5; i++) emu_log(" %02X", s_seq[i]);
    emu_log("\n");
}

/* For hosts that drive a real VGA: the four planes, the display start and
 * pitch, and the 16 effective colours (6-bit DAC values after the attribute
 * controller). Returns 1 only in 16-colour planar graphics modes. */
int vga_planar(const u8 **planes, u32 *start, u32 *pitch, int *w, int *h, u8 pal[16][3])
{
    int i;
    if (!graphics() || (s_seq[4] & 8)) return 0;
    for (i = 0; i < 4; i++) planes[i] = s_vram[i];
    *w = (s_crtc[1] + 1) * 8;
    *h = (s_crtc[0x12] | ((s_crtc[7] & 2) << 7) | ((s_crtc[7] & 0x40) << 3)) + 1;
    if (s_crtc[9] & 0x80) *h /= 2;
    *pitch = s_crtc[0x13] * 2;
    *start = (s_crtc[0x0C] << 8) | s_crtc[0x0D];
    for (i = 0; i < 16; i++) {
        u8 a = s_att[i & s_att[0x12]];
        int idx = (s_att[0x10] & 0x80) ? ((s_att[0x14] & 0x0F) << 4) | (a & 0x0F)
                                       : ((s_att[0x14] & 0x0C) << 4) | (a & 0x3F);
        idx &= s_pel_mask;
        pal[i][0] = s_dac[idx][0]; pal[i][1] = s_dac[idx][1]; pal[i][2] = s_dac[idx][2];
    }
    return 1;
}

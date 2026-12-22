/* Memory, I/O ports and the AT chipset: 8259 PICs, 8254 PIT, 8042
 * keyboard controller with PS/2 mouse, CMOS RTC, A20 gate, reset. */
#include <stdarg.h>
#include <stdio.h>
#include "pc.h"

u8  *g_ram;
u32  g_a20_mask = 0xFFEFFFFF;
u64  g_vtime;
int  g_running = 1;

void emu_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    buf[sizeof(buf) - 1] = 0;
    va_end(ap);
    host_log(buf);
}

/* ------------------------------------------------------------------ */
/* memory                                                              */

int  a20_enabled(void) { return g_a20_mask == 0xFFFFFFFF; }
void a20_set(int on) { g_a20_mask = on ? 0xFFFFFFFF : 0xFFEFFFFF; }

#define PLAIN(a) ((a) < 0xA0000 || ((a) >= 0xC0000 && (a) < RAM_SIZE))

u32 g_watch_lo = 0xFFFFFFFF, g_watch_hi = 0;
static void watch(u32 a, u32 v, int n)
{
    if (a + n > g_watch_lo && a < g_watch_hi)
        emu_log("watch: write%d [%08X]=%X at %04X:%08X\n", n * 8, a, v, cpu.sr[S_CS].sel, cpu.eip);
}
#define WATCH(a, v, n) if (g_watch_hi) watch((a) & g_a20_mask, (v), (n))

u8 mem_rb(u32 a)
{
    a &= g_a20_mask;
    if (PLAIN(a)) return g_ram[a];
    if (a < 0xC0000) return vga_mem_read(a);
    return 0xFF;
}
void mem_wb(u32 a, u8 v)
{
    WATCH(a, v, 1);
    a &= g_a20_mask;
    if (PLAIN(a)) { g_ram[a] = v; return; }
    if (a < 0xC0000) vga_mem_write(a, v);
}
u16 mem_rw(u32 a)
{
    u32 m = a & g_a20_mask;
    if (m < 0x9FFFF || (m >= 0xC0000 && m < RAM_SIZE - 1)) return *(u16 *)(g_ram + m);
    return (u16)(mem_rb(a) | (mem_rb(a + 1) << 8));
}
void mem_ww(u32 a, u16 v)
{
    u32 m = a & g_a20_mask;
    WATCH(a, v, 2);
    if (m < 0x9FFFF || (m >= 0xC0000 && m < RAM_SIZE - 1)) { *(u16 *)(g_ram + m) = v; return; }
    mem_wb(a, (u8)v); mem_wb(a + 1, (u8)(v >> 8));
}
u32 mem_rd(u32 a)
{
    u32 m = a & g_a20_mask;
    if (m < 0x9FFFD || (m >= 0xC0000 && m < RAM_SIZE - 3)) return *(u32 *)(g_ram + m);
    return mem_rw(a) | ((u32)mem_rw(a + 2) << 16);
}
void mem_wd(u32 a, u32 v)
{
    u32 m = a & g_a20_mask;
    WATCH(a, v, 4);
    if (m < 0x9FFFD || (m >= 0xC0000 && m < RAM_SIZE - 3)) { *(u32 *)(g_ram + m) = v; return; }
    mem_ww(a, (u16)v); mem_ww(a + 2, (u16)(v >> 16));
}

/* ------------------------------------------------------------------ */
/* 8259 PIC pair                                                       */

typedef struct PIC {
    u8 irr, isr, imr, base;
    u8 icw_step, need_icw4, read_isr, auto_eoi;
} PIC;
static PIC s_pic[2];

void pic_raise(int irq)
{
    s_pic[irq >> 3].irr |= (u8)(1 << (irq & 7));
}

static int pic_best(PIC *p, u8 extra)
{
    u8 req = (u8)((p->irr | extra) & ~p->imr);
    int i;
    for (i = 0; i < 8; i++) {
        if (p->isr & (1 << i)) return -1;       /* higher priority in service */
        if (req & (1 << i)) return i;
    }
    return -1;
}

int pic_pending(void)
{
    int s = pic_best(&s_pic[1], 0);
    int m = pic_best(&s_pic[0], (u8)(s >= 0 ? 4 : 0));
    if (m < 0) return -1;
    if (m == 2 && s >= 0) {
        s_pic[0].isr |= 4;
        s_pic[1].irr &= (u8)~(1 << s);
        if (!s_pic[1].auto_eoi) s_pic[1].isr |= (u8)(1 << s);
        if (s_pic[0].auto_eoi) s_pic[0].isr &= (u8)~4;
        return s_pic[1].base + s;
    }
    s_pic[0].irr &= (u8)~(1 << m);
    if (!s_pic[0].auto_eoi) s_pic[0].isr |= (u8)(1 << m);
    return s_pic[0].base + m;
}

static void pic_out(int n, int port, u8 v)
{
    PIC *p = &s_pic[n];
    if (port == 0) {
        if (v & 0x10) {                 /* ICW1 */
            p->icw_step = 1; p->need_icw4 = v & 1;
            p->imr = 0; p->isr = 0; p->irr = 0; p->read_isr = 0;
        } else if ((v & 0x18) == 0x08) { /* OCW3 */
            if (v & 2) p->read_isr = v & 1;
        } else {                        /* OCW2 */
            int cmd = v >> 5, i;
            if (cmd == 1 || cmd == 5) {  /* non-specific EOI */
                for (i = 0; i < 8; i++) if (p->isr & (1 << i)) { p->isr &= (u8)~(1 << i); break; }
            } else if (cmd == 3 || cmd == 7) p->isr &= (u8)~(1 << (v & 7));
        }
    } else {
        switch (p->icw_step) {
        case 1: p->base = (u8)(v & 0xF8); p->icw_step = 2; break;
        case 2: p->icw_step = p->need_icw4 ? 3 : 0; break;
        case 3: p->auto_eoi = (v & 2) != 0; p->icw_step = 0; break;
        default: p->imr = v;
        }
    }
}

static u8 pic_in(int n, int port)
{
    PIC *p = &s_pic[n];
    if (port) return p->imr;
    return p->read_isr ? p->isr : p->irr;
}

/* ------------------------------------------------------------------ */
/* 8254 PIT (virtual time)                                             */

#define PIT_HZ 1193182
typedef struct PITCH {
    u32 reload;                 /* 1..65536 */
    u64 start;                  /* vtime when the gate last opened (or the count was loaded) */
    u64 acc;                    /* PIT ticks counted before that */
    u8  mode, rw, latched, lsb_next, wlsb_next, gate;
    u8  status, status_latched;
    u16 latch;
    u8  wlow;
} PITCH;
static PITCH s_pit[3];
static u64 s_next_irq0;
static u8 s_port61;

static u64 ticks_to_ns(u64 t) { return t * 1000000000 / PIT_HZ; }

static u64 pit_ticks(PITCH *c)
{
    return c->acc + (c->gate ? (g_vtime - c->start) * PIT_HZ / 1000000000 : 0);
}

static u16 pit_count(PITCH *c)
{
    u64 ticks = pit_ticks(c);
    u32 r = c->reload;
    if (c->mode == 0 || c->mode == 1 || c->mode == 4 || c->mode == 5)
        return (u16)(r - (u32)ticks);           /* one-shot: keeps counting down, wrapping */
    if (c->mode == 3) return (u16)(r - (u32)((ticks * 2) % r));
    return (u16)(r - (u32)(ticks % r));
}

static int pit_output(PITCH *c)
{
    u64 ticks = pit_ticks(c);
    switch (c->mode) {
    case 0: case 1: return ticks >= c->reload;
    case 3: return (ticks % c->reload) < (c->reload + 1) / 2;
    default: return 1;
    }
}

static void pit_set_gate(PITCH *c, int g)
{
    if (g == c->gate) return;
    if (g) {
        c->start = g_vtime;
        if (c->mode == 1 || c->mode == 5) c->acc = 0;   /* hardware-retriggered */
    } else c->acc = pit_ticks(c);
    c->gate = (u8)g;
}

static void pit_out(int port, u8 v)
{
    if (port == 3) {
        int ch = v >> 6;
        PITCH *c;
        if (ch == 3) {                          /* read-back */
            int i;
            for (i = 0; i < 3; i++) {
                if (!(v & (2 << i))) continue;
                c = &s_pit[i];
                if (!(v & 0x20) && !c->latched) { c->latch = pit_count(c); c->latched = 2; c->lsb_next = 1; }
                if (!(v & 0x10) && !c->status_latched) {
                    c->status = (u8)((pit_output(c) ? 0x80 : 0) | (c->rw << 4) | (c->mode << 1));
                    c->status_latched = 1;
                }
            }
            return;
        }
        c = &s_pit[ch];
        if (((v >> 4) & 3) == 0) { c->latch = pit_count(c); c->latched = 2; c->lsb_next = 1; return; }
        c->rw = (v >> 4) & 3;
        c->mode = (v >> 1) & 7;
        if (c->mode > 5) c->mode -= 4;
        c->wlsb_next = 1;
        c->lsb_next = 1;
        c->latched = 0; c->status_latched = 0;
        return;
    }
    {
        PITCH *c = &s_pit[port];
        u32 val;
        if (c->rw == 3 && c->wlsb_next) { c->wlow = v; c->wlsb_next = 0; return; }
        if (c->rw == 3) { val = c->wlow | (v << 8); c->wlsb_next = 1; }
        else if (c->rw == 1) val = v;
        else val = (u32)v << 8;
        c->reload = val ? val : 65536;
        c->start = g_vtime;
        c->acc = 0;
        if (port == 0) s_next_irq0 = g_vtime + ticks_to_ns(c->reload);
    }
}

static u8 pit_in(int port)
{
    PITCH *c = &s_pit[port];
    u16 v;
    if (port == 3) return 0xFF;
    if (c->status_latched) { c->status_latched = 0; return c->status; }
    v = c->latched ? c->latch : pit_count(c);
    if (c->rw == 1) { c->latched = 0; return (u8)v; }
    if (c->rw == 2) { c->latched = 0; return (u8)(v >> 8); }
    if (c->lsb_next) { c->lsb_next = 0; return (u8)v; }
    c->lsb_next = 1;
    if (c->latched) c->latched = 0;
    return (u8)(v >> 8);
}

/* ------------------------------------------------------------------ */
/* 8042 keyboard controller + PS/2 mouse                               */

#define QN 64
typedef struct BQ { u8 b[QN]; int h, t; } BQ;
static BQ s_kq, s_aq;
static u8 s_kbc_out, s_kbc_status = 0x14, s_kbc_cmdbyte = 0x45;
static u8 s_kbc_pending;            /* controller command awaiting a data byte */
static u8 s_kbd_pending;            /* keyboard command awaiting a parameter */
static u8 s_aux_pending;
static int s_aux_enabled, s_aux_stream;
static u8 s_outport = 0xDD;

static void q_put(BQ *q, u8 v) { int n = (q->t + 1) % QN; if (n != q->h) { q->b[q->t] = v; q->t = n; } }
static int  q_get(BQ *q) { int v; if (q->h == q->t) return -1; v = q->b[q->h]; q->h = (q->h + 1) % QN; return v; }

static void kbc_fill(void)
{
    int v;
    if (s_kbc_status & 1) return;
    if (!(s_kbc_cmdbyte & 0x10) && (v = q_get(&s_kq)) >= 0) {
        s_kbc_out = (u8)v;
        s_kbc_status = (u8)((s_kbc_status & ~0x20) | 1);
        if (s_kbc_cmdbyte & 1) pic_raise(1);
        return;
    }
    if (!(s_kbc_cmdbyte & 0x20) && (v = q_get(&s_aq)) >= 0) {
        s_kbc_out = (u8)v;
        s_kbc_status |= 0x21;
        if (s_kbc_cmdbyte & 2) pic_raise(12);
    }
}

/* controller-generated bytes go straight to the output buffer */
static void kbc_reply(u8 v)
{
    s_kbc_out = v;
    s_kbc_status = (u8)((s_kbc_status & ~0x20) | 1);
}

void kbd_scancode(u8 code)
{
    q_put(&s_kq, code);
    kbc_fill();
}

void ps2_mouse_move(int dx, int dy, int buttons)
{
    u8 b0;
    if (!s_aux_enabled || !s_aux_stream) { static int n; if (n++ < 2) emu_log("pc: mouse off (aux %d stream %d)\n", s_aux_enabled, s_aux_stream); return; }
    if (dx > 255) dx = 255; if (dx < -256) dx = -256;
    if (dy > 255) dy = 255; if (dy < -256) dy = -256;
    dy = -dy;                       /* PS/2: up is positive */
    b0 = (u8)(0x08 | (buttons & 7) | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0));
    q_put(&s_aq, b0);
    q_put(&s_aq, (u8)dx);
    q_put(&s_aq, (u8)dy);
    kbc_fill();
}

static void kbd_command(u8 v)
{
    if (s_kbd_pending) { s_kbd_pending = 0; q_put(&s_kq, 0xFA); return; }
    switch (v) {
    case 0xED: case 0xF3: s_kbd_pending = v; q_put(&s_kq, 0xFA); break;
    case 0xF2: q_put(&s_kq, 0xFA); q_put(&s_kq, 0xAB); q_put(&s_kq, 0x41); break;
    case 0xFF: q_put(&s_kq, 0xFA); q_put(&s_kq, 0xAA); break;
    case 0xEE: q_put(&s_kq, 0xEE); break;
    default: q_put(&s_kq, 0xFA);
    }
}

static void aux_command(u8 v)
{
    if (s_aux_pending) { s_aux_pending = 0; q_put(&s_aq, 0xFA); return; }
    switch (v) {
    case 0xE8: case 0xF3: s_aux_pending = v; q_put(&s_aq, 0xFA); break;
    case 0xF2: q_put(&s_aq, 0xFA); q_put(&s_aq, 0x00); break;
    case 0xF4: s_aux_stream = 1; q_put(&s_aq, 0xFA); break;
    case 0xF5: s_aux_stream = 0; q_put(&s_aq, 0xFA); break;
    case 0xF6: s_aux_stream = 0; q_put(&s_aq, 0xFA); break;
    case 0xFF: s_aux_stream = 0; q_put(&s_aq, 0xFA); q_put(&s_aq, 0xAA); q_put(&s_aq, 0x00); break;
    case 0xE9: q_put(&s_aq, 0xFA); q_put(&s_aq, 0); q_put(&s_aq, 2); q_put(&s_aq, 100); break;
    default: q_put(&s_aq, 0xFA);
    }
}

static void kbc_out60(u8 v)
{
    if (s_kbc_pending) {
        u8 c = s_kbc_pending;
        s_kbc_pending = 0;
        switch (c) {
        case 0x60: s_kbc_cmdbyte = v; break;
        case 0xD1: s_outport = v; a20_set((v & 2) != 0); if (!(v & 1)) pc_reset(); break;
        case 0xD2: q_put(&s_kq, v); break;
        case 0xD3: q_put(&s_aq, v); break;
        case 0xD4: s_aux_enabled = 1; aux_command(v); break;
        }
    } else {
        s_kbc_cmdbyte &= (u8)~0x10;
        kbd_command(v);
    }
    kbc_fill();
}

static void kbc_out64(u8 v)
{
    switch (v) {
    case 0x20: kbc_reply(s_kbc_cmdbyte); return;
    case 0x60: case 0xD1: case 0xD2: case 0xD3: case 0xD4: s_kbc_pending = v; return;
    case 0xA7: s_kbc_cmdbyte |= 0x20; break;
    case 0xA8: s_kbc_cmdbyte &= (u8)~0x20; s_aux_enabled = 1; break;
    case 0xA9: kbc_reply(0x00); return;
    case 0xAA: kbc_reply(0x55); return;
    case 0xAB: kbc_reply(0x00); return;
    case 0xAD: s_kbc_cmdbyte |= 0x10; break;
    case 0xAE: s_kbc_cmdbyte &= (u8)~0x10; break;
    case 0xC0: kbc_reply(0xBF); return;
    case 0xD0: kbc_reply((u8)(s_outport | (a20_enabled() ? 2 : 0))); return;
    case 0xDD: a20_set(0); break;
    case 0xDF: a20_set(1); break;
    default:
        if (v >= 0xF0) { if (!(v & 1)) pc_reset(); }
    }
    kbc_fill();
}

static u8 kbc_in60(void)
{
    u8 v = s_kbc_out;
    s_kbc_status &= (u8)~0x21;
    kbc_fill();
    return v;
}

/* ------------------------------------------------------------------ */
/* CMOS                                                                */

static u8 s_cmos[128];
static u8 s_cmos_idx;

static u8 bcd(int v) { return (u8)(((v / 10) << 4) | (v % 10)); }

u8 cmos_read(int reg)
{
    int y, mo, d, h, mi, s;
    if (reg <= 9) {
        host_time(&y, &mo, &d, &h, &mi, &s);
        switch (reg) {
        case 0: return bcd(s);
        case 2: return bcd(mi);
        case 4: return bcd(h);
        case 6: return 1;
        case 7: return bcd(d);
        case 8: return bcd(mo);
        case 9: return bcd(y % 100);
        default: return 0;
        }
    }
    if (reg == 0x32) { host_time(&y, &mo, &d, &h, &mi, &s); return bcd(y / 100); }
    if (reg == 0x0C) return 0;
    return s_cmos[reg & 0x7F];
}

static void cmos_init(void)
{
    u32 ext = (RAM_SIZE >> 10) - 1024;
    s_cmos[0x0A] = 0x26;
    s_cmos[0x0B] = 0x02;
    s_cmos[0x0D] = 0x80;
    s_cmos[0x10] = 0x00;            /* no floppies */
    s_cmos[0x14] = 0x06;            /* VGA/EGA, keyboard present, no floppies */
    s_cmos[0x15] = 0x80; s_cmos[0x16] = 0x02;          /* 640 KB */
    s_cmos[0x17] = (u8)ext; s_cmos[0x18] = (u8)(ext >> 8);
    s_cmos[0x30] = (u8)ext; s_cmos[0x31] = (u8)(ext >> 8);
}

/* ------------------------------------------------------------------ */
/* reset: a 286-style "return to real mode" via the CMOS shutdown byte */

void pc_reset(void)
{
    u8 code = s_cmos[0x0F];
    int i;
    if (code == 0x05 || code == 0x0A || code == 0x09) {
        u16 off = mem_rw(0x467), seg = mem_rw(0x469);
        u32 esp = cpu.reg[R_ESP];
        u32 regs[8];
        for (i = 0; i < 8; i++) regs[i] = cpu.reg[i];
        cpu_init();
        for (i = 0; i < 8; i++) cpu.reg[i] = regs[i];
        cpu.reg[R_ESP] = esp;
        if (code == 0x05) { pic_out(0, 0, 0x20); }
        s_cmos[0x0F] = 0;
        cpu_load_seg_real(S_CS, seg);
        cpu.eip = off;
        return;
    }
    emu_log("pc: system reset (shutdown code %02X)\n", code);
    g_running = 0;
    cpu.halted = 1;
}

/* ------------------------------------------------------------------ */
/* I/O dispatch                                                        */

static u8 port_in8(u16 p)
{
    switch (p) {
    case 0x20: case 0x21: return pic_in(0, p & 1);
    case 0xA0: case 0xA1: return pic_in(1, p & 1);
    case 0x40: case 0x41: case 0x42: case 0x43: return pit_in(p & 3);
    case 0x60: return kbc_in60();
    case 0x61: s_port61 ^= 0x10; return (u8)(s_port61 | (pit_output(&s_pit[2]) ? 0x20 : 0));
    case 0x64: return s_kbc_status;
    case 0x71: return cmos_read(s_cmos_idx);
    case 0x92: return (u8)(a20_enabled() ? 2 : 0);
    }
    if (p >= 0x3B0 && p <= 0x3DF) return vga_port_in(p);
    return 0xFF;
}

static void port_out8(u16 p, u8 v)
{
    switch (p) {
    case 0x20: case 0x21: pic_out(0, p & 1, v); return;
    case 0xA0: case 0xA1: pic_out(1, p & 1, v); return;
    case 0x40: case 0x41: case 0x42: case 0x43: pit_out(p & 3, v); return;
    case 0x60: kbc_out60(v); return;
    case 0x61: s_port61 = (u8)((s_port61 & 0x10) | (v & 0x0F)); pit_set_gate(&s_pit[2], v & 1); return;
    case 0x64: kbc_out64(v); return;
    case 0x70: s_cmos_idx = (u8)(v & 0x7F); return;
    case 0x71: s_cmos[s_cmos_idx] = v; return;
    case 0x92: a20_set((v & 2) != 0); if (v & 1) pc_reset(); return;
    case 0x80: case 0xED: return;
    }
    if (p >= 0x3B0 && p <= 0x3DF) vga_port_out(p, v);
}

u32 io_in(u16 port, int size)
{
    u32 v = port_in8(port);
    if (size >= 2) v |= (u32)port_in8((u16)(port + 1)) << 8;
    if (size == 4) v |= ((u32)port_in8((u16)(port + 2)) << 16) | ((u32)port_in8((u16)(port + 3)) << 24);
    return v;
}

void io_out(u16 port, u32 v, int size)
{
    port_out8(port, (u8)v);
    if (size >= 2) port_out8((u16)(port + 1), (u8)(v >> 8));
    if (size == 4) { port_out8((u16)(port + 2), (u8)(v >> 16)); port_out8((u16)(port + 3), (u8)(v >> 24)); }
}

/* ------------------------------------------------------------------ */

void pc_init(void)
{
    int i;
    g_ram = (u8 *)host_alloc(RAM_SIZE);
    for (i = 0; i < 3; i++) { s_pit[i].reload = 65536; s_pit[i].rw = 3; s_pit[i].mode = 3; s_pit[i].lsb_next = 1; s_pit[i].wlsb_next = 1; s_pit[i].gate = i != 2; }
    s_next_irq0 = ticks_to_ns(65536);
    s_pic[0].base = 0x08; s_pic[1].base = 0x70;
    s_pic[0].imr = 0xB8; s_pic[1].imr = 0x8F;
    cmos_init();
    cpu_init();
    vga_init();
    bios_init();
    xms_init();
    dos_init();
}

void pc_run_slice(int insns)
{
    int n = cpu_run(insns);
    g_vtime += (u64)n * NS_PER_INSN;
    if (cpu.halted && g_running) {
        /* idle: skip ahead to the next timer tick */
        if (g_vtime < s_next_irq0) g_vtime = s_next_irq0;
    }
    while (g_vtime >= s_next_irq0) {
        pic_raise(0);
        s_next_irq0 += ticks_to_ns(s_pit[0].reload);
        if (s_next_irq0 < g_vtime) s_next_irq0 = g_vtime + ticks_to_ns(s_pit[0].reload);
    }
    kbc_fill();
}

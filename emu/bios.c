/* BIOS in native code. Every vector points at a small stub in segment F000
 * whose first instruction is the trap FE 38 nn, which calls hle[nn]. */
#include "pc.h"

#define BIOS_SEG 0xF000

static void (*s_hle[256])(void);
static int  s_nhle;
static u16  s_stub_next = 0x1000;

int hle_register(void (*fn)(void))
{
    s_hle[s_nhle] = fn;
    return s_nhle++;
}

void hle_call(int n)
{
    if (n == HLE_BRIDGE) host_bridge();
    else if (s_hle[n]) s_hle[n]();
    else emu_log("hle: unknown call %d\n", n);
}

u16 stub_emit(const u8 *code, int n)
{
    u16 at = s_stub_next;
    int i;
    for (i = 0; i < n; i++) g_ram[BIOS_SEG * 16 + at + i] = code[i];
    s_stub_next = (u16)(s_stub_next + n);
    return at;
}

/* FE 38 id, then CF (iret) */
static u16 stub_iret(void (*fn)(void))
{
    u8 c[4];
    c[0] = 0xFE; c[1] = 0x38; c[2] = (u8)hle_register(fn); c[3] = 0xCF;
    return stub_emit(c, 4);
}

void set_ivt(int vec, u16 seg, u16 off)
{
    mem_ww(vec * 4, off);
    mem_ww(vec * 4 + 2, seg);
}

/* the IRET frame of the interrupt being serviced: IP, CS, FLAGS at SS:SP */
static u32 frame_flags_addr(void) { return cpu.sr[S_SS].base + ((SP + 4) & 0xFFFF); }
void iret_cf(int cf)
{
    u32 a = frame_flags_addr();
    u16 f = mem_rw(a);
    mem_ww(a, (u16)(cf ? f | F_CF : f & ~F_CF));
}
void iret_zf(int zf)
{
    u32 a = frame_flags_addr();
    u16 f = mem_rw(a);
    mem_ww(a, (u16)(zf ? f | F_ZF : f & ~F_ZF));
}

static void eoi_master(void) { io_out(0x20, 0x20, 1); }
static void eoi_both(void) { io_out(0xA0, 0x20, 1); io_out(0x20, 0x20, 1); }

/* ------------------------------------------------------------------ */
/* hardware interrupts                                                 */

static void h_irq0(void)
{
    u32 t = mem_rd(0x46C) + 1;
    if (t >= 0x1800B0) { t = 0; mem_wb(0x470, 1); }
    mem_wd(0x46C, t);
    eoi_master();
}

/* set-1 scancode to ASCII, unshifted / shifted */
static const char s_kb_lo[0x3A] =
    "\0\x1b" "1234567890-=\b\tqwertyuiop[]\r\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
static const char s_kb_hi[0x3A] =
    "\0\x1b" "!@#$%^&*()_+\b\tQWERTYUIOP{}\r\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
static int s_e0;

static void kbbuf_put(u16 v)
{
    u16 head = mem_rw(0x41A), tail = mem_rw(0x41C), next = (u16)(tail + 2);
    if (next >= mem_rw(0x482)) next = mem_rw(0x480);
    if (next == head) return;
    mem_ww(0x400 + tail, v);
    mem_ww(0x41C, next);
}

static void h_irq1(void)
{
    u8 sc = (u8)io_in(0x60, 1);
    u8 shift = mem_rb(0x417);
    int brk = sc & 0x80, code = sc & 0x7F;
    if (sc == 0xE0) { s_e0 = 1; eoi_master(); return; }
    if (code == 0x2A || code == 0x36) shift = (u8)(brk ? shift & ~(code == 0x2A ? 2 : 1) : shift | (code == 0x2A ? 2 : 1));
    else if (code == 0x1D) shift = (u8)(brk ? shift & ~4 : shift | 4);
    else if (code == 0x38) shift = (u8)(brk ? shift & ~8 : shift | 8);
    else if (!brk) {
        u8 ch = 0;
        if (!s_e0 && code < 0x3A) ch = (u8)((shift & 3) ? s_kb_hi[code] : s_kb_lo[code]);
        if (shift & 4 && ch >= 'a' && ch <= 'z') ch = (u8)(ch - 'a' + 1);
        kbbuf_put((u16)((code << 8) | ch));
    }
    mem_wb(0x417, shift);
    s_e0 = 0;
    eoi_master();
}

static void h_irq_master(void) { eoi_master(); }
static void h_irq_slave(void) { eoi_both(); }

/* PS/2 mouse BIOS (INT 15h C2xx) and its IRQ12 handler */
static u16 s_sysconf;                /* F000 offset of the INT 15h C0 table */
static u16 s_mouse_handler_ptr;     /* F000 offset of the far pointer */
static u8  s_mpkt[3];
static int s_mpkt_n, s_mouse_on;

static void h_irq12(void)
{
    u8 b;
    DX = 0;
    if ((io_in(0x64, 1) & 0x21) != 0x21) { eoi_both(); return; }   /* no mouse byte waiting */
    b = (u8)io_in(0x60, 1);
    if (s_mpkt_n == 0 && !(b & 8)) { eoi_both(); return; }     /* resync */
    s_mpkt[s_mpkt_n++] = b;
    if (s_mpkt_n == 3) {
        static int n;
        if (n++ < 4) emu_log("bios: irq12 packet %02X %02X %02X on=%d handler=%04X:%04X\n", s_mpkt[0], s_mpkt[1], b,
                             s_mouse_on, mem_rw(BIOS_SEG * 16 + s_mouse_handler_ptr + 2), mem_rw(BIOS_SEG * 16 + s_mouse_handler_ptr));
        s_mpkt_n = 0;
        if (s_mouse_on && mem_rd(BIOS_SEG * 16 + s_mouse_handler_ptr)) {
            AX = s_mpkt[0]; BX = s_mpkt[1]; CX = s_mpkt[2]; DX = 1;
        }
    }
    eoi_both();
}

static void mouse_stream(int on)
{
    /* talk to the emulated 8042 like a BIOS would, then drop the ACKs */
    u8 cb;
    io_out(0x64, 0x20, 1);
    cb = (u8)io_in(0x60, 1);
    io_out(0x64, 0x60, 1);
    io_out(0x60, cb & ~0x02, 1);        /* no IRQ12 for the ACK */
    io_out(0x64, 0xA8, 1);
    io_out(0x64, 0xD4, 1);
    io_out(0x60, on ? 0xF4 : 0xF5, 1);
    while (io_in(0x64, 1) & 1) io_in(0x60, 1);
    s_mpkt_n = 0;
    if (on) {                           /* then mouse IRQ12 on */
        io_out(0x64, 0x60, 1);
        io_out(0x60, cb | 0x02, 1);
    }
}

static void int15_mouse(void)
{
    if (AL == 0x00 || AL == 0x07) emu_log("bios: mouse C2%02X BH=%02X ES:BX=%04X:%04X pm=%d\n", AL, BH,
                                          cpu.sr[S_ES].sel, BX, (cpu.cr0 & 1));
    AH = 0;
    switch (AL) {
    case 0x00: s_mouse_on = BH != 0; mouse_stream(s_mouse_on); break;
    case 0x01: BH = 0x00; BL = 0xAA; s_mpkt_n = 0; break;
    case 0x02: case 0x03: break;
    case 0x04: BH = 0x00; break;
    case 0x05: s_mpkt_n = 0; break;
    case 0x06: BL = 0x20; CL = 2; DL = 100; break;
    case 0x07:
        mem_ww(BIOS_SEG * 16 + s_mouse_handler_ptr, BX);
        mem_ww(BIOS_SEG * 16 + s_mouse_handler_ptr + 2, cpu.sr[S_ES].sel);
        break;
    default: AH = 1; iret_cf(1); return;
    }
    iret_cf(0);
}

/* ------------------------------------------------------------------ */
/* software interrupts                                                 */

static void h_int10(void)
{
    switch (AH) {
    case 0x00: vga_set_mode(AL & 0x7F, !(AL & 0x80)); break;
    case 0x01: mem_ww(0x460, CX); break;
    case 0x02: mem_ww(0x450 + mem_rb(0x462) * 2, DX); break;
    case 0x03: DX = mem_rw(0x450 + mem_rb(0x462) * 2); CX = mem_rw(0x460); break;
    case 0x05: mem_wb(0x462, AL); break;
    case 0x0E: {
        char s[2];
        s[0] = (char)AL; s[1] = 0;
        host_log(s);
        break;
    }
    case 0x0F: AL = mem_rb(0x449); AH = 80; BH = mem_rb(0x462); break;
    case 0x10:
        if (AL == 0x00) { io_in(0x3DA, 1); io_out(0x3C0, BL, 1); io_out(0x3C0, BH, 1); io_out(0x3C0, 0x20, 1); }
        else if (AL == 0x01) { io_in(0x3DA, 1); io_out(0x3C0, 0x11, 1); io_out(0x3C0, BH, 1); io_out(0x3C0, 0x20, 1); }
        else if (AL == 0x02) {
            int i;
            for (i = 0; i < 17; i++) {
                io_in(0x3DA, 1);
                io_out(0x3C0, i < 16 ? i : 0x11, 1);
                io_out(0x3C0, vm_rb(S_ES, (u32)(DX + i)), 1);
            }
            io_out(0x3C0, 0x20, 1);
        }
        else if (AL == 0x03) {
            u8 m;
            io_in(0x3DA, 1); io_out(0x3C0, 0x10, 1); m = (u8)io_in(0x3C1, 1);
            m = (u8)((m & ~8) | (BL ? 8 : 0));
            io_out(0x3C0, m, 1); io_out(0x3C0, 0x20, 1);
        }
        else if (AL == 0x07) { io_in(0x3DA, 1); io_out(0x3C0, BL & 0x1F, 1); BH = (u8)io_in(0x3C1, 1); io_out(0x3C0, 0x20, 1); }
        else if (AL == 0x08) { io_in(0x3DA, 1); io_out(0x3C0, 0x11, 1); BH = (u8)io_in(0x3C1, 1); io_out(0x3C0, 0x20, 1); }
        else if (AL == 0x09) {
            int i;
            for (i = 0; i < 17; i++) {
                io_in(0x3DA, 1); io_out(0x3C0, i < 16 ? i : 0x11, 1);
                vm_wb(S_ES, (u32)(DX + i), (u8)io_in(0x3C1, 1));
            }
            io_out(0x3C0, 0x20, 1);
        }
        else if (AL == 0x15) { io_out(0x3C7, BL, 1); DH = (u8)io_in(0x3C9, 1); CH = (u8)io_in(0x3C9, 1); CL = (u8)io_in(0x3C9, 1); }
        else if (AL == 0x17) {
            int i;
            io_out(0x3C7, BL, 1);
            for (i = 0; i < CX * 3; i++) vm_wb(S_ES, (u32)(DX + i), (u8)io_in(0x3C9, 1));
        }
        else if (AL == 0x10) { io_out(0x3C8, BX, 1); io_out(0x3C9, DH, 1); io_out(0x3C9, CH, 1); io_out(0x3C9, CL, 1); }
        else if (AL == 0x12) {
            int i;
            io_out(0x3C8, BX, 1);
            for (i = 0; i < CX * 3; i++) io_out(0x3C9, vm_rb(S_ES, (u32)(DX + i)), 1);
        }
        break;
    case 0x11:
        if (AL == 0x30) {
            cpu_load_seg_real(S_ES, 0xC000);
            BP = 0; CX = 16; DL = (u8)mem_rb(0x484);
        }
        break;
    case 0x12:
        if (BL == 0x10) { BH = 0; BL = 3; CH = 0; CL = 9; }
        break;
    case 0x1A:
        if (AL == 0) { AL = 0x1A; BX = 0x0008; }
        break;
    default:
        break;
    }
}

static void h_int11(void) { AX = mem_rw(0x410); }
static void h_int12(void) { AX = mem_rw(0x413); }
static void h_int13(void)
{
    if (AH == 0x15) { AH = 0; iret_cf(0); return; }
    AH = 0x01;
    iret_cf(1);
}
static void h_int14(void) { AX = 0; }
static void h_int17(void) { AH = 0x30; }

static void h_int15(void)
{
    switch (AH) {
    case 0x4F: iret_cf(1); return;
    case 0x85: case 0x90: case 0x91: AH = 0; iret_cf(0); return;
    case 0x86: AH = 0; iret_cf(0); return;
    case 0x88: AX = 0; iret_cf(0); return;
    case 0x87: { /* block move: ES:SI -> GDT */
        u32 g = cpu.sr[S_ES].base + SI;
        u32 src = mem_rd(g + 0x12) & 0xFFFFFF, dst = mem_rd(g + 0x1A) & 0xFFFFFF;
        u32 n = (u32)CX * 2, i;
        src |= (u32)mem_rb(g + 0x17) << 24;
        dst |= (u32)mem_rb(g + 0x1F) << 24;
        {
            u32 save = g_a20_mask;
            g_a20_mask = 0xFFFFFFFF;
            for (i = 0; i < n; i++) mem_wb(dst + i, mem_rb(src + i));
            g_a20_mask = save;
        }
        AH = 0;
        iret_cf(0);
        return;
    }
    case 0x24:
        switch (AL) {
        case 0: a20_set(0); AH = 0; break;
        case 1: a20_set(1); AH = 0; break;
        case 2: AL = (u8)a20_enabled(); AH = 0; break;
        case 3: BX = 3; AH = 0; break;
        }
        iret_cf(0);
        return;
    case 0xC0:                          /* system configuration table */
        cpu_load_seg_real(S_ES, BIOS_SEG);
        BX = s_sysconf;
        AH = 0;
        iret_cf(0);
        return;
    case 0xC2: int15_mouse(); return;
    }
    AH = 0x86;
    iret_cf(1);
}

static void h_int16(void)
{
    u16 head = mem_rw(0x41A), tail = mem_rw(0x41C);
    switch (AH) {
    case 0x00: case 0x10:
        if (head == tail) {             /* wait for a key: re-run after an interrupt */
            cpu.eip -= 3;
            cpu.eflags |= F_IF;
            cpu.halted = 1;
            return;
        }
        AX = mem_rw(0x400 + head);
        head = (u16)(head + 2);
        if (head >= mem_rw(0x482)) head = mem_rw(0x480);
        mem_ww(0x41A, head);
        break;
    case 0x01: case 0x11:
        if (head == tail) { iret_zf(1); break; }
        AX = mem_rw(0x400 + head);
        iret_zf(0);
        break;
    case 0x02: AL = mem_rb(0x417); break;
    case 0x12: AX = mem_rb(0x417); break;
    case 0x05: kbbuf_put(CX); AL = 0; break;
    }
}

static u8 bcd8(int v) { return (u8)(((v / 10) << 4) | (v % 10)); }

static void h_int1a(void)
{
    int y, mo, d, h, mi, s;
    switch (AH) {
    case 0x00: CX = mem_rw(0x46E); DX = mem_rw(0x46C); AL = mem_rb(0x470); mem_wb(0x470, 0); break;
    case 0x01: mem_ww(0x46E, CX); mem_ww(0x46C, DX); break;
    case 0x02: host_time(&y, &mo, &d, &h, &mi, &s); CH = bcd8(h); CL = bcd8(mi); DH = bcd8(s); DL = 0; break;
    case 0x04: host_time(&y, &mo, &d, &h, &mi, &s); CH = bcd8(y / 100); CL = bcd8(y % 100); DH = bcd8(mo); DL = bcd8(d); break;
    default: iret_cf(1); return;
    }
    iret_cf(0);
}

static void h_int19(void)
{
    emu_log("bios: INT 19h (reboot)\n");
    g_running = 0;
    cpu.halted = 1;
}

static void h_unhandled(void) { }

/* ------------------------------------------------------------------ */

void bios_init(void)
{
    u16 def, irqm, irqs, off;
    int i;

    /* default handlers */
    def = stub_iret(h_unhandled);
    irqm = stub_iret(h_irq_master);
    irqs = stub_iret(h_irq_slave);
    for (i = 0; i < 256; i++) set_ivt(i, BIOS_SEG, def);
    for (i = 0x08; i <= 0x0F; i++) set_ivt(i, BIOS_SEG, irqm);
    for (i = 0x70; i <= 0x77; i++) set_ivt(i, BIOS_SEG, irqs);

    {   /* IRQ0: tick, EOI, INT 1Ch */
        u8 c[6];
        c[0] = 0xFE; c[1] = 0x38; c[2] = (u8)hle_register(h_irq0);
        c[3] = 0xCD; c[4] = 0x1C; c[5] = 0xCF;
        set_ivt(0x08, BIOS_SEG, stub_emit(c, 6));
    }
    set_ivt(0x09, BIOS_SEG, stub_iret(h_irq1));

    {   /* IRQ12: collect a packet, then far-call the INT 15h C207 handler */
        static u8 c[] = {
            0x60,                   /* pusha */
            0x1E, 0x06,             /* push ds, push es */
            0xFE, 0x38, 0x00,       /* HLE: DX=1 if a packet is ready */
            0x85, 0xD2,             /* test dx,dx */
            0x74, 0x0D,             /* jz done */
            0x50, 0x53, 0x51,       /* push status, x, y */
            0x6A, 0x00,             /* push 0 */
            0x2E, 0xFF, 0x1E, 0x00, 0x00, /* call far cs:[ptr] */
            0x83, 0xC4, 0x08,       /* add sp,8 */
            0x07, 0x1F, 0x61,       /* done: pop es, pop ds, popa */
            0xCF                    /* iret */
        };
        u8 zero[4] = { 0, 0, 0, 0 };
        s_mouse_handler_ptr = stub_emit(zero, 4);
        c[5] = (u8)hle_register(h_irq12);
        c[18] = (u8)s_mouse_handler_ptr;
        c[19] = (u8)(s_mouse_handler_ptr >> 8);
        set_ivt(0x74, BIOS_SEG, stub_emit(c, sizeof(c)));
    }

    set_ivt(0x10, BIOS_SEG, stub_iret(h_int10));
    set_ivt(0x11, BIOS_SEG, stub_iret(h_int11));
    set_ivt(0x12, BIOS_SEG, stub_iret(h_int12));
    set_ivt(0x13, BIOS_SEG, stub_iret(h_int13));
    set_ivt(0x14, BIOS_SEG, stub_iret(h_int14));
    set_ivt(0x15, BIOS_SEG, stub_iret(h_int15));
    set_ivt(0x16, BIOS_SEG, stub_iret(h_int16));
    set_ivt(0x17, BIOS_SEG, stub_iret(h_int17));
    set_ivt(0x19, BIOS_SEG, stub_iret(h_int19));
    set_ivt(0x1A, BIOS_SEG, stub_iret(h_int1a));

    /* BIOS data area */
    mem_ww(0x410, 0x0026);              /* 80x25 colour, PS/2 mouse, FPU, no floppy */
    {   /* AT (model FC), second 8259, RTC, INT 9 calls INT 15h 4F */
        static const u8 conf[10] = { 8, 0, 0xFC, 0x01, 0x00, 0x70, 0, 0, 0, 0 };
        s_sysconf = stub_emit(conf, sizeof(conf));
    }
    mem_ww(0x413, 640);
    mem_wb(0x417, 0);
    mem_ww(0x41A, 0x1E); mem_ww(0x41C, 0x1E);
    mem_ww(0x480, 0x1E); mem_ww(0x482, 0x3E);
    mem_wb(0x475, 0);                   /* no hard disks */
    mem_wb(0x496, 0x10);                /* 101-key keyboard */
    /* ROM identification */
    g_ram[0xFFFFE] = 0xFC;              /* AT */
    for (i = 0; i < 8; i++) g_ram[0xFFFF5 + i] = (u8)"01/01/92"[i];
    /* reset vector: jmp far F000:E05B -> HLT */
    g_ram[0xFFFF0] = 0xF4;
    /* VGA ROM font pointer target (INT 10h 1130h): blank */
    off = 0;
    (void)off;
}

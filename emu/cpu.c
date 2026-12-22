/* 386 interpreter. See cpu.h. */
#include "cpu.h"

CPU cpu;

static emu_jmp_buf s_jb;
static u32  s_eip0, s_esp0;          /* state at instruction start, for faults */
static int  s_fault_depth;
static int  s_fvec;
static u32  s_ferr;

/* decode state for the current instruction */
static int  opsz, adsz, segov, repp;
static int  m_mod, m_reg, m_rm, m_seg;
static u32  m_off;

static u8   s_parity[256];

/* recent instructions, dumped on a triple fault */
#define TRACE_N 3000
typedef struct TREC { u16 cs; u32 eip; u8 b[6]; u32 eax, ebx, ecx, edx, esp, esi, edi, ebp; u16 ss, ds, es; u32 ssb; } TREC;
static TREC s_trace[TRACE_N];
static int  s_trace_i;

void cpu_dump_trace(void)
{
#ifdef EMU_TRACE
    int i, k;
    emu_log("cpu: last %d instructions:\n", TRACE_N);
    for (i = 0; i < TRACE_N; i++) {
        TREC *t = &s_trace[(s_trace_i + i) % TRACE_N];
        char hex[20];
        for (k = 0; k < 6; k++) {
            static const char h[] = "0123456789ABCDEF";
            hex[k * 3] = h[t->b[k] >> 4]; hex[k * 3 + 1] = h[t->b[k] & 15]; hex[k * 3 + 2] = ' ';
        }
        hex[18] = 0;
        emu_log("  %04X:%08X  %s a=%08X b=%08X c=%08X d=%08X si=%04X di=%04X bp=%04X ss:sp=%04X:%04X(%X) ds=%04X es=%04X\n",
                t->cs, t->eip, hex, t->eax, t->ebx, t->ecx, t->edx, t->esi & 0xFFFF, t->edi & 0xFFFF,
                t->ebp & 0xFFFF, t->ss, t->esp & 0xFFFF, t->ssb, t->ds, t->es);
    }
    emu_log("  cr0=%08X gdt=%08X/%04X idt=%08X/%04X ldt=%04X tr=%04X cpl=%d eflags=%08X\n",
            cpu.cr0, cpu.gdt_base, cpu.gdt_limit, cpu.idt_base, cpu.idt_limit, cpu.ldtr.sel, cpu.tr.sel,
            cpu.cpl, cpu.eflags);
#endif
}

/* ------------------------------------------------------------------ */
/* faults                                                              */

static void fault(int vec, u32 err)
{
    s_fvec = vec;
    s_ferr = err;
    emu_longjmp(s_jb, 1);
}
#define GP(e) fault(13, (e))
#define UD()  fault(6, 0)

/* ------------------------------------------------------------------ */
/* segmented memory                                                    */

static void segchk(int s, u32 off, u32 len, int write)
{
    SEGREG *g = &cpu.sr[s];
    int vec = (s == S_SS) ? 12 : 13;
    if (!g->valid) fault(vec, 0);
    if (PMODE) {
        if (write) { if ((g->access & 0x0A) != 0x02) GP(0); }
        else if ((g->access & 0x0A) == 0x08) GP(0);
    }
    if ((g->access & 0x1C) == 0x14) {           /* expand-down data */
        u32 top = g->big ? 0xFFFFFFFF : 0xFFFF;
        if (off <= g->limit || off > top || len > top - off) fault(vec, 0);
    } else if (off > g->limit || len > g->limit - off)
        fault(vec, 0);
}

static u8  rm8 (int s, u32 o) { segchk(s, o, 0, 0); return mem_rb(cpu.sr[s].base + o); }
static u16 rm16(int s, u32 o) { segchk(s, o, 1, 0); return mem_rw(cpu.sr[s].base + o); }
static u32 rm32(int s, u32 o) { segchk(s, o, 3, 0); return mem_rd(cpu.sr[s].base + o); }
static void wm8 (int s, u32 o, u8 v)  { segchk(s, o, 0, 1); mem_wb(cpu.sr[s].base + o, v); }
static void wm16(int s, u32 o, u16 v) { segchk(s, o, 1, 1); mem_ww(cpu.sr[s].base + o, v); }
static void wm32(int s, u32 o, u32 v) { segchk(s, o, 3, 1); mem_wd(cpu.sr[s].base + o, v); }

static u32 rmem(int sz, int s, u32 o)
{
    return sz == 1 ? rm8(s, o) : sz == 2 ? rm16(s, o) : rm32(s, o);
}
static void wmem(int sz, int s, u32 o, u32 v)
{
    if (sz == 1) wm8(s, o, (u8)v); else if (sz == 2) wm16(s, o, (u16)v); else wm32(s, o, v);
}

/* HLE access: no checks, segment base only */
u8   vm_rb(int s, u32 o) { return mem_rb(cpu.sr[s].base + o); }
u16  vm_rw(int s, u32 o) { return mem_rw(cpu.sr[s].base + o); }
u32  vm_rd(int s, u32 o) { return mem_rd(cpu.sr[s].base + o); }
void vm_wb(int s, u32 o, u8 v)  { mem_wb(cpu.sr[s].base + o, v); }
void vm_ww(int s, u32 o, u16 v) { mem_ww(cpu.sr[s].base + o, v); }
void vm_wd(int s, u32 o, u32 v) { mem_wd(cpu.sr[s].base + o, v); }

/* ------------------------------------------------------------------ */
/* instruction fetch                                                   */

static u32 ipmask(void) { return cpu.sr[S_CS].big ? 0xFFFFFFFF : 0xFFFF; }

static u8 fetch8(void)
{
    u32 ip = cpu.eip;
    if (ip > cpu.sr[S_CS].limit) GP(0);
    cpu.eip = (ip + 1) & ipmask();
    return mem_rb(cpu.sr[S_CS].base + ip);
}
static u16 fetch16(void) { u16 lo = fetch8(); return (u16)(lo | (fetch8() << 8)); }
static u32 fetch32(void) { u32 lo = fetch16(); return lo | ((u32)fetch16() << 16); }
static u32 fetchv(int sz) { return sz == 1 ? fetch8() : sz == 2 ? fetch16() : fetch32(); }

/* ------------------------------------------------------------------ */
/* registers                                                           */

static u32 rget(int sz, int r)
{
    if (sz == 4) return cpu.reg[r];
    if (sz == 2) return cpu.reg[r] & 0xFFFF;
    return r < 4 ? cpu.reg[r] & 0xFF : (cpu.reg[r - 4] >> 8) & 0xFF;
}
static void rset(int sz, int r, u32 v)
{
    if (sz == 4) cpu.reg[r] = v;
    else if (sz == 2) cpu.reg[r] = (cpu.reg[r] & 0xFFFF0000) | (v & 0xFFFF);
    else if (r < 4) cpu.reg[r] = (cpu.reg[r] & ~0xFFu) | (v & 0xFF);
    else cpu.reg[r - 4] = (cpu.reg[r - 4] & ~0xFF00u) | ((v & 0xFF) << 8);
}

static u32 szmask(int sz) { return sz == 1 ? 0xFF : sz == 2 ? 0xFFFF : 0xFFFFFFFF; }
static u32 szsign(int sz) { return sz == 1 ? 0x80 : sz == 2 ? 0x8000 : 0x80000000; }
static u32 sext(int sz, u32 v) { return sz == 1 ? (u32)(s32)(s8)v : sz == 2 ? (u32)(s32)(s16)v : v; }

/* ------------------------------------------------------------------ */
/* ModRM                                                               */

static void modrm(void)
{
    u8 m = fetch8();
    int seg = S_DS;
    m_mod = m >> 6;
    m_reg = (m >> 3) & 7;
    m_rm = m & 7;
    if (m_mod == 3) return;
    if (adsz == 2) {
        u32 o = 0;
        switch (m_rm) {
        case 0: o = BX + SI; break;
        case 1: o = BX + DI; break;
        case 2: o = BP + SI; seg = S_SS; break;
        case 3: o = BP + DI; seg = S_SS; break;
        case 4: o = SI; break;
        case 5: o = DI; break;
        case 6: if (m_mod == 0) o = fetch16(); else { o = BP; seg = S_SS; } break;
        case 7: o = BX; break;
        }
        if (m_mod == 1) o += (u32)(s32)(s8)fetch8();
        else if (m_mod == 2) o += fetch16();
        m_off = o & 0xFFFF;
    } else {
        u32 o = 0;
        int base = m_rm;
        if (m_rm == 4) {
            u8 sib = fetch8();
            int idx = (sib >> 3) & 7;
            base = sib & 7;
            if (idx != 4) o = cpu.reg[idx] << (sib >> 6);
            if (base == 5 && m_mod == 0) o += fetch32();
            else {
                o += cpu.reg[base];
                if (base == R_ESP || base == R_EBP) seg = S_SS;
            }
        } else if (m_rm == 5 && m_mod == 0) {
            o = fetch32();
        } else {
            o = cpu.reg[m_rm];
            if (m_rm == R_EBP) seg = S_SS;
        }
        if (m_mod == 1) o += (u32)(s32)(s8)fetch8();
        else if (m_mod == 2) o += fetch32();
        m_off = o;
    }
    m_seg = segov >= 0 ? segov : seg;
}

static u32 getrm(int sz)
{
    return m_mod == 3 ? rget(sz, m_rm) : rmem(sz, m_seg, m_off);
}
static void setrm(int sz, u32 v)
{
    if (m_mod == 3) rset(sz, m_rm, v); else wmem(sz, m_seg, m_off, v);
}

/* ------------------------------------------------------------------ */
/* flags                                                               */

#define ARITH (F_CF | F_PF | F_AF | F_ZF | F_SF | F_OF)

static void szp(u32 r, int sz)
{
    r &= szmask(sz);
    if (!r) cpu.eflags |= F_ZF;
    if (r & szsign(sz)) cpu.eflags |= F_SF;
    if (s_parity[r & 0xFF]) cpu.eflags |= F_PF;
}

static u32 alu(int op, u32 a, u32 b, int sz)
{
    u32 m = szmask(sz), sb = szsign(sz), r = 0, c;
    a &= m; b &= m;
    c = cpu.eflags & F_CF;
    cpu.eflags &= ~ARITH;
    switch (op) {
    case 0: /* add */
        r = (a + b) & m;
        if (r < a) cpu.eflags |= F_CF;
        if ((a ^ r) & (b ^ r) & sb) cpu.eflags |= F_OF;
        if ((a ^ b ^ r) & 0x10) cpu.eflags |= F_AF;
        break;
    case 2: /* adc */
        r = (a + b + c) & m;
        if (c ? r <= a : r < a) cpu.eflags |= F_CF;
        if ((a ^ r) & (b ^ r) & sb) cpu.eflags |= F_OF;
        if ((a ^ b ^ r) & 0x10) cpu.eflags |= F_AF;
        break;
    case 5: case 7: /* sub, cmp */
        r = (a - b) & m;
        if (a < b) cpu.eflags |= F_CF;
        if ((a ^ b) & (a ^ r) & sb) cpu.eflags |= F_OF;
        if ((a ^ b ^ r) & 0x10) cpu.eflags |= F_AF;
        break;
    case 3: /* sbb */
        r = (a - b - c) & m;
        if (c ? a <= b : a < b) cpu.eflags |= F_CF;
        if ((a ^ b) & (a ^ r) & sb) cpu.eflags |= F_OF;
        if ((a ^ b ^ r) & 0x10) cpu.eflags |= F_AF;
        break;
    case 1: r = a | b; break;
    case 4: r = a & b; break;
    case 6: r = a ^ b; break;
    }
    szp(r, sz);
    return r;
}

static u32 incdec(u32 a, int dec, int sz)
{
    u32 cf = cpu.eflags & F_CF;
    u32 r = alu(dec ? 5 : 0, a, 1, sz);
    cpu.eflags = (cpu.eflags & ~F_CF) | cf;
    return r;
}

static u32 shift(int op, u32 v, int cnt, int sz)
{
    int bits = sz * 8;
    u32 m = szmask(sz), sb = szsign(sz), r = v & m;
    u32 cf;
    int i, c;
    cnt &= 0x1F;
    if (!cnt) return r;
    switch (op) {
    case 0: /* rol */
        c = cnt % bits;
        if (c) r = ((r << c) | (r >> (bits - c))) & m;
        cpu.eflags &= ~(F_CF | F_OF);
        if (r & 1) cpu.eflags |= F_CF;
        if (((r & sb) != 0) ^ ((r & 1) != 0)) cpu.eflags |= F_OF;
        return r;
    case 1: /* ror */
        c = cnt % bits;
        if (c) r = ((r >> c) | (r << (bits - c))) & m;
        cpu.eflags &= ~(F_CF | F_OF);
        if (r & sb) cpu.eflags |= F_CF;
        if (((r & sb) != 0) ^ ((r & (sb >> 1)) != 0)) cpu.eflags |= F_OF;
        return r;
    case 2: /* rcl */
        c = cnt % (bits + 1);
        cf = cpu.eflags & F_CF;
        for (i = 0; i < c; i++) {
            u32 n = (r & sb) != 0;
            r = ((r << 1) | cf) & m;
            cf = n;
        }
        cpu.eflags &= ~(F_CF | F_OF);
        if (cf) cpu.eflags |= F_CF;
        if (((r & sb) != 0) ^ (cf != 0)) cpu.eflags |= F_OF;
        return r;
    case 3: /* rcr */
        c = cnt % (bits + 1);
        cf = cpu.eflags & F_CF;
        cpu.eflags &= ~F_OF;
        if (((r & sb) != 0) ^ (cf != 0)) cpu.eflags |= F_OF;
        for (i = 0; i < c; i++) {
            u32 n = r & 1;
            r = (r >> 1) | (cf ? sb : 0);
            cf = n;
        }
        cpu.eflags &= ~F_CF;
        if (cf) cpu.eflags |= F_CF;
        return r;
    case 4: case 6: /* shl */
        cf = cnt <= bits ? (u32)(((u64)r >> (bits - cnt)) & 1) : 0;
        r = (u32)(((u64)r << cnt) & m);
        cpu.eflags &= ~ARITH;
        if (cf) cpu.eflags |= F_CF;
        if (((r & sb) != 0) ^ (cf != 0)) cpu.eflags |= F_OF;
        szp(r, sz);
        return r;
    case 5: /* shr */
        cf = cnt <= bits ? (u32)(((u64)r >> (cnt - 1)) & 1) : 0;
        cpu.eflags &= ~ARITH;
        if (r & sb) cpu.eflags |= F_OF;
        r = (u32)((u64)r >> cnt);
        if (cf) cpu.eflags |= F_CF;
        szp(r, sz);
        return r;
    case 7: { /* sar */
        s32 sv = (s32)sext(sz, r);
        int sc = cnt > 31 ? 31 : cnt;
        cf = (u32)(sv >> (sc - 1)) & 1;
        r = (u32)(sv >> sc) & m;
        cpu.eflags &= ~ARITH;
        if (cf) cpu.eflags |= F_CF;
        szp(r, sz);
        return r;
    }
    }
    return r;
}

static int cond(int c)
{
    u32 f = cpu.eflags;
    int r = 0;
    switch (c >> 1) {
    case 0: r = (f & F_OF) != 0; break;
    case 1: r = (f & F_CF) != 0; break;
    case 2: r = (f & F_ZF) != 0; break;
    case 3: r = (f & (F_CF | F_ZF)) != 0; break;
    case 4: r = (f & F_SF) != 0; break;
    case 5: r = (f & F_PF) != 0; break;
    case 6: r = ((f & F_SF) != 0) != ((f & F_OF) != 0); break;
    case 7: r = (f & F_ZF) || (((f & F_SF) != 0) != ((f & F_OF) != 0)); break;
    }
    return (c & 1) ? !r : r;
}

/* ------------------------------------------------------------------ */
/* stack                                                               */

static u32 spget(void) { return cpu.sr[S_SS].big ? cpu.reg[R_ESP] : SP; }
static void spset(u32 v) { if (cpu.sr[S_SS].big) cpu.reg[R_ESP] = v; else SP = (u16)v; }
static u32 spadd(u32 sp, s32 d) { return cpu.sr[S_SS].big ? sp + d : (u16)(sp + d); }

static void push(int sz, u32 v)
{
    u32 sp = spadd(spget(), -sz);
    wmem(sz, S_SS, sp, v);
    spset(sp);
}
static u32 pop(int sz)
{
    u32 sp = spget();
    u32 v = rmem(sz, S_SS, sp);
    spset(spadd(sp, sz));
    return v;
}
/* read the stack at a byte offset without popping */
static u32 peek(int sz, u32 at) { return rmem(sz, S_SS, spadd(spget(), at)); }

/* ------------------------------------------------------------------ */
/* descriptors                                                         */

static void read_desc(u16 sel, u8 *d)
{
    u32 base, limit, a;
    int i;
    if (sel & 4) {
        if (!cpu.ldtr.valid) GP(sel & 0xFFFC);
        base = cpu.ldtr.base; limit = cpu.ldtr.limit;
    } else { base = cpu.gdt_base; limit = cpu.gdt_limit; }
    if ((u32)(sel | 7) > limit) GP(sel & 0xFFFC);
    a = base + (sel & 0xFFF8);
    for (i = 0; i < 8; i++) d[i] = mem_rb(a + i);
}

static void set_accessed(u16 sel, u8 *d)
{
    u32 base = (sel & 4) ? cpu.ldtr.base : cpu.gdt_base;
    if (!(d[5] & 1) && (d[5] & 0x10)) {
        d[5] |= 1;
        mem_wb(base + (sel & 0xFFF8) + 5, d[5]);
    }
}

static void desc_seg(SEGREG *g, u16 sel, const u8 *d)
{
    u32 limit = d[0] | (d[1] << 8) | ((d[6] & 0x0F) << 16);
    if (d[6] & 0x80) limit = (limit << 12) | 0xFFF;
    g->sel = sel;
    g->base = d[2] | (d[3] << 8) | (d[4] << 16) | ((u32)d[7] << 24);
    g->limit = limit;
    g->access = d[5];
    g->big = (d[6] & 0x40) != 0;
    g->valid = 1;
}

#define D_DPL(d)   (((d)[5] >> 5) & 3)
#define D_P(d)     ((d)[5] & 0x80)
#define D_S(d)     ((d)[5] & 0x10)
#define D_CODE(d)  (((d)[5] & 0x18) == 0x18)
#define D_CONF(d)  (((d)[5] & 0x1C) == 0x1C)

void cpu_load_seg_real(int s, u16 sel)
{
    cpu.sr[s].sel = sel;
    cpu.sr[s].base = (u32)sel << 4;
    cpu.sr[s].valid = 1;
}

static void load_seg(int s, u16 sel)
{
    u8 d[8];
    int rpl = sel & 3;
    if (!PMODE) { cpu_load_seg_real(s, sel); return; }
    if (s == S_SS) {
        if (!(sel & 0xFFFC)) GP(0);
        read_desc(sel, d);
        if (rpl != cpu.cpl || D_DPL(d) != cpu.cpl || !D_S(d) || (d[5] & 0x0A) != 0x02) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(12, sel & 0xFFFC);
    } else {
        if (!(sel & 0xFFFC)) {
            cpu.sr[s].sel = sel;
            cpu.sr[s].valid = 0;
            return;
        }
        read_desc(sel, d);
        if (!D_S(d) || (d[5] & 0x0A) == 0x08) GP(sel & 0xFFFC);
        if (!D_CONF(d) && (D_DPL(d) < cpu.cpl || D_DPL(d) < rpl)) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(11, sel & 0xFFFC);
    }
    set_accessed(sel, d);
    desc_seg(&cpu.sr[s], sel, d);
}

static void load_cs(u16 sel, const u8 *d, int cpl)
{
    cpu.cpl = cpl;
    desc_seg(&cpu.sr[S_CS], (u16)((sel & 0xFFFC) | cpl), d);
}

/* after a return to an outer ring, data segments it may not use go null */
static void null_inner_segs(void)
{
    static const int ss[4] = { S_ES, S_DS, S_FS, S_GS };
    int i;
    for (i = 0; i < 4; i++) {
        SEGREG *g = &cpu.sr[ss[i]];
        int dpl = (g->access >> 5) & 3;
        int conf = (g->access & 0x1C) == 0x1C;
        if (g->valid && !conf && dpl < cpu.cpl) { g->valid = 0; g->sel = 0; }
    }
}

static void tss_stack(int ring, u16 *ss, u32 *esp)
{
    if ((cpu.tr.access & 0x0F) == 0x09 || (cpu.tr.access & 0x0F) == 0x0B) {
        *esp = mem_rd(cpu.tr.base + 4 + ring * 8);
        *ss = mem_rw(cpu.tr.base + 8 + ring * 8);
    } else {
        *esp = mem_rw(cpu.tr.base + 2 + ring * 4);
        *ss = mem_rw(cpu.tr.base + 4 + ring * 4);
    }
}

/* flags written by POPF / IRET */
static void write_flags(u32 v, int sz)
{
    u32 mask = F_CF | F_PF | F_AF | F_ZF | F_SF | F_TF | F_DF | F_OF | F_NT | 0x0002;
    if (!PMODE || cpu.cpl == 0) mask |= F_IOPL;
    if (!PMODE || cpu.cpl <= (int)((cpu.eflags >> 12) & 3)) mask |= F_IF;
    if (sz == 4) mask |= F_RF | 0x40000 | 0x200000;    /* RF, AC, ID: a 486 with CPUID */
    if (sz == 2) mask &= 0xFFFF;
    cpu.eflags = (cpu.eflags & ~mask) | (v & mask) | 2;
}

/* ------------------------------------------------------------------ */
/* control transfers                                                   */

static void far_transfer(u16 sel, u32 off, int call, int sz)
{
    u8 d[8], t[8];
    if (!PMODE) {
        if (call) { push(sz, cpu.sr[S_CS].sel); push(sz, cpu.eip); }
        cpu_load_seg_real(S_CS, sel);
        cpu.eip = sz == 2 ? off & 0xFFFF : off;
        return;
    }
    if (!(sel & 0xFFFC)) GP(0);
    read_desc(sel, d);
    if (D_S(d)) {
        if (!D_CODE(d)) GP(sel & 0xFFFC);
        if (D_CONF(d)) { if (D_DPL(d) > cpu.cpl) GP(sel & 0xFFFC); }
        else if ((sel & 3) > cpu.cpl || D_DPL(d) != cpu.cpl) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(11, sel & 0xFFFC);
        if (call) {
            u32 sp = spget();
            /* check both pushes fit before changing anything */
            segchk(S_SS, spadd(sp, -2 * sz), 2 * sz - 1, 1);
            push(sz, cpu.sr[S_CS].sel);
            push(sz, cpu.eip);
        }
        set_accessed(sel, d);
        load_cs(sel, d, cpu.cpl);
        cpu.eip = sz == 2 ? off & 0xFFFF : off;
        if (cpu.eip > cpu.sr[S_CS].limit) GP(0);
        return;
    }
    switch (d[5] & 0x0F) {
    case 0x04: case 0x0C: { /* call gate */
        int gsz = (d[5] & 0x08) ? 4 : 2;
        u16 tsel = (u16)(d[2] | (d[3] << 8));
        u32 toff = d[0] | (d[1] << 8);
        int nparm = d[4] & 0x1F, dpl;
        if (gsz == 4) toff |= ((u32)d[6] << 16) | ((u32)d[7] << 24);
        if (D_DPL(d) < cpu.cpl || D_DPL(d) < (sel & 3)) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(11, sel & 0xFFFC);
        if (!(tsel & 0xFFFC)) GP(0);
        read_desc(tsel, t);
        if (!D_S(t) || !D_CODE(t) || D_DPL(t) > cpu.cpl) GP(tsel & 0xFFFC);
        if (!D_P(t)) fault(11, tsel & 0xFFFC);
        dpl = D_DPL(t);
        if (call && !D_CONF(t) && dpl < cpu.cpl) {
            u16 nss, oss = cpu.sr[S_SS].sel, ocs = cpu.sr[S_CS].sel;
            u32 nsp, osp = cpu.reg[R_ESP], oip = cpu.eip, parm[32];
            int i, ocpl = cpu.cpl;
            SEGREG savess = cpu.sr[S_SS];
            for (i = 0; i < nparm; i++) parm[i] = peek(gsz, (u32)(i * gsz));
            tss_stack(dpl, &nss, &nsp);
            cpu.cpl = dpl;
            if ((nss & 3) != dpl) { cpu.cpl = ocpl; fault(10, nss & 0xFFFC); }
            load_seg(S_SS, nss);
            cpu.reg[R_ESP] = cpu.sr[S_SS].big ? nsp : (cpu.reg[R_ESP] & 0xFFFF0000) | (nsp & 0xFFFF);
            push(gsz, oss);
            push(gsz, osp);
            for (i = nparm - 1; i >= 0; i--) push(gsz, parm[i]);
            push(gsz, ocs);
            push(gsz, oip);
            (void)savess;
        } else {
            if (!call && !D_CONF(t) && dpl != cpu.cpl) GP(tsel & 0xFFFC);
            if (call) { push(gsz, cpu.sr[S_CS].sel); push(gsz, cpu.eip); }
            dpl = cpu.cpl;
        }
        set_accessed(tsel, t);
        load_cs(tsel, t, dpl);
        cpu.eip = gsz == 2 ? toff & 0xFFFF : toff;
        return;
    }
    default:
        emu_log("cpu: unsupported far %s to system descriptor %04X: %02X %02X %02X %02X %02X %02X %02X %02X\n",
                call ? "call" : "jmp", sel, d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]);
        GP(sel & 0xFFFC);
    }
}

static void far_return(int sz, u32 imm, int iret)
{
    u32 nip, ncs, nfl = 0, nsp, nss;
    u8 d[8];
    int rpl;
    if (!PMODE) {
        nip = pop(sz); ncs = pop(sz) & 0xFFFF;
        if (iret) nfl = pop(sz);
        cpu_load_seg_real(S_CS, (u16)ncs);
        cpu.eip = sz == 2 ? nip & 0xFFFF : nip;
        if (iret) write_flags(nfl, sz);
        else spset(spadd(spget(), (s32)imm));
        return;
    }
    if (iret && (cpu.eflags & F_NT)) {
        emu_log("cpu: IRET with NT set (task return) not supported\n");
        GP(0);
    }
    nip = peek(sz, 0);
    ncs = peek(sz, (u32)sz) & 0xFFFF;
    if (iret) nfl = peek(sz, (u32)(2 * sz));
    if (iret && sz == 4 && (nfl & F_VM) && cpu.cpl == 0) {
        emu_log("cpu: IRET to V86 mode not supported\n");
        GP(0);
    }
    rpl = ncs & 3;
    if (!(ncs & 0xFFFC)) GP(0);
    read_desc((u16)ncs, d);
    if (rpl < cpu.cpl || !D_S(d) || !D_CODE(d)) GP(ncs & 0xFFFC);
    if (D_CONF(d) ? D_DPL(d) > rpl : D_DPL(d) != rpl) GP(ncs & 0xFFFC);
    if (!D_P(d)) fault(11, ncs & 0xFFFC);
    if (rpl == cpu.cpl) {
        spset(spadd(spget(), (s32)((iret ? 3 : 2) * sz + imm)));
        if (iret) write_flags(nfl, sz);
        set_accessed((u16)ncs, d);
        load_cs((u16)ncs, d, rpl);
        cpu.eip = sz == 2 ? nip & 0xFFFF : nip;
        return;
    }
    {
        u32 at = (u32)((iret ? 3 : 2) * sz + imm);
        int ocpl = cpu.cpl;
        nsp = peek(sz, at);
        nss = peek(sz, at + sz) & 0xFFFF;
        if (iret) write_flags(nfl, sz);  /* uses the old CPL */
        set_accessed((u16)ncs, d);
        load_cs((u16)ncs, d, rpl);
        cpu.eip = sz == 2 ? nip & 0xFFFF : nip;
        load_seg(S_SS, (u16)nss);
        if (sz == 4 || cpu.sr[S_SS].big) cpu.reg[R_ESP] = sz == 4 ? nsp : nsp & 0xFFFF;
        else SP = (u16)nsp;
        if (!iret) spset(spadd(spget(), (s32)imm));
        null_inner_segs();
        (void)ocpl;
    }
}

/* kind: 0 hardware, 1 software INT n, 2 exception */
static void interrupt(int vec, int kind, int haserr, u32 err)
{
    u8 g[8], d[8];
    if (!PMODE) {
        u32 a = cpu.idt_base + vec * 4;
        push(2, cpu.eflags & 0xFFFF);
        push(2, cpu.sr[S_CS].sel);
        push(2, cpu.eip);
        cpu.eflags &= ~(F_IF | F_TF);
        cpu_load_seg_real(S_CS, mem_rw(a + 2));
        cpu.eip = mem_rw(a);
        return;
    }
    {
        u32 a, off, oflags = cpu.eflags;
        u16 sel;
        int type, gsz, dpl, ext = kind != 1;
        if ((u32)(vec * 8 + 7) > cpu.idt_limit) GP(vec * 8 + 2 + ext);
        a = cpu.idt_base + vec * 8;
        for (type = 0; type < 8; type++) g[type] = mem_rb(a + type);
        type = g[5] & 0x1F;
        if (type != 0x06 && type != 0x07 && type != 0x0E && type != 0x0F) {
            if (type == 0x05) emu_log("cpu: task gate for interrupt %02X not supported\n", vec);
            GP(vec * 8 + 2 + ext);
        }
        if (kind == 1 && D_DPL(g) < cpu.cpl) GP(vec * 8 + 2);
        if (!D_P(g)) fault(11, vec * 8 + 2 + ext);
        gsz = (type & 8) ? 4 : 2;
        sel = (u16)(g[2] | (g[3] << 8));
        off = g[0] | (g[1] << 8);
        if (gsz == 4) off |= ((u32)g[6] << 16) | ((u32)g[7] << 24);
        if (!(sel & 0xFFFC)) GP(ext);
        read_desc(sel, d);
        if (!D_S(d) || !D_CODE(d) || D_DPL(d) > cpu.cpl) GP((sel & 0xFFFC) + ext);
        if (!D_P(d)) fault(11, (sel & 0xFFFC) + ext);
        dpl = D_DPL(d);
        if (!D_CONF(d) && dpl < cpu.cpl) {
            u16 nss, oss = cpu.sr[S_SS].sel, ocs = cpu.sr[S_CS].sel;
            u32 nsp, osp = cpu.reg[R_ESP];
            int ocpl = cpu.cpl;
            tss_stack(dpl, &nss, &nsp);
            cpu.cpl = dpl;
            if ((nss & 3) != dpl) { cpu.cpl = ocpl; fault(10, nss & 0xFFFC); }
            load_seg(S_SS, nss);
            cpu.reg[R_ESP] = cpu.sr[S_SS].big ? nsp : (cpu.reg[R_ESP] & 0xFFFF0000) | (nsp & 0xFFFF);
            push(gsz, oss);
            push(gsz, osp);
            push(gsz, oflags);
            push(gsz, ocs);
            push(gsz, cpu.eip);
        } else {
            push(gsz, oflags);
            push(gsz, cpu.sr[S_CS].sel);
            push(gsz, cpu.eip);
            dpl = cpu.cpl;
        }
        if (haserr) push(gsz, err);
        set_accessed(sel, d);
        load_cs(sel, d, dpl);
        cpu.eip = gsz == 2 ? off & 0xFFFF : off;
        cpu.eflags &= ~(F_TF | F_NT | F_RF);
        if (!(type & 1)) cpu.eflags &= ~F_IF;
    }
}

void cpu_interrupt(int vec)
{
    interrupt(vec, 0, 0, 0);
}

/* ------------------------------------------------------------------ */
/* I/O permission                                                      */

static int iopl(void) { return (cpu.eflags >> 12) & 3; }

static void io_check(u16 port, int sz)
{
    u32 bm;
    int i;
    if (!PMODE || cpu.cpl <= iopl()) return;
    if ((cpu.tr.access & 0x0F) != 0x09 && (cpu.tr.access & 0x0F) != 0x0B) GP(0);
    if (cpu.tr.limit < 0x67) GP(0);
    bm = mem_rw(cpu.tr.base + 0x66);
    for (i = 0; i < sz; i++) {
        u32 p = port + i;
        if (bm + p / 8 > cpu.tr.limit) GP(0);
        if (mem_rb(cpu.tr.base + bm + p / 8) & (1 << (p & 7))) GP(0);
    }
}

static void priv0(void) { if (PMODE && cpu.cpl) GP(0); }

/* ------------------------------------------------------------------ */
/* string instructions                                                 */

static u32 idx_get(int r) { return adsz == 4 ? cpu.reg[r] : (cpu.reg[r] & 0xFFFF); }
static void idx_step(int r, int sz)
{
    s32 d = (cpu.eflags & F_DF) ? -sz : sz;
    if (adsz == 4) cpu.reg[r] += d;
    else cpu.reg[r] = (cpu.reg[r] & 0xFFFF0000) | ((cpu.reg[r] + d) & 0xFFFF);
}
static u32 cnt_get(void) { return adsz == 4 ? cpu.reg[R_ECX] : CX; }
static void cnt_dec(void) { if (adsz == 4) cpu.reg[R_ECX]--; else CX--; }

static void string_op(u8 op)
{
    int sz = (op & 1) ? opsz : 1;
    int src = segov >= 0 ? segov : S_DS;
    u32 a, b;
    for (;;) {
        if (repp && !cnt_get()) break;
        switch (op) {
        case 0xA4: case 0xA5: /* movs */
            a = rmem(sz, src, idx_get(R_ESI));
            wmem(sz, S_ES, idx_get(R_EDI), a);
            idx_step(R_ESI, sz); idx_step(R_EDI, sz);
            break;
        case 0xA6: case 0xA7: /* cmps */
            a = rmem(sz, src, idx_get(R_ESI));
            b = rmem(sz, S_ES, idx_get(R_EDI));
            alu(7, a, b, sz);
            idx_step(R_ESI, sz); idx_step(R_EDI, sz);
            break;
        case 0xAA: case 0xAB: /* stos */
            wmem(sz, S_ES, idx_get(R_EDI), rget(sz, R_EAX));
            idx_step(R_EDI, sz);
            break;
        case 0xAC: case 0xAD: /* lods */
            rset(sz, R_EAX, rmem(sz, src, idx_get(R_ESI)));
            idx_step(R_ESI, sz);
            break;
        case 0xAE: case 0xAF: /* scas */
            b = rmem(sz, S_ES, idx_get(R_EDI));
            alu(7, rget(sz, R_EAX), b, sz);
            idx_step(R_EDI, sz);
            break;
        case 0x6C: case 0x6D: /* ins */
            io_check(DX, sz);
            wmem(sz, S_ES, idx_get(R_EDI), io_in(DX, sz));
            idx_step(R_EDI, sz);
            break;
        case 0x6E: case 0x6F: /* outs */
            io_check(DX, sz);
            io_out(DX, rmem(sz, src, idx_get(R_ESI)), sz);
            idx_step(R_ESI, sz);
            break;
        }
        if (!repp) break;
        cnt_dec();
        if (op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) {
            int zf = (cpu.eflags & F_ZF) != 0;
            if (repp == 0xF3 && !zf) break;
            if (repp == 0xF2 && zf) break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* descriptor queries                                                  */

static int query_desc(u16 sel, u8 *d)
{
    u32 base, limit;
    int i;
    if (!(sel & 0xFFFC)) return 0;
    if (sel & 4) { if (!cpu.ldtr.valid) return 0; base = cpu.ldtr.base; limit = cpu.ldtr.limit; }
    else { base = cpu.gdt_base; limit = cpu.gdt_limit; }
    if ((u32)(sel | 7) > limit) return 0;
    for (i = 0; i < 8; i++) d[i] = mem_rb(base + (sel & 0xFFF8) + i);
    return 1;
}

static int priv_ok(u16 sel, const u8 *d)
{
    if (D_S(d) && D_CONF(d)) return 1;
    return D_DPL(d) >= cpu.cpl && D_DPL(d) >= (sel & 3);
}

static void grp6(void)
{
    u8 d[8];
    u16 sel;
    if (!PMODE) UD();
    modrm();
    switch (m_reg) {
    case 0: setrm(m_mod == 3 ? opsz : 2, cpu.ldtr.sel); break;
    case 1: setrm(m_mod == 3 ? opsz : 2, cpu.tr.sel); break;
    case 2: /* lldt */
        priv0();
        sel = (u16)getrm(2);
        if (!(sel & 0xFFFC)) { cpu.ldtr.sel = sel; cpu.ldtr.valid = 0; cpu.ldtr.base = 0; cpu.ldtr.limit = 0; break; }
        if (sel & 4) GP(sel & 0xFFFC);
        read_desc(sel, d);
        if ((d[5] & 0x1F) != 0x02) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(11, sel & 0xFFFC);
        desc_seg(&cpu.ldtr, sel, d);
        break;
    case 3: /* ltr */
        priv0();
        sel = (u16)getrm(2);
        if (!(sel & 0xFFFC) || (sel & 4)) GP(sel & 0xFFFC);
        read_desc(sel, d);
        if ((d[5] & 0x1F) != 0x01 && (d[5] & 0x1F) != 0x09) GP(sel & 0xFFFC);
        if (!D_P(d)) fault(11, sel & 0xFFFC);
        d[5] |= 2;
        mem_wb(cpu.gdt_base + (sel & 0xFFF8) + 5, d[5]);
        desc_seg(&cpu.tr, sel, d);
        break;
    case 4: case 5: { /* verr, verw */
        int ok;
        sel = (u16)getrm(2);
        ok = query_desc(sel, d) && D_S(d) && priv_ok(sel, d);
        if (ok) {
            if (m_reg == 4) ok = !D_CODE(d) || (d[5] & 2);
            else ok = !D_CODE(d) && (d[5] & 2);
        }
        if (ok) cpu.eflags |= F_ZF; else cpu.eflags &= ~F_ZF;
        break;
    }
    default: UD();
    }
}

static void grp7(void)
{
    u32 base;
    u16 lim;
    modrm();
    switch (m_reg) {
    case 0: case 1: /* sgdt, sidt */
        if (m_mod == 3) UD();
        lim = (u16)(m_reg ? cpu.idt_limit : cpu.gdt_limit);
        base = m_reg ? cpu.idt_base : cpu.gdt_base;
        if (opsz == 2) base &= 0x00FFFFFF;
        wm16(m_seg, m_off, lim);
        wm32(m_seg, m_off + 2, base);
        break;
    case 2: case 3: /* lgdt, lidt */
        if (m_mod == 3) UD();
        priv0();
        lim = rm16(m_seg, m_off);
        base = rm32(m_seg, m_off + 2);
        if (opsz == 2) base &= 0x00FFFFFF;
        if (m_reg == 2) { cpu.gdt_base = base; cpu.gdt_limit = lim; }
        else { cpu.idt_base = base; cpu.idt_limit = lim; }
        break;
    case 4: /* smsw */
        setrm(m_mod == 3 ? opsz : 2, cpu.cr0 & (m_mod == 3 && opsz == 4 ? 0xFFFFFFFF : 0xFFFF));
        break;
    case 6: { /* lmsw */
        u32 v;
        priv0();
        v = getrm(2) & 0x0F;
        if (cpu.cr0 & 1) v |= 1;               /* cannot clear PE */
        if (!(cpu.cr0 & 1) && (v & 1)) cpu.cpl = 0;
        cpu.cr0 = (cpu.cr0 & ~0x0Fu) | v;
        break;
    }
    case 7: priv0(); break;                     /* invlpg */
    default: UD();
    }
}

/* ------------------------------------------------------------------ */
/* multiply / divide                                                   */

static void grp3(int sz)
{
    u32 m = szmask(sz), v;
    modrm();
    switch (m_reg) {
    case 0: case 1: alu(4, getrm(sz), fetchv(sz), sz); break;
    case 2: setrm(sz, ~getrm(sz)); break;
    case 3: v = getrm(sz); setrm(sz, alu(5, 0, v, sz)); if (v & m) cpu.eflags |= F_CF; else cpu.eflags &= ~F_CF; break;
    case 4: { /* mul */
        u64 r = (u64)rget(sz, R_EAX) * getrm(sz);
        int hi;
        if (sz == 1) { AX = (u16)r; hi = (r >> 8) != 0; }
        else if (sz == 2) { AX = (u16)r; DX = (u16)(r >> 16); hi = (r >> 16) != 0; }
        else { cpu.reg[R_EAX] = (u32)r; cpu.reg[R_EDX] = (u32)(r >> 32); hi = (r >> 32) != 0; }
        cpu.eflags &= ~(F_CF | F_OF);
        if (hi) cpu.eflags |= F_CF | F_OF;
        break;
    }
    case 5: { /* imul */
        s64 r = (s64)(s32)sext(sz, rget(sz, R_EAX)) * (s32)sext(sz, getrm(sz));
        int fits;
        if (sz == 1) { AX = (u16)r; fits = r == (s8)r; }
        else if (sz == 2) { AX = (u16)r; DX = (u16)(r >> 16); fits = r == (s16)r; }
        else { cpu.reg[R_EAX] = (u32)r; cpu.reg[R_EDX] = (u32)((u64)r >> 32); fits = r == (s32)r; }
        cpu.eflags &= ~(F_CF | F_OF);
        if (!fits) cpu.eflags |= F_CF | F_OF;
        break;
    }
    case 6: { /* div */
        u64 n, q, r;
        u32 dv = getrm(sz);
        if (!dv) fault(0, 0);
        if (sz == 1) n = AX; else if (sz == 2) n = ((u32)DX << 16) | AX;
        else n = ((u64)cpu.reg[R_EDX] << 32) | cpu.reg[R_EAX];
        q = n / dv; r = n % dv;
        if (q > m) fault(0, 0);
        if (sz == 1) { AL = (u8)q; AH = (u8)r; }
        else if (sz == 2) { AX = (u16)q; DX = (u16)r; }
        else { cpu.reg[R_EAX] = (u32)q; cpu.reg[R_EDX] = (u32)r; }
        break;
    }
    case 7: { /* idiv */
        s64 n, q, r, dv = (s32)sext(sz, getrm(sz));
        if (!dv) fault(0, 0);
        if (sz == 1) n = (s16)AX; else if (sz == 2) n = (s32)(((u32)DX << 16) | AX);
        else n = (s64)(((u64)cpu.reg[R_EDX] << 32) | cpu.reg[R_EAX]);
        if (sz == 4 && n == (s64)0x8000000000000000ULL && dv == -1) fault(0, 0);
        q = n / dv; r = n % dv;
        if (q != (s32)sext(sz, (u32)q & m) || (sz == 4 && q != (s32)q)) fault(0, 0);
        if (sz == 1) { AL = (u8)q; AH = (u8)r; }
        else if (sz == 2) { AX = (u16)q; DX = (u16)r; }
        else { cpu.reg[R_EAX] = (u32)q; cpu.reg[R_EDX] = (u32)r; }
        break;
    }
    }
}

/* ------------------------------------------------------------------ */
/* 0F xx                                                               */

static void bitop(int op, u32 bit, int sz, int memform)
{
    u32 v, mask;
    if (memform && m_mod != 3) {
        /* bit offset may address outside the operand (register forms) */
        s32 boff = (s32)sext(sz, bit);
        u32 off = m_off + (u32)((boff >> (sz == 2 ? 4 : 5)) * sz);
        if (adsz == 2) off &= 0xFFFF;
        bit = (u32)boff & (sz * 8 - 1);
        v = rmem(sz, m_seg, off);
        mask = 1u << bit;
        if (v & mask) cpu.eflags |= F_CF; else cpu.eflags &= ~F_CF;
        if (op == 1) wmem(sz, m_seg, off, v | mask);
        else if (op == 2) wmem(sz, m_seg, off, v & ~mask);
        else if (op == 3) wmem(sz, m_seg, off, v ^ mask);
        return;
    }
    bit &= sz * 8 - 1;
    v = getrm(sz);
    mask = 1u << bit;
    if (v & mask) cpu.eflags |= F_CF; else cpu.eflags &= ~F_CF;
    if (op == 1) setrm(sz, v | mask);
    else if (op == 2) setrm(sz, v & ~mask);
    else if (op == 3) setrm(sz, v ^ mask);
}

static void shxd(int left, int cnt, int sz)
{
    int bits = sz * 8;
    u32 d, s, r, m = szmask(sz);
    u64 w;
    cnt &= 0x1F;
    d = getrm(sz); s = rget(sz, m_reg);
    if (!cnt) return;
    if (sz == 2 && cnt > 16) cnt &= 0x0F;
    if (!cnt) return;
    cpu.eflags &= ~ARITH;
    if (left) {
        w = ((u64)d << bits) | s;
        if (((w << cnt) >> (2 * bits)) & 1) cpu.eflags |= F_CF;
        r = (u32)((w << cnt) >> bits) & m;
        if (((d ^ r) & szsign(sz))) cpu.eflags |= F_OF;
    } else {
        w = ((u64)s << bits) | d;
        if ((w >> (cnt - 1)) & 1) cpu.eflags |= F_CF;
        r = (u32)(w >> cnt) & m;
        if (((d ^ r) & szsign(sz))) cpu.eflags |= F_OF;
    }
    szp(r, sz);
    setrm(sz, r);
}

static void ext_op(void)
{
    u8 op = fetch8();
    u32 v, t;
    u8 d[8];
    int i;
    switch (op) {
    case 0x00: grp6(); break;
    case 0x01: grp7(); break;
    case 0x02: case 0x03: { /* lar, lsl */
        int ok;
        if (!PMODE) UD();
        modrm();
        t = getrm(2);
        ok = query_desc((u16)t, d) && priv_ok((u16)t, d);
        if (ok && !D_S(d)) {
            int ty = d[5] & 0x0F;
            ok = op == 0x02 ? (ty == 1 || ty == 2 || ty == 3 || ty == 4 || ty == 5 || ty == 9 || ty == 0xB || ty == 0xC)
                            : (ty == 1 || ty == 2 || ty == 3 || ty == 9 || ty == 0xB);
        }
        if (ok) {
            if (op == 0x02) v = ((u32)d[5] << 8) | ((u32)(d[6] & 0xF0) << 16);
            else {
                v = d[0] | (d[1] << 8) | ((d[6] & 0x0F) << 16);
                if (d[6] & 0x80) v = (v << 12) | 0xFFF;
            }
            rset(opsz, m_reg, opsz == 2 ? v & 0xFFFF : v);
            cpu.eflags |= F_ZF;
        } else cpu.eflags &= ~F_ZF;
        break;
    }
    case 0x06: priv0(); cpu.cr0 &= ~8u; break;          /* clts */
    case 0x08: case 0x09: priv0(); break;               /* invd, wbinvd */
    case 0x20: case 0x21: case 0x22: case 0x23: {       /* mov cr/dr */
        priv0();
        modrm();
        if (op == 0x20) {
            v = m_reg == 0 ? cpu.cr0 : m_reg == 2 ? cpu.cr2 : m_reg == 3 ? cpu.cr3 : 0;
            cpu.reg[m_rm] = v;
        } else if (op == 0x21) cpu.reg[m_rm] = cpu.dr[m_reg];
        else if (op == 0x22) {
            v = cpu.reg[m_rm];
            if (m_reg == 0) {
                if (!(cpu.cr0 & 1) && (v & 1)) cpu.cpl = 0;
                if ((cpu.cr0 & 1) && !(v & 1)) cpu.cpl = 0;
                if (v & 0x80000000) emu_log("cpu: paging not supported (CR0=%08X)\n", v);
                cpu.cr0 = v | 0x10;
            } else if (m_reg == 2) cpu.cr2 = v;
            else if (m_reg == 3) cpu.cr3 = v;
        } else cpu.dr[m_reg] = cpu.reg[m_rm];
        break;
    }
    case 0xA0: push(opsz, cpu.sr[S_FS].sel); break;
    case 0xA1: { u32 s = pop(opsz); load_seg(S_FS, (u16)s); break; }
    case 0xA8: push(opsz, cpu.sr[S_GS].sel); break;
    case 0xA9: { u32 s = pop(opsz); load_seg(S_GS, (u16)s); break; }
    case 0xA3: modrm(); bitop(0, rget(opsz, m_reg), opsz, 1); break;
    case 0xA2:                                              /* cpuid: 486DX with FPU */
        if (cpu.reg[R_EAX] == 0) {
            cpu.reg[R_EAX] = 1;
            cpu.reg[R_EBX] = 0x756E6547; cpu.reg[R_EDX] = 0x49656E69; cpu.reg[R_ECX] = 0x6C65746E;
        } else {
            cpu.reg[R_EAX] = 0x0421; cpu.reg[R_EBX] = 0; cpu.reg[R_ECX] = 0; cpu.reg[R_EDX] = 1;
        }
        break;
    case 0xAB: modrm(); bitop(1, rget(opsz, m_reg), opsz, 1); break;
    case 0xB3: modrm(); bitop(2, rget(opsz, m_reg), opsz, 1); break;
    case 0xBB: modrm(); bitop(3, rget(opsz, m_reg), opsz, 1); break;
    case 0xBA:
        modrm();
        if (m_reg < 4) UD();
        bitop(m_reg - 4, fetch8(), opsz, 0);
        break;
    case 0xA4: modrm(); shxd(1, fetch8(), opsz); break;
    case 0xA5: modrm(); shxd(1, CL, opsz); break;
    case 0xAC: modrm(); shxd(0, fetch8(), opsz); break;
    case 0xAD: modrm(); shxd(0, CL, opsz); break;
    case 0xAF: { /* imul r, rm */
        s64 r;
        modrm();
        r = (s64)(s32)sext(opsz, rget(opsz, m_reg)) * (s32)sext(opsz, getrm(opsz));
        rset(opsz, m_reg, (u32)r);
        cpu.eflags &= ~(F_CF | F_OF);
        if (opsz == 2 ? r != (s16)r : r != (s32)r) cpu.eflags |= F_CF | F_OF;
        break;
    }
    case 0xB0: case 0xB1: { /* cmpxchg */
        int sz = op & 1 ? opsz : 1;
        modrm();
        v = getrm(sz);
        alu(7, rget(sz, R_EAX), v, sz);
        if (cpu.eflags & F_ZF) setrm(sz, rget(sz, m_reg)); else rset(sz, R_EAX, v);
        break;
    }
    case 0xC0: case 0xC1: { /* xadd */
        int sz = op & 1 ? opsz : 1;
        modrm();
        v = getrm(sz); t = rget(sz, m_reg);
        setrm(sz, alu(0, v, t, sz));
        rset(sz, m_reg, v);
        break;
    }
    case 0xB2: case 0xB4: case 0xB5: { /* lss, lfs, lgs */
        u16 s;
        modrm();
        if (m_mod == 3) UD();
        v = rmem(opsz, m_seg, m_off);
        s = rm16(m_seg, m_off + opsz);
        load_seg(op == 0xB2 ? S_SS : op == 0xB4 ? S_FS : S_GS, s);
        rset(opsz, m_reg, v);
        if (op == 0xB2) cpu.inhibit = 1;
        break;
    }
    case 0xB6: modrm(); rset(opsz, m_reg, getrm(1)); break;
    case 0xB7: modrm(); rset(opsz, m_reg, getrm(2)); break;
    case 0xBE: modrm(); rset(opsz, m_reg, sext(1, getrm(1))); break;
    case 0xBF: modrm(); rset(opsz, m_reg, sext(2, getrm(2))); break;
    case 0xBC: case 0xBD: /* bsf, bsr */
        modrm();
        v = getrm(opsz);
        if (!v) { cpu.eflags |= F_ZF; break; }
        cpu.eflags &= ~F_ZF;
        if (op == 0xBC) { for (i = 0; !(v & (1u << i)); i++) ; }
        else { for (i = opsz * 8 - 1; !(v & (1u << i)); i--) ; }
        rset(opsz, m_reg, (u32)i);
        break;
    default:
        if (op >= 0x80 && op <= 0x8F) {
            u32 rel = opsz == 2 ? sext(2, fetch16()) : fetch32();
            if (cond(op & 0x0F)) cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF);
        } else if (op >= 0x90 && op <= 0x9F) {
            modrm();
            setrm(1, cond(op & 0x0F) ? 1 : 0);
        } else if (op >= 0xC8 && op <= 0xCF) {
            v = cpu.reg[op & 7];
            cpu.reg[op & 7] = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
        } else {
            UD();
        }
    }
}

/* ------------------------------------------------------------------ */
/* one instruction                                                     */

#include "fpu.inc"

static void exec(void)
{
    u8 op;
    u32 v, t;
    int sz, i;

    opsz = cpu.sr[S_CS].big ? 4 : 2;
    adsz = opsz;
    segov = -1;
    repp = 0;

    for (i = 0; ; i++) {
        op = fetch8();
        if (i > 14) GP(0);
        switch (op) {
        case 0x26: segov = S_ES; continue;
        case 0x2E: segov = S_CS; continue;
        case 0x36: segov = S_SS; continue;
        case 0x3E: segov = S_DS; continue;
        case 0x64: segov = S_FS; continue;
        case 0x65: segov = S_GS; continue;
        case 0x66: opsz = cpu.sr[S_CS].big ? 2 : 4; continue;
        case 0x67: adsz = cpu.sr[S_CS].big ? 2 : 4; continue;
        case 0xF0: continue;
        case 0xF2: case 0xF3: repp = op; continue;
        }
        break;
    }

    if (op < 0x40 && (op & 7) < 6) {             /* ALU group: 00-3F */
        int aop = op >> 3;
        switch (op & 7) {
        case 0: modrm(); v = alu(aop, getrm(1), rget(1, m_reg), 1); if (aop != 7) setrm(1, v); break;
        case 1: modrm(); v = alu(aop, getrm(opsz), rget(opsz, m_reg), opsz); if (aop != 7) setrm(opsz, v); break;
        case 2: modrm(); v = alu(aop, rget(1, m_reg), getrm(1), 1); if (aop != 7) rset(1, m_reg, v); break;
        case 3: modrm(); v = alu(aop, rget(opsz, m_reg), getrm(opsz), opsz); if (aop != 7) rset(opsz, m_reg, v); break;
        case 4: v = alu(aop, AL, fetch8(), 1); if (aop != 7) AL = (u8)v; break;
        case 5: v = alu(aop, rget(opsz, R_EAX), fetchv(opsz), opsz); if (aop != 7) rset(opsz, R_EAX, v); break;
        }
        return;
    }

    switch (op) {
    case 0x06: push(opsz, cpu.sr[S_ES].sel); break;
    case 0x07: v = pop(opsz); load_seg(S_ES, (u16)v); break;
    case 0x0E: push(opsz, cpu.sr[S_CS].sel); break;
    case 0x0F: ext_op(); break;
    case 0x16: push(opsz, cpu.sr[S_SS].sel); break;
    case 0x17: v = peek(opsz, 0); load_seg(S_SS, (u16)v); spset(spadd(spget(), opsz)); cpu.inhibit = 1; break;
    case 0x1E: push(opsz, cpu.sr[S_DS].sel); break;
    case 0x1F: v = pop(opsz); load_seg(S_DS, (u16)v); break;

    case 0x27: { /* daa */
        u8 a = AL; int cf = (cpu.eflags & F_CF) != 0, af = (cpu.eflags & F_AF) != 0;
        cpu.eflags &= ~ARITH;
        if ((a & 0x0F) > 9 || af) { AL = (u8)(AL + 6); cpu.eflags |= F_AF; }
        if (a > 0x99 || cf) { AL = (u8)(AL + 0x60); cpu.eflags |= F_CF; }
        szp(AL, 1);
        break;
    }
    case 0x2F: { /* das */
        u8 a = AL; int cf = (cpu.eflags & F_CF) != 0, af = (cpu.eflags & F_AF) != 0;
        cpu.eflags &= ~ARITH;
        if ((a & 0x0F) > 9 || af) { AL = (u8)(AL - 6); cpu.eflags |= F_AF; }
        if (a > 0x99 || cf) { AL = (u8)(AL - 0x60); cpu.eflags |= F_CF; }
        szp(AL, 1);
        break;
    }
    case 0x37: case 0x3F: /* aaa, aas */
        if ((AL & 0x0F) > 9 || (cpu.eflags & F_AF)) {
            if (op == 0x37) { AX = (u16)(AX + 0x106); } else { AL = (u8)(AL - 6); AH = (u8)(AH - 1); }
            cpu.eflags |= F_AF | F_CF;
        } else cpu.eflags &= ~(F_AF | F_CF);
        AL &= 0x0F;
        break;

    case 0x60: /* pusha */
        t = cpu.reg[R_ESP];
        for (i = 0; i < 8; i++) push(opsz, i == R_ESP ? t : cpu.reg[i]);
        break;
    case 0x61: /* popa */
        for (i = 7; i >= 0; i--) { v = pop(opsz); if (i != R_ESP) rset(opsz, i, v); }
        break;
    case 0x62: { /* bound */
        s32 idx, lo, hi;
        modrm();
        if (m_mod == 3) UD();
        idx = (s32)sext(opsz, rget(opsz, m_reg));
        lo = (s32)sext(opsz, rmem(opsz, m_seg, m_off));
        hi = (s32)sext(opsz, rmem(opsz, m_seg, m_off + opsz));
        if (idx < lo || idx > hi) fault(5, 0);
        break;
    }
    case 0x63: /* arpl */
        if (!PMODE) UD();
        modrm();
        v = getrm(2); t = rget(2, m_reg);
        if ((v & 3) < (t & 3)) { setrm(2, (v & ~3u) | (t & 3)); cpu.eflags |= F_ZF; }
        else cpu.eflags &= ~F_ZF;
        break;
    case 0x68: push(opsz, fetchv(opsz)); break;
    case 0x6A: push(opsz, sext(1, fetch8())); break;
    case 0x69: case 0x6B: { /* imul r, rm, imm */
        s64 r;
        modrm();
        v = getrm(opsz);
        t = op == 0x69 ? fetchv(opsz) : sext(1, fetch8());
        r = (s64)(s32)sext(opsz, v) * (s32)sext(opsz, t);
        rset(opsz, m_reg, (u32)r);
        cpu.eflags &= ~(F_CF | F_OF);
        if (opsz == 2 ? r != (s16)r : r != (s32)r) cpu.eflags |= F_CF | F_OF;
        break;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF:
        string_op(op);
        break;

    case 0x80: case 0x81: case 0x82: case 0x83:
        sz = op == 0x81 || op == 0x83 ? opsz : 1;
        modrm();
        t = op == 0x81 ? fetchv(opsz) : op == 0x83 ? sext(1, fetch8()) : fetch8();
        v = alu(m_reg, getrm(sz), t, sz);
        if (m_reg != 7) setrm(sz, v);
        break;
    case 0x84: case 0x85: sz = op & 1 ? opsz : 1; modrm(); alu(4, getrm(sz), rget(sz, m_reg), sz); break;
    case 0x86: case 0x87:
        sz = op & 1 ? opsz : 1; modrm();
        v = getrm(sz); setrm(sz, rget(sz, m_reg)); rset(sz, m_reg, v);
        break;
    case 0x88: modrm(); setrm(1, rget(1, m_reg)); break;
    case 0x89: modrm(); setrm(opsz, rget(opsz, m_reg)); break;
    case 0x8A: modrm(); rset(1, m_reg, getrm(1)); break;
    case 0x8B: modrm(); rset(opsz, m_reg, getrm(opsz)); break;
    case 0x8C: modrm(); if (m_reg > 5) UD(); setrm(m_mod == 3 ? opsz : 2, cpu.sr[m_reg].sel); break;
    case 0x8D: modrm(); if (m_mod == 3) UD(); rset(opsz, m_reg, m_off); break;
    case 0x8E:
        modrm();
        if (m_reg > 5 || m_reg == S_CS) UD();
        load_seg(m_reg, (u16)getrm(2));
        if (m_reg == S_SS) cpu.inhibit = 1;
        break;
    case 0x8F: modrm(); v = pop(opsz); setrm(opsz, v); break;
    case 0x90: break;
    case 0x98: if (opsz == 2) AX = (u16)(s16)(s8)AL; else cpu.reg[R_EAX] = (u32)(s32)(s16)AX; break;
    case 0x99:
        if (opsz == 2) DX = (AX & 0x8000) ? 0xFFFF : 0;
        else cpu.reg[R_EDX] = (cpu.reg[R_EAX] & 0x80000000) ? 0xFFFFFFFF : 0;
        break;
    case 0x9A: { u32 o = fetchv(opsz); u16 s = fetch16(); far_transfer(s, o, 1, opsz); break; }
    case 0x9B: if ((cpu.cr0 & 0x0A) == 0x0A) fault(7, 0); break;
    case 0x9C: push(opsz, opsz == 2 ? cpu.eflags & 0xFFFF : cpu.eflags & ~(F_RF | F_VM)); break;
    case 0x9D: v = pop(opsz); write_flags(v, opsz); break;
    case 0x9E: cpu.eflags = (cpu.eflags & ~0xD5u) | (AH & 0xD5) | 2; break;
    case 0x9F: AH = (u8)(cpu.eflags & 0xFF); break;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        u32 o = adsz == 4 ? fetch32() : fetch16();
        int s = segov >= 0 ? segov : S_DS;
        sz = op & 1 ? opsz : 1;
        if (op < 0xA2) rset(sz, R_EAX, rmem(sz, s, o)); else wmem(sz, s, o, rget(sz, R_EAX));
        break;
    }
    case 0xA8: alu(4, AL, fetch8(), 1); break;
    case 0xA9: alu(4, rget(opsz, R_EAX), fetchv(opsz), opsz); break;

    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int cnt;
        sz = op & 1 ? opsz : 1;
        modrm();
        cnt = op < 0xD0 ? fetch8() : op < 0xD2 ? 1 : CL;
        setrm(sz, shift(m_reg, getrm(sz), cnt, sz));
        break;
    }
    case 0xC2: v = fetch16(); t = pop(opsz); spset(spadd(spget(), (s32)v)); cpu.eip = opsz == 2 ? t & 0xFFFF : t; break;
    case 0xC3: t = pop(opsz); cpu.eip = opsz == 2 ? t & 0xFFFF : t; break;
    case 0xC4: case 0xC5: {
        u16 s;
        modrm();
        if (m_mod == 3) UD();
        v = rmem(opsz, m_seg, m_off);
        s = rm16(m_seg, m_off + opsz);
        load_seg(op == 0xC4 ? S_ES : S_DS, s);
        rset(opsz, m_reg, v);
        break;
    }
    case 0xC6: modrm(); setrm(1, fetch8()); break;
    case 0xC7: modrm(); setrm(opsz, fetchv(opsz)); break;
    case 0xC8: { /* enter */
        u16 size = fetch16();
        int level = fetch8() & 31;
        u32 fp;
        push(opsz, rget(opsz, R_EBP));
        fp = spget();
        if (level) {
            u32 bp = rget(cpu.sr[S_SS].big ? 4 : 2, R_EBP);
            for (i = 1; i < level; i++) {
                bp = spadd(bp, -opsz);
                push(opsz, rmem(opsz, S_SS, bp));
            }
            push(opsz, fp);
        }
        rset(cpu.sr[S_SS].big ? 4 : 2, R_EBP, fp);
        spset(spadd(spget(), -(s32)size));
        break;
    }
    case 0xC9: /* leave */
        spset(rget(cpu.sr[S_SS].big ? 4 : 2, R_EBP));
        rset(opsz, R_EBP, pop(opsz));
        break;
    case 0xCA: far_return(opsz, fetch16(), 0); break;
    case 0xCB: far_return(opsz, 0, 0); break;
    case 0xCC: interrupt(3, 1, 0, 0); break;
    case 0xCD: interrupt(fetch8(), 1, 0, 0); break;
    case 0xCE: if (cpu.eflags & F_OF) interrupt(4, 1, 0, 0); break;
    case 0xCF: far_return(opsz, 0, 1); break;

    case 0xD4: { u8 b = fetch8(); if (!b) fault(0, 0); AH = (u8)(AL / b); AL = (u8)(AL % b); cpu.eflags &= ~ARITH; szp(AL, 1); break; }
    case 0xD5: { u8 b = fetch8(); AL = (u8)(AL + AH * b); AH = 0; cpu.eflags &= ~ARITH; szp(AL, 1); break; }
    case 0xD6: AL = (cpu.eflags & F_CF) ? 0xFF : 0; break;
    case 0xD7: AL = rm8(segov >= 0 ? segov : S_DS, (adsz == 4 ? cpu.reg[R_EBX] : BX) + AL & (adsz == 4 ? 0xFFFFFFFF : 0xFFFF)); break;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        fpu_exec(op);
        break;

    case 0xE0: case 0xE1: case 0xE2: { /* loopne, loope, loop */
        s32 rel = (s8)fetch8();
        int z = (cpu.eflags & F_ZF) != 0, jump;
        cnt_dec();
        jump = cnt_get() != 0;
        if (op == 0xE0) jump = jump && !z;
        if (op == 0xE1) jump = jump && z;
        if (jump) cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF);
        break;
    }
    case 0xE3: { s32 rel = (s8)fetch8(); if (!cnt_get()) cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF); break; }
    case 0xE4: t = fetch8(); io_check((u16)t, 1); AL = (u8)io_in((u16)t, 1); break;
    case 0xE5: t = fetch8(); io_check((u16)t, opsz); rset(opsz, R_EAX, io_in((u16)t, opsz)); break;
    case 0xE6: t = fetch8(); io_check((u16)t, 1); io_out((u16)t, AL, 1); break;
    case 0xE7: t = fetch8(); io_check((u16)t, opsz); io_out((u16)t, rget(opsz, R_EAX), opsz); break;
    case 0xE8: { u32 rel = opsz == 2 ? fetch16() : fetch32(); push(opsz, cpu.eip); cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF); break; }
    case 0xE9: { u32 rel = opsz == 2 ? fetch16() : fetch32(); cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF); break; }
    case 0xEA: { u32 o = fetchv(opsz); u16 s = fetch16(); far_transfer(s, o, 0, opsz); break; }
    case 0xEB: { s32 rel = (s8)fetch8(); cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF); break; }
    case 0xEC: io_check(DX, 1); AL = (u8)io_in(DX, 1); break;
    case 0xED: io_check(DX, opsz); rset(opsz, R_EAX, io_in(DX, opsz)); break;
    case 0xEE: io_check(DX, 1); io_out(DX, AL, 1); break;
    case 0xEF: io_check(DX, opsz); io_out(DX, rget(opsz, R_EAX), opsz); break;

    case 0xF4: priv0(); cpu.halted = 1; break;
    case 0xF5: cpu.eflags ^= F_CF; break;
    case 0xF6: grp3(1); break;
    case 0xF7: grp3(opsz); break;
    case 0xF8: cpu.eflags &= ~F_CF; break;
    case 0xF9: cpu.eflags |= F_CF; break;
    case 0xFA: if (PMODE && cpu.cpl > iopl()) GP(0); cpu.eflags &= ~F_IF; break;
    case 0xFB: if (PMODE && cpu.cpl > iopl()) GP(0); if (!(cpu.eflags & F_IF)) cpu.inhibit = 1; cpu.eflags |= F_IF; break;
    case 0xFC: cpu.eflags &= ~F_DF; break;
    case 0xFD: cpu.eflags |= F_DF; break;
    case 0xFE: {
        u8 m = mem_rb(cpu.sr[S_CS].base + cpu.eip);
        if (m == 0x38) {                         /* FE 38 nn: native call */
            fetch8();
            hle_call(fetch8());
            break;
        }
        modrm();
        if (m_reg > 1) UD();
        setrm(1, incdec(getrm(1), m_reg, 1));
        break;
    }
    case 0xFF:
        modrm();
        switch (m_reg) {
        case 0: case 1: setrm(opsz, incdec(getrm(opsz), m_reg, opsz)); break;
        case 2: v = getrm(opsz); push(opsz, cpu.eip); cpu.eip = opsz == 2 ? v & 0xFFFF : v; break;
        case 3: case 5: {
            u16 s;
            if (m_mod == 3) UD();
            v = rmem(opsz, m_seg, m_off);
            s = rm16(m_seg, m_off + opsz);
            far_transfer(s, v, m_reg == 3, opsz);
            break;
        }
        case 4: v = getrm(opsz); cpu.eip = opsz == 2 ? v & 0xFFFF : v; break;
        case 6: v = getrm(opsz); push(opsz, v); break;
        default: UD();
        }
        break;

    default:
        if (op >= 0x40 && op <= 0x47) rset(opsz, op & 7, incdec(rget(opsz, op & 7), 0, opsz));
        else if (op >= 0x48 && op <= 0x4F) rset(opsz, op & 7, incdec(rget(opsz, op & 7), 1, opsz));
        else if (op >= 0x50 && op <= 0x57) push(opsz, rget(opsz, op & 7));
        else if (op >= 0x58 && op <= 0x5F) { v = pop(opsz); rset(opsz, op & 7, v); }
        else if (op >= 0x70 && op <= 0x7F) {
            s32 rel = (s8)fetch8();
            if (cond(op & 0x0F)) cpu.eip = (cpu.eip + rel) & (opsz == 2 ? 0xFFFF : 0xFFFFFFFF);
        }
        else if (op >= 0x91 && op <= 0x97) { v = rget(opsz, R_EAX); rset(opsz, R_EAX, rget(opsz, op & 7)); rset(opsz, op & 7, v); }
        else if (op >= 0xB0 && op <= 0xB7) rset(1, op & 7, fetch8());
        else if (op >= 0xB8 && op <= 0xBF) rset(opsz, op & 7, fetchv(opsz));
        else UD();
    }
}

/* ------------------------------------------------------------------ */

void cpu_init(void)
{
    int i, j, p;
    fpu_reset();
    for (i = 0; i < 256; i++) {
        for (p = 1, j = 0; j < 8; j++) if (i & (1 << j)) p ^= 1;
        s_parity[i] = (u8)p;
    }
    for (i = 0; i < 8; i++) cpu.reg[i] = 0;
    for (i = 0; i < 6; i++) {
        cpu.sr[i].sel = 0; cpu.sr[i].base = 0; cpu.sr[i].limit = 0xFFFF;
        cpu.sr[i].access = 0x93; cpu.sr[i].big = 0; cpu.sr[i].valid = 1;
    }
    cpu.sr[S_CS].access = 0x9B;
    cpu.eflags = 2;
    cpu.cr0 = 0x10;
    cpu.idt_base = 0; cpu.idt_limit = 0x3FF;
    cpu.gdt_base = 0; cpu.gdt_limit = 0xFFFF;
    cpu.ldtr.valid = 0; cpu.tr.valid = 0;
    cpu.cpl = 0;
    cpu.halted = 0;
    cpu.inhibit = 0;
    s_fault_depth = 0;
}

int cpu_run(int n)
{
    volatile int done = 0;
    if (emu_setjmp(s_jb)) {
        int vec = s_fvec;
        u32 err = s_ferr;
        cpu.eip = s_eip0;
        cpu.reg[R_ESP] = s_esp0;
        done++;
        if (s_fault_depth >= 2) {
            emu_log("cpu: triple fault (vector %02X err %04X) at %04X:%08X\n", vec, err, cpu.sr[S_CS].sel, cpu.eip);
            cpu_dump_trace();
            s_fault_depth = 0;
            pc_reset();
        } else {
            if (s_fault_depth == 1) { vec = 8; err = 0; }
            {
                static int nlogged;
                if (nlogged < 40 || (vec != 0x0B && vec != 0x0D)) {
                    u32 a = cpu.sr[S_CS].base + cpu.eip;
                    emu_log("cpu: exception %02X err %04X at %04X:%08X [%02X %02X %02X %02X %02X %02X] cpl %d\n",
                            vec, err, cpu.sr[S_CS].sel, cpu.eip, mem_rb(a), mem_rb(a + 1), mem_rb(a + 2),
                            mem_rb(a + 3), mem_rb(a + 4), mem_rb(a + 5), cpu.cpl);
                    {
                        u32 sa = cpu.sr[S_SS].base + (cpu.sr[S_SS].big ? cpu.reg[R_ESP] : SP);
                        emu_log("     cs access %02X big %d, ss access %02X, tr access %02X base %08X\n",
                                cpu.sr[S_CS].access, cpu.sr[S_CS].big, cpu.sr[S_SS].access, cpu.tr.access, cpu.tr.base);
                        emu_log("     ss base %08X limit %08X; stack: %04X %04X %04X %04X %04X %04X\n",
                                cpu.sr[S_SS].base, cpu.sr[S_SS].limit, mem_rw(sa), mem_rw(sa + 2), mem_rw(sa + 4),
                                mem_rw(sa + 6), mem_rw(sa + 8), mem_rw(sa + 10));
                    }
                    if (nlogged == 0) {
                        int g;
                        u32 ib = cpu.idt_base + 0x31 * 8;
                        emu_log("     idt[31]: %08X %08X\n", mem_rd(ib), mem_rd(ib + 4));
                        for (g = 0; g < 0x120; g += 8)
                            emu_log("     gdt[%02X]: %08X %08X\n", g, mem_rd(cpu.gdt_base + g), mem_rd(cpu.gdt_base + g + 4));
                        cpu_dump_trace();
                    }
                    nlogged++;
                }
            }
            s_fault_depth++;
            interrupt(vec, 2, vec == 8 || (vec >= 10 && vec <= 14) || vec == 17, err);
            s_fault_depth = 0;
        }
    }
    while (done < n) {
        int tf;
        if (!cpu.inhibit && (cpu.eflags & F_IF)) {
            int v = pic_pending();
            if (v >= 0) {
                cpu.halted = 0;
                s_eip0 = cpu.eip;
                s_esp0 = cpu.reg[R_ESP];
                interrupt(v, 0, 0, 0);
            }
        }
        if (cpu.halted) break;
        cpu.inhibit = 0;
        s_eip0 = cpu.eip;
        s_esp0 = cpu.reg[R_ESP];
        tf = (cpu.eflags & F_TF) != 0;
#ifdef EMU_TRACE
        {
            TREC *t = &s_trace[s_trace_i];
            int k;
            s_trace_i = (s_trace_i + 1) % TRACE_N;
            t->cs = cpu.sr[S_CS].sel; t->eip = cpu.eip;
            for (k = 0; k < 6; k++) t->b[k] = mem_rb(cpu.sr[S_CS].base + cpu.eip + k);
            t->eax = cpu.reg[R_EAX]; t->ebx = cpu.reg[R_EBX]; t->ecx = cpu.reg[R_ECX]; t->edx = cpu.reg[R_EDX];
            t->esp = cpu.reg[R_ESP]; t->esi = cpu.reg[R_ESI]; t->edi = cpu.reg[R_EDI]; t->ebp = cpu.reg[R_EBP]; t->ss = cpu.sr[S_SS].sel; t->ssb = cpu.sr[S_SS].base; t->ds = cpu.sr[S_DS].sel; t->es = cpu.sr[S_ES].sel;
        }
#endif
        exec();
        cpu.icount++;
        done++;
        if (tf && (cpu.eflags & F_TF)) interrupt(1, 2, 0, 0);
    }
    return done;
}

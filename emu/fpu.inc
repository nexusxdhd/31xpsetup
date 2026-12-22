/*
 * x87 FPU, included into cpu.c (it uses the decoder's modrm state and
 * memory helpers). Registers are host doubles, so 80-bit precision is
 * reduced to 64-bit; that is plenty for Windows 3.1 and its applications.
 * All exceptions behave as masked: flags are set, no #MF / IRQ13 is raised.
 */
#include <math.h>
#include <float.h>

static double s_st[8];          /* physical registers */
static u8     s_empty[8];       /* 1 = tag empty */
static int    s_top;
static u16    s_cw = 0x037F, s_sw;
static u32    s_fip, s_fdp;
static u16    s_fcs, s_fds, s_fop;

#define SW_IE 0x0001
#define SW_ZE 0x0004
#define SW_SF 0x0040
#define SW_C0 0x0100
#define SW_C1 0x0200
#define SW_C2 0x0400
#define SW_C3 0x4000
#define SW_CC (SW_C0 | SW_C1 | SW_C2 | SW_C3)

#define ST(i) s_st[(s_top + (i)) & 7]

static double fnan(void) { double z = 0.0; return z / z; }

static int st_isempty(int i) { return s_empty[(s_top + i) & 7]; }

static double st_get(int i)
{
    if (st_isempty(i)) { s_sw |= SW_IE | SW_SF; s_sw &= ~SW_C1; return fnan(); }
    return ST(i);
}

static void fpush(double v)
{
    s_top = (s_top - 1) & 7;
    if (!s_empty[s_top]) { s_sw |= SW_IE | SW_SF | SW_C1; v = fnan(); }
    s_st[s_top] = v;
    s_empty[s_top] = 0;
}

static void fpop(void)
{
    s_empty[s_top] = 1;
    s_top = (s_top + 1) & 7;
}

static void st_set(int i, double v) { ST(i) = v; s_empty[(s_top + i) & 7] = 0; }

static void fpu_reset(void)
{
    int i;
    s_cw = 0x037F; s_sw = 0; s_top = 0;
    for (i = 0; i < 8; i++) { s_empty[i] = 1; s_st[i] = 0.0; }
    s_fip = s_fdp = 0; s_fcs = s_fds = s_fop = 0;
}

static u16 fpu_sw(void) { return (u16)((s_sw & ~0x3800) | ((s_top & 7) << 11) | ((s_sw & 0x3F & ~s_cw & 0x3F) ? 0x80 : 0)); }

static int fpu_tag(int phys)
{
    double v = s_st[phys];
    if (s_empty[phys]) return 3;
    if (v == 0.0) return 1;
    if (v != v || v - v != 0.0) return 2;       /* NaN or infinity */
    return 0;
}

static u16 fpu_tagword(void)
{
    int i;
    u16 t = 0;
    for (i = 0; i < 8; i++) t |= (u16)(fpu_tag(i) << (i * 2));
    return t;
}

/* ---- rounding ---- */
static double fround(double v)
{
    double f;
    switch ((s_cw >> 10) & 3) {
    case 1: return floor(v);
    case 2: return ceil(v);
    case 3: return v < 0 ? ceil(v) : floor(v);
    }
    f = floor(v);
    if (v - f > 0.5) return f + 1.0;
    if (v - f < 0.5) return f;
    return (fmod(f, 2.0) == 0.0) ? f : f + 1.0;
}

/* ---- memory formats ---- */
static double rd_f32(void)
{
    union { u32 u; float f; } c;
    c.u = rm32(m_seg, m_off);
    return (double)c.f;
}

static void wr_f32(double v)
{
    union { u32 u; float f; } c;
    c.f = (float)v;
    wm32(m_seg, m_off, c.u);
}

static double rd_f64(u32 off)
{
    union { u32 u[2]; double d; } c;
    c.u[0] = rm32(m_seg, off); c.u[1] = rm32(m_seg, off + 4);
    return c.d;
}

static void wr_f64(u32 off, double v)
{
    union { u32 u[2]; double d; } c;
    c.d = v;
    wm32(m_seg, off, c.u[0]); wm32(m_seg, off + 4, c.u[1]);
}

static double rd_f80(u32 off)
{
    u32 lo = rm32(m_seg, off), hi = rm32(m_seg, off + 4);
    u16 se = rm16(m_seg, off + 8);
    int e = se & 0x7FFF;
    double m;
    if (e == 0 && lo == 0 && hi == 0) return (se & 0x8000) ? -0.0 : 0.0;
    if (e == 0x7FFF) {
        if ((hi & 0x7FFFFFFF) || lo) return fnan();
        m = DBL_MAX; m = m * 2.0;               /* infinity */
        return (se & 0x8000) ? -m : m;
    }
    m = ((double)hi * 4294967296.0 + (double)lo);
    m = ldexp(m, e - 16383 - 63);
    return (se & 0x8000) ? -m : m;
}

static void wr_f80(u32 off, double v)
{
    u32 lo = 0, hi = 0;
    u16 se = 0;
    if (v != v) { se = 0x7FFF; hi = 0xC0000000; }
    else {
        if (v < 0 || (v == 0.0 && 1.0 / v < 0)) { se = 0x8000; v = -v; }
        if (v == 0.0) ;
        else if (v - v != 0.0) { se |= 0x7FFF; hi = 0x80000000; }
        else {
            int e;
            double f = frexp(v, &e);            /* v = f * 2^e, 0.5 <= f < 1 */
            double m = ldexp(f, 64);            /* 64-bit integer mantissa */
            double h = floor(m / 4294967296.0);
            hi = (u32)h;
            lo = (u32)(m - h * 4294967296.0);
            se |= (u16)(e - 1 + 16383);
        }
    }
    wm32(m_seg, off, lo); wm32(m_seg, off + 4, hi); wm16(m_seg, off + 8, se);
}

static double rd_i64(void)
{
    u32 lo = rm32(m_seg, m_off), hi = rm32(m_seg, m_off + 4);
    if (hi & 0x80000000) {                      /* negative: two's complement */
        lo = ~lo + 1; hi = ~hi + (lo == 0);
        return -((double)hi * 4294967296.0 + (double)lo);
    }
    return (double)hi * 4294967296.0 + (double)lo;
}

/* integer store with overflow -> "integer indefinite" */
static int to_int(double v, double lim, s32 *out)
{
    v = fround(v);
    if (v != v || v >= lim || v < -lim) { s_sw |= SW_IE; return 0; }
    *out = (s32)v;
    return 1;
}

static void wr_i64(double v)
{
    u32 lo, hi;
    int neg;
    v = fround(v);
    if (v != v || v >= 9223372036854775808.0 || v < -9223372036854775808.0) {
        s_sw |= SW_IE; wm32(m_seg, m_off, 0); wm32(m_seg, m_off + 4, 0x80000000); return;
    }
    neg = v < 0; if (neg) v = -v;
    hi = (u32)floor(v / 4294967296.0);
    lo = (u32)(v - (double)hi * 4294967296.0);
    if (neg) { lo = ~lo + 1; hi = ~hi + (lo == 0); }
    wm32(m_seg, m_off, lo); wm32(m_seg, m_off + 4, hi);
}

static double rd_bcd(void)
{
    double v = 0;
    int i;
    for (i = 8; i >= 0; i--) {
        u8 b = rm8(m_seg, m_off + i);
        v = v * 100 + (b >> 4) * 10 + (b & 15);
    }
    return (rm8(m_seg, m_off + 9) & 0x80) ? -v : v;
}

static void wr_bcd(double v)
{
    int i, neg = v < 0;
    v = fround(neg ? -v : v);
    if (v >= 1e18) { s_sw |= SW_IE; for (i = 0; i < 7; i++) wm8(m_seg, m_off + i, 0); wm8(m_seg, m_off + 7, 0xC0); wm16(m_seg, m_off + 8, 0xFFFF); return; }
    for (i = 0; i < 9; i++) {
        int d = (int)fmod(v, 100.0);
        v = floor(v / 100.0);
        wm8(m_seg, m_off + i, (u8)(((d / 10) << 4) | (d % 10)));
    }
    wm8(m_seg, m_off + 9, (u8)(neg ? 0x80 : 0));
}

/* ---- arithmetic ---- */
static void fcompare(double a, double b)
{
    s_sw &= ~SW_CC;
    if (a != a || b != b) { s_sw |= SW_C0 | SW_C2 | SW_C3 | SW_IE; return; }
    if (a < b) s_sw |= SW_C0;
    else if (a == b) s_sw |= SW_C3;
}

static double farith(int op, double a, double b)  /* a = st0 side, b = operand */
{
    switch (op) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: if (b == 0.0 && a == a) s_sw |= SW_ZE; return a / b;
    case 7: if (a == 0.0 && b == b) s_sw |= SW_ZE; return b / a;
    }
    return a;
}

/* D8/DA/DC/DE memory forms and D8 register form: st0 = st0 op x */
static void farith_st0(int reg, double x)
{
    double a = st_get(0);
    if (reg == 2 || reg == 3) { fcompare(a, x); if (reg == 3) fpop(); return; }
    st_set(0, farith(reg, a, x));
}

static void fxam(void)
{
    double v = ST(0);
    s_sw &= ~SW_CC;
    if (s_empty[s_top]) { s_sw |= SW_C3 | SW_C0; return; }
    if (v < 0 || (v == 0.0 && 1.0 / v < 0)) s_sw |= SW_C1;
    if (v != v) s_sw |= SW_C0;
    else if (v - v != 0.0) s_sw |= SW_C2 | SW_C0;
    else if (v == 0.0) s_sw |= SW_C3;
    else s_sw |= SW_C2;
}

static void fprem(int ieee)
{
    double a = st_get(0), b = st_get(1), q;
    s_sw &= ~SW_CC;
    if (b == 0.0 || a != a || b != b) { s_sw |= SW_IE; st_set(0, fnan()); return; }
    q = a / b;
    q = ieee ? floor(q + 0.5) : (q < 0 ? ceil(q) : floor(q));
    if (q != q || fabs(q) > 1e18) { st_set(0, fmod(a, b)); return; }
    st_set(0, a - q * b);
    q = fabs(q);
    if (fmod(q, 2.0) >= 1.0) s_sw |= SW_C1;
    if (fmod(floor(q / 2.0), 2.0) >= 1.0) s_sw |= SW_C3;
    if (fmod(floor(q / 4.0), 2.0) >= 1.0) s_sw |= SW_C0;
}

/* environment: 14 bytes (16-bit) or 28 bytes (32-bit) */
static u32 fstenv(u32 off)
{
    if (opsz == 4) {
        wm32(m_seg, off, s_cw); wm32(m_seg, off + 4, fpu_sw()); wm32(m_seg, off + 8, fpu_tagword());
        wm32(m_seg, off + 12, s_fip); wm32(m_seg, off + 16, s_fcs | ((u32)s_fop << 16));
        wm32(m_seg, off + 20, s_fdp); wm32(m_seg, off + 24, s_fds);
        return 28;
    }
    wm16(m_seg, off, s_cw); wm16(m_seg, off + 2, fpu_sw()); wm16(m_seg, off + 4, fpu_tagword());
    wm16(m_seg, off + 6, (u16)s_fip); wm16(m_seg, off + 8, s_fcs);
    wm16(m_seg, off + 10, (u16)s_fdp); wm16(m_seg, off + 12, s_fds);
    return 14;
}

static u32 fldenv(u32 off)
{
    u16 tw;
    int i;
    if (opsz == 4) {
        s_cw = (u16)rm32(m_seg, off); s_sw = (u16)rm32(m_seg, off + 4); tw = (u16)rm32(m_seg, off + 8);
    } else {
        s_cw = rm16(m_seg, off); s_sw = rm16(m_seg, off + 2); tw = rm16(m_seg, off + 4);
    }
    s_top = (s_sw >> 11) & 7;
    for (i = 0; i < 8; i++) s_empty[i] = ((tw >> (i * 2)) & 3) == 3;
    return opsz == 4 ? 28 : 14;
}

static void fpu_exec(int op)
{
    int reg, i;
    s32 iv;
    double v;
    if (cpu.cr0 & 0x0C) fault(7, 0);            /* EM or TS */
    modrm();
    reg = m_reg;
    i = m_rm;
    if (m_mod != 3) {
        switch (op) {
        case 0xD8: farith_st0(reg, rd_f32()); break;
        case 0xDA: farith_st0(reg, (double)(s32)rm32(m_seg, m_off)); break;
        case 0xDC: farith_st0(reg, rd_f64(m_off)); break;
        case 0xDE: farith_st0(reg, (double)(s16)rm16(m_seg, m_off)); break;
        case 0xD9:
            switch (reg) {
            case 0: v = rd_f32(); fpush(v); break;
            case 2: wr_f32(st_get(0)); break;
            case 3: wr_f32(st_get(0)); fpop(); break;
            case 4: fldenv(m_off); break;
            case 5: s_cw = rm16(m_seg, m_off); break;
            case 6: fstenv(m_off); s_cw |= 0x3F; break;
            case 7: wm16(m_seg, m_off, s_cw); break;
            default: UD();
            }
            break;
        case 0xDB:
            switch (reg) {
            case 0: fpush((double)(s32)rm32(m_seg, m_off)); break;
            case 2: case 3:
                if (!to_int(st_get(0), 2147483648.0, &iv)) iv = (s32)0x80000000;
                wm32(m_seg, m_off, (u32)iv);
                if (reg == 3) fpop();
                break;
            case 5: v = rd_f80(m_off); fpush(v); break;
            case 7: wr_f80(m_off, st_get(0)); fpop(); break;
            default: UD();
            }
            break;
        case 0xDD:
            switch (reg) {
            case 0: v = rd_f64(m_off); fpush(v); break;
            case 2: wr_f64(m_off, st_get(0)); break;
            case 3: wr_f64(m_off, st_get(0)); fpop(); break;
            case 4: {                           /* frstor */
                u32 o = m_off + fldenv(m_off);
                int k;
                for (k = 0; k < 8; k++) {
                    int empty = s_empty[(s_top + k) & 7];
                    ST(k) = rd_f80(o + k * 10);
                    s_empty[(s_top + k) & 7] = (u8)empty;
                }
                break;
            }
            case 6: {                           /* fnsave */
                u32 o = m_off + fstenv(m_off);
                int k;
                for (k = 0; k < 8; k++) wr_f80(o + k * 10, ST(k));
                fpu_reset();
                break;
            }
            case 7: wm16(m_seg, m_off, fpu_sw()); break;
            default: UD();
            }
            break;
        case 0xDF:
            switch (reg) {
            case 0: fpush((double)(s16)rm16(m_seg, m_off)); break;
            case 2: case 3:
                if (!to_int(st_get(0), 32768.0, &iv)) iv = -32768;
                wm16(m_seg, m_off, (u16)iv);
                if (reg == 3) fpop();
                break;
            case 4: v = rd_bcd(); fpush(v); break;
            case 5: v = rd_i64(); fpush(v); break;
            case 6: wr_bcd(st_get(0)); fpop(); break;
            case 7: wr_i64(st_get(0)); fpop(); break;
            default: UD();
            }
            break;
        }
        return;
    }

    /* register forms */
    switch (op) {
    case 0xD8: farith_st0(reg, st_get(i)); break;
    case 0xDC: case 0xDE:
        if (reg == 2 || reg == 3) {             /* fcom/fcomp aliases, DE D9 = fcompp */
            fcompare(st_get(0), st_get(i));
            if (op == 0xDE) { if (i == 1 && reg == 3) { fpop(); fpop(); } else UD(); }
            else if (reg == 3) fpop();
            break;
        }
        {
            double a = st_get(i), b = st_get(0), r;
            switch (reg) {
            case 0: r = a + b; break;
            case 1: r = a * b; break;
            case 4: r = b - a; break;           /* fsubr st(i),st0 : st0 - st(i) */
            case 5: r = a - b; break;           /* fsub  st(i),st0 : st(i) - st0 */
            case 6: if (a == 0.0) s_sw |= SW_ZE; r = b / a; break;
            default: if (b == 0.0) s_sw |= SW_ZE; r = a / b; break;
            }
            st_set(i, r);
            if (op == 0xDE) fpop();
        }
        break;
    case 0xD9:
        switch (reg) {
        case 0: v = st_get(i); fpush(v); break;
        case 1: v = st_get(0); st_set(0, st_get(i)); st_set(i, v); break;
        case 2: break;                          /* fnop */
        case 3: v = st_get(0); st_set(i, v); fpop(); break;   /* fstp1 alias */
        case 4:
            switch (i) {
            case 0: st_set(0, -st_get(0)); break;
            case 1: st_set(0, fabs(st_get(0))); break;
            case 4: fcompare(st_get(0), 0.0); break;
            case 5: fxam(); break;
            default: UD();
            }
            break;
        case 5: {
            static const double k[7] = { 1.0, 3.32192809488736234787, 1.44269504088896340736,
                3.14159265358979323846, 0.30102999566398119521, 0.69314718055994530942, 0.0 };
            if (i == 7) UD();
            fpush(k[i]);
            break;
        }
        case 6:
            switch (i) {
            case 0: st_set(0, pow(2.0, st_get(0)) - 1.0); break;
            case 1: v = st_get(1) * (log(st_get(0)) / log(2.0)); fpop(); st_set(0, v); break;
            case 2: st_set(0, tan(st_get(0))); fpush(1.0); s_sw &= ~SW_C2; break;
            case 3: v = atan2(st_get(1), st_get(0)); fpop(); st_set(0, v); break;
            case 4: {
                int e;
                double a = st_get(0), f;
                if (a == 0.0) { s_sw |= SW_ZE; st_set(0, -(DBL_MAX * 2.0)); fpush(a); break; }
                f = frexp(a, &e);
                st_set(0, (double)(e - 1));
                fpush(f * 2.0);
                break;
            }
            case 5: fprem(1); break;
            case 6: s_top = (s_top - 1) & 7; break;
            case 7: s_top = (s_top + 1) & 7; break;
            }
            break;
        case 7:
            switch (i) {
            case 0: fprem(0); break;
            case 1: v = st_get(1) * (log(st_get(0) + 1.0) / log(2.0)); fpop(); st_set(0, v); break;
            case 2: v = st_get(0); if (v < 0) s_sw |= SW_IE; st_set(0, sqrt(v)); break;
            case 3: v = st_get(0); st_set(0, sin(v)); fpush(cos(v)); s_sw &= ~SW_C2; break;
            case 4: st_set(0, fround(st_get(0))); break;
            case 5: st_set(0, ldexp(st_get(0), (int)(st_get(1) < 0 ? ceil(st_get(1)) : floor(st_get(1))))); break;
            case 6: st_set(0, sin(st_get(0))); s_sw &= ~SW_C2; break;
            case 7: st_set(0, cos(st_get(0))); s_sw &= ~SW_C2; break;
            }
            break;
        }
        break;
    case 0xDA:
        if (reg == 5 && i == 1) { fcompare(st_get(0), st_get(1)); fpop(); fpop(); }   /* fucompp */
        else UD();
        break;
    case 0xDB:
        if (reg == 4) {
            if (i == 2) s_sw &= 0x7F00;         /* fnclex */
            else if (i == 3) fpu_reset();       /* fninit */
            /* feni / fdisi / fsetpm: no-ops on a 387 */
        } else UD();
        break;
    case 0xDD:
        switch (reg) {
        case 0: s_empty[(s_top + i) & 7] = 1; break;          /* ffree */
        case 2: st_set(i, st_get(0)); break;                  /* fst st(i) */
        case 3: v = st_get(0); st_set(i, v); fpop(); break;   /* fstp st(i) */
        case 4: fcompare(st_get(0), st_get(i)); break;        /* fucom */
        case 5: fcompare(st_get(0), st_get(i)); fpop(); break; /* fucomp */
        default: UD();
        }
        break;
    case 0xDF:
        if (reg == 4 && i == 0) AX = fpu_sw();                /* fnstsw ax */
        else if (reg == 0) { s_empty[(s_top + i) & 7] = 1; fpop(); }  /* ffreep */
        else UD();
        break;
    }
}

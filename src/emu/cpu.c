/* x86-32-Interpreter, siehe cpu.h.
 *
 * Flags werden verzoegert berechnet: Rechenbefehle merken Art, Operanden
 * und Ergebnis (lop, la, lb, lr, lcf); erst wer Flags liest, rechnet sie
 * aus. x87 rechnet mit double (statt 80 Bit), das reicht fuer das Spiel.
 * Host und Gast sind beide little endian (Windows/PS5 auf x86-64). */
#include "cpu.h"

#include <math.h>
#include <string.h>

enum { LOP_NONE = 0, LOP_ADD, LOP_ADC, LOP_SUB, LOP_SBB, LOP_LOGIC, LOP_INC, LOP_DEC,
       LOP_NEG, LOP_SHL, LOP_SHR, LOP_SAR };

/* ---- Speicher ---- */

static uint32_t fault(Cpu *c, uint32_t a)
{
    if (!c->stop) {
        c->stop = CPU_STOP_FAULT;
        c->fault_addr = a;
    }
    return 0;
}

static inline uint8_t rd8(Cpu *c, uint32_t a)
{
    if (a >= c->mem_size) return (uint8_t)fault(c, a);
    return c->mem[a];
}
static inline uint16_t rd16(Cpu *c, uint32_t a)
{
    uint16_t v;
    if (a >= c->mem_size - 1) return (uint16_t)fault(c, a);
    memcpy(&v, c->mem + a, 2);
    return v;
}
static inline uint32_t rd32(Cpu *c, uint32_t a)
{
    uint32_t v;
    if (a >= c->mem_size - 3) return fault(c, a);
    memcpy(&v, c->mem + a, 4);
    return v;
}
static inline uint64_t rd64(Cpu *c, uint32_t a)
{
    uint64_t v;
    if (a >= c->mem_size - 7) return fault(c, a);
    memcpy(&v, c->mem + a, 8);
    return v;
}
static inline void wr8(Cpu *c, uint32_t a, uint8_t v)
{
    if (a >= c->mem_size) { fault(c, a); return; }
    c->mem[a] = v;
}
static inline void wr16(Cpu *c, uint32_t a, uint16_t v)
{
    if (a >= c->mem_size - 1) { fault(c, a); return; }
    memcpy(c->mem + a, &v, 2);
}
static inline void wr32(Cpu *c, uint32_t a, uint32_t v)
{
    if (a >= c->mem_size - 3) { fault(c, a); return; }
    memcpy(c->mem + a, &v, 4);
}
static inline void wr64(Cpu *c, uint32_t a, uint64_t v)
{
    if (a >= c->mem_size - 7) { fault(c, a); return; }
    memcpy(c->mem + a, &v, 8);
}
static uint32_t rdn(Cpu *c, uint32_t a, int sz)
{
    return sz == 1 ? rd8(c, a) : sz == 2 ? rd16(c, a) : rd32(c, a);
}
static void wrn(Cpu *c, uint32_t a, uint32_t v, int sz)
{
    if (sz == 1) wr8(c, a, (uint8_t)v);
    else if (sz == 2) wr16(c, a, (uint16_t)v);
    else wr32(c, a, v);
}

static inline uint8_t fetch8(Cpu *c)
{
    return rd8(c, c->eip++);
}
static inline uint16_t fetch16(Cpu *c)
{
    uint16_t v = rd16(c, c->eip);
    c->eip += 2;
    return v;
}
static inline uint32_t fetch32(Cpu *c)
{
    uint32_t v = rd32(c, c->eip);
    c->eip += 4;
    return v;
}

static void push32(Cpu *c, uint32_t v)
{
    c->r[ESP] -= 4;
    wr32(c, c->r[ESP], v);
}
static uint32_t pop32(Cpu *c)
{
    uint32_t v = rd32(c, c->r[ESP]);
    c->r[ESP] += 4;
    return v;
}
static void push16(Cpu *c, uint16_t v)
{
    c->r[ESP] -= 2;
    wr16(c, c->r[ESP], v);
}
static uint16_t pop16(Cpu *c)
{
    uint16_t v = rd16(c, c->r[ESP]);
    c->r[ESP] += 2;
    return v;
}

/* ---- Register ---- */

static inline uint32_t getreg(Cpu *c, int r, int sz)
{
    if (sz == 4) return c->r[r];
    if (sz == 2) return c->r[r] & 0xFFFF;
    return r < 4 ? c->r[r] & 0xFF : (c->r[r - 4] >> 8) & 0xFF;
}
static inline void setreg(Cpu *c, int r, uint32_t v, int sz)
{
    if (sz == 4) c->r[r] = v;
    else if (sz == 2) c->r[r] = (c->r[r] & 0xFFFF0000u) | (v & 0xFFFF);
    else if (r < 4) c->r[r] = (c->r[r] & 0xFFFFFF00u) | (v & 0xFF);
    else c->r[r - 4] = (c->r[r - 4] & 0xFFFF00FFu) | ((v & 0xFF) << 8);
}

static inline uint32_t szmask(int sz) { return sz == 4 ? 0xFFFFFFFFu : sz == 2 ? 0xFFFFu : 0xFFu; }
static inline uint32_t szsign(int sz) { return sz == 4 ? 0x80000000u : sz == 2 ? 0x8000u : 0x80u; }

/* ---- Flags ---- */

static int parity(uint32_t v)
{
    v &= 0xFF;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    return !(v & 1);
}

static uint32_t lazy_flags(const Cpu *c)
{
    uint32_t m = szmask(c->lsz), sb = szsign(c->lsz);
    uint32_t a = c->la & m, b = c->lb & m, r = c->lr & m, f = 0;
    if (!r) f |= F_ZF;
    if (r & sb) f |= F_SF;
    if (parity(r)) f |= F_PF;
    switch (c->lop) {
    case LOP_ADD:
        if (r < a) f |= F_CF;
        if ((a ^ r) & (b ^ r) & sb) f |= F_OF;
        if ((a ^ b ^ r) & 0x10) f |= F_AF;
        break;
    case LOP_ADC:
        if (c->lcf ? r <= a : r < a) f |= F_CF;
        if ((a ^ r) & (b ^ r) & sb) f |= F_OF;
        if ((a ^ b ^ r) & 0x10) f |= F_AF;
        break;
    case LOP_SUB:
        if (a < b) f |= F_CF;
        if ((a ^ b) & (a ^ r) & sb) f |= F_OF;
        if ((a ^ b ^ r) & 0x10) f |= F_AF;
        break;
    case LOP_SBB:
        if (c->lcf ? a <= b : a < b) f |= F_CF;
        if ((a ^ b) & (a ^ r) & sb) f |= F_OF;
        if ((a ^ b ^ r) & 0x10) f |= F_AF;
        break;
    case LOP_LOGIC: break;
    case LOP_INC:
        if (c->lcf) f |= F_CF;
        if (r == sb) f |= F_OF;
        if ((r & 0xF) == 0) f |= F_AF;
        break;
    case LOP_DEC:
        if (c->lcf) f |= F_CF;
        if (r == sb - 1) f |= F_OF;
        if ((r & 0xF) == 0xF) f |= F_AF;
        break;
    case LOP_NEG:
        if (r) f |= F_CF;
        if (r == sb) f |= F_OF;
        if (r & 0xF) f |= F_AF;
        break;
    case LOP_SHL:
        if (c->lcf) f |= F_CF;
        if (((r & sb) != 0) != (c->lcf != 0)) f |= F_OF;
        break;
    case LOP_SHR:
        if (c->lcf) f |= F_CF;
        if (a & sb) f |= F_OF;
        break;
    case LOP_SAR:
        if (c->lcf) f |= F_CF;
        break;
    default: break;
    }
    return f;
}

uint32_t cpu_get_flags(Cpu *c)
{
    if (c->lop) {
        c->flags = (c->flags & ~F_ARITH) | lazy_flags(c);
        c->lop = LOP_NONE;
    }
    return c->flags | 2u;
}

void cpu_set_flags(Cpu *c, uint32_t f)
{
    c->lop = LOP_NONE;
    c->flags = (f & 0x00244FD5u) | 2u;
}

static inline void set_lazy(Cpu *c, int op, int sz, uint32_t a, uint32_t b, uint32_t r)
{
    c->lop = op;
    c->lsz = sz;
    c->la = a;
    c->lb = b;
    c->lr = r;
}

static inline int get_cf(Cpu *c)
{
    switch (c->lop) {
    case LOP_NONE: return (c->flags & F_CF) != 0;
    case LOP_SUB: return (c->la & szmask(c->lsz)) < (c->lb & szmask(c->lsz));
    case LOP_LOGIC: return 0;
    case LOP_INC: case LOP_DEC: case LOP_SHL: case LOP_SHR: case LOP_SAR: return c->lcf != 0;
    case LOP_ADD: return (c->lr & szmask(c->lsz)) < (c->la & szmask(c->lsz));
    default: return (cpu_get_flags(c) & F_CF) != 0;
    }
}

/* Flags mit gesetztem CF/OF (fuer mul, rotate ...) */
static void set_cf_of(Cpu *c, int cf, int of)
{
    uint32_t f = cpu_get_flags(c) & ~(F_CF | F_OF);
    if (cf) f |= F_CF;
    if (of) f |= F_OF;
    c->flags = f;
}

static int cond(Cpu *c, int cc)
{
    int r;
    if (c->lop == LOP_SUB) {
        uint32_t m = szmask(c->lsz), sb = szsign(c->lsz);
        uint32_t a = c->la & m, b = c->lb & m, res = c->lr & m;
        int32_t sa, sbv;
        if (c->lsz == 4) { sa = (int32_t)a; sbv = (int32_t)b; }
        else if (c->lsz == 2) { sa = (int16_t)a; sbv = (int16_t)b; }
        else { sa = (int8_t)a; sbv = (int8_t)b; }
        switch (cc >> 1) {
        case 1: r = a < b; break;
        case 2: r = res == 0; break;
        case 3: r = a <= b; break;
        case 4: r = (res & sb) != 0; break;
        case 6: r = sa < sbv; break;
        case 7: r = sa <= sbv; break;
        default: goto generic;
        }
        return (cc & 1) ? !r : r;
    }
    if (c->lop != LOP_NONE && ((cc >> 1) == 2 || (cc >> 1) == 4)) {
        uint32_t res = c->lr & szmask(c->lsz);
        r = (cc >> 1) == 2 ? res == 0 : (res & szsign(c->lsz)) != 0;
        return (cc & 1) ? !r : r;
    }
    if (c->lop == LOP_LOGIC) {
        uint32_t res = c->lr & szmask(c->lsz);
        int zf = res == 0, sf = (res & szsign(c->lsz)) != 0;
        switch (cc >> 1) {
        case 0: case 1: r = 0; break;
        case 3: r = zf; break;
        case 6: r = sf; break;
        case 7: r = zf || sf; break;
        default: goto generic;
        }
        return (cc & 1) ? !r : r;
    }
generic: {
        uint32_t f = cpu_get_flags(c);
        int cf = (f & F_CF) != 0, zf = (f & F_ZF) != 0, sf = (f & F_SF) != 0, of = (f & F_OF) != 0;
        switch (cc >> 1) {
        case 0: r = of; break;
        case 1: r = cf; break;
        case 2: r = zf; break;
        case 3: r = cf || zf; break;
        case 4: r = sf; break;
        case 5: r = (f & F_PF) != 0; break;
        case 6: r = sf != of; break;
        default: r = zf || (sf != of); break;
        }
        return (cc & 1) ? !r : r;
    }
}

/* ---- ALU ---- */

/* op: 0 add 1 or 2 adc 3 sbb 4 and 5 sub 6 xor 7 cmp; liefert Ergebnis */
static uint32_t alu(Cpu *c, int op, uint32_t a, uint32_t b, int sz)
{
    uint32_t m = szmask(sz), r, cin;
    a &= m;
    b &= m;
    switch (op) {
    case 0: r = (a + b) & m; set_lazy(c, LOP_ADD, sz, a, b, r); return r;
    case 1: r = a | b; set_lazy(c, LOP_LOGIC, sz, a, b, r); return r;
    case 2:
        cin = (uint32_t)get_cf(c);
        r = (a + b + cin) & m;
        set_lazy(c, LOP_ADC, sz, a, b, r);
        c->lcf = cin;
        return r;
    case 3:
        cin = (uint32_t)get_cf(c);
        r = (a - b - cin) & m;
        set_lazy(c, LOP_SBB, sz, a, b, r);
        c->lcf = cin;
        return r;
    case 4: r = a & b; set_lazy(c, LOP_LOGIC, sz, a, b, r); return r;
    case 5:
    case 7: r = (a - b) & m; set_lazy(c, LOP_SUB, sz, a, b, r); return op == 7 ? a : r;
    default: r = a ^ b; set_lazy(c, LOP_LOGIC, sz, a, b, r); return r;
    }
}

static uint32_t inc_dec(Cpu *c, uint32_t a, int sz, int dec)
{
    uint32_t m = szmask(sz), r;
    int cf = get_cf(c);
    r = (dec ? a - 1 : a + 1) & m;
    set_lazy(c, dec ? LOP_DEC : LOP_INC, sz, a, 1, r);
    c->lcf = (uint32_t)cf;
    return r;
}

/* Schiebe-/Rotationsgruppe: op 0 rol 1 ror 2 rcl 3 rcr 4 shl 5 shr 6 sal 7 sar */
static uint32_t shift(Cpu *c, int op, uint32_t a, unsigned n, int sz)
{
    uint32_t m = szmask(sz), sb = szsign(sz), r;
    int bits = sz * 8;
    n &= 31;
    a &= m;
    if (!n) return a;
    switch (op) {
    case 0: {
        unsigned k = n % (unsigned)bits;
        r = k ? ((a << k) | (a >> (bits - k))) & m : a;
        set_cf_of(c, r & 1, ((r & sb) != 0) != ((r & 1) != 0));
        return r;
    }
    case 1: {
        unsigned k = n % (unsigned)bits;
        r = k ? ((a >> k) | (a << (bits - k))) & m : a;
        set_cf_of(c, (r & sb) != 0, ((r ^ (r << 1)) & sb) != 0);
        return r;
    }
    case 2: {
        unsigned k = n % (unsigned)(bits + 1), i;
        int cf = get_cf(c);
        r = a;
        for (i = 0; i < k; i++) {
            int out = (r & sb) != 0;
            r = ((r << 1) | (uint32_t)cf) & m;
            cf = out;
        }
        set_cf_of(c, cf, ((r & sb) != 0) != cf);
        return r;
    }
    case 3: {
        unsigned k = n % (unsigned)(bits + 1), i;
        int cf = get_cf(c), of = ((a & sb) != 0) != cf;
        r = a;
        for (i = 0; i < k; i++) {
            int out = r & 1;
            r = (r >> 1) | (cf ? sb : 0);
            cf = out;
        }
        set_cf_of(c, cf, of);
        return r;
    }
    case 4:
    case 6:
        r = n < 32 ? (a << n) & m : 0;
        set_lazy(c, LOP_SHL, sz, a, n, r);
        c->lcf = n <= (unsigned)bits ? (a >> (bits - n)) & 1 : 0;
        return r;
    case 5:
        r = a >> n;
        set_lazy(c, LOP_SHR, sz, a, n, r);
        c->lcf = (a >> (n - 1)) & 1;
        return r;
    default: {
        int32_t s = sz == 4 ? (int32_t)a : sz == 2 ? (int16_t)a : (int8_t)a;
        r = (uint32_t)(s >> (n > 31 ? 31 : n)) & m;
        set_lazy(c, LOP_SAR, sz, a, n, r);
        c->lcf = (uint32_t)(s >> (n - 1 > 31 ? 31 : n - 1)) & 1;
        return r;
    }
    }
}

/* ---- ModRM ---- */

typedef struct ModRM {
    int mod, reg, rm;
    uint32_t addr;
} ModRM;

static void decode_modrm(Cpu *c, ModRM *m, int seg)
{
    uint8_t b = fetch8(c);
    uint32_t a = 0;
    int def_ss = 0;
    m->mod = b >> 6;
    m->reg = (b >> 3) & 7;
    m->rm = b & 7;
    if (m->mod == 3) return;
    if (m->rm == 4) {
        uint8_t sib = fetch8(c);
        int base = sib & 7, idx = (sib >> 3) & 7, sc = sib >> 6;
        if (base == 5 && m->mod == 0) a = fetch32(c);
        else {
            a = c->r[base];
            if (base == ESP || base == EBP) def_ss = 1;
        }
        if (idx != 4) a += c->r[idx] << sc;
    } else if (m->rm == 5 && m->mod == 0) {
        a = fetch32(c);
    } else {
        a = c->r[m->rm];
        if (m->rm == EBP) def_ss = 1;
    }
    if (m->mod == 1) a += (uint32_t)(int32_t)(int8_t)fetch8(c);
    else if (m->mod == 2) a += fetch32(c);
    (void)def_ss;
    if (seg >= 0) a += c->seg_base[seg];
    m->addr = a;
}

static inline uint32_t rm_read(Cpu *c, const ModRM *m, int sz)
{
    return m->mod == 3 ? getreg(c, m->rm, sz) : rdn(c, m->addr, sz);
}
static inline void rm_write(Cpu *c, const ModRM *m, uint32_t v, int sz)
{
    if (m->mod == 3) setreg(c, m->rm, v, sz);
    else wrn(c, m->addr, v, sz);
}

/* ---- x87 ---- */

#define ST(i) c->fpr[(c->ftop + (i)) & 7]

static void fpush(Cpu *c, double v)
{
    c->ftop = (c->ftop - 1) & 7;
    c->fpr[c->ftop] = v;
    c->ftag[c->ftop] = 0;
}
static double fpop(Cpu *c)
{
    double v = c->fpr[c->ftop];
    c->ftag[c->ftop] = 1;
    c->ftop = (c->ftop + 1) & 7;
    return v;
}

static double f80_load(Cpu *c, uint32_t a)
{
    uint64_t mant = rd64(c, a);
    uint16_t se = rd16(c, a + 8);
    int e = se & 0x7FFF;
    double v;
    if (e == 0 && mant == 0) v = 0.0;
    else if (e == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = ldexp((double)mant, e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}

static void f80_store(Cpu *c, uint32_t a, double v)
{
    uint64_t mant = 0;
    uint16_t se = 0;
    if (signbit(v)) { se = 0x8000; v = -v; }
    if (isnan(v)) { se |= 0x7FFF; mant = 0xC000000000000000ull; }
    else if (isinf(v)) { se |= 0x7FFF; mant = 0x8000000000000000ull; }
    else if (v != 0.0) {
        int e;
        double fr = frexp(v, &e);          /* v = fr * 2^e, fr in [0.5, 1) */
        mant = (uint64_t)ldexp(fr, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    wr64(c, a, mant);
    wr16(c, a + 8, se);
}

static double fround(Cpu *c, double v)
{
    switch ((c->fcw >> 10) & 3) {
    case 0: {
        double r = floor(v + 0.5);
        if (r - v == 0.5 && fmod(r, 2.0) != 0.0) r -= 1.0;     /* zur geraden Zahl */
        return r;
    }
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return v < 0 ? ceil(v) : floor(v);
    }
}

static int64_t fist(Cpu *c, double v, int bits)
{
    double r = fround(c, v);
    double lim = ldexp(1.0, bits - 1);
    if (isnan(r) || r >= lim || r < -lim) return bits == 64 ? INT64_MIN : (bits == 32 ? INT32_MIN : INT16_MIN);
    return (int64_t)r;
}

static void fcompare(Cpu *c, double a, double b)
{
    c->fsw = (uint16_t)(c->fsw & ~0x4500u);
    if (isnan(a) || isnan(b)) c->fsw |= 0x4500;
    else if (a < b) c->fsw |= 0x0100;
    else if (a == b) c->fsw |= 0x4000;
}

static void fcomi(Cpu *c, double a, double b)
{
    uint32_t f = cpu_get_flags(c) & ~(F_ZF | F_PF | F_CF | F_OF | F_SF | F_AF);
    if (isnan(a) || isnan(b)) f |= F_ZF | F_PF | F_CF;
    else if (a < b) f |= F_CF;
    else if (a == b) f |= F_ZF;
    c->flags = f;
}

static double farith(int op, double a, double b)
{
    switch (op) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: return a / b;
    default: return b / a;
    }
}

static uint16_t fsw_get(Cpu *c)
{
    return (uint16_t)((c->fsw & ~0x3800u) | ((unsigned)(c->ftop & 7) << 11));
}

static int fpu(Cpu *c, uint8_t op, int seg)
{
    ModRM m;
    int i;
    decode_modrm(c, &m, seg);
    i = m.rm;
    if (m.mod != 3) {
        uint32_t a = m.addr;
        if (op == 0xD8 || op == 0xDA || op == 0xDC || op == 0xDE) {
            double v;
            if (op == 0xD8) { uint32_t t = rd32(c, a); float f; memcpy(&f, &t, 4); v = f; }
            else if (op == 0xDC) { uint64_t t = rd64(c, a); memcpy(&v, &t, 8); }
            else if (op == 0xDA) v = (double)(int32_t)rd32(c, a);
            else v = (double)(int16_t)rd16(c, a);
            if (m.reg == 2 || m.reg == 3) {
                fcompare(c, ST(0), v);
                if (m.reg == 3) fpop(c);
            } else {
                ST(0) = farith(m.reg, ST(0), v);
            }
            return 1;
        }
        switch (op) {
        case 0xD9:
            switch (m.reg) {
            case 0: { uint32_t t = rd32(c, a); float f; memcpy(&f, &t, 4); fpush(c, f); return 1; }
            case 2: case 3: { float f = (float)ST(0); uint32_t t; memcpy(&t, &f, 4); wr32(c, a, t);
                              if (m.reg == 3) fpop(c); return 1; }
            case 4: return 1;                           /* fldenv */
            case 5: c->fcw = rd16(c, a); return 1;
            case 6: {                                   /* fnstenv (28 Bytes) */
                int k;
                for (k = 0; k < 28; k += 4) wr32(c, a + (uint32_t)k, 0);
                wr16(c, a, c->fcw);
                wr16(c, a + 4, fsw_get(c));
                return 1;
            }
            case 7: wr16(c, a, c->fcw); return 1;
            default: return 0;
            }
        case 0xDB:
            switch (m.reg) {
            case 0: fpush(c, (double)(int32_t)rd32(c, a)); return 1;
            case 1: wr32(c, a, (uint32_t)(int32_t)(ST(0) < 0 ? ceil(ST(0)) : floor(ST(0)))); fpop(c); return 1;
            case 2: case 3: wr32(c, a, (uint32_t)fist(c, ST(0), 32)); if (m.reg == 3) fpop(c); return 1;
            case 5: fpush(c, f80_load(c, a)); return 1;
            case 7: f80_store(c, a, ST(0)); fpop(c); return 1;
            default: return 0;
            }
        case 0xDD:
            switch (m.reg) {
            case 0: { uint64_t t = rd64(c, a); double d; memcpy(&d, &t, 8); fpush(c, d); return 1; }
            case 1: wr64(c, a, (uint64_t)(int64_t)ST(0)); fpop(c); return 1;
            case 2: case 3: { uint64_t t; double d = ST(0); memcpy(&t, &d, 8); wr64(c, a, t);
                              if (m.reg == 3) fpop(c); return 1; }
            case 4: return 1;                           /* frstor: nicht noetig */
            case 6: { int k; for (k = 0; k < 108; k += 4) wr32(c, a + (uint32_t)k, 0);
                      wr16(c, a, c->fcw); wr16(c, a + 4, fsw_get(c)); return 1; }
            case 7: wr16(c, a, fsw_get(c)); return 1;
            default: return 0;
            }
        case 0xDF:
            switch (m.reg) {
            case 0: fpush(c, (double)(int16_t)rd16(c, a)); return 1;
            case 2: case 3: wr16(c, a, (uint16_t)fist(c, ST(0), 16)); if (m.reg == 3) fpop(c); return 1;
            case 5: fpush(c, (double)(int64_t)rd64(c, a)); return 1;
            case 7: wr64(c, a, (uint64_t)fist(c, ST(0), 64)); fpop(c); return 1;
            default: return 0;
            }
        default: return 0;
        }
    }
    /* Registerformen */
    switch (op) {
    case 0xD8:
        if (m.reg == 2 || m.reg == 3) {
            fcompare(c, ST(0), ST(i));
            if (m.reg == 3) fpop(c);
        } else ST(0) = farith(m.reg, ST(0), ST(i));
        return 1;
    case 0xD9:
        switch (m.reg) {
        case 0: { double v = ST(i); fpush(c, v); return 1; }
        case 1: { double t = ST(0); ST(0) = ST(i); ST(i) = t; return 1; }
        case 2: return 1;                               /* fnop */
        case 3: ST(i) = ST(0); fpop(c); return 1;       /* fstp1 */
        case 4:
            switch (i) {
            case 0: ST(0) = -ST(0); return 1;
            case 1: ST(0) = fabs(ST(0)); return 1;
            case 4: fcompare(c, ST(0), 0.0); return 1;
            case 5: {
                double v = ST(0);
                c->fsw = (uint16_t)(c->fsw & ~0x4700u);
                if (signbit(v)) c->fsw |= 0x0200;
                if (c->ftag[c->ftop]) c->fsw |= 0x4100;
                else if (isnan(v)) c->fsw |= 0x0100;
                else if (isinf(v)) c->fsw |= 0x0500;
                else if (v == 0.0) c->fsw |= 0x4000;
                else c->fsw |= 0x0400;
                return 1;
            }
            default: return 0;
            }
        case 5: {
            static const double K[7] = {1.0, 3.32192809488736234787, 1.44269504088896340736,
                                        3.14159265358979323846, 0.30102999566398119521,
                                        0.69314718055994530942, 0.0};
            if (i == 7) return 0;
            fpush(c, K[i]);
            return 1;
        }
        case 6:
            switch (i) {
            case 0: ST(0) = pow(2.0, ST(0)) - 1.0; return 1;
            case 1: { double x = ST(0); fpop(c); ST(0) = ST(0) * log2(x); return 1; }
            case 2: ST(0) = tan(ST(0)); fpush(c, 1.0); c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1;
            case 3: { double x = ST(0); fpop(c); ST(0) = atan2(ST(0), x); return 1; }
            case 4: { int e; double v = ST(0), fr = frexp(v, &e);
                      ST(0) = (double)(e - 1); fpush(c, fr * 2.0); return 1; }
            case 5: { double r = remainder(ST(0), ST(1)); ST(0) = r; c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1; }
            case 6: c->ftop = (c->ftop - 1) & 7; return 1;
            case 7: c->ftop = (c->ftop + 1) & 7; return 1;
            default: return 0;
            }
        default:
            switch (i) {
            case 0: { double r = fmod(ST(0), ST(1)); ST(0) = r; c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1; }
            case 1: { double x = ST(0); fpop(c); ST(0) = ST(0) * log2(x + 1.0); return 1; }
            case 2: ST(0) = sqrt(ST(0)); return 1;
            case 3: { double v = ST(0); ST(0) = sin(v); fpush(c, cos(v)); c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1; }
            case 4: ST(0) = fround(c, ST(0)); return 1;
            case 5: { double s = ST(1); ST(0) = ldexp(ST(0), (int)(s < 0 ? ceil(s) : floor(s))); return 1; }
            case 6: ST(0) = sin(ST(0)); c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1;
            default: ST(0) = cos(ST(0)); c->fsw = (uint16_t)(c->fsw & ~0x0400u); return 1;
            }
        }
    case 0xDA:
        if (m.reg == 5 && i == 1) {                     /* fucompp */
            fcompare(c, ST(0), ST(1));
            fpop(c);
            fpop(c);
            return 1;
        }
        if (m.reg < 4) {                                /* fcmovb/e/be/u */
            static const int CC[4] = {2, 4, 6, 10};
            if (cond(c, CC[m.reg])) ST(0) = ST(i);
            return 1;
        }
        return 0;
    case 0xDB:
        if (m.reg < 4) {                                /* fcmovnb/ne/nbe/nu */
            static const int CC[4] = {3, 5, 7, 11};
            if (cond(c, CC[m.reg])) ST(0) = ST(i);
            return 1;
        }
        if (m.reg == 4) {
            if (i == 2) { c->fsw &= 0x7F00; return 1; }                 /* fclex */
            if (i == 3) {                                               /* finit */
                int k;
                c->fcw = 0x037F; c->fsw = 0; c->ftop = 0;
                for (k = 0; k < 8; k++) c->ftag[k] = 1;
                return 1;
            }
            return 1;
        }
        if (m.reg == 5 || m.reg == 6) { fcomi(c, ST(0), ST(i)); return 1; }
        return 0;
    case 0xDC:
        switch (m.reg) {
        case 0: ST(i) = ST(i) + ST(0); return 1;
        case 1: ST(i) = ST(i) * ST(0); return 1;
        case 2: fcompare(c, ST(0), ST(i)); return 1;
        case 3: fcompare(c, ST(0), ST(i)); fpop(c); return 1;
        case 4: ST(i) = ST(0) - ST(i); return 1;
        case 5: ST(i) = ST(i) - ST(0); return 1;
        case 6: ST(i) = ST(0) / ST(i); return 1;
        default: ST(i) = ST(i) / ST(0); return 1;
        }
    case 0xDD:
        switch (m.reg) {
        case 0: c->ftag[(c->ftop + i) & 7] = 1; return 1;
        case 2: ST(i) = ST(0); return 1;
        case 3: ST(i) = ST(0); fpop(c); return 1;
        case 4: fcompare(c, ST(0), ST(i)); return 1;
        case 5: fcompare(c, ST(0), ST(i)); fpop(c); return 1;
        default: return 0;
        }
    case 0xDE:
        switch (m.reg) {
        case 0: ST(i) = ST(i) + ST(0); fpop(c); return 1;
        case 1: ST(i) = ST(i) * ST(0); fpop(c); return 1;
        case 3: if (i == 1) { fcompare(c, ST(0), ST(1)); fpop(c); fpop(c); return 1; } return 0;
        case 4: ST(i) = ST(0) - ST(i); fpop(c); return 1;
        case 5: ST(i) = ST(i) - ST(0); fpop(c); return 1;
        case 6: ST(i) = ST(0) / ST(i); fpop(c); return 1;
        case 7: ST(i) = ST(i) / ST(0); fpop(c); return 1;
        default: return 0;
        }
    case 0xDF:
        if (m.reg == 4 && i == 0) { setreg(c, EAX, fsw_get(c), 2); return 1; }
        if (m.reg == 5 || m.reg == 6) { fcomi(c, ST(0), ST(i)); fpop(c); return 1; }
        return 0;
    default: return 0;
    }
}

/* ---- Stringbefehle ---- */

static void string_op(Cpu *c, uint8_t op, int sz, int rep, int seg)
{
    int d = (cpu_get_flags(c) & F_DF) ? -sz : sz;
    uint32_t src_base = seg >= 0 ? c->seg_base[seg] : 0;
    for (;;) {
        if (rep && c->r[ECX] == 0) return;
        switch (op) {
        case 0xA4: case 0xA5:
            if (rep && d > 0 && sz == 4 && c->r[ECX] > 4 && src_base == 0) {
                uint32_t n = c->r[ECX] * 4, s = c->r[ESI], t = c->r[EDI];
                if (cpu_ok(c, s, n) && cpu_ok(c, t, n) && (t + n <= s || s + n <= t || t <= s)) {
                    memmove(c->mem + t, c->mem + s, n);
                    c->r[ESI] += n;
                    c->r[EDI] += n;
                    c->r[ECX] = 0;
                    return;
                }
            }
            wrn(c, c->r[EDI], rdn(c, c->r[ESI] + src_base, sz), sz);
            c->r[ESI] += (uint32_t)d;
            c->r[EDI] += (uint32_t)d;
            break;
        case 0xAA: case 0xAB:
            if (rep && d > 0 && sz == 4 && c->r[ECX] > 4 && cpu_ok(c, c->r[EDI], c->r[ECX] * 4)) {
                uint32_t k, v = c->r[EAX], n = c->r[ECX];
                uint8_t *p = c->mem + c->r[EDI];
                for (k = 0; k < n; k++) memcpy(p + 4 * k, &v, 4);
                c->r[EDI] += n * 4;
                c->r[ECX] = 0;
                return;
            }
            if (rep && d > 0 && sz == 1 && cpu_ok(c, c->r[EDI], c->r[ECX])) {
                memset(c->mem + c->r[EDI], (int)(c->r[EAX] & 0xFF), c->r[ECX]);
                c->r[EDI] += c->r[ECX];
                c->r[ECX] = 0;
                return;
            }
            wrn(c, c->r[EDI], c->r[EAX], sz);
            c->r[EDI] += (uint32_t)d;
            break;
        case 0xAC: case 0xAD:
            setreg(c, EAX, rdn(c, c->r[ESI] + src_base, sz), sz);
            c->r[ESI] += (uint32_t)d;
            break;
        case 0xA6: case 0xA7: {
            uint32_t a = rdn(c, c->r[ESI] + src_base, sz), b = rdn(c, c->r[EDI], sz);
            alu(c, 7, a, b, sz);
            c->r[ESI] += (uint32_t)d;
            c->r[EDI] += (uint32_t)d;
            break;
        }
        default: {          /* scas */
            uint32_t b = rdn(c, c->r[EDI], sz);
            alu(c, 7, c->r[EAX], b, sz);
            c->r[EDI] += (uint32_t)d;
            break;
        }
        }
        if (c->stop) return;
        if (!rep) return;
        c->r[ECX]--;
        if (op == 0xA6 || op == 0xA7 || op == 0xAE || op == 0xAF) {
            int zf = cond(c, 4);
            if (rep == 1 && !zf) return;      /* repe */
            if (rep == 2 && zf) return;       /* repne */
        }
    }
}

/* ---- Hauptschleife ---- */

void cpu_init(Cpu *c, uint8_t *mem, uint32_t size)
{
    int k;
    memset(c, 0, sizeof *c);
    c->mem = mem;
    c->mem_size = size;
    c->flags = 0x202;
    c->fcw = 0x037F;
    for (k = 0; k < 8; k++) c->ftag[k] = 1;
    c->seg_sel[SEG_CS] = 0x1B;
    c->seg_sel[SEG_DS] = c->seg_sel[SEG_ES] = c->seg_sel[SEG_SS] = 0x23;
    c->seg_sel[SEG_FS] = 0x3B;
}

static int step(Cpu *c);

uint32_t *cpu_prof;
uint32_t cpu_ftol_addr;
uint32_t cpu_hook_addr, cpu_hook_addr2;
uint32_t cpu_call_hook[CPU_CALL_HOOKS];

/* __ftol: ST0 abschneidend nach EDX:EAX, ST0 entfernen, ret. Das Original
 * setzt dafuer kurz das Steuerwort um (fstcw/fldcw/fistp/fldcw/leave);
 * Flags danach wertet kein Aufrufer aus. */
static void ftol_native(Cpu *c)
{
    double v = ST(0), t = v < 0 ? ceil(v) : floor(v);
    int64_t r = (isnan(t) || t >= 9223372036854775808.0 || t < -9223372036854775808.0) ? INT64_MIN : (int64_t)t;
    fpop(c);
    c->r[EAX] = (uint32_t)r;
    c->r[EDX] = (uint32_t)((uint64_t)r >> 32);
    c->eip = pop32(c);
}

int cpu_run(Cpu *c, uint32_t budget)
{
    c->stop = CPU_STOP_NONE;
    while (budget--) {
        if (c->eip >= CPU_THUNK_BASE) {
            c->stop = c->eip == CPU_RETURN_MAGIC ? CPU_STOP_RETURN : CPU_STOP_THUNK;
            break;
        }
        if ((c->eip == cpu_hook_addr && cpu_hook_addr) || (c->eip == cpu_hook_addr2 && cpu_hook_addr2)) {
            c->stop = CPU_STOP_HOOK;
            break;
        }
        if (c->eip == cpu_ftol_addr && cpu_ftol_addr) {
            ftol_native(c);
            c->icount++;
            continue;
        }
        c->start_eip = c->eip;
        if (cpu_prof && c->eip - 0x400000u < 0x70000u) cpu_prof[c->eip - 0x400000u]++;
        if (!step(c)) {
            if (!c->stop) c->stop = CPU_STOP_UNDEF;
        }
        c->icount++;
        if (c->stop) break;
    }
    return c->stop;
}

static uint32_t imm_sz(Cpu *c, int sz)
{
    return sz == 1 ? fetch8(c) : sz == 2 ? fetch16(c) : fetch32(c);
}

static uint32_t sext(uint32_t v, int sz)
{
    return sz == 1 ? (uint32_t)(int32_t)(int8_t)v : sz == 2 ? (uint32_t)(int32_t)(int16_t)v : v;
}

static int step(Cpu *c)
{
    int osz = 4, rep = 0, seg = -1;
    uint8_t op;
    ModRM m;
    for (;;) {
        op = fetch8(c);
        switch (op) {
        case 0x66: osz = 2; continue;
        case 0x67: return 0;                    /* 16-Bit-Adressen: nicht unterstuetzt */
        case 0xF2: rep = 2; continue;
        case 0xF3: rep = 1; continue;
        case 0xF0: continue;
        case 0x26: seg = SEG_ES; continue;
        case 0x2E: seg = SEG_CS; continue;
        case 0x36: seg = SEG_SS; continue;
        case 0x3E: seg = SEG_DS; continue;
        case 0x64: seg = SEG_FS; continue;
        case 0x65: seg = SEG_GS; continue;
        default: break;
        }
        break;
    }
    if (c->stop) return 1;

    if (op < 0x40 && (op & 7) < 6) {            /* ALU-Gruppe */
        int aop = op >> 3, sz = (op & 1) ? osz : 1;
        switch (op & 7) {
        case 0: case 1: {
            uint32_t r;
            decode_modrm(c, &m, seg);
            r = alu(c, aop, rm_read(c, &m, sz), getreg(c, m.reg, sz), sz);
            if (aop != 7) rm_write(c, &m, r, sz);
            return 1;
        }
        case 2: case 3: {
            uint32_t r;
            decode_modrm(c, &m, seg);
            r = alu(c, aop, getreg(c, m.reg, sz), rm_read(c, &m, sz), sz);
            if (aop != 7) setreg(c, m.reg, r, sz);
            return 1;
        }
        case 4: {
            uint32_t r = alu(c, aop, c->r[EAX], fetch8(c), 1);
            if (aop != 7) setreg(c, EAX, r, 1);
            return 1;
        }
        default: {
            uint32_t r = alu(c, aop, c->r[EAX], imm_sz(c, osz), osz);
            if (aop != 7) setreg(c, EAX, r, osz);
            return 1;
        }
        }
    }

    switch (op) {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        push32(c, c->seg_sel[op >> 3]);
        return 1;
    case 0x07: case 0x17: case 0x1F:
        c->seg_sel[op >> 3] = (uint16_t)pop32(c);
        return 1;
    case 0x0F: break;
    case 0x27: case 0x2F: {                     /* daa / das */
        uint32_t f = cpu_get_flags(c), al = c->r[EAX] & 0xFF, oal = al;
        int cf = (f & F_CF) != 0, ncf = 0;
        f &= ~(F_CF | F_AF);
        if ((al & 0xF) > 9 || (cpu_get_flags(c) & F_AF)) {
            al = op == 0x27 ? al + 6 : al - 6;
            f |= F_AF;
            ncf = cf || (op == 0x27 ? al > 0xFF : oal < 6);
        }
        if (oal > 0x99 || cf) {
            al = op == 0x27 ? al + 0x60 : al - 0x60;
            ncf = 1;
        }
        al &= 0xFF;
        setreg(c, EAX, al, 1);
        f &= ~(F_ZF | F_SF | F_PF);
        if (!al) f |= F_ZF;
        if (al & 0x80) f |= F_SF;
        if (parity(al)) f |= F_PF;
        if (ncf) f |= F_CF;
        c->flags = f;
        return 1;
    }
    case 0x37: case 0x3F: {                     /* aaa / aas */
        uint32_t f = cpu_get_flags(c);
        if ((c->r[EAX] & 0xF) > 9 || (f & F_AF)) {
            if (op == 0x37) { setreg(c, EAX, (c->r[EAX] & 0xFFFF) + 0x106, 2); }
            else { setreg(c, EAX, (c->r[EAX] & 0xFFFF) - 6, 2); setreg(c, 4, ((c->r[EAX] >> 8) - 1) & 0xFF, 1); }
            f |= F_AF | F_CF;
        } else f &= ~(F_AF | F_CF);
        setreg(c, EAX, c->r[EAX] & 0xFF0F, 2);
        c->flags = f;
        return 1;
    }
    default: break;
    }

    if (op == 0x0F) {
        uint8_t o2 = fetch8(c);
        if (o2 >= 0x80 && o2 <= 0x8F) {
            uint32_t d = osz == 4 ? fetch32(c) : sext(fetch16(c), 2);
            if (cond(c, o2 & 15)) c->eip += d;
            return 1;
        }
        if (o2 >= 0x90 && o2 <= 0x9F) {
            decode_modrm(c, &m, seg);
            rm_write(c, &m, (uint32_t)cond(c, o2 & 15), 1);
            return 1;
        }
        if (o2 >= 0x40 && o2 <= 0x4F) {
            uint32_t v;
            decode_modrm(c, &m, seg);
            v = rm_read(c, &m, osz);
            if (cond(c, o2 & 15)) setreg(c, m.reg, v, osz);
            return 1;
        }
        if (o2 >= 0xC8 && o2 <= 0xCF) {
            uint32_t v = c->r[o2 & 7];
            c->r[o2 & 7] = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
            return 1;
        }
        switch (o2) {
        case 0x1F: decode_modrm(c, &m, seg); return 1;          /* nop Ev */
        case 0x31: {                                            /* rdtsc */
            uint64_t t = c->icount * 4;
            c->r[EAX] = (uint32_t)t;
            c->r[EDX] = (uint32_t)(t >> 32);
            return 1;
        }
        case 0xA2: {                                            /* cpuid */
            uint32_t leaf = c->r[EAX];
            if (leaf == 0) {
                c->r[EAX] = 1;
                c->r[EBX] = 0x756E6547; c->r[EDX] = 0x49656E69; c->r[ECX] = 0x6C65746E;
            } else {
                c->r[EAX] = 0x00000633; c->r[EBX] = 0; c->r[ECX] = 0;
                c->r[EDX] = 0x00008001;     /* FPU, CMOV */
            }
            return 1;
        }
        case 0xA3: case 0xAB: case 0xB3: case 0xBB: {           /* bt/bts/btr/btc Ev,Gv */
            uint32_t bit, a, v, mask;
            int kind = o2 == 0xA3 ? 0 : o2 == 0xAB ? 1 : o2 == 0xB3 ? 2 : 3;
            decode_modrm(c, &m, seg);
            bit = getreg(c, m.reg, osz);
            if (m.mod == 3) {
                bit &= (uint32_t)(osz * 8 - 1);
                v = getreg(c, m.rm, osz);
                mask = 1u << bit;
                set_cf_of(c, (v & mask) != 0, (cpu_get_flags(c) & F_OF) != 0);
                if (kind == 1) v |= mask; else if (kind == 2) v &= ~mask; else if (kind == 3) v ^= mask;
                if (kind) setreg(c, m.rm, v, osz);
            } else {
                int32_t sb = osz == 4 ? (int32_t)bit : (int16_t)bit;
                a = m.addr + (uint32_t)((sb >> 3) & ~(osz - 1));
                bit = (uint32_t)sb & (uint32_t)(osz * 8 - 1);
                v = rdn(c, a, osz);
                mask = 1u << bit;
                set_cf_of(c, (v & mask) != 0, (cpu_get_flags(c) & F_OF) != 0);
                if (kind == 1) v |= mask; else if (kind == 2) v &= ~mask; else if (kind == 3) v ^= mask;
                if (kind) wrn(c, a, v, osz);
            }
            return 1;
        }
        case 0xBA: {                                            /* bt* Ev,Ib */
            uint32_t v, mask;
            unsigned bit;
            decode_modrm(c, &m, seg);
            bit = fetch8(c) & (unsigned)(osz * 8 - 1);
            if (m.reg < 4) return 0;
            v = rm_read(c, &m, osz);
            mask = 1u << bit;
            set_cf_of(c, (v & mask) != 0, (cpu_get_flags(c) & F_OF) != 0);
            if (m.reg == 5) v |= mask; else if (m.reg == 6) v &= ~mask; else if (m.reg == 7) v ^= mask;
            if (m.reg != 4) rm_write(c, &m, v, osz);
            return 1;
        }
        case 0xA4: case 0xA5: case 0xAC: case 0xAD: {          /* shld / shrd */
            unsigned n;
            uint32_t d, s, r;
            int bits = osz * 8;
            decode_modrm(c, &m, seg);
            n = ((o2 & 1) ? c->r[ECX] : fetch8(c)) & 31;
            if (!n) return 1;
            d = rm_read(c, &m, osz);
            s = getreg(c, m.reg, osz);
            if (o2 <= 0xA5) {
                uint64_t w = ((uint64_t)d << bits) | s;
                r = (uint32_t)((w << n) >> bits) & szmask(osz);
                set_lazy(c, LOP_SHL, osz, d, n, r);
                c->lcf = (d >> (bits - n)) & 1;
            } else {
                uint64_t w = ((uint64_t)s << bits) | d;
                r = (uint32_t)(w >> n) & szmask(osz);
                set_lazy(c, LOP_SHR, osz, d, n, r);
                c->lcf = (d >> (n - 1)) & 1;
            }
            rm_write(c, &m, r, osz);
            return 1;
        }
        case 0xAF: {
            int64_t r;
            decode_modrm(c, &m, seg);
            if (osz == 4) {
                r = (int64_t)(int32_t)c->r[m.reg] * (int32_t)rm_read(c, &m, 4);
                c->r[m.reg] = (uint32_t)r;
                set_cf_of(c, r != (int32_t)r, r != (int32_t)r);
            } else {
                r = (int64_t)(int16_t)getreg(c, m.reg, 2) * (int16_t)rm_read(c, &m, 2);
                setreg(c, m.reg, (uint32_t)r, 2);
                set_cf_of(c, r != (int16_t)r, r != (int16_t)r);
            }
            return 1;
        }
        case 0xB0: case 0xB1: {                                 /* cmpxchg */
            int sz = o2 == 0xB0 ? 1 : osz;
            uint32_t v;
            decode_modrm(c, &m, seg);
            v = rm_read(c, &m, sz);
            alu(c, 7, c->r[EAX], v, sz);
            if ((c->r[EAX] & szmask(sz)) == v) rm_write(c, &m, getreg(c, m.reg, sz), sz);
            else setreg(c, EAX, v, sz);
            return 1;
        }
        case 0xC0: case 0xC1: {                                 /* xadd */
            int sz = o2 == 0xC0 ? 1 : osz;
            uint32_t d, s;
            decode_modrm(c, &m, seg);
            d = rm_read(c, &m, sz);
            s = getreg(c, m.reg, sz);
            rm_write(c, &m, alu(c, 0, d, s, sz), sz);
            setreg(c, m.reg, d, sz);
            return 1;
        }
        case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
            int ssz = (o2 & 1) ? 2 : 1;
            uint32_t v;
            decode_modrm(c, &m, seg);
            v = rm_read(c, &m, ssz);
            if (o2 >= 0xBE) v = sext(v, ssz);
            setreg(c, m.reg, v, osz);
            return 1;
        }
        case 0xBC: case 0xBD: {                                 /* bsf / bsr */
            uint32_t v;
            uint32_t f;
            decode_modrm(c, &m, seg);
            v = rm_read(c, &m, osz);
            f = cpu_get_flags(c) & ~F_ZF;
            if (!v) f |= F_ZF;
            else {
                int k;
                if (o2 == 0xBC) { for (k = 0; !(v & (1u << k)); k++) {} }
                else { for (k = osz * 8 - 1; !(v & (1u << k)); k--) {} }
                setreg(c, m.reg, (uint32_t)k, osz);
            }
            c->flags = f;
            return 1;
        }
        default:
            return 0;
        }
    }

    switch (op) {
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
        setreg(c, op & 7, inc_dec(c, getreg(c, op & 7, osz), osz, 0), osz);
        return 1;
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        setreg(c, op & 7, inc_dec(c, getreg(c, op & 7, osz), osz, 1), osz);
        return 1;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57: {
        uint32_t v = c->r[op & 7];
        if (osz == 4) push32(c, v); else push16(c, (uint16_t)v);
        return 1;
    }
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (osz == 4) c->r[op & 7] = pop32(c);
        else setreg(c, op & 7, pop16(c), 2);
        return 1;
    case 0x60: {
        uint32_t sp = c->r[ESP];
        int k;
        for (k = 0; k < 8; k++) push32(c, k == ESP ? sp : c->r[k]);
        return 1;
    }
    case 0x61: {
        int k;
        for (k = 7; k >= 0; k--) {
            uint32_t v = pop32(c);
            if (k != ESP) c->r[k] = v;
        }
        return 1;
    }
    case 0x68: push32(c, imm_sz(c, osz)); return 1;
    case 0x6A: push32(c, sext(fetch8(c), 1)); return 1;
    case 0x69: case 0x6B: {
        int64_t r;
        uint32_t b;
        decode_modrm(c, &m, seg);
        {
            uint32_t a = rm_read(c, &m, osz);
            b = op == 0x6B ? sext(fetch8(c), 1) : imm_sz(c, osz);
            if (osz == 4) {
                r = (int64_t)(int32_t)a * (int32_t)b;
                c->r[m.reg] = (uint32_t)r;
                set_cf_of(c, r != (int32_t)r, r != (int32_t)r);
            } else {
                r = (int64_t)(int16_t)a * (int16_t)b;
                setreg(c, m.reg, (uint32_t)r, 2);
                set_cf_of(c, r != (int16_t)r, r != (int16_t)r);
            }
        }
        return 1;
    }
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76: case 0x77:
    case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        uint32_t d = sext(fetch8(c), 1);
        if (cond(c, op & 15)) c->eip += d;
        return 1;
    }
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int sz = (op & 1) ? osz : 1;
        uint32_t b, r;
        decode_modrm(c, &m, seg);
        b = op == 0x83 ? sext(fetch8(c), 1) : imm_sz(c, sz);
        r = alu(c, m.reg, rm_read(c, &m, sz), b, sz);
        if (m.reg != 7) rm_write(c, &m, r, sz);
        return 1;
    }
    case 0x84: case 0x85: {
        int sz = (op & 1) ? osz : 1;
        decode_modrm(c, &m, seg);
        alu(c, 4, rm_read(c, &m, sz), getreg(c, m.reg, sz), sz);
        return 1;
    }
    case 0x86: case 0x87: {
        int sz = (op & 1) ? osz : 1;
        uint32_t a, b;
        decode_modrm(c, &m, seg);
        a = rm_read(c, &m, sz);
        b = getreg(c, m.reg, sz);
        rm_write(c, &m, b, sz);
        setreg(c, m.reg, a, sz);
        return 1;
    }
    case 0x88: case 0x89: {
        int sz = (op & 1) ? osz : 1;
        decode_modrm(c, &m, seg);
        rm_write(c, &m, getreg(c, m.reg, sz), sz);
        return 1;
    }
    case 0x8A: case 0x8B: {
        int sz = (op & 1) ? osz : 1;
        decode_modrm(c, &m, seg);
        setreg(c, m.reg, rm_read(c, &m, sz), sz);
        return 1;
    }
    case 0x8C:
        decode_modrm(c, &m, seg);
        rm_write(c, &m, c->seg_sel[m.reg < 6 ? m.reg : 0], m.mod == 3 ? osz : 2);
        return 1;
    case 0x8D:
        decode_modrm(c, &m, -1);
        setreg(c, m.reg, m.addr, osz);
        return 1;
    case 0x8E:
        decode_modrm(c, &m, seg);
        if (m.reg < 6 && m.reg != SEG_FS && m.reg != SEG_GS) c->seg_sel[m.reg] = (uint16_t)rm_read(c, &m, 2);
        return 1;
    case 0x8F: {
        uint32_t v = osz == 4 ? pop32(c) : pop16(c);
        decode_modrm(c, &m, seg);
        rm_write(c, &m, v, osz);
        return 1;
    }
    case 0x90: return 1;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
        uint32_t a = getreg(c, EAX, osz), b = getreg(c, op & 7, osz);
        setreg(c, EAX, b, osz);
        setreg(c, op & 7, a, osz);
        return 1;
    }
    case 0x98:
        if (osz == 4) c->r[EAX] = sext(c->r[EAX] & 0xFFFF, 2);
        else setreg(c, EAX, sext(c->r[EAX] & 0xFF, 1), 2);
        return 1;
    case 0x99:
        if (osz == 4) c->r[EDX] = (c->r[EAX] & 0x80000000u) ? 0xFFFFFFFFu : 0;
        else setreg(c, EDX, (c->r[EAX] & 0x8000) ? 0xFFFF : 0, 2);
        return 1;
    case 0x9B: return 1;                        /* fwait */
    case 0x9C:
        if (osz == 4) push32(c, cpu_get_flags(c));
        else push16(c, (uint16_t)cpu_get_flags(c));
        return 1;
    case 0x9D:
        cpu_set_flags(c, osz == 4 ? pop32(c) : (cpu_get_flags(c) & 0xFFFF0000u) | pop16(c));
        return 1;
    case 0x9E: {
        uint32_t f = cpu_get_flags(c);
        c->flags = (f & ~0xD5u) | ((c->r[EAX] >> 8) & 0xD5u);
        return 1;
    }
    case 0x9F:
        setreg(c, 4, cpu_get_flags(c) & 0xFF, 1);
        return 1;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int sz = (op & 1) ? osz : 1;
        uint32_t a = fetch32(c) + (seg >= 0 ? c->seg_base[seg] : 0);
        if (op <= 0xA1) setreg(c, EAX, rdn(c, a, sz), sz);
        else wrn(c, a, c->r[EAX], sz);
        return 1;
    }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7: case 0xAA: case 0xAB: case 0xAC: case 0xAD:
    case 0xAE: case 0xAF:
        string_op(c, op, (op & 1) ? osz : 1, rep, seg);
        return 1;
    case 0xA8: alu(c, 4, c->r[EAX], fetch8(c), 1); return 1;
    case 0xA9: alu(c, 4, c->r[EAX], imm_sz(c, osz), osz); return 1;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        setreg(c, op & 7, fetch8(c), 1);
        return 1;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        setreg(c, op & 7, imm_sz(c, osz), osz);
        return 1;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int sz = (op & 1) ? osz : 1;
        unsigned n;
        decode_modrm(c, &m, seg);
        n = op <= 0xC1 ? fetch8(c) : op <= 0xD1 ? 1u : (c->r[ECX] & 0xFF);
        rm_write(c, &m, shift(c, m.reg, rm_read(c, &m, sz), n, sz), sz);
        return 1;
    }
    case 0xC2: {
        uint16_t n = fetch16(c);
        c->eip = pop32(c);
        c->r[ESP] += n;
        return 1;
    }
    case 0xC3:
        c->eip = pop32(c);
        return 1;
    case 0xC6: case 0xC7: {
        int sz = (op & 1) ? osz : 1;
        decode_modrm(c, &m, seg);
        rm_write(c, &m, imm_sz(c, sz), sz);
        return 1;
    }
    case 0xC8: {
        uint16_t n = fetch16(c);
        uint8_t lvl = fetch8(c);
        uint32_t fp;
        push32(c, c->r[EBP]);
        fp = c->r[ESP];
        if (lvl) {
            int k;
            for (k = 1; k < lvl; k++) {
                c->r[EBP] -= 4;
                push32(c, rd32(c, c->r[EBP]));
            }
            push32(c, fp);
        }
        c->r[EBP] = fp;
        c->r[ESP] -= n;
        return 1;
    }
    case 0xC9:
        c->r[ESP] = c->r[EBP];
        c->r[EBP] = pop32(c);
        return 1;
    case 0xCC:
        c->stop = CPU_STOP_INT;
        return 1;
    case 0xCD:
        fetch8(c);
        c->stop = CPU_STOP_INT;
        return 1;
    case 0xD4: {                                /* aam */
        uint8_t b = fetch8(c), al = (uint8_t)c->r[EAX];
        if (!b) { c->stop = CPU_STOP_DIV0; return 1; }
        setreg(c, EAX, ((uint32_t)(al / b) << 8) | (al % b), 2);
        alu(c, 1, c->r[EAX] & 0xFF, 0, 1);
        return 1;
    }
    case 0xD5: {                                /* aad */
        uint8_t b = fetch8(c);
        uint32_t v = ((c->r[EAX] >> 8) & 0xFF) * b + (c->r[EAX] & 0xFF);
        setreg(c, EAX, v & 0xFF, 2);
        alu(c, 1, v & 0xFF, 0, 1);
        return 1;
    }
    case 0xD6:                                  /* salc */
        setreg(c, EAX, get_cf(c) ? 0xFF : 0, 1);
        return 1;
    case 0xD7:                                  /* xlat */
        setreg(c, EAX, rd8(c, c->r[EBX] + (c->r[EAX] & 0xFF) + (seg >= 0 ? c->seg_base[seg] : 0)), 1);
        return 1;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF:
        return fpu(c, op, seg);
    case 0xE0: case 0xE1: case 0xE2: {
        uint32_t d = sext(fetch8(c), 1);
        int zf;
        c->r[ECX]--;
        zf = op == 0xE2 ? 0 : cond(c, 4);
        if (c->r[ECX] != 0 && (op == 0xE2 || (op == 0xE1 ? zf : !zf))) c->eip += d;
        return 1;
    }
    case 0xE3: {
        uint32_t d = sext(fetch8(c), 1);
        if (c->r[ECX] == 0) c->eip += d;
        return 1;
    }
    case 0xE8: {
        uint32_t d = fetch32(c);
        push32(c, c->eip);
        c->eip += d;
        if ((c->eip == cpu_call_hook[0] || c->eip == cpu_call_hook[1] || c->eip == cpu_call_hook[2]) && !c->stop)
            c->stop = CPU_STOP_HOOK;
        return 1;
    }
    case 0xE9: { uint32_t d = fetch32(c); c->eip += d; return 1; }
    case 0xEB: { uint32_t d = sext(fetch8(c), 1); c->eip += d; return 1; }
    case 0xF4: c->stop = CPU_STOP_HLT; return 1;
    case 0xF5: { uint32_t f = cpu_get_flags(c); c->flags = f ^ F_CF; return 1; }
    case 0xF6: case 0xF7: {
        int sz = (op & 1) ? osz : 1;
        uint32_t v;
        decode_modrm(c, &m, seg);
        v = rm_read(c, &m, sz);
        switch (m.reg) {
        case 0: case 1: alu(c, 4, v, imm_sz(c, sz), sz); return 1;
        case 2: rm_write(c, &m, ~v, sz); return 1;
        case 3: {
            uint32_t r = (0u - v) & szmask(sz);
            set_lazy(c, LOP_NEG, sz, 0, v, r);
            rm_write(c, &m, r, sz);
            return 1;
        }
        case 4: case 5: {                       /* mul / imul */
            if (sz == 1) {
                uint32_t r;
                if (m.reg == 4) { r = (c->r[EAX] & 0xFF) * v; set_cf_of(c, r > 0xFF, r > 0xFF); }
                else {
                    int32_t s = (int8_t)c->r[EAX] * (int8_t)v;
                    r = (uint32_t)s;
                    set_cf_of(c, s != (int8_t)s, s != (int8_t)s);
                }
                setreg(c, EAX, r, 2);
            } else if (sz == 2) {
                uint32_t r;
                int hi;
                if (m.reg == 4) { r = (c->r[EAX] & 0xFFFF) * v; hi = (r >> 16) != 0; }
                else { int32_t s = (int16_t)c->r[EAX] * (int16_t)v; r = (uint32_t)s; hi = s != (int16_t)s; }
                setreg(c, EAX, r, 2);
                setreg(c, EDX, r >> 16, 2);
                set_cf_of(c, hi, hi);
            } else {
                uint64_t r;
                int hi;
                if (m.reg == 4) { r = (uint64_t)c->r[EAX] * v; hi = (r >> 32) != 0; }
                else { int64_t s = (int64_t)(int32_t)c->r[EAX] * (int32_t)v; r = (uint64_t)s; hi = s != (int32_t)s; }
                c->r[EAX] = (uint32_t)r;
                c->r[EDX] = (uint32_t)(r >> 32);
                set_cf_of(c, hi, hi);
            }
            return 1;
        }
        default: {                              /* div / idiv */
            if (!v) { c->stop = CPU_STOP_DIV0; return 1; }
            if (sz == 1) {
                uint32_t a = c->r[EAX] & 0xFFFF;
                if (m.reg == 6) {
                    uint32_t q = a / v;
                    if (q > 0xFF) { c->stop = CPU_STOP_DIV0; return 1; }
                    setreg(c, EAX, ((a % v) << 8) | q, 2);
                } else {
                    int32_t sa = (int16_t)a, sv = (int8_t)v, q = sa / sv;
                    if (q != (int8_t)q) { c->stop = CPU_STOP_DIV0; return 1; }
                    setreg(c, EAX, (((uint32_t)(sa % sv) & 0xFF) << 8) | ((uint32_t)q & 0xFF), 2);
                }
            } else if (sz == 2) {
                uint32_t a = ((c->r[EDX] & 0xFFFF) << 16) | (c->r[EAX] & 0xFFFF);
                if (m.reg == 6) {
                    uint32_t q = a / v;
                    if (q > 0xFFFF) { c->stop = CPU_STOP_DIV0; return 1; }
                    setreg(c, EAX, q, 2);
                    setreg(c, EDX, a % v, 2);
                } else {
                    int32_t sa = (int32_t)a, sv = (int16_t)v, q = sa / sv;
                    if (q != (int16_t)q) { c->stop = CPU_STOP_DIV0; return 1; }
                    setreg(c, EAX, (uint32_t)q, 2);
                    setreg(c, EDX, (uint32_t)(sa % sv), 2);
                }
            } else {
                uint64_t a = ((uint64_t)c->r[EDX] << 32) | c->r[EAX];
                if (m.reg == 6) {
                    uint64_t q = a / v;
                    if (q > 0xFFFFFFFFull) { c->stop = CPU_STOP_DIV0; return 1; }
                    c->r[EAX] = (uint32_t)q;
                    c->r[EDX] = (uint32_t)(a % v);
                } else {
                    int64_t sa = (int64_t)a, sv = (int32_t)v, q;
                    if (sv == -1 && sa == INT64_MIN) { c->stop = CPU_STOP_DIV0; return 1; }
                    q = sa / sv;
                    if (q != (int32_t)q) { c->stop = CPU_STOP_DIV0; return 1; }
                    c->r[EAX] = (uint32_t)q;
                    c->r[EDX] = (uint32_t)(sa % sv);
                }
            }
            return 1;
        }
        }
    }
    case 0xF8: cpu_get_flags(c); c->flags &= ~F_CF; return 1;
    case 0xF9: cpu_get_flags(c); c->flags |= F_CF; return 1;
    case 0xFA: c->flags &= ~F_IF; return 1;
    case 0xFB: c->flags |= F_IF; return 1;
    case 0xFC: c->flags &= ~F_DF; return 1;
    case 0xFD: c->flags |= F_DF; return 1;
    case 0xFE: {
        decode_modrm(c, &m, seg);
        if (m.reg > 1) return 0;
        rm_write(c, &m, inc_dec(c, rm_read(c, &m, 1), 1, m.reg), 1);
        return 1;
    }
    case 0xFF: {
        uint32_t v;
        decode_modrm(c, &m, seg);
        switch (m.reg) {
        case 0: case 1:
            rm_write(c, &m, inc_dec(c, rm_read(c, &m, osz), osz, m.reg), osz);
            return 1;
        case 2:
            v = rm_read(c, &m, 4);
            push32(c, c->eip);
            c->eip = v;
            return 1;
        case 4:
            c->eip = rm_read(c, &m, 4);
            return 1;
        case 6:
            v = rm_read(c, &m, osz);
            if (osz == 4) push32(c, v); else push16(c, (uint16_t)v);
            return 1;
        default: return 0;
        }
    }
    default:
        return 0;
    }
}

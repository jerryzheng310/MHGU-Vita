// Guest CPU state (AArch32) and helpers used by recompiled code.
//
// Guest memory is NOT a host window any more and there is no GUEST_BASE: each mapped guest region is a real
// sceKernelAllocMemBlock USER_RW block behind "aot_memory.h" (implemented by src/platform/vita/aot_memory.c),
// a guest address is not a native address, and an alias view shares its backing under a reference count. The
// GUEST_BASE macro itself is deleted rather than set to 0, so any later caller has to go through the bridge
// instead of silently getting an identity mapping. Recompiled code still reaches memory through the LD / ST
// macros only, so the guest's 32-bit address arithmetic wraps exactly as on hardware, and an address that was
// never mapped is a fatal bridge error instead of a wild pointer into the process.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "aot_memory.h"  // real memory bridge: mapping, size-aware copies, pins, atomics, fatal reporter

typedef struct __attribute__((aligned(16))) Cpu {
    uint32_t r[16];          // 0: r0-r14 (r13 sp, r14 lr); r[15] unused (pc reads are constants)
    uint32_t pc;             // 64: target of an indirect branch, for rt_dispatch
    uint32_t nf, zf, cf, vf; // 68: APSR flags, each 0 or 1
    uint32_t qf;             // 84: sticky saturation flag
    uint32_t ge;             // 88: GE[3:0] (parallel add/sub, SEL)
    uint32_t fpscr;          // 92: guest FPSCR (rounding mode, FZ, DN, cumulative flags; NZCV of the last VCMP)
    uint32_t tpidruro;       // 96: TPIDRURO (Horizon: the thread's TLS block)
    uint32_t tpidrurw;       // 100: TPIDRURW (user read/write thread register)
    uint32_t excl_addr;      // 104: exclusive monitor address (~0: open)
    uint32_t _pad0;
    uint64_t excl_val;       // 112: value loaded by the last exclusive load
    void *thread;            // 120: runtime thread object
    uint8_t _pad[256 - 128];
    union {                  // 256: VFP / Advanced SIMD register file: s0-s31 overlay d0-d15, q0-q15 = d pairs
        uint64_t d[32];
        uint32_t s[64];
        float f[64];
        double df[32];
        uint8_t b[256];
        uint16_t h[128];
    } v;
} Cpu;

_Static_assert(offsetof(Cpu, pc) == 64, "pc");
_Static_assert(offsetof(Cpu, nf) == 68, "nf");
_Static_assert(offsetof(Cpu, tpidruro) == 96, "tpidruro");
_Static_assert(offsetof(Cpu, v) == 256, "v");

typedef void (*GuestFn)(Cpu *);

// ---- runtime services (runtime/*.c)
void rt_dispatch(Cpu *c);                 // call the function at c->pc
void rt_svc(Cpu *c, uint32_t imm, uint32_t pc);
void rt_bkpt(Cpu *c, uint32_t imm, uint32_t pc) __attribute__((noreturn));
void rt_udf(Cpu *c, uint32_t pc) __attribute__((noreturn));
void rt_thumb(Cpu *c, uint32_t pc) __attribute__((noreturn));
uint64_t rt_ticks(void);

// ---- memory
// These upstream aliases stay for the runtime sources that are not part of this archive (runtime/interp.c);
// the accessors below no longer need them, because a guest access is a sized copy inside the bridge, not a
// native dereference of a rebased address.
typedef uint16_t __attribute__((aligned(1), may_alias)) u16u;
typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
typedef uint64_t __attribute__((aligned(1), may_alias)) u64u;
typedef float __attribute__((aligned(1), may_alias)) f32u;
typedef double __attribute__((aligned(1), may_alias)) f64u;
typedef uint8_t __attribute__((may_alias)) u8a;

// Raw address translation is legal ONLY inside a span the calling thread explicitly opened with
// mhgu_aot_borrow_open: with no bias to add or subtract, an address outside this thread's pins cannot be
// translated, and the bridge says so fatally instead of returning a pointer nothing owns.
#define G2H(a) mhgu_aot_g2h((uint32_t)(a))
#define H2G(p) mhgu_aot_h2g_raw((const void *)(p))

// Every access is checked, and a failure is fatal with the real guest address, width and native code: a load
// never yields 0 and a store is never skipped. Width is in bytes (1 / 2 / 4 / 8), the address and the value
// are evaluated exactly once, and the copy goes through the region that owns each guest byte -- so a wide
// access crossing two adjacent (but physically discontiguous) regions is still copied correctly, and no
// unaligned native access is ever attempted.
static inline void aot_mem_check(uint32_t guest, uint32_t width, int code, const char *op) {
    if (__builtin_expect(code != 0, 0)) mhgu_aot_fatal(guest, width, code, op);
}
static inline uint8_t aot_ld8(uint32_t a) { uint8_t v; aot_mem_check(a, 1u, mhgu_aot_ld(a, &v, 1u), "ld8"); return v; }
static inline uint16_t aot_ld16(uint32_t a) { uint16_t v; aot_mem_check(a, 2u, mhgu_aot_ld(a, &v, 2u), "ld16"); return v; }
static inline uint32_t aot_ld32(uint32_t a) { uint32_t v; aot_mem_check(a, 4u, mhgu_aot_ld(a, &v, 4u), "ld32"); return v; }
static inline uint64_t aot_ld64(uint32_t a) { uint64_t v; aot_mem_check(a, 8u, mhgu_aot_ld(a, &v, 8u), "ld64"); return v; }
// Float / double travel as their bit pattern through the same sized copy (memcpy, so no type punning).
static inline float aot_ldf(uint32_t a) { uint32_t u = aot_ld32(a); float f; memcpy(&f, &u, sizeof f); return f; }
static inline double aot_ldd(uint32_t a) { uint64_t u = aot_ld64(a); double d; memcpy(&d, &u, sizeof d); return d; }
static inline void aot_st8(uint32_t a, uint8_t x) { aot_mem_check(a, 1u, mhgu_aot_st(a, &x, 1u), "st8"); }
static inline void aot_st16(uint32_t a, uint16_t x) { aot_mem_check(a, 2u, mhgu_aot_st(a, &x, 2u), "st16"); }
static inline void aot_st32(uint32_t a, uint32_t x) { aot_mem_check(a, 4u, mhgu_aot_st(a, &x, 4u), "st32"); }
static inline void aot_st64(uint32_t a, uint64_t x) { aot_mem_check(a, 8u, mhgu_aot_st(a, &x, 8u), "st64"); }
static inline void aot_stf(uint32_t a, float x) { uint32_t u; memcpy(&u, &x, sizeof u); aot_mem_check(a, 4u, mhgu_aot_st(a, &u, 4u), "stf"); }
static inline void aot_std(uint32_t a, double x) { uint64_t u; memcpy(&u, &x, sizeof u); aot_mem_check(a, 8u, mhgu_aot_st(a, &u, 8u), "std"); }

#define LD8(a)  aot_ld8((uint32_t)(a))
#define LD16(a) aot_ld16((uint32_t)(a))
#define LD32(a) aot_ld32((uint32_t)(a))
#define LD64(a) aot_ld64((uint32_t)(a))
#define LDF(a)  aot_ldf((uint32_t)(a))
#define LDD(a)  aot_ldd((uint32_t)(a))
#define ST8(a, x)  aot_st8((uint32_t)(a), (uint8_t)(x))
#define ST16(a, x) aot_st16((uint32_t)(a), (uint16_t)(x))
#define ST32(a, x) aot_st32((uint32_t)(a), (uint32_t)(x))
#define ST64(a, x) aot_st64((uint32_t)(a), (uint64_t)(x))
#define STF(a, x)  aot_stf((uint32_t)(a), (float)(x))
#define STD(a, x)  aot_std((uint32_t)(a), (double)(x))

// Function-entry profiler (runtime/fnprof.c, MHGU_FNPROF): one predictable branch per call when off.
extern volatile int g_fnprof;
void fnprof_hit(uint32_t addr, uint32_t lr, uint32_t r0);
// Function hooks (runtime/dispatch.c, fnhook_set): a bit per word of the code region below 0x03000000, set at the
// entry of a hooked function; fnhook_enter runs the hook and returns 1 when the function itself must not run.
extern uint8_t g_fnhook[];
int fnhook_enter(struct Cpu *c, uint32_t addr);
#define FN_ENTER(a) do {                                                                         \
        if (__builtin_expect(g_fnprof, 0)) fnprof_hit(a, c->r[14], c->r[0]);                     \
        if (__builtin_expect((g_fnhook[(a) >> 5] >> (((a) >> 2) & 7)) & 1, 0) && fnhook_enter(c, a)) return; \
    } while (0)

// ---- exclusive monitor (emulated with compare-and-swap on the value the exclusive load saw)
// The monitor itself is untouched: the exclusive load records (address, value), the store closes the monitor
// BEFORE the CAS, and a failed CAS reports failure without inventing an old value (the value the CAS actually
// saw stays in its local and is never written back into a guest register). Only the memory target changed --
// mhgu_aot_atomic_* runs on a pinned span that lies inside one region and is aligned by width in BOTH the
// guest and the native address, with the same orders as before: LDREX acquire, CAS seq_cst.
#define EXCL(N, T)                                                                          \
    static inline uint32_t ldrex##N(Cpu *c, uint32_t a) {                                   \
        T v;                                                                                \
        aot_mem_check(a, (N) / 8u, mhgu_aot_atomic_load(a, (N) / 8u, &v), "ldrex");         \
        c->excl_addr = a;                                                                   \
        c->excl_val = v;                                                                    \
        return (uint32_t)v;                                                                 \
    }                                                                                       \
    static inline uint32_t strex##N(Cpu *c, uint32_t a, uint32_t v) {                       \
        if (c->excl_addr != a) return 1;                                                    \
        c->excl_addr = ~0u;                                                                 \
        T expected = (T)c->excl_val;                                                        \
        T desired = (T)v; int code = mhgu_aot_atomic_cas(a, (N) / 8u, &expected, &desired);                       \
        aot_mem_check(a, (N) / 8u, code < 0 ? code : 0, "strex");                           \
        return code == 0 ? 0u : 1u;   /* 0 = swapped = STREX success; 1 = failed */         \
    }
EXCL(8, uint8_t)
EXCL(16, uint16_t)
EXCL(32, uint32_t)
static inline uint64_t ldrexd(Cpu *c, uint32_t a) {
    uint64_t v;
    aot_mem_check(a, 8u, mhgu_aot_atomic_load(a, 8u, &v), "ldrexd");
    c->excl_addr = a;
    c->excl_val = v;
    return v;
}
static inline uint32_t strexd(Cpu *c, uint32_t a, uint64_t v) {
    if (c->excl_addr != a) return 1;
    c->excl_addr = ~0u;
    uint64_t expected = c->excl_val;
    uint64_t desired = v;
    int code = mhgu_aot_atomic_cas(a, 8u, &expected, &desired);
    aot_mem_check(a, 8u, code < 0 ? code : 0, "strexd");
    return code == 0 ? 0u : 1u;
}
// LDA / STL (ARMv8): acquire load and release store, same as before, on the same pinned and aligned span.
// Generated code passes (width, type, address[, value]); the address and the value are each evaluated once.
static inline uint32_t aot_lda8(uint32_t a) { uint8_t v; aot_mem_check(a, 1u, mhgu_aot_atomic_load(a, 1u, &v), "lda"); return (uint32_t)v; }
static inline uint32_t aot_lda16(uint32_t a) { uint16_t v; aot_mem_check(a, 2u, mhgu_aot_atomic_load(a, 2u, &v), "lda"); return (uint32_t)v; }
static inline uint32_t aot_lda32(uint32_t a) { uint32_t v; aot_mem_check(a, 4u, mhgu_aot_atomic_load(a, 4u, &v), "lda"); return v; }
static inline void aot_stl8(uint32_t a, uint8_t x) { aot_mem_check(a, 1u, mhgu_aot_atomic_store(a, 1u, &x), "stl"); }
static inline void aot_stl16(uint32_t a, uint16_t x) { aot_mem_check(a, 2u, mhgu_aot_atomic_store(a, 2u, &x), "stl"); }
static inline void aot_stl32(uint32_t a, uint32_t x) { aot_mem_check(a, 4u, mhgu_aot_atomic_store(a, 4u, &x), "stl"); }
#define LDA(N, T, a) aot_lda##N((uint32_t)(a))
#define STL(N, T, a, v) aot_stl##N((uint32_t)(a), (T)(v))

// ---- flags
#define COND_EQ (c->zf)
#define COND_NE (!c->zf)
#define COND_CS (c->cf)
#define COND_CC (!c->cf)
#define COND_MI (c->nf)
#define COND_PL (!c->nf)
#define COND_VS (c->vf)
#define COND_VC (!c->vf)
#define COND_HI (c->cf && !c->zf)
#define COND_LS (!c->cf || c->zf)
#define COND_GE (c->nf == c->vf)
#define COND_LT (c->nf != c->vf)
#define COND_GT (!c->zf && c->nf == c->vf)
#define COND_LE (c->zf || c->nf != c->vf)

static inline uint32_t f_adds(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a + b;
    c->nf = r >> 31; c->zf = r == 0; c->cf = r < a; c->vf = ((a ^ r) & (b ^ r)) >> 31;
    return r;
}
static inline uint32_t f_subs(Cpu *c, uint32_t a, uint32_t b) {
    uint32_t r = a - b;
    c->nf = r >> 31; c->zf = r == 0; c->cf = a >= b; c->vf = ((a ^ b) & (a ^ r)) >> 31;
    return r;
}
static inline uint32_t f_adcs(Cpu *c, uint32_t a, uint32_t b) {
    uint64_t w = (uint64_t)a + b + c->cf;
    uint32_t r = (uint32_t)w;
    c->nf = r >> 31; c->zf = r == 0; c->cf = (uint32_t)(w >> 32); c->vf = ((a ^ r) & (b ^ r)) >> 31;
    return r;
}
static inline uint32_t f_sbcs(Cpu *c, uint32_t a, uint32_t b) { return f_adcs(c, a, ~b); }
static inline uint32_t f_nz(Cpu *c, uint32_t r) { c->nf = r >> 31; c->zf = r == 0; return r; }

// ---- shifts (register-specified amounts: ARM uses the bottom byte; LSL/LSR by 32+ give 0, ASR saturates)
static inline uint32_t sh_lsl(uint32_t v, uint32_t s) { s &= 0xFF; return s >= 32 ? 0 : v << s; }
static inline uint32_t sh_lsr(uint32_t v, uint32_t s) { s &= 0xFF; return s >= 32 ? 0 : v >> s; }
static inline uint32_t sh_asr(uint32_t v, uint32_t s) { s &= 0xFF; return (uint32_t)((int32_t)v >> (s >= 32 ? 31 : s)); }
static inline uint32_t sh_ror(uint32_t v, uint32_t s) { s &= 31; return s ? (v >> s) | (v << (32 - s)) : v; }
// ... and with the shifter carry-out (flag-setting logical instructions)
static inline uint32_t shc_lsl(Cpu *c, uint32_t v, uint32_t s) {
    s &= 0xFF;
    if (!s) return v;
    if (s < 32) { c->cf = (v >> (32 - s)) & 1; return v << s; }
    c->cf = s == 32 ? v & 1 : 0;
    return 0;
}
static inline uint32_t shc_lsr(Cpu *c, uint32_t v, uint32_t s) {
    s &= 0xFF;
    if (!s) return v;
    if (s < 32) { c->cf = (v >> (s - 1)) & 1; return v >> s; }
    c->cf = s == 32 ? v >> 31 : 0;
    return 0;
}
static inline uint32_t shc_asr(Cpu *c, uint32_t v, uint32_t s) {
    s &= 0xFF;
    if (!s) return v;
    if (s < 32) { c->cf = ((int32_t)v >> (s - 1)) & 1; return (uint32_t)((int32_t)v >> s); }
    c->cf = v >> 31;
    return (uint32_t)((int32_t)v >> 31);
}
static inline uint32_t shc_ror(Cpu *c, uint32_t v, uint32_t s) {
    s &= 0xFF;
    if (!s) return v;
    uint32_t r = sh_ror(v, s);
    c->cf = r >> 31;
    return r;
}
#define ROR32(v, r) ((uint32_t)(v) >> ((r) & 31) | (uint32_t)(v) << ((32 - ((r) & 31)) & 31))

// ---- misc integer
static inline uint32_t clz32(uint32_t v) { return v ? __builtin_clz(v) : 32; }
static inline uint32_t rbit32(uint32_t v) { return __builtin_bitreverse32(v); }
static inline uint32_t rev16_32(uint32_t v) { return ((v & 0x00ff00ffu) << 8) | ((v >> 8) & 0x00ff00ffu); }
static inline uint32_t revsh32(uint32_t v) { return (uint32_t)(int32_t)(int16_t)(((v & 0xFF) << 8) | ((v >> 8) & 0xFF)); }
static inline uint32_t udiv32(uint32_t a, uint32_t b) { return b ? a / b : 0; }
static inline uint32_t sdiv32(uint32_t a, uint32_t b) {
    if (!b) return 0;
    if ((int32_t)a == INT32_MIN && (int32_t)b == -1) return a;
    return (uint32_t)((int32_t)a / (int32_t)b);
}
static inline uint32_t ssat32(Cpu *c, int64_t v, int n) {  // signed saturate to n bits (1..32)
    int64_t hi = ((int64_t)1 << (n - 1)) - 1, lo = -((int64_t)1 << (n - 1));
    if (v > hi) { c->qf = 1; return (uint32_t)hi; }
    if (v < lo) { c->qf = 1; return (uint32_t)lo; }
    return (uint32_t)v;
}
static inline uint32_t usat32(Cpu *c, int64_t v, int n) {  // unsigned saturate to n bits (0..31)
    int64_t hi = ((int64_t)1 << n) - 1;
    if (v > hi) { c->qf = 1; return (uint32_t)hi; }
    if (v < 0) { c->qf = 1; return 0; }
    return (uint32_t)v;
}
static inline uint32_t qadd32(Cpu *c, uint32_t a, uint32_t b) { return ssat32(c, (int64_t)(int32_t)a + (int32_t)b, 32); }
static inline uint32_t qsub32(Cpu *c, uint32_t a, uint32_t b) { return ssat32(c, (int64_t)(int32_t)a - (int32_t)b, 32); }
static inline uint32_t sxtb16(uint32_t v) { return ((uint32_t)(int32_t)(int8_t)v & 0xFFFF) | ((uint32_t)(int16_t)(int8_t)(v >> 16) << 16); }
static inline uint32_t uxtb16(uint32_t v) { return v & 0x00FF00FFu; }

// APSR as a word (MRS) and back (MSR APSR_nzcvq / _g)
static inline uint32_t apsr_get(Cpu *c) {
    return (c->nf << 31) | (c->zf << 30) | (c->cf << 29) | (c->vf << 28) | (c->qf << 27) | ((c->ge & 15) << 16) | 0x10;
}
static inline void apsr_set(Cpu *c, uint32_t v, int nzcvq, int g) {
    if (nzcvq) { c->nf = v >> 31; c->zf = (v >> 30) & 1; c->cf = (v >> 29) & 1; c->vf = (v >> 28) & 1; c->qf = (v >> 27) & 1; }
    if (g) c->ge = (v >> 16) & 15;
}

// CRC32 / CRC32C (ARMv8): acc updated with the low `bytes` bytes of v, reflected polynomial tables in simd_int.c
extern const uint32_t rt_crc32_tab[256], rt_crc32c_tab[256];
static inline uint32_t crc32_n(uint32_t acc, uint32_t v, int bytes, const uint32_t *tab) {
    for (int i = 0; i < bytes; i++) acc = tab[(acc ^ (v >> (8 * i))) & 0xFF] ^ (acc >> 8);
    return acc;
}

// Parallel add / subtract and friends (rare in game code: out of line, runtime/simd_int.c)
uint32_t rt_parallel(Cpu *c, uint32_t op, uint32_t a, uint32_t b);
uint32_t rt_sel(Cpu *c, uint32_t a, uint32_t b);
uint32_t rt_usad8(uint32_t a, uint32_t b);

// ---- VFP (scalar floating point), runtime/vfp.h
#include "vfp.h"

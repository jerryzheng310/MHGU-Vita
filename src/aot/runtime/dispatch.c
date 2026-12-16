// Guest address -> recompiled function lookup, and the host (HLE) function registry.
// Ported from MHGURecomp runtime/dispatch.c (MIT License, Copyright (c) 2026 Rokk); adapted to the
// Vita AOT slice: real static tables and hook/profiler symbols, a real HLE registry, no interpreter
// and no Forge/cheats trampolines.  Those optional entries are not linked and never run here.
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "gamelib.h"
#include "kernel.h"
#include "platform.h"
#include "trace.h"  // bounded diagnostic: the last HLE calls before a crash (ux0:data/mhxx/trace.log)

typedef struct { const uint32_t *addrs; const GuestFn *fns; uint32_t count, lo, hi; } FnTable;
static FnTable tables[2];

// HLE functions live at fake addresses HLE_BASE + 16 * i
#define MAX_HLE 8192
typedef struct { const char *name; HostFn fn; } HleSlot;
static HleSlot hle_slots[MAX_HLE];
static int hle_count;
static pthread_mutex_t hle_lock = PTHREAD_MUTEX_INITIALIZER;

// Overrides of recompiled guest functions (by address)
#define MAX_OVERRIDE 1024
static struct { uint32_t addr; HostFn fn; const char *name; } overrides[MAX_OVERRIDE];
static int override_count;

// Host implementations registered by name (HLE_FUNC).  The linker brackets the hle_impls section;
// the empty local entry keeps that section (and __start/__stop) present before any real HLE
// implementation is added.  No unbound name is turned into a default success.
typedef struct { const char *name; HostFn fn; } HleImplEntry;
extern const HleImplEntry __start_hle_impls[], __stop_hle_impls[];
__attribute__((used, section("hle_impls"))) static const HleImplEntry hle_empty_impl = {NULL, NULL};

HostFn hle_lookup_impl(const char *name) {
    const char *skip = getenv("MHGU_HLE_SKIP");  // debugging: disable HLE for names containing this
    if (skip && *skip && strstr(name, skip)) return NULL;
    const HleImplEntry *start = __start_hle_impls, *stop = __stop_hle_impls;
    __asm__("" : "+r"(start), "+r"(stop));  // separate objects: keep the compiler from reasoning about them
    for (const HleImplEntry *p = start; p < stop; p++)
        if (p->name && !strcmp(p->name, name)) return p->fn;
    return NULL;
}

uint32_t hle_register(const char *name, HostFn fn) {
    if (name == NULL || fn == NULL) FATAL("hle_register: NULL name or implementation\n");
    pthread_mutex_lock(&hle_lock);
    for (int i = 0; i < hle_count; i++)
        if (!strcmp(hle_slots[i].name, name)) { pthread_mutex_unlock(&hle_lock); return HLE_BASE + 16u * i; }
    if (hle_count == MAX_HLE) { pthread_mutex_unlock(&hle_lock); FATAL("too many HLE stubs\n"); }
    char *copy = strdup(name);
    if (copy == NULL) { pthread_mutex_unlock(&hle_lock); FATAL("out of memory for an HLE name\n"); }
    hle_slots[hle_count].name = copy;
    hle_slots[hle_count].fn = fn;
    uint32_t a = HLE_BASE + 16u * hle_count++;
    pthread_mutex_unlock(&hle_lock);
    return a;
}

/* The name an HLE slot was registered under, or NULL for an address outside the registry.  A diagnostic
 * aid (the unimplemented-stub log): the registry's own record is the authority, and a name that was
 * registered but then overflowed a second, smaller table is still named here. */
const char *hle_slot_name(uint32_t addr) {
    if (addr < HLE_BASE || addr - HLE_BASE >= 16u * (uint32_t)hle_count) return NULL;
    uint32_t i = (addr - HLE_BASE) / 16u;
    const char *name = hle_slots[i].name;
    return name != NULL && name[0] != '\0' ? name : NULL;
}

void hle_override(uint32_t addr, HostFn fn, const char *name) {
    if (fn == NULL) FATAL("hle_override: NULL implementation\n");
    if (override_count == MAX_OVERRIDE) FATAL("too many overrides\n");
    overrides[override_count].addr = addr;
    overrides[override_count].fn = fn;
    overrides[override_count].name = name;
    override_count++;
}

uint32_t guest_sym(const char *name) {
    static struct { const char *name; uint32_t addr; } cache[64];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64 && cache[i].name; i++)
        if (cache[i].name == name) { uint32_t a = cache[i].addr; pthread_mutex_unlock(&m); return a; }
    pthread_mutex_unlock(&m);
    uint32_t a = loader_find_symbol(name);
    if (!a) FATAL("guest symbol %s not found\n", name);
    pthread_mutex_lock(&m);
    for (int i = 0; i < 64; i++) if (!cache[i].name) { cache[i].name = name; cache[i].addr = a; break; }
    pthread_mutex_unlock(&m);
    return a;
}

void dispatch_init(void) {
    const GameLibTables *g = gamelib_tables();
    if (g == NULL) FATAL("dispatch_init: gamelib_load has not run\n");
    uint32_t nm = *g->main_count, ns = *g->sdk_count;
    if (nm == 0u || ns == 0u || g->main_addrs == NULL || g->main_fns == NULL ||
        g->sdk_addrs == NULL || g->sdk_fns == NULL)
        FATAL("dispatch_init: the static game tables are incomplete\n");
    tables[0] = (FnTable){g->main_addrs, g->main_fns, nm, g->main_addrs[0], g->main_addrs[nm - 1]};
    tables[1] = (FnTable){g->sdk_addrs, g->sdk_fns, ns, g->sdk_addrs[0], g->sdk_addrs[ns - 1]};
}

GuestFn dispatch_lookup(uint32_t addr) {
    for (int t = 0; t < 2; t++) {
        FnTable *ft = &tables[t];
        if (addr < ft->lo || addr > ft->hi) continue;
        uint32_t lo = 0, hi = ft->count;
        while (lo < hi) {
            uint32_t mid = (lo + hi) / 2;
            if (ft->addrs[mid] < addr) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ft->count && ft->addrs[lo] == addr) return ft->fns[lo];
    }
    return NULL;
}

uint32_t dispatch_function_at(uint32_t addr, uint32_t *next) {
    FnTable *ft = &tables[addr >= SDK_BASE];
    *next = 0;
    if (!ft->count || addr < ft->lo) return 0;
    uint32_t lo = 0, hi = ft->count;  // the first entry above addr
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        if (ft->addrs[mid] <= addr) lo = mid + 1;
        else hi = mid;
    }
    if (lo < ft->count) *next = ft->addrs[lo];
    return ft->addrs[lo - 1];
}

// ---- function hooks (rt.h): generated code calls fnhook_enter at every entry (cpu.h FN_ENTER).
// The hook table is real; an unset slot returns 0 and runs the recompiled function.  Trampolines and
// interpreted originals belong to the optional Forge/interpreter path and are not linked here.
uint8_t g_fnhook[HLE_BASE >> 5];
#define MAX_HOOKS 1024
static struct { uint32_t addr, detour; } hooks[MAX_HOOKS];
static int nhooks;
static pthread_mutex_t hook_lock = PTHREAD_MUTEX_INITIALIZER;
static __thread uint32_t t_hook_bypass;  // the next entry of this function runs it (the hook's original)

bool fnhook_set(uint32_t addr, uint32_t detour) {
    if (addr >= HLE_BASE || !dispatch_lookup(addr)) {
        LOG("[hook] %08x is not the start of a recompiled function: not hooked\n", addr);
        return false;
    }
    pthread_mutex_lock(&hook_lock);
    int i = 0;
    while (i < nhooks && hooks[i].addr != addr) i++;
    if (i == nhooks) {
        if (nhooks == MAX_HOOKS) {
            pthread_mutex_unlock(&hook_lock);
            LOG("[hook] too many function hooks (%d): %08x is not hooked\n", MAX_HOOKS, addr);
            return false;
        }
        hooks[i].addr = addr;
        __atomic_store_n(&nhooks, nhooks + 1, __ATOMIC_RELEASE);
    }
    __atomic_store_n(&hooks[i].detour, detour, __ATOMIC_RELEASE);
    uint8_t bit = (uint8_t)(1u << ((addr >> 2) & 7));
    if (detour) __atomic_fetch_or(&g_fnhook[addr >> 5], bit, __ATOMIC_RELEASE);
    else __atomic_fetch_and(&g_fnhook[addr >> 5], (uint8_t)~bit, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&hook_lock);
    return true;
}

uint32_t fnhook_get(uint32_t addr) {
    int n = __atomic_load_n(&nhooks, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++)
        if (hooks[i].addr == addr) return __atomic_load_n(&hooks[i].detour, __ATOMIC_ACQUIRE);
    return 0;
}

int fnhook_enter(Cpu *c, uint32_t addr) {
    if (t_hook_bypass == addr) {
        t_hook_bypass = 0;
        return 0;
    }
    uint32_t detour = fnhook_get(addr);
    if (!detour) return 0;
    c->pc = detour;  // (in the function's place: the detour returns to the function's caller)
    rt_dispatch(c);
    return 1;
}

void fnhook_call_original(Cpu *c, uint32_t addr) {
    GuestFn f = dispatch_lookup(addr);
    if (!f) FATAL("hook original: no function at %x (interpreter is not linked)\n", addr);
    t_hook_bypass = addr;
    f(c);
    t_hook_bypass = 0;
}

/* One lookup per indirect guest call, including the fault-report PC.
 * The bridge gives each native thread a stable, non-evicted reader slot.
 * Only its owner uses this cache. Threads without a slot use real TLS. */
extern unsigned mhgu_aot_thread_slot(void);
enum { DCACHE = 128, DISPATCH_SLOTS = 256 };
typedef struct {
    uint32_t pc;
    struct { uint32_t addr; GuestFn fn; } entries[DCACHE];
} DispatchCache;
static DispatchCache dispatch_slots[DISPATCH_SLOTS];
static __thread DispatchCache fallback_cache;

static inline DispatchCache *dispatch_cache(void) {
    unsigned slot = mhgu_aot_thread_slot();
    return slot < DISPATCH_SLOTS ? &dispatch_slots[slot] : &fallback_cache;
}
uint32_t rt_current_dispatch_pc(void) { return dispatch_cache()->pc; }

static GuestFn dispatch_slow(Cpu *c, DispatchCache *cache, unsigned h) {
    uint32_t pc = c->pc;
    if (pc >= HLE_BASE && pc < HLE_BASE + HLE_SIZE) {
        rt_unwind_point();
        int i = (int)((pc - HLE_BASE) / 16);
        char slot_name[16];  // trace only: an unbound slot has no name, so it reports its number
        trace_hle(i >= 0 && i < hle_count && hle_slots[i].name != NULL
                      ? hle_slots[i].name
                      : ((void)snprintf(slot_name, sizeof slot_name, "slot%d", i), slot_name));
        if (i < hle_count && hle_slots[i].fn) return hle_slots[i].fn;
        FATAL("no bound HLE function at %x (slot %d of %d)\n", pc, i, hle_count);
    }
    for (int i = 0; i < override_count; i++)
        if (overrides[i].addr == pc) return overrides[i].fn;
    GuestFn f = dispatch_lookup(pc);
    if (!f) {
        char sym[96];
        uint32_t off = 0;
        bool found = loader_symbol_at(c->r[14], &off, sym, sizeof sym);
        FATAL("no function at %x (lr=%x %s+%x)\n", pc, c->r[14], found ? sym : "?", off);
    }
    cache->entries[h].addr = pc;
    cache->entries[h].fn = f;
    return f;
}

extern void native_resources_spk_release(Cpu *c);

void rt_dispatch(Cpu *c) {
    DispatchCache *cache = dispatch_cache();
    cache->pc = c->pc;
    if (__builtin_expect(c->r[14] == 0xee2798u, 0))
        native_resources_spk_release(c);
    unsigned h = ((c->pc >> 2) ^ (c->pc >> 10)) & (DCACHE - 1);
    GuestFn f = cache->entries[h].addr == c->pc && cache->entries[h].fn
                ? cache->entries[h].fn : dispatch_slow(c, cache, h);
    __attribute__((musttail)) return f(c);
}

void guest_call(Cpu *c, uint32_t addr) {
    uint32_t lr = c->r[14];
    c->r[14] = 0;
    c->pc = addr;
    rt_dispatch(c);
    c->r[14] = lr;
}

// Runtime log sink: the platform registers a writer for its own log file, and every LOG/FATAL
// record reaches both stderr and that file.  Default is NULL, i.e. stderr only -- exactly the
// previous behaviour -- so an entry point that never registers a sink is unchanged.
static void (*g_log_sink)(const char *line);
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;

void rt_log_set_sink(void (*fn)(const char *line)) {
    pthread_mutex_lock(&g_log_lock);
    g_log_sink = fn;
    pthread_mutex_unlock(&g_log_lock);
}

void rt_log_emit(const char *fmt, ...) {
    char buf[512];
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    fputs(buf, stderr);
    pthread_mutex_lock(&g_log_lock);
    if (g_log_sink != NULL) g_log_sink(buf);
    pthread_mutex_unlock(&g_log_lock);
}

// Fatal diagnostics: report the guest CPU state and the last return-address symbol, then abort.
// The guest stack is not scanned here: it is not guaranteed mapped and a fault inside this reporter
// would recurse.  No Linux signal, fixed guest base or desktop backtrace dependency is used.
void rt_fatal_trace(void) {
    Cpu *c = kernel_current_cpu();
    if (c) {
        char sym[96];
        uint32_t off = 0;
        bool found = loader_symbol_at(c->r[14], &off, sym, sizeof sym);
        /* LOG, not fprintf: the guest register dump is the single most valuable line at a
         * boot fault, and it must reach the delivered aot.log, not only the system TTY. */
        /* tpidruro is printed because the SDK reads its TLS block through fixed offsets off this
         * register (nn::os::GetTlsValue at +0x1fc, __nnmusl_ErrnoLocation at +0x1ec); a zero here
         * turns into an anonymous null dereference inside guest code, and this is the only line
         * that tells the two cases apart. */
        LOG("guest: sp=%08x lr=%08x (%s+%x) pc=%08x tpidruro=%08x\n", c->r[13], c->r[14],
            found ? sym : "?", off, c->pc, c->tpidruro);
        for (int i = 0; i < 16; i += 4)
            LOG("  r%-2d %08x  r%-2d %08x  r%-2d %08x  r%-2d %08x\n", i, c->r[i],
                i + 1, c->r[i + 1], i + 2, c->r[i + 2], i + 3, c->r[i + 3]);
    }
    fflush(stderr);
    abort();
}

void rt_udf(Cpu *c, uint32_t pc) {
    (void)c;
    FATAL("undefined instruction / trap at %x\n", pc);
}

void rt_thumb(Cpu *c, uint32_t pc) {
    (void)c;
    FATAL("BLX to Thumb code at %x\n", pc);
}

void rt_bkpt(Cpu *c, uint32_t imm, uint32_t pc) {
    (void)c;
    FATAL("bkpt #%u at %x\n", imm, pc);
}

// ---- function-entry profiler (MHGU_FNPROF=1): counts calls per guest function, prints the top ones every 5 s.
// MHGU_FNTRACE=lo-hi[:n] (hex) instead logs calls of functions in [lo, hi) (the first n, default 2000) with the
// caller and the calling thread.
volatile int g_fnprof;
static uint32_t trace_lo, trace_hi;
static int trace_left = -1;
static bool new_mode;  // (fnnew, below)
void fnprof_init(void) {
    const char *t = getenv("MHGU_FNTRACE");
    if (t) {
        trace_left = 2000;
        if (sscanf(t, "%x-%x:%d", &trace_lo, &trace_hi, &trace_left) >= 2) g_fnprof = 1;
    }
    if (getenv("MHGU_FNPROF")) g_fnprof = 1, trace_left = -1;
}
// TEMPORARY boot-stall diagnostic (remove once the boot stop point is named): fnprof_init() reads the
// environment only, so in a production run g_fnprof stays 0 and the instrument below sleeps.  This
// turns on the counting mode (trace_left < 0) without an environment variable, so the top-20 report
// names the guest function the boot spins in.  It changes no game, HLE or kernel behaviour.
void fnprof_force_counting(void) { g_fnprof = 1, trace_left = -1; }
// The control file's "fntrace <lo> <hi> [n] [r0 lo] [r0 hi]": start tracing calls of [lo, hi) in a running game (n = 0:
// stop); with an r0 range, only calls whose first argument is in it (the methods of one object).
static uint32_t trace_r0_lo, trace_r0_hi;
void fntrace_set(uint32_t lo, uint32_t hi, int n, uint32_t r0_lo, uint32_t r0_hi) {
    trace_lo = lo, trace_hi = hi, trace_left = n, new_mode = false;
    trace_r0_lo = r0_lo, trace_r0_hi = r0_hi;
    g_fnprof = n > 0;
}
// "fnnew <lo> <hi> [learn ms]": functions in [lo, hi) called during the first learn ms (default 3000) are only noted;
// after that, the first call of every other function there is logged once. Finds what an event (a menu choice, a
// scene change) runs for the first time without the per-frame noise of fntrace. "fnnew 0 0" stops.
static uint64_t new_learn_until;
static uint32_t new_seen[1 << 16];
void fnnew_set(uint32_t lo, uint32_t hi, int learn_ms) {
    memset(new_seen, 0, sizeof new_seen);
    trace_lo = lo, trace_hi = hi, trace_left = 0, new_mode = hi > lo;
    new_learn_until = plat_now_ns() + (uint64_t)(learn_ms > 0 ? learn_ms : 3000) * 1000000;
    g_fnprof = new_mode;
}
static void fnnew_hit(uint32_t addr, uint32_t lr, uint32_t r0) {
    if (addr < trace_lo || addr >= trace_hi) return;
    enum { N = 1 << 16 };
    uint32_t h = (addr >> 2) * 2654435761u >> 16;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t k = (h + i) & (N - 1);
        if (new_seen[k] == addr) return;
        if (!new_seen[k]) {
            new_seen[k] = addr;  // (threads may race here; a function logged twice is harmless)
            if (plat_now_ns() >= new_learn_until)
                LOG("[fnnew] t%x %08x from %08x r0=%08x\n", kernel_current_thread_handle(), addr, lr, r0);
            return;
        }
    }
}
void fnprof_hit(uint32_t addr, uint32_t lr, uint32_t r0) {
    if (new_mode) { fnnew_hit(addr, lr, r0); return; }
    if (trace_left >= 0) {
        if (addr >= trace_lo && addr < trace_hi && trace_left > 0 &&
            (trace_r0_hi <= trace_r0_lo || (r0 >= trace_r0_lo && r0 < trace_r0_hi))) {
            trace_left--;
            // Two fields of the object the traced method was called on: a method that answers "not found" because a
            // member was never initialised looks exactly like one whose lookup missed, and these two words separate
            // the two cases without a debugger.  Reads go through the bridge and a failure just reports -1.
            uint32_t f58 = 0xffffffffu, f1c = 0xffffffffu;
            if (r0 != 0u) {
                if (mhgu_aot_read(r0 + 0x58u, 4u, &f58).status != MHGU_AOT_OK) f58 = 0xfffffffeu;
                if (mhgu_aot_read(r0 + 0x1cu, 4u, &f1c).status != MHGU_AOT_OK) f1c = 0xfffffffeu;
            }
            LOG("[fntrace] t%x %08x from %08x r0=%08x [r0+58]=%08x [r0+1c]=%08x\n",
                kernel_current_thread_handle(), addr, lr, r0, f58, f1c);
        }
        return;
    }
    enum { N = 1 << 16 };
    static uint32_t keys[N];
    static uint64_t counts[N];
    static uint64_t last;
    uint32_t h = (addr >> 2) * 2654435761u >> 16;
    for (uint32_t i = 0; i < 64; i++) {
        uint32_t k = (h + i) & (N - 1);
        if (keys[k] == addr) { counts[k]++; break; }
        if (!keys[k]) { keys[k] = addr; counts[k] = 1; break; }
    }
    uint64_t now = plat_now_ns();
    if (now - last > 5000000000ull) {
        last = now;
        for (int j = 0; j < 20; j++) {
            uint64_t best = 0;
            int bi = -1;
            for (int k = 0; k < N; k++) if (counts[k] > best) { best = counts[k]; bi = k; }
            if (bi < 0) break;
            char sym[96];
            uint32_t off = 0;
            bool found = loader_symbol_at(keys[bi], &off, sym, sizeof sym);
            LOG("[fnprof] %08x %10llu %s\n", keys[bi], (unsigned long long)best, found ? sym : "");
            (void)off;
            counts[bi] = 0;
        }
    }
}

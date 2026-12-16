// Run-time support functions of the SDK replaced by host code: integer division (the SDK's compiler-rt versions
// are unrolled loops entered by computed jumps) and the memory / string primitives every subsystem leans on.
#include <string.h>

#include "hle.h"

// ---- 32-bit division (AEABI: quotient in r0, remainder in r1). Division by zero returns 0, as the SDK's
// __aeabi_idiv0 does.
static void udivmod32(Cpu *c) {
    uint32_t n = ARG(0), d = ARG(1);
    c->r[0] = d ? n / d : 0;
    c->r[1] = d ? n % d : 0;
}
static void sdivmod32(Cpu *c) {
    int32_t n = (int32_t)ARG(0), d = (int32_t)ARG(1);
    if (!d) { c->r[0] = c->r[1] = 0; return; }
    if (n == INT32_MIN && d == -1) { c->r[0] = (uint32_t)n; c->r[1] = 0; return; }
    c->r[0] = (uint32_t)(n / d);
    c->r[1] = (uint32_t)(n % d);
}
HLE_SDK("__aeabi_uidiv", __aeabi_uidiv) { udivmod32(c); }
HLE_SDK("__aeabi_uidivmod", __aeabi_uidivmod) { udivmod32(c); }
HLE_SDK("__udivsi3", __udivsi3) { udivmod32(c); }
HLE_SDK("__umodsi3", __umodsi3) { udivmod32(c); c->r[0] = c->r[1]; }
HLE_SDK("__aeabi_idiv", __aeabi_idiv) { sdivmod32(c); }
HLE_SDK("__aeabi_idivmod", __aeabi_idivmod) { sdivmod32(c); }
HLE_SDK("__divsi3", __divsi3) { sdivmod32(c); }
HLE_SDK("__modsi3", __modsi3) { sdivmod32(c); c->r[0] = c->r[1]; }

// ---- 64-bit division (n in r0:r1, d in r2:r3; AEABI: quotient r0:r1, remainder r2:r3)
static void udivmod64(Cpu *c) {
    uint64_t n = ARG64(0), d = ARG64(2), q = d ? n / d : 0, r = d ? n % d : 0;
    c->r[0] = (uint32_t)q; c->r[1] = (uint32_t)(q >> 32);
    c->r[2] = (uint32_t)r; c->r[3] = (uint32_t)(r >> 32);
}
static void sdivmod64(Cpu *c) {
    int64_t n = (int64_t)ARG64(0), d = (int64_t)ARG64(2), q, r;
    if (!d) q = r = 0;
    else if (n == INT64_MIN && d == -1) q = n, r = 0;
    else q = n / d, r = n % d;
    c->r[0] = (uint32_t)q; c->r[1] = (uint32_t)((uint64_t)q >> 32);
    c->r[2] = (uint32_t)r; c->r[3] = (uint32_t)((uint64_t)r >> 32);
}
HLE_SDK("__aeabi_uldivmod", __aeabi_uldivmod) { udivmod64(c); }
HLE_SDK("__aeabi_ldivmod", __aeabi_ldivmod) { sdivmod64(c); }
HLE_SDK("__udivdi3", __udivdi3) { udivmod64(c); }
HLE_SDK("__divdi3", __divdi3) { sdivmod64(c); }
HLE_SDK("__umoddi3", __umoddi3) { udivmod64(c); c->r[0] = c->r[2]; c->r[1] = c->r[3]; }
HLE_SDK("__moddi3", __moddi3) { sdivmod64(c); c->r[0] = c->r[2]; c->r[1] = c->r[3]; }
HLE_SDK("__udivmoddi4", __udivmoddi4) {  // (a, b, uint64_t *rem): rem pointer on the stack
    uint32_t remp = STK(0);
    udivmod64(c);
    if (remp) { ST32(remp, c->r[2]); ST32(remp + 4, c->r[3]); }
}

// ---- memory / strings: guest spans are copied through the bridge, never cast to host pointers
// (debug) MHGU_MEMCPY_WATCH=lo-hi (hex): log copies whose source lies in [lo, hi) (the first 200)
static void memcpy_watch(Cpu *c) {
    static uint32_t lo, hi;
    static int state = -1, n;
    if (state < 0) state = getenv("MHGU_MEMCPY_WATCH") && sscanf(getenv("MHGU_MEMCPY_WATCH"), "%x-%x", &lo, &hi) == 2;
    if (state && ARG(1) >= lo && ARG(1) < hi && n++ < 200)
        LOG("[memcpy] %x <- %x size %x lr %x\n", ARG(0), ARG(1), ARG(2), c->r[14]);
}

#define GUEST_COPY_CHUNK 256u
// Sparse assets often span dozens of views. Batch the checked fallback
// without changing overlap direction or holding pins across guest calls.
#define GUEST_BULK_CHUNK (16u * 1024u)

static void guest_read(uint32_t src, void *dst, uint32_t n) {
    mhgu_aot_result r = mhgu_aot_read(src, n, dst);
    if (r.status != MHGU_AOT_OK)
        FATAL("HLE read %08x+%x failed: status %d platform %d\n", src, n, (int)r.status, r.platform_error);
}
static void guest_write(uint32_t dst, const void *src, uint32_t n) {
    mhgu_aot_result r = mhgu_aot_write(dst, n, src);
    if (r.status != MHGU_AOT_OK)
        FATAL("HLE write %08x+%x failed: status %d platform %d\n", dst, n, (int)r.status, r.platform_error);
}

// Most large movie and asset copies fit a single view on each side. Pin
// both spans for one native memmove. For discontiguous mappings or a full
// borrow table, leave the entire operation to the checked chunk path below.
static bool guest_pin_span(uint32_t addr, uint32_t n, uint32_t perm,
                           mhgu_aot_borrow **pin, void **ptr) {
    mhgu_aot_result r = mhgu_aot_borrow_open(addr, n, perm, pin, ptr);
    if (r.status == MHGU_AOT_OK) return true;
    if (r.status == MHGU_AOT_ERR_RANGE || r.status == MHGU_AOT_ERR_FULL) return false;
    FATAL("HLE pin %08x+%x failed: status %d platform %d\n",
          addr, n, (int)r.status, r.platform_error);
}

static void guest_unpin_span(mhgu_aot_borrow **pin) {
    mhgu_aot_result r = mhgu_aot_borrow_close(pin);
    if (r.status != MHGU_AOT_OK)
        FATAL("HLE unpin failed: status %d platform %d\n", (int)r.status, r.platform_error);
}

// memmove semantics across overlapping guest spans: forward chunks when dst < src, backward chunks otherwise,
// so a write can never clobber a source byte that has not been read yet.
static void guest_memmove(uint32_t dst, uint32_t src, uint32_t n) {
    uint8_t tmp[GUEST_BULK_CHUNK];
    uint64_t d = dst, s = src;
    if (n == 0) return;
    if (n >= 1024u) {
        mhgu_aot_borrow *rd, *wr;
        void *from, *to;
        if (guest_pin_span(src, n, MHGU_AOT_PERM_R, &rd, &from)) {
            bool pinned = guest_pin_span(dst, n, MHGU_AOT_PERM_W, &wr, &to);
            if (pinned) {
                memmove(to, from, n);
                guest_unpin_span(&wr);
            }
            guest_unpin_span(&rd);
            if (pinned) return;
        }
    }
    if (d > s && d < s + n) {
        uint32_t pos = n;
        while (pos != 0) {
            uint32_t chunk = pos > GUEST_BULK_CHUNK ? GUEST_BULK_CHUNK : pos;
            pos -= chunk;
            guest_read(src + pos, tmp, chunk);
            guest_write(dst + pos, tmp, chunk);
        }
    } else {
        uint32_t pos = 0;
        while (pos < n) {
            uint32_t chunk = n - pos > GUEST_BULK_CHUNK ? GUEST_BULK_CHUNK : n - pos;
            guest_read(src + pos, tmp, chunk);
            guest_write(dst + pos, tmp, chunk);
            pos += chunk;
        }
    }
}
static void guest_memset(uint32_t dst, uint32_t value, uint32_t n) {
    uint8_t tmp[GUEST_BULK_CHUNK];
    /* Pinning a fresh hole would allocate a full pool block solely
     * to fill it with zero. The checked bulk path preserves holes and
     * still clears every resident portion of a mixed span. */
    if (n >= 1024u && (uint8_t)value != 0u) {
        mhgu_aot_borrow *wr;
        void *to;
        if (guest_pin_span(dst, n, MHGU_AOT_PERM_W, &wr, &to)) {
            memset(to, (int)value, n);
            guest_unpin_span(&wr);
            return;
        }
    }
    memset(tmp, (int)value, n < sizeof tmp ? n : sizeof tmp);
    while (n != 0) {
        uint32_t chunk = n > GUEST_BULK_CHUNK ? GUEST_BULK_CHUNK : n;
        guest_write(dst, tmp, chunk);
        dst += chunk;
        n -= chunk;
    }
}
static int guest_memcmp(uint32_t a, uint32_t b, uint32_t n) {
    uint8_t x[GUEST_COPY_CHUNK], y[GUEST_COPY_CHUNK];
    while (n != 0) {
        uint32_t chunk = n > GUEST_COPY_CHUNK ? GUEST_COPY_CHUNK : n;
        int r;
        guest_read(a, x, chunk);
        guest_read(b, y, chunk);
        r = memcmp(x, y, chunk);
        if (r != 0) return r < 0 ? -1 : 1;
        a += chunk;
        b += chunk;
        n -= chunk;
    }
    return 0;
}
static uint32_t guest_strlen(uint32_t p) {
    uint32_t n = 0;
    while (LD8(p + n)) n++;
    return n;
}
static int guest_strcmp(uint32_t a, uint32_t b) {
    for (;;) {
        uint8_t x = LD8(a), y = LD8(b);
        if (x != y) return x < y ? -1 : 1;
        if (x == 0) return 0;
        a++;
        b++;
    }
}
static int guest_strncmp(uint32_t a, uint32_t b, uint32_t n) {
    while (n != 0) {
        uint8_t x = LD8(a), y = LD8(b);
        if (x != y) return x < y ? -1 : 1;
        if (x == 0) return 0;
        a++;
        b++;
        n--;
    }
    return 0;
}
static void guest_strcpy(uint32_t dst, uint32_t src) {
    for (;;) {
        uint8_t v = LD8(src);
        ST8(dst, v);
        if (v == 0) return;
        dst++;
        src++;
    }
}

HLE_SDK("memcpy", memcpy) { memcpy_watch(c); guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("memmove", memmove) { guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("memset", memset) { guest_memset(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("memcmp", memcmp) { RET(guest_memcmp(ARG(0), ARG(1), ARG(2))); }
HLE_SDK("strlen", strlen) { RET(guest_strlen(ARG(0))); }
HLE_SDK("strcmp", strcmp) { RET(guest_strcmp(ARG(0), ARG(1))); }
HLE_SDK("strncmp", strncmp) { RET(guest_strncmp(ARG(0), ARG(1), ARG(2))); }
HLE_SDK("strcpy", strcpy) { guest_strcpy(ARG(0), ARG(1)); }
// AEABI forms: (dest, src, n), memset is (dest, n, value), memclr (dest, n); no return value
HLE_SDK("__aeabi_memcpy", __aeabi_memcpy) { memcpy_watch(c); guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memcpy4", __aeabi_memcpy4) { memcpy_watch(c); guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memcpy8", __aeabi_memcpy8) { memcpy_watch(c); guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memmove", __aeabi_memmove) { guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memmove4", __aeabi_memmove4) { guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memmove8", __aeabi_memmove8) { guest_memmove(ARG(0), ARG(1), ARG(2)); }
HLE_SDK("__aeabi_memset", __aeabi_memset) { guest_memset(ARG(0), ARG(2), ARG(1)); }
HLE_SDK("__aeabi_memset4", __aeabi_memset4) { guest_memset(ARG(0), ARG(2), ARG(1)); }
HLE_SDK("__aeabi_memset8", __aeabi_memset8) { guest_memset(ARG(0), ARG(2), ARG(1)); }
HLE_SDK("__aeabi_memclr", __aeabi_memclr) { guest_memset(ARG(0), 0, ARG(1)); }
HLE_SDK("__aeabi_memclr4", __aeabi_memclr4) { guest_memset(ARG(0), 0, ARG(1)); }
HLE_SDK("__aeabi_memclr8", __aeabi_memclr8) { guest_memset(ARG(0), 0, ARG(1)); }

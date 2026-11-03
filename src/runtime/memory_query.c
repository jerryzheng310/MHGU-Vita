/* The compatible-kernel memory-query model (SVC #0x02 QueryMemory).
 *
 * See memory_query.h for WHAT the two VMAs are and WHY the domain exists.  This
 * TU only implements it, and every check here is a real check against the LIVE
 * guest map: nothing is cached from open time except the identity of the stack
 * region, and that identity is re-verified on every query.
 *
 * This TU deliberately does NOT include any backend header, and it calls no libc
 * function at all: the model is a self-contained policy over the guest map, so it
 * carries a tiny bounded reason writer and a byte-zero helper instead of reaching
 * into the entry backend's private set_why()/memset().  That also keeps the model
 * usable from any translation unit (including the portable fixtures) without
 * pulling in the backend family.
 */
#include "memory_query.h"

/* ------------------------------------------------------------------------- */
/* Bounded, dependency-free reason writer.  It never reads or writes past the */
/* caller's buffer, and a NULL/zero buffer simply discards everything.        */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *dst;
    size_t cap;
    size_t used;
} mq_out;

static void mq_out_init(mq_out *out, char *dst, size_t cap)
{
    out->dst = dst;
    out->cap = cap;
    out->used = 0u;
    if (dst != NULL && cap > 0u) {
        dst[0] = '\0';
    }
}

static void mq_out_ch(mq_out *out, char ch)
{
    if (out->dst == NULL || out->cap == 0u) {
        return;
    }
    if (out->used + 1u < out->cap) {
        out->dst[out->used] = ch;
        out->used += 1u;
        out->dst[out->used] = '\0';
    }
}

static void mq_out_text(mq_out *out, const char *text)
{
    while (text != NULL && *text != '\0') {
        mq_out_ch(out, *text);
        text += 1;
    }
}

/* Unsigned decimal, most significant digit first (no sign, no locale). */
static void mq_out_u32(mq_out *out, uint32_t value)
{
    char digits[10];
    uint32_t count = 0u;

    if (value == 0u) {
        mq_out_ch(out, '0');
        return;
    }
    while (value != 0u && count < (uint32_t)sizeof(digits)) {
        digits[count] = (char)('0' + (char)(value % 10u));
        value /= 10u;
        count += 1u;
    }
    while (count > 0u) {
        count -= 1u;
        mq_out_ch(out, digits[count]);
    }
}

/* 0x + exactly eight lower-case hex digits: every address in this model is a
 * 32-bit guest VA, so the width is fixed instead of guessed. */
static void mq_out_hex32(mq_out *out, uint32_t value)
{
    static const char hex[] = "0123456789abcdef";
    int shift;

    mq_out_text(out, "0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        mq_out_ch(out, hex[(value >> (uint32_t)shift) & 0x0Fu]);
    }
}

static void mq_out_u64_range(mq_out *out, uint32_t base, uint32_t len)
{
    mq_out_hex32(out, base);
    mq_out_ch(out, ',');
    mq_out_hex32(out, (uint32_t)((uint64_t)base + (uint64_t)len));
}

/* Zeroes `len` bytes without memcpy/memset.  Both callers pass a struct they own
 * by value, so this is the plain "every byte zero" initialisation the model
 * needs (no padding is interpreted). */
static void mq_zero(void *dst, size_t len)
{
    unsigned char *bytes = (unsigned char *)dst;
    size_t i;

    for (i = 0u; i < len; ++i) {
        bytes[i] = 0u;
    }
}

/* Exactly one GR_REGION_STACK region, or NULL (ambiguous/missing).  The same
 * rule the entry profile's own find_stack() applies, so the model can never
 * describe a stack the runtime would not agree with. */
static const gr_region *mq_find_stack(const gr_map *map, uint32_t *index)
{
    const gr_region *found = NULL;
    uint32_t found_index = 0u;
    size_t i;

    for (i = 0u; i < map->count; ++i) {
        if (map->regions[i].kind != GR_REGION_STACK) {
            continue;
        }
        if (found != NULL) {
            return NULL; /* ambiguous: more than one stack region */
        }
        found = &map->regions[i];
        found_index = (uint32_t)i;
    }
    if (found != NULL && index != NULL) {
        *index = found_index;
    }
    return found;
}

/* Byte membership, computed in 64 bits so an address range that ends exactly at
 * 2^32 cannot wrap; the LAST byte of a VMA is a member and no alignment or
 * "addr+4 inside the region" rule is imposed on a query address. */
static int mq_byte_in(uint32_t addr, uint32_t base, uint32_t len)
{
    return (uint64_t)addr >= (uint64_t)base && (uint64_t)addr < (uint64_t)base + (uint64_t)len;
}

static int mq_ranges_overlap(uint32_t a, uint32_t alen, uint32_t b, uint32_t blen)
{
    return (uint64_t)a < (uint64_t)b + (uint64_t)blen && (uint64_t)b < (uint64_t)a + (uint64_t)alen;
}

/* The free part of the domain must be wholly unused: no backed, declared or
 * otherwise registered region of ANY kind may overlap it, because such a region
 * would mean the domain is not this compatible kernel's to declare free. */
static int mq_free_part_is_empty(const gr_map *map, uint32_t base, uint32_t len, char *why,
                                 size_t why_len)
{
    mq_out out;
    size_t i;

    mq_out_init(&out, why, why_len);
    if (len == 0u) {
        return 1; /* nothing to register below the stack */
    }
    for (i = 0u; i < map->count; ++i) {
        const gr_region *region = &map->regions[i];

        if (mq_ranges_overlap(region->va, region->len, base, len)) {
            mq_out_text(&out, "region '");
            mq_out_text(&out, region->name);
            mq_out_text(&out, "' kind ");
            mq_out_u32(&out, (uint32_t)region->kind);
            mq_out_text(&out, " [");
            mq_out_u64_range(&out, region->va, region->len);
            mq_out_text(&out, ") overlaps the compat-managed free part [");
            mq_out_u64_range(&out, base, len);
            mq_out_text(&out, "); the domain is not declared free");
            return 0;
        }
    }
    return 1;
}

/* The stack region must be the owned, writable, word-tracked, page aligned
 * storage whose top is the launch-policy top and whose base is inside the
 * domain.  A page shape that does not round-trip is refused instead of being
 * rounded into pages this runtime does not back.  When the model was just built
 * the recorded identity IS this region's, so the identity comparison below also
 * validates the model-construction path itself. */
static int mq_stack_identity_ok(const gr_mq_model *model, const gr_region *stack, uint32_t index,
                                char *why, size_t why_len)
{
    mq_out out;
    uint64_t end = (uint64_t)stack->va + (uint64_t)stack->len;

    mq_out_init(&out, why, why_len);
    if (stack->kind != GR_REGION_STACK) {
        mq_out_text(&out, "the resolved stack region is not GR_REGION_STACK");
        return 0;
    }
    if (stack->host == NULL || stack->whost == NULL || stack->known == NULL ||
        stack->epoch == NULL || stack->known_mode != (uint8_t)GR_KNOWN_TRACKED ||
        stack->granule != 4u) {
        mq_out_text(&out, "stack region '");
        mq_out_text(&out, stack->name);
        mq_out_text(&out,
                    "' is not owned writable word-tracked storage with write identity");
        return 0;
    }
    if (stack->len == 0u || (stack->len % GR_MQ_PAGE) != 0u || (stack->va % GR_MQ_PAGE) != 0u) {
        mq_out_text(&out, "stack region [");
        mq_out_u64_range(&out, stack->va, stack->len);
        mq_out_text(&out,
                    ") is not page aligned/sized; no page this runtime does not back is invented");
        return 0;
    }
    if (end != (uint64_t)model->domain_top) {
        mq_out_text(&out, "stack top ");
        mq_out_hex32(&out, (uint32_t)end);
        mq_out_text(&out, " is not the launch-policy top ");
        mq_out_hex32(&out, model->domain_top);
        mq_out_text(&out, " the domain ends at");
        return 0;
    }
    if (stack->va < model->domain_base) {
        mq_out_text(&out, "stack base ");
        mq_out_hex32(&out, stack->va);
        mq_out_text(&out, " is below the compat-managed domain base ");
        mq_out_hex32(&out, model->domain_base);
        return 0;
    }
    if (index != model->stack_index || stack->va != model->stack_va ||
        stack->len != model->stack_len || stack->host != model->stack_host ||
        stack->whost != model->stack_whost || stack->known != model->stack_known ||
        stack->epoch != model->stack_epoch || stack->granule != model->stack_granule ||
        stack->known_mode != model->stack_known_mode) {
        mq_out_text(&out,
                    "the stack region identity changed since the model was built (VA/len/"
                    "backing/knownness/write identity no longer match)");
        return 0;
    }
    return 1;
}

void gr_mq_model_init(gr_mq_model *model, const gr_map *map, uint32_t owner)
{
    const gr_region *stack;
    uint32_t index = 0u;

    if (model == NULL) {
        return;
    }
    mq_zero(model, sizeof(*model));
    model->map = map;
    model->owner = owner;
    model->version = GR_MQ_POLICY_VERSION;
    model->domain_base = GR_MQ_DOMAIN_BASE;
    model->domain_top = GR_MQ_DOMAIN_TOP;
    if (map == NULL) {
        return; /* usable == 0: every query refuses */
    }
    stack = mq_find_stack(map, &index);
    if (stack == NULL) {
        return; /* missing or ambiguous */
    }
    model->stack_va = stack->va;
    model->stack_len = stack->len;
    model->free_va = model->domain_base;
    model->free_len = (stack->va >= model->domain_base)
                          ? (uint32_t)((uint64_t)stack->va - (uint64_t)model->domain_base)
                          : 0u;
    model->stack_host = stack->host;
    model->stack_whost = stack->whost;
    model->stack_known = stack->known;
    model->stack_epoch = stack->epoch;
    model->stack_granule = stack->granule;
    model->stack_known_mode = stack->known_mode;
    model->stack_index = index;
    /* Both checks run against the identity just recorded, so "usable" is only set
     * when the region really is the one this policy describes and the free part
     * really holds no other region. */
    if (!mq_stack_identity_ok(model, stack, index, NULL, 0u)) {
        return;
    }
    if (!mq_free_part_is_empty(map, model->free_va, model->free_len, NULL, 0u)) {
        return;
    }
    model->usable = 1u;
}

void gr_mq_model_release(gr_mq_model *model)
{
    if (model == NULL) {
        return;
    }
    /* The model owns no bytes: dropping the binding is the whole release.  The
     * session's arrays are NOT touched here (they outlive the backend). */
    mq_zero(model, sizeof(*model));
}

int gr_mq_revalidate(const gr_mq_model *model, const gr_map *map, uint32_t owner, char *why,
                     size_t why_len)
{
    const gr_region *stack;
    mq_out out;
    uint32_t index = 0u;

    mq_out_init(&out, why, why_len);
    if (model == NULL || model->usable == 0u) {
        mq_out_text(&out,
                    "the compat memory-query model is not usable on this run (no exact stack "
                    "identity and/or no empty free part in [");
        mq_out_u64_range(&out, GR_MQ_DOMAIN_BASE, (uint32_t)(GR_MQ_DOMAIN_TOP - GR_MQ_DOMAIN_BASE));
        mq_out_text(&out, "))");
        return 0;
    }
    if (model->version != GR_MQ_POLICY_VERSION) {
        mq_out_text(&out, "the compat memory-query model version ");
        mq_out_u32(&out, model->version);
        mq_out_text(&out, " is not the policy this kernel implements (");
        mq_out_u32(&out, GR_MQ_POLICY_VERSION);
        mq_out_text(&out, ")");
        return 0;
    }
    if (map == NULL || map != model->map) {
        mq_out_text(&out,
                    "the guest map is not the one the compat memory-query model was validated "
                    "against; refusing to reuse a stale descriptor");
        return 0;
    }
    if (owner == 0u || owner != model->owner) {
        mq_out_text(&out, "the monitor owner identity ");
        mq_out_u32(&out, owner);
        mq_out_text(&out, " does not own the compat memory-query model (");
        mq_out_u32(&out, model->owner);
        mq_out_text(&out, "); refusing");
        return 0;
    }
    stack = mq_find_stack(map, &index);
    if (stack == NULL) {
        mq_out_text(&out,
                    "the live map no longer has exactly one stack region, so the managed domain "
                    "cannot be described");
        return 0;
    }
    if (!mq_stack_identity_ok(model, stack, index, why, why_len)) {
        return 0;
    }
    if (!mq_free_part_is_empty(map, model->free_va, model->free_len, why, why_len)) {
        return 0;
    }
    return 1;
}

gr_status gr_mq_query(const gr_mq_model *model, const gr_map *map, uint32_t owner, uint32_t addr,
                      gr_mq_answer *out, char *why, size_t why_len)
{
    gr_mq_answer answer;
    mq_out w;

    if (out == NULL) {
        mq_out_init(&w, why, why_len);
        mq_out_text(&w, "a memory query needs an answer slot");
        return GR_E_INVALID_ARG;
    }
    if (!gr_mq_revalidate(model, map, owner, why, why_len)) {
        return GR_E_MAP_INVALID;
    }
    mq_zero(&answer, sizeof(answer));
    if (mq_byte_in(addr, model->stack_va, model->stack_len)) {
        /* The real, owned main stack: page base/size as mapped, RW, Locked. */
        answer.base = model->stack_va;
        answer.size = model->stack_len;
        answer.perm = GR_MQ_PERM_RW;
        answer.state = GR_MQ_STATE_LOCKED;
        answer.page_flags = 0u;
        answer.vma = GR_MQ_VMA_STACK;
        *out = answer;
        return GR_OK;
    }
    if (model->free_len != 0u && mq_byte_in(addr, model->free_va, model->free_len)) {
        /* Compat-kernel owned, NOT committed: the registration state is what is
         * reported, and no guest byte is claimed to exist here. */
        answer.base = model->free_va;
        answer.size = model->free_len;
        answer.perm = GR_MQ_PERM_NONE;
        answer.state = GR_MQ_STATE_FREE;
        answer.page_flags = 0u;
        answer.vma = GR_MQ_VMA_FREE;
        *out = answer;
        return GR_OK;
    }
    mq_out_init(&w, why, why_len);
    mq_out_text(&w, "address ");
    mq_out_hex32(&w, addr);
    mq_out_text(&w, " is outside the compat-managed VMAs (stack [");
    mq_out_u64_range(&w, model->stack_va, model->stack_len);
    mq_out_text(&w, ") and free [");
    mq_out_u64_range(&w, model->free_va, model->free_len);
    mq_out_text(&w, ")); a failed lookup is not \"free\" and no state is invented");
    return GR_E_MAP_UNMAPPED;
}

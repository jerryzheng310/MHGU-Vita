/* The compatible-kernel guest-process descriptor (SVC #0x2B GetProcessInfo).
 *
 * See process_info.h for WHAT the descriptor is, WHY the type-20 answer is an
 * address-conversion property rather than an allocation, and which exheader offsets
 * the facts come from.  This TU only implements it, and every check below is a real
 * check against the bytes it was handed and against the LIVE guest map: nothing is
 * cached from a previous answer, and the stack identity recorded at init is verified
 * again on every prepare.
 *
 * It deliberately includes no backend header and calls no libc function: the model is
 * a self-contained policy over the guest map (exactly like memory_query.c), so it
 * carries a tiny bounded reason writer and a byte-zero helper instead of reaching
 * into the entry backend's private set_why()/memset().  That keeps it usable from any
 * translation unit, including the portable fixtures, without pulling in the backend
 * family.  The one extra include below is srv_endpoint.h, the compat service context,
 * which is the SAME KIND of object as this header (a policy over the guest map, not a
 * backend); the service attachment needs its real ownership identity, and even there
 * this TU calls no libc function and no backend function.
 */
#include "process_info.h"
#include "srv_endpoint.h"

/* ------------------------------------------------------------------------- */
/* Bounded, dependency-free reason writer.  It never reads or writes past the */
/* caller's buffer, and a NULL/zero buffer simply discards everything.        */
/* ------------------------------------------------------------------------- */

typedef struct {
    char *dst;
    size_t cap;
    size_t used;
} pi_out;

static void pi_out_init(pi_out *out, char *dst, size_t cap)
{
    out->dst = dst;
    out->cap = cap;
    out->used = 0u;
    if (dst != NULL && cap > 0u) {
        dst[0] = '\0';
    }
}

static void pi_out_ch(pi_out *out, char ch)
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

static void pi_out_text(pi_out *out, const char *text)
{
    while (text != NULL && *text != '\0') {
        pi_out_ch(out, *text);
        text += 1;
    }
}

/* Unsigned decimal, most significant digit first (no sign, no locale). */
static void pi_out_u32(pi_out *out, uint32_t value)
{
    char digits[10];
    uint32_t count = 0u;

    if (value == 0u) {
        pi_out_ch(out, '0');
        return;
    }
    while (value != 0u && count < (uint32_t)sizeof(digits)) {
        digits[count] = (char)('0' + (char)(value % 10u));
        value /= 10u;
        count += 1u;
    }
    while (count > 0u) {
        count -= 1u;
        pi_out_ch(out, digits[count]);
    }
}

/* 0x + exactly eight lower-case hex digits: every fact here is a 32-bit guest value. */
static void pi_out_hex32(pi_out *out, uint32_t value)
{
    static const char hex[] = "0123456789abcdef";
    int shift;

    pi_out_text(out, "0x");
    for (shift = 28; shift >= 0; shift -= 4) {
        pi_out_ch(out, hex[(value >> (uint32_t)shift) & 0x0Fu]);
    }
}

/* Zeroes `len` bytes without memcpy/memset (same reason as memory_query.c: no libc
 * dependency and no interpretation of padding). */
static void pi_zero(void *dst, size_t len)
{
    unsigned char *bytes = (unsigned char *)dst;
    size_t i;

    for (i = 0u; i < len; ++i) {
        bytes[i] = 0u;
    }
}

/* Little-endian readers over the verified exheader bytes; the loader has already
 * hashed those bytes, so this is the ONLY source of the policy facts. */
static uint32_t pi_read_u32(const uint8_t *p)
{
    return ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t pi_read_u64(const uint8_t *p)
{
    return (uint64_t)pi_read_u32(p) | ((uint64_t)pi_read_u32(p + 4) << 32);
}

/* Exactly one GR_REGION_STACK region, or NULL (missing/ambiguous).  The same rule the
 * entry profile's own find_stack() applies, so the descriptor can never describe a
 * stack the runtime would not agree with. */
static const gr_region *pi_find_stack(const gr_map *map, uint32_t *index)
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

/* The address policy the INIT-TIME release facts imply, recomputed from the seed.  It
 * deliberately reads nothing but `seed.kernel_version`: the mutable public fields
 * (linear_base/offset_low/offset_high/fcram_paddr) are compared AGAINST this result, so
 * a caller that edits them cannot also move the expectation. */
static void pi_policy_from_seed(const gr_pi_model *model, uint32_t *linear_base,
                                uint32_t *offset_low, uint32_t *offset_high)
{
    uint32_t base = (model->seed.kernel_version < GR_PI_RELEASE_SWITCH)
                        ? GR_PI_LINEAR_HEAP_LEGACY
                        : GR_PI_LINEAR_HEAP_NEW;

    if (linear_base != NULL) {
        *linear_base = base;
    }
    if (offset_low != NULL) {
        *offset_low = GR_PI_FCRAM_PADDR - base;
    }
    if (offset_high != NULL) {
        *offset_high = 0u; /* zero extension of a u32 difference, never a sign extension */
    }
}

/* Real per-descriptor ownership generations.  A plain counter is enough (one writer,
 * no threads) as long as it never wraps and never repeats: a reused generation would
 * let a stale descriptor look like the same owner. */
static uint32_t g_pi_generation_seq;
static uint8_t g_pi_generation_exhausted;

/* The stack the policy implies, as the identity block the descriptor records.  The
 * checks are the ones the runtime itself imposes: owned writable word-tracked storage
 * with per-word write identity, at the exact placement the declared size implies. */
static int pi_stack_identity_ok(const gr_region *stack, uint32_t stack_va, uint32_t stack_size,
                               pi_out *out)
{
    if (stack == NULL) {
        pi_out_text(out, "the live address space does not have exactly one main stack region");
        return 0;
    }
    if (stack->kind != GR_REGION_STACK || stack->va != stack_va || stack->len != stack_size) {
        pi_out_text(out, "the mapped stack [");
        pi_out_hex32(out, stack->va);
        pi_out_text(out, ",+");
        pi_out_hex32(out, stack->len);
        pi_out_text(out, ") is not the placement the exheader declares (");
        pi_out_hex32(out, stack_va);
        pi_out_text(out, ",+");
        pi_out_hex32(out, stack_size);
        pi_out_text(out, ")");
        return 0;
    }
    if (stack->host == NULL || stack->whost == NULL || stack->known == NULL ||
        stack->epoch == NULL || stack->known_mode != (uint8_t)GR_KNOWN_TRACKED ||
        stack->granule != 4u) {
        pi_out_text(out,
                    "the mapped stack is not owned writable word-tracked storage with write "
                    "identity");
        return 0;
    }
    return 1;
}

gr_status gr_pi_init(gr_pi_model *model, const uint8_t *exheader, uint32_t exheader_len,
                     const gr_map *map, char *why, size_t why_len)
{
    pi_out out;
    const gr_region *stack = NULL;
    uint32_t index = 0u;
    uint32_t i;
    uint32_t matches = 0u;
    uint32_t match_index = 0u;
    uint32_t match_raw = 0u;
    uint32_t stack_size;
    uint32_t stack_va;

    pi_out_init(&out, why, why_len);
    if (model == NULL || map == NULL) {
        pi_out_text(&out, "a guest-process descriptor needs a model slot and an address space");
        return GR_E_INVALID_ARG;
    }
    pi_zero(model, sizeof(*model));
    model->map = map;
    model->version = GR_PI_POLICY_VERSION;
    model->fcram_paddr = GR_PI_FCRAM_PADDR;

    /* No wrap, no reuse: once the generation space is used up the descriptor can never
     * be published again, so a stale owner id cannot silently come back. */
    if (g_pi_generation_exhausted != 0u || g_pi_generation_seq == 0xFFFFFFFFu) {
        g_pi_generation_exhausted = 1u;
        pi_out_text(&out,
                    "guest-process ownership generations are exhausted; refusing to reuse one");
        return GR_E_OUT_OF_MEMORY;
    }

    /* Every failure below leaves a PUBLISHED but NOT READY descriptor: the session (and
     * every legacy synthetic header) keeps working, while SVC #0x2B refuses atomically
     * instead of answering 0 or a default 0x22E. */
    if (exheader == NULL || exheader_len != GR_PI_EXHEADER_BYTES) {
        pi_out_text(&out,
                    "no verified 0x400-byte exheader was supplied, so no process-policy fact is "
                    "known; the descriptor is not ready and SVC #0x2B will refuse");
        goto publish;
    }
    model->exheader_len = exheader_len;

    model->program_id = pi_read_u64(exheader + GR_PI_PROGRAM_ID_OFF);
    if (model->program_id == 0u) {
        pi_out_text(&out,
                    "the exheader's ARM11 system-local caps declare no program id; the "
                    "descriptor is not ready (no id is invented)");
        goto publish;
    }
    model->program_id_known = 1u;
    model->program_id_off = GR_PI_PROGRAM_ID_OFF;

    /* Exactly ONE kernel-release descriptor: the release is what selects the linear
     * heap base, so a missing or conflicting one is never resolved by picking a word. */
    for (i = 0u; i < GR_PI_KERNEL_CAPS_COUNT; ++i) {
        uint32_t word = pi_read_u32(exheader + GR_PI_KERNEL_CAPS_OFF + 4u * i);

        if (((word >> 20) & GR_PI_RELEASE_TYPE_MASK) != GR_PI_RELEASE_TYPE_VALUE) {
            continue;
        }
        matches += 1u;
        if (matches == 1u) {
            match_index = i;
            match_raw = word;
        }
    }
    if (matches == 0u) {
        pi_out_text(&out,
                    "the exheader declares no ARM11 kernel-release-version descriptor "
                    "((word>>20)&0xfe0 == 0xfc0); refusing to guess a kernel version or a "
                    "linear-heap base");
        goto publish;
    }
    if (matches > 1u) {
        pi_out_text(&out,
                    "the exheader declares conflicting ARM11 kernel-release-version "
                    "descriptors; refusing to pick one");
        goto publish;
    }
    model->release_known = 1u;
    model->release_index = (uint8_t)match_index;
    model->release_raw = match_raw;
    model->release_off = GR_PI_KERNEL_CAPS_OFF + 4u * match_index;
    model->kernel_version = match_raw & GR_PI_RELEASE_VERSION_MASK;
    model->linear_base = (model->kernel_version < GR_PI_RELEASE_SWITCH)
                             ? GR_PI_LINEAR_HEAP_LEGACY
                             : GR_PI_LINEAR_HEAP_NEW;
    /* The type-20 answer: a u32 subtraction (it really wraps in 32 bits) that is then
     * ZERO-EXTENDED, so the high word is 0 by construction and never a sign extension.
     * This registers NO linear range, size or backing: it is a conversion property. */
    model->offset_low = GR_PI_FCRAM_PADDR - model->linear_base;
    model->offset_high = 0u;

    stack_size = pi_read_u32(exheader + GR_PI_STACK_SIZE_OFF);
    if (stack_size == 0u || (stack_size % GR_PI_PAGE) != 0u ||
        stack_size > (GR_PI_HEAP_END - GR_PI_HEAP_BASE)) {
        pi_out_text(&out, "the declared stack size ");
        pi_out_hex32(&out, stack_size);
        pi_out_text(&out,
                    " is not a positive page multiple inside the modelled heap region; the "
                    "descriptor is not ready");
        goto publish;
    }
    stack_va = GR_PI_HEAP_END - stack_size;
    if (stack_va < GR_PI_HEAP_BASE || (stack_va % GR_PI_PAGE) != 0u) {
        pi_out_text(&out,
                    "the declared stack would start below the modelled heap base or off the "
                    "page grid; the descriptor is not ready");
        goto publish;
    }
    stack = pi_find_stack(map, &index);
    if (!pi_stack_identity_ok(stack, stack_va, stack_size, &out)) {
        goto publish;
    }
    model->stack_known = 1u;
    model->stack_index = index;
    model->stack_va = stack->va;
    model->stack_len = stack->len;
    model->stack_host = stack->host;
    model->stack_whost = stack->whost;
    model->stack_known_array = stack->known;
    model->stack_epoch = stack->epoch;
    model->stack_granule = (uint8_t)stack->granule;
    model->stack_known_mode = stack->known_mode;
    model->ready = 1u;
    pi_out_text(&out, "guest-process descriptor ready: program id ");
    pi_out_hex32(&out, (uint32_t)model->program_id);
    pi_out_text(&out, ", release descriptor ");
    pi_out_hex32(&out, model->release_raw);
    pi_out_text(&out, " (kernel version ");
    pi_out_hex32(&out, model->kernel_version);
    pi_out_text(&out, "), linear heap base ");
    pi_out_hex32(&out, model->linear_base);
    pi_out_text(&out, ", type-20 answer ");
    pi_out_hex32(&out, model->offset_low);
    pi_out_text(&out, ":");
    pi_out_hex32(&out, model->offset_high);

publish:
    /* Freeze the init-time logical seed BEFORE the generation is published: every later
     * revalidation compares the live fields against THIS independent copy, so a mutated
     * known flag, program id/provenance, release descriptor or stack identity is
     * detectable instead of being taken as the new truth. */
    model->seed.program_id_known = model->program_id_known;
    model->seed.program_id_off = model->program_id_off;
    model->seed.program_id = model->program_id;
    model->seed.exheader_len = model->exheader_len;
    model->seed.release_known = model->release_known;
    model->seed.release_index = model->release_index;
    model->seed.release_raw = model->release_raw;
    model->seed.release_off = model->release_off;
    model->seed.kernel_version = model->kernel_version;
    model->seed.stack_known = model->stack_known;
    model->seed.stack_index = model->stack_index;
    model->seed.stack_va = model->stack_va;
    model->seed.stack_len = model->stack_len;
    model->seed.stack_host = model->stack_host;
    model->seed.stack_whost = model->stack_whost;
    model->seed.stack_known_array = model->stack_known_array;
    model->seed.stack_epoch = model->stack_epoch;
    model->seed.stack_granule = model->stack_granule;
    model->seed.stack_known_mode = model->stack_known_mode;
    /* Explicit service defaults, in the descriptor AND in the seed: init itself never
     * publishes a service context, so every earlier open and every session without the
     * services profile keeps NULL/0 here and both service SVCs refuse exactly as they
     * did before.  A missing context is never "services answered with zero". */
    model->services = NULL;
    model->service_generation = 0u;
    model->seed.service_known = 0u;
    model->seed.service_context = NULL;
    model->seed.service_init_seed = 0u;
    /* The generation is published LAST and is the descriptor's identity from now on. */
    g_pi_generation_seq += 1u;
    model->generation = g_pi_generation_seq;
    model->live = 1u;
    return GR_OK;
}

void gr_pi_model_release(gr_pi_model *model)
{
    if (model == NULL) {
        return;
    }
    /* The descriptor owns no bytes: dropping the binding is the whole release.  The
     * session's stack arrays are NOT touched here (they outlive the descriptor), and
     * the SAME zeroing detaches the service context: the compat context (with its
     * session-owned ledger and kernel mask) is embedded in the SESSION, so releasing a
     * descriptor must never free or fini it -- it only stops being nameable. */
    pi_zero(model, sizeof(*model));
}

void gr_pi_mark_dead(gr_pi_model *model)
{
    if (model == NULL) {
        return;
    }
    /* One flag kills every consumer: gr_pi_revalidate() refuses a dead descriptor, so
     * a dead process also stops answering the service-currency check below without
     * this call touching (or freeing) the session's service context. */
    model->live = 0u;
}

int gr_pi_revalidate(const gr_pi_model *model, const gr_map *map, uint32_t generation, char *why,
                     size_t why_len)
{
    pi_out out;
    const gr_region *stack;
    uint32_t index = 0u;

    pi_out_init(&out, why, why_len);
    if (model == NULL) {
        pi_out_text(&out, "no guest-process descriptor exists on this run");
        return 0;
    }
    if (model->version != GR_PI_POLICY_VERSION) {
        pi_out_text(&out, "the guest-process descriptor version ");
        pi_out_u32(&out, model->version);
        pi_out_text(&out, " is not the policy this kernel implements (");
        pi_out_u32(&out, GR_PI_POLICY_VERSION);
        pi_out_text(&out, ")");
        return 0;
    }
    if (map == NULL || model->map != map) {
        pi_out_text(&out,
                    "the guest map is not the address space this guest-process descriptor was "
                    "built for; refusing to reuse a stale descriptor");
        return 0;
    }
    if (generation == 0u || model->generation == 0u || generation != model->generation) {
        pi_out_text(&out, "the guest-process ownership generation ");
        pi_out_u32(&out, generation);
        pi_out_text(&out, " is not the descriptor's (");
        pi_out_u32(&out, model->generation);
        pi_out_text(&out, "); refusing");
        return 0;
    }
    if (model->live == 0u) {
        pi_out_text(&out, "the guest-process descriptor is dead (released); it cannot answer");
        return 0;
    }
    if (model->ready == 0u) {
        pi_out_text(&out,
                    "the guest-process descriptor is not ready: no complete, unique "
                    "process-policy metadata was verified for this exheader");
        return 0;
    }
    /* The address space must still be bound to THIS descriptor.  A map that now carries
     * another owner's binding (or no binding at all) must never be answered with this
     * descriptor's policy, and releasing one owner never unbinds a foreign one. */
    if (gr_map_process(map) != model) {
        pi_out_text(&out,
                    "the address space is not bound to this guest-process descriptor any "
                    "more; a stale or foreign binding is never answered");
        return 0;
    }
    /* Immutable logical facts: known flags, program identity/provenance, the ONE release
     * descriptor with its raw/index/offset, the verified length and the recorded stack
     * identity must all still be exactly the init-time values. */
    if (model->program_id_known != model->seed.program_id_known ||
        model->program_id_off != model->seed.program_id_off ||
        model->program_id != model->seed.program_id ||
        model->exheader_len != model->seed.exheader_len ||
        model->release_known != model->seed.release_known ||
        model->release_index != model->seed.release_index ||
        model->release_raw != model->seed.release_raw ||
        model->release_off != model->seed.release_off ||
        model->kernel_version != model->seed.kernel_version ||
        model->stack_known != model->seed.stack_known ||
        model->stack_index != model->seed.stack_index ||
        model->stack_va != model->seed.stack_va ||
        model->stack_len != model->seed.stack_len ||
        model->stack_host != model->seed.stack_host ||
        model->stack_whost != model->seed.stack_whost ||
        model->stack_known_array != model->seed.stack_known_array ||
        model->stack_epoch != model->seed.stack_epoch ||
        model->stack_granule != model->seed.stack_granule ||
        model->stack_known_mode != model->seed.stack_known_mode) {
        pi_out_text(&out,
                    "a logical policy/provenance field no longer holds the fact verified at "
                    "init; the descriptor is not the process it was built for");
        return 0;
    }
    if (model->seed.program_id_known != 1u || model->seed.release_known != 1u ||
        model->seed.stack_known != 1u || model->seed.program_id == 0u ||
        model->seed.program_id_off != GR_PI_PROGRAM_ID_OFF ||
        model->seed.exheader_len != GR_PI_EXHEADER_BYTES) {
        pi_out_text(&out,
                    "the init-time logical facts do not describe a complete verified "
                    "process policy");
        return 0;
    }
    if (((model->seed.release_raw >> 20) & GR_PI_RELEASE_TYPE_MASK) !=
            GR_PI_RELEASE_TYPE_VALUE ||
        (model->seed.release_raw & GR_PI_RELEASE_VERSION_MASK) != model->seed.kernel_version) {
        pi_out_text(&out,
                    "the recorded kernel-release descriptor no longer decodes as the version "
                    "it was accepted with");
        return 0;
    }
    /* Derived policy, RECOMPUTED from the init-time release facts: linear-heap base,
     * FCRAM origin and the u32 difference with its forced zero high word. */
    {
        uint32_t linear = 0u;
        uint32_t low = 0u;
        uint32_t high = 0u;

        pi_policy_from_seed(model, &linear, &low, &high);
        if (model->linear_base != linear || model->fcram_paddr != GR_PI_FCRAM_PADDR ||
            model->offset_low != low || model->offset_high != high ||
            model->offset_high != 0u) {
            pi_out_text(&out,
                        "the derived address policy does not match the policy the init-time "
                        "release facts imply; refusing to answer a mutated descriptor");
            return 0;
        }
    }
    stack = pi_find_stack(map, &index);
    if (stack == NULL) {
        pi_out_text(&out,
                    "the live address space no longer has exactly one main stack region, so the "
                    "process placement cannot be described");
        return 0;
    }
    if (index != model->stack_index || stack->va != model->stack_va ||
        stack->len != model->stack_len || stack->host != model->stack_host ||
        stack->whost != model->stack_whost || stack->known != model->stack_known_array ||
        stack->epoch != model->stack_epoch ||
        stack->granule != (uint32_t)model->stack_granule ||
        stack->known_mode != model->stack_known_mode) {
        pi_out_text(&out,
                    "the mapped stack identity changed since the descriptor was built (index/"
                    "VA/len/backing/knownness/write identity no longer match)");
        return 0;
    }
    return 1;
}

gr_status gr_pi_answer_revalidate(const gr_pi_model *model, const gr_map *map, uint32_t generation,
                                  const gr_pi_answer *plan, char *why, size_t why_len)
{
    pi_out out;
    uint32_t linear = 0u;
    uint32_t low = 0u;
    uint32_t high = 0u;

    pi_out_init(&out, why, why_len);
    if (plan == NULL) {
        pi_out_text(&out, "a pre-commit check needs the prepared answer snapshot");
        return GR_E_INVALID_ARG;
    }
    /* The live descriptor, its binding and the whole init-time policy must still hold. */
    if (!gr_pi_revalidate(model, map, generation, why, why_len)) {
        return GR_E_MAP_INVALID;
    }
    if (plan->model != model || plan->map != map || plan->generation != model->generation) {
        pi_out_text(&out,
                    "the prepared answer was built for another descriptor, address space or "
                    "ownership generation; refusing to commit it");
        return GR_E_MAP_INVALID;
    }
    /* The plan's copy of every logical fact must still equal the init-time seed.  A
     * changed binding/model/generation/map between prepare and this check, or a plan
     * field rewritten after prepare, is refused here instead of being papered over. */
    if (plan->program_id_known != model->seed.program_id_known ||
        plan->release_known != model->seed.release_known ||
        plan->release_index != model->seed.release_index ||
        plan->stack_known != model->seed.stack_known ||
        plan->program_id != model->seed.program_id ||
        plan->exheader_len != model->seed.exheader_len ||
        plan->release_raw != model->seed.release_raw ||
        plan->release_off != model->seed.release_off ||
        plan->kernel_version != model->seed.kernel_version ||
        plan->stack_index != model->seed.stack_index ||
        plan->stack_va != model->seed.stack_va || plan->stack_len != model->seed.stack_len ||
        plan->stack_host != model->seed.stack_host ||
        plan->stack_whost != model->seed.stack_whost ||
        plan->stack_known_array != model->seed.stack_known_array ||
        plan->stack_epoch != model->seed.stack_epoch) {
        pi_out_text(&out,
                    "the prepared logical snapshot no longer equals the init-time policy "
                    "facts; a stale or corrupted plan is never committed");
        return GR_E_MAP_INVALID;
    }
    /* The answer must be EXACTLY the value recomputed from the seed: low word equal to
     * the u32 FCRAM difference, high word zero (a sign-extended high word is corruption,
     * not an answer). */
    pi_policy_from_seed(model, &linear, &low, &high);
    if (plan->linear_base != linear || plan->fcram_paddr != GR_PI_FCRAM_PADDR) {
        pi_out_text(&out,
                    "the prepared address policy is not the policy the release facts imply");
        return GR_E_MAP_INVALID;
    }
    if (plan->low != low || plan->high != high || plan->high != 0u) {
        pi_out_text(&out,
                    "the prepared answer is not the exact zero-extended u32 policy "
                    "difference (corrupted low word or a non-zero high word); refusing");
        return GR_E_MAP_INVALID;
    }
    return GR_OK;
}

gr_status gr_pi_prepare_type20(const gr_pi_model *model, const gr_map *map, uint32_t generation,
                               uint32_t handle, uint32_t type, gr_pi_answer *out, char *why,
                               size_t why_len)
{
    pi_out w;

    pi_out_init(&w, why, why_len);
    if (out == NULL) {
        pi_out_text(&w, "a process-info query needs an answer slot");
        return GR_E_INVALID_ARG;
    }
    if (!gr_pi_revalidate(model, map, generation, why, why_len)) {
        return GR_E_MAP_INVALID;
    }
    if (handle != GR_PI_CUR_PROCESS_HANDLE) {
        pi_out_text(&w, "the request names handle ");
        pi_out_hex32(&w, handle);
        pi_out_text(&w,
                    ", which is not the current-process pseudo handle 0xffff8001; a thread "
                    "alias, an arbiter handle and an unknown handle are all refused");
        return GR_E_INVALID_ARG;
    }
    if (type != GR_PI_TYPE_LINEAR_BASE) {
        pi_out_text(&w, "ProcessInfoType ");
        pi_out_u32(&w, type);
        pi_out_text(&w,
                    " is not the answered type 20 (LINEAR_BASE_ADDR_OFFSET); no other type is "
                    "guessed");
        return GR_E_INVALID_ARG;
    }
    out->model = model;
    out->map = map;
    out->generation = model->generation; /* == generation, already proven equal */
    out->program_id_known = model->seed.program_id_known;
    out->release_known = model->seed.release_known;
    out->release_index = model->seed.release_index;
    out->stack_known = model->seed.stack_known;
    out->program_id = model->seed.program_id;
    out->exheader_len = model->seed.exheader_len;
    out->release_raw = model->seed.release_raw;
    out->release_off = model->seed.release_off;
    out->kernel_version = model->seed.kernel_version;
    out->linear_base = model->linear_base;
    out->fcram_paddr = model->fcram_paddr;
    out->stack_index = model->seed.stack_index;
    out->stack_va = model->seed.stack_va;
    out->stack_len = model->seed.stack_len;
    out->stack_host = model->seed.stack_host;
    out->stack_whost = model->seed.stack_whost;
    out->stack_known_array = model->seed.stack_known_array;
    out->stack_epoch = model->seed.stack_epoch;
    out->low = model->offset_low;
    out->high = model->offset_high;
    return GR_OK;
}

/* ------------------------------------------------------------------------- */
/* The ONE service-context attachment.                                        */
/* ------------------------------------------------------------------------- */

/* Does `ctx` really belong to THIS descriptor, on THIS map, under THIS generation --
 * right now, from the context's OWN frozen facts?  The context was initialised with
 * the owner token, the owner generation and the independent init seed by its own
 * session; nothing here hashes the context, derives anything from the process
 * generation, or compares a field with itself.  Readiness (published ledger, kernel
 * mask, realm PID) is deliberately NOT required here: the publication step belongs to
 * the service layer, and every caller re-checks it through srv_current() on every
 * single call, so an unready context can answer nothing. */
static int pi_service_context_bound(const gr_pi_model *model, const gr_srv_context *ctx,
                                    uint32_t init_seed)
{
    if (ctx == NULL || gr_srv_context_valid(ctx) == 0) {
        return 0;
    }
    if (ctx->map != model->map || (const gr_pi_model *)ctx->owner != model) {
        return 0;
    }
    if (ctx->owner_generation != model->generation ||
        ctx->realm.process_generation != model->generation) {
        return 0;
    }
    /* The seed passed in must be the seed the context itself froze: publishing a
     * different number would make every later currency check fail for the RIGHT
     * reason but the WRONG fact, which is exactly the mistake this layer exists to
     * avoid.  The scalar seed is an observation, not an ownership proof by itself. */
    return ctx->init_seed == init_seed ? 1 : 0;
}

gr_status gr_pi_attach_services(gr_pi_model *model, struct gr_srv_context *services,
                                uint32_t init_seed)
{
    if (model == NULL || services == NULL) {
        return GR_E_INVALID_ARG;
    }
    /* A SECOND publication is refused, including a re-publication of the same pointer:
     * a service lifetime is not refreshable.  Checked against BOTH the live field and
     * the frozen seed, so a half-published state can never be overwritten. */
    if (model->services != NULL || model->service_generation != 0u ||
        model->seed.service_known != 0u || model->seed.service_context != NULL) {
        return GR_E_INVALID_ARG;
    }
    /* The descriptor must be the live, ready, map-bound owner it claims to be (same
     * version, same address space, non-zero generation still its own, live, ready, the
     * map still bound to IT, every init-time fact and the stack identity unchanged).
     * An unready model stays open for the legacy paths and simply refuses the
     * attachment here instead of guessing a process. */
    if (!gr_pi_revalidate(model, model->map, model->generation, NULL, 0u)) {
        return GR_E_MAP_INVALID;
    }
    if (!pi_service_context_bound(model, services, init_seed)) {
        return GR_E_INVALID_ARG;
    }
    /* Publish in ONE step: the frozen known-flag, context pointer and seed move in the
     * SAME call that sets the live fields, so there is no window in which a published
     * context has no frozen fact behind it.  The generation stored is the descriptor's
     * own software ownership generation, which revalidation and every caller require to
     * stay equal. */
    model->seed.service_known = 1u;
    model->seed.service_context = services;
    model->seed.service_init_seed = init_seed;
    model->services = services;
    model->service_generation = model->generation;
    return GR_OK;
}

int gr_pi_services_current(const gr_pi_model *model, const gr_map *map, uint32_t *seed_out,
                           char *why, size_t why_len)
{
    pi_out out;
    const gr_srv_context *ctx;

    pi_out_init(&out, why, why_len);
    if (seed_out == NULL) {
        pi_out_text(&out, "a service-currency check needs a seed slot");
        return 0;
    }
    *seed_out = 0u;
    if (model == NULL) {
        pi_out_text(&out, "no guest-process descriptor exists on this run");
        return 0;
    }
    /* Version, address space, non-zero unchanged generation, live, ready, the map still
     * bound to THIS descriptor, the init-time logical facts and the mapped stack
     * identity: the whole descriptor must still be true before a service is named. */
    if (!gr_pi_revalidate(model, map, model->generation, why, why_len)) {
        return 0;
    }
    if (model->seed.service_known != 1u) {
        pi_out_text(&out,
                    "no compat service context was ever published for this guest process; the "
                    "service is refused, never answered with zero");
        return 0;
    }
    ctx = model->services;
    if (ctx == NULL || (const struct gr_srv_context *)model->seed.service_context != ctx) {
        pi_out_text(&out,
                    "the published service context is not the one frozen at attachment; a "
                    "replaced context is a different owner even if it looks identical");
        return 0;
    }
    if (model->service_generation != model->generation) {
        pi_out_text(&out,
                    "the service context was published under another ownership generation; "
                    "refusing");
        return 0;
    }
    /* The independent anchor: the context's OWN frozen owner token, map, generation and
     * init seed, re-read live.  Not a hash of the context and not a self-comparison --
     * a detached, foreign or re-initialised context fails here even while the descriptor
     * itself still validates. */
    if (gr_srv_context_valid(ctx) == 0 || ctx->map != map ||
        (const gr_pi_model *)ctx->owner != model || ctx->owner_generation != model->generation ||
        ctx->realm.process_generation != model->generation ||
        ctx->init_seed != model->seed.service_init_seed) {
        pi_out_text(&out,
                    "the service context no longer names this descriptor, address space, "
                    "ownership generation or its own frozen init seed; refusing");
        return 0;
    }
    *seed_out = model->seed.service_init_seed;
    return 1;
}

/* Explicit opt-in "CreateAddressArbiter wrapper" profile.
 *
 * WHAT THIS PROFILE IS
 *   The kernel-SVC profile answers the libctru CreateAddressArbiter wrapper's
 *   svc #0x21 at 0x0012b114 with a real Result 0 and a real handle, and then has
 *   to stop, because nothing modelled the rest of that wrapper.  The caller of
 *   that wrapper really does keep going, and the four original words it runs are
 *   pinned (docs/evidence/runtime/arbiter-wrapper-c-v1/static-next-words-v1,
 *   code sha256 961dd77c...0018):
 *
 *     0x0012b118  e59d2000  ldr r2,[sp]        <- plain load, NOT post-index
 *     0x0012b11c  e5821000  str r1,[r2]        <- the caller's out slot
 *     0x0012b120  e28dd004  add sp,sp,#4       <- S=0, so NZCV is untouched
 *     0x0012b124  e12fff1e  bx lr              <- the REAL LR decides PC/state
 *
 *   This TU is that continuation for one explicit profile only.  The kernel and
 *   platform profiles keep stopping at 0x0012b118 exactly as before: the four
 *   dispatch cases in backend_entry.c forward here, and for any other profile
 *   entry_wrapper_step() answers UNSUPPORTED without touching anything.
 *
 * ONE WORD = ONE CHECKED TRANSACTION
 *   Every word is re-read from the guest map and compared with its pinned original
 *   before it is decoded, and the decoded fields (base/value register, offset,
 *   writeback, S bit) are checked against the pinned shape.  An unknown source
 *   register, an unaligned or out-of-region address, a read-only/unwritable span
 *   or a missing knownness is refused with the CPU, the guest memory, the epochs,
 *   the write counter, the semantic-step counter and the object table all exactly
 *   as they were: *evaluated is 0, so a refused word never inflates the executed
 *   count.
 *
 *   The store's only identity guarantee is the one this file can really prove:
 *   its target IS the pointer this very LDR read from the guest map and recorded
 *   (r2 must still equal that recorded word), word aligned, inside the mapped
 *   main stack, with modelled knownness, and writable.  The handle it stores is
 *   whatever r1 really holds -- its provenance is the answered svc's committed
 *   lookup -- so the STR performs the native store and adds no second identity
 *   check of its own.
 *
 * WHAT IS DELIBERATELY NOT DONE
 *   The store goes through gr_map_write_u32() (never through a host pointer), so
 *   the modelled span validation, knownness bit and write epoch all advance
 *   normally.  Nothing after 0x0012b124 is executed: the BX commits the PC the
 *   REAL LR selects (ARM or Thumb bit state), and the run stops there with
 *   UNSUPPORTED -- the opt-in stage is exactly these four words, so even an LR
 *   that happens to be an otherwise supported dispatch point is not fetched or
 *   executed.  0x0012b128 is a different function (and its svc #0x2 is a
 *   different service), so it is never entered.  The separate opt-in
 *   arbiter-caller profile (backend_entry_caller.c) is the only one that may
 *   continue, and only when that real LR is 0x0012aac4.  wrapper_steps therefore
 *   stops at exactly 4 for both profiles: the caller stage counts its own five
 *   words separately (1 svc + 4 wrapper + 5 caller stay separate slot counts).
 */
#include "backend_entry_internal.h"

/* The four real original words, in original order.  Each one is verified through
 * the guest map both at init and immediately before it is executed. */
#define ENTRY_WRAPPER_LDR_PC 0x0012b118u
#define ENTRY_WRAPPER_STR_PC 0x0012b11cu
#define ENTRY_WRAPPER_ADD_PC 0x0012b120u
#define ENTRY_WRAPPER_BX_PC 0x0012b124u
#define ENTRY_WRAPPER_WORDS 4u

static const entry_pin ENTRY_WRAPPER_PINS[] = {
    {ENTRY_WRAPPER_LDR_PC, 0xe59d2000u}, /* ldr r2,[sp]                  */
    {ENTRY_WRAPPER_STR_PC, 0xe5821000u}, /* str r1,[r2]                  */
    {ENTRY_WRAPPER_ADD_PC, 0xe28dd004u}, /* add sp,sp,#4                 */
    {ENTRY_WRAPPER_BX_PC, 0xe12fff1eu}   /* bx lr                        */
};
#define ENTRY_WRAPPER_PIN_COUNT (sizeof(ENTRY_WRAPPER_PINS) / sizeof(ENTRY_WRAPPER_PINS[0]))

#define WRAPPER_SP_INDEX 13u
#define WRAPPER_LR_INDEX 14u
#define WRAPPER_OUTPTR_INDEX 2u
#define WRAPPER_HANDLE_INDEX 1u

typedef enum {
    WRAPPER_REFUSED = 0, /* nothing was committed; *evaluated stays 0 */
    WRAPPER_COMMITTED = 1
} wrapper_commit;

static uint32_t wrapper_ror32(uint32_t value, uint32_t rotate)
{
    rotate &= 31u;
    if (rotate == 0u) {
        return value;
    }
    return (value >> rotate) | (value << (32u - rotate));
}

/* 0x0012b118: ldr r2,[sp].  Plain (post-index-free) word load from the SP the
 * answered svc left behind; the loaded word IS the caller's out-slot pointer and
 * is recorded so the following store can be tied to it.  A load cannot fault on
 * its own value, so the value's legality is judged by the store that uses it. */
static wrapper_commit wrapper_ldr(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t offset = word & 0xFFFu;
    uint32_t address;
    uint32_t value = 0u;
    gr_status status;

    /* LDR, immediate offset, P=1 U=1 B=0 W=0 L=1 I=0, no writeback. */
    if ((word & 0x0FF00000u) != 0x05900000u || rn != WRAPPER_SP_INDEX || rd == 15u ||
        offset != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the plain ldr r,[sp] the wrapper uses",
                (unsigned long)b->pc);
        return WRAPPER_REFUSED;
    }
    if (!reg_known(b, WRAPPER_SP_INDEX)) {
        set_why(why, why_len, "wrapper ldr would read an unknown SP");
        return WRAPPER_REFUSED;
    }
    address = b->r[WRAPPER_SP_INDEX];
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "wrapper ldr source SP 0x%08lx is not word aligned",
                (unsigned long)address);
        return WRAPPER_REFUSED;
    }
    if (!slot_in_stack(b, address, 4u)) {
        set_why(why, why_len, "wrapper ldr source 0x%08lx is outside the mapped main stack",
                (unsigned long)address);
        return WRAPPER_REFUSED;
    }
    /* gr_map_read_u32() refuses a tracked granule that no guest store established,
     * so a poisoned/unknown stack word is never read as a number here. */
    status = gr_map_read_u32(b->map, address, &value);
    if (status != GR_OK) {
        set_why(why, why_len, "wrapper ldr at 0x%08lx failed: %s", (unsigned long)address,
                gr_status_name(status));
        return WRAPPER_REFUSED;
    }
    b->r[rd] = value;
    b->r_known_mask |= (1u << rd);
    b->wrapper_outptr = value;
    b->wrapper_outptr_valid = 1u;
    b->pc += 4u;
    return WRAPPER_COMMITTED;
}

/* 0x0012b11c: str r1,[r2].  The only store this profile performs: it must target
 * exactly the out slot the wrapper's own LDR just read, inside the mapped stack,
 * word aligned and writable.  The write itself goes through gr_map_write_u32(), so
 * the span check, the knownness bit, the write epoch and the write counter are the
 * model's, not a host memcpy. */
static wrapper_commit wrapper_str(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t offset = word & 0xFFFu;
    uint32_t address;
    uint8_t was_known = 0u;
    gr_status status;

    /* STR, immediate offset, P=1 U=1 B=0 W=0 L=0 I=0, no writeback. */
    if ((word & 0x0FF00000u) != 0x05800000u || rn != WRAPPER_OUTPTR_INDEX ||
        rd != WRAPPER_HANDLE_INDEX || offset != 0u) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the plain str r1,[r2] the wrapper uses",
                (unsigned long)b->pc);
        return WRAPPER_REFUSED;
    }
    if (b->wrapper_outptr_valid == 0u) {
        set_why(why, why_len,
                "wrapper store has no out slot: its own ldr r2,[sp] was never executed");
        return WRAPPER_REFUSED;
    }
    if (!reg_known(b, WRAPPER_OUTPTR_INDEX) || !reg_known(b, WRAPPER_HANDLE_INDEX)) {
        set_why(why, why_len, "wrapper store would read an unknown pointer or handle (r2=%s r1=%s)",
                reg_known(b, WRAPPER_OUTPTR_INDEX) ? "known" : "unknown",
                reg_known(b, WRAPPER_HANDLE_INDEX) ? "known" : "unknown");
        return WRAPPER_REFUSED;
    }
    address = b->r[WRAPPER_OUTPTR_INDEX];
    if (address != b->wrapper_outptr) {
        set_why(why, why_len,
                "wrapper store target 0x%08lx is not the out slot 0x%08lx its ldr read",
                (unsigned long)address, (unsigned long)b->wrapper_outptr);
        return WRAPPER_REFUSED;
    }
    if ((address & 3u) != 0u) {
        set_why(why, why_len, "wrapper store target 0x%08lx is not word aligned",
                (unsigned long)address);
        return WRAPPER_REFUSED;
    }
    if (!slot_in_stack(b, address, 4u)) {
        set_why(why, why_len, "wrapper store target 0x%08lx is outside the mapped main stack",
                (unsigned long)address);
        return WRAPPER_REFUSED;
    }
    if (gr_map_known_word(b->map, address, &was_known) != GR_OK) {
        set_why(why, why_len, "wrapper store target 0x%08lx has no modelled knownness",
                (unsigned long)address);
        return WRAPPER_REFUSED;
    }
    status = gr_map_write_u32(b->map, address, b->r[WRAPPER_HANDLE_INDEX]);
    if (status != GR_OK) {
        set_why(why, why_len, "wrapper store at 0x%08lx refused: %s", (unsigned long)address,
                gr_status_name(status));
        return WRAPPER_REFUSED;
    }
    b->writes += 1u;
    if (was_known == 0u) {
        b->stack_words_known += 1u;
    }
    b->pc += 4u;
    return WRAPPER_COMMITTED;
}

/* 0x0012b120: add sp,sp,#4.  The original word has S=0, so this MUST NOT touch
 * NZCV (nor their knownness); only SP moves, and only into the mapped stack. */
static wrapper_commit wrapper_add_sp(entry_backend *b, uint32_t word, char *why, size_t why_len)
{
    uint32_t rn = (word >> 16) & 0xFu;
    uint32_t rd = (word >> 12) & 0xFu;
    uint32_t immediate;
    uint32_t new_sp;

    /* Data-processing immediate, opcode ADD, S=0, I=1. */
    if ((word & 0x0FF00000u) != 0x02800000u || rn != WRAPPER_SP_INDEX ||
        rd != WRAPPER_SP_INDEX) {
        set_why(why, why_len, "pinned word at 0x%08lx is not the plain add sp,sp,#imm",
                (unsigned long)b->pc);
        return WRAPPER_REFUSED;
    }
    immediate = wrapper_ror32(word & 0xFFu, ((word >> 8) & 0xFu) * 2u);
    if (immediate != 4u) {
        set_why(why, why_len, "pinned add sp,sp,#%lu is not the wrapper's +4",
                (unsigned long)immediate);
        return WRAPPER_REFUSED;
    }
    if (!reg_known(b, WRAPPER_SP_INDEX)) {
        set_why(why, why_len, "wrapper add would read an unknown SP");
        return WRAPPER_REFUSED;
    }
    new_sp = b->r[WRAPPER_SP_INDEX] + immediate;
    if (new_sp < b->r[WRAPPER_SP_INDEX]) {
        set_why(why, why_len, "wrapper add would wrap SP 0x%08lx",
                (unsigned long)b->r[WRAPPER_SP_INDEX]);
        return WRAPPER_REFUSED;
    }
    if (!slot_in_stack(b, new_sp, 0u)) {
        set_why(why, why_len, "wrapper add would move SP to 0x%08lx, outside the mapped stack",
                (unsigned long)new_sp);
        return WRAPPER_REFUSED;
    }
    b->r[WRAPPER_SP_INDEX] = new_sp;
    b->r_known_mask |= (1u << WRAPPER_SP_INDEX);
    b->pc += 4u;
    return WRAPPER_COMMITTED;
}

/* 0x0012b124: bx lr.  The real LR value decides everything: bit 0 selects ARM or
 * Thumb state, bit 1 must be clear for an ARM target, and the resulting PC is where
 * the run stops.  The opt-in wrapper stage is exactly the four pinned words, so
 * after the real LR is committed to PC the stop is UNCONDITIONAL: an ARM target is
 * never resumed even when that PC is an otherwise supported dispatch point.  No
 * return address is ever fabricated, and no instruction at the target is
 * executed. */
static entry_dispatch wrapper_bx(entry_backend *b, uint32_t word, int *evaluated, char *why,
                                 size_t why_len)
{
    uint32_t rm = word & 0xFu;

    if ((word & 0x0FFFFFF0u) != 0x012FFF10u || rm != WRAPPER_LR_INDEX) {
        set_why(why, why_len, "pinned word at 0x%08lx is not bx lr", (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (!reg_known(b, WRAPPER_LR_INDEX)) {
        set_why(why, why_len, "wrapper bx would read an unknown LR");
        return ENTRY_DISPATCH_FAULT;
    }
    if ((b->r[WRAPPER_LR_INDEX] & 1u) != 0u) {
        /* The LR really selects Thumb.  Record the observed state honestly and
         * refuse to execute anything there: no Thumb executor exists. */
        b->thumb = 1u;
        b->state_known = 1u;
        b->pc = b->r[WRAPPER_LR_INDEX] & ~1u;
        b->wrapper_steps += 1u;
        *evaluated = 1;
        set_why(why, why_len,
                "wrapper bx LR 0x%08lx selects Thumb, which is not implemented; nothing after the "
                "wrapper was executed",
                (unsigned long)b->r[WRAPPER_LR_INDEX]);
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if ((b->r[WRAPPER_LR_INDEX] & 2u) != 0u) {
        set_why(why, why_len, "wrapper bx LR 0x%08lx is not word aligned",
                (unsigned long)b->r[WRAPPER_LR_INDEX]);
        return ENTRY_DISPATCH_FAULT;
    }
    b->pc = b->r[WRAPPER_LR_INDEX];
    b->wrapper_steps += 1u;
    *evaluated = 1;
    /* Real ARM target committed.  The opt-in arbiter-caller profile is the ONLY
     * one allowed to continue past it, and only when the REAL LR is that caller's
     * pinned entry 0x0012aac4; any other target -- including a PC the old prefix
     * already pins -- is still never fetched.  Every other profile keeps the
     * unconditional four-word stop below. */
    if (b->caller_profile != 0u && b->pc == ENTRY_CALLER_ENTRY_PC) {
        b->caller_stage = 1u;
        set_why(why, why_len,
                "wrapper bx committed the real LR PC 0x%08lx; the opt-in caller stage continues "
                "at its five pinned words",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_STEP;
    }
    /* Real ARM target committed, then the opt-in stage ends here.  Whether that
     * PC is supported for some other profile is irrelevant: resuming it would
     * run the old prefix on top of the wrapper's exit, so it is never fetched. */
    set_why(why, why_len,
            "wrapper bx committed the real LR PC 0x%08lx; the opt-in wrapper stage ends after "
            "its four words, so that PC is not fetched or executed",
            (unsigned long)b->pc);
    return ENTRY_DISPATCH_UNSUPPORTED;
}

static const entry_pin *wrapper_pin_for(uint32_t pc)
{
    size_t i;

    for (i = 0u; i < ENTRY_WRAPPER_PIN_COUNT; ++i) {
        if (ENTRY_WRAPPER_PINS[i].pc == pc) {
            return &ENTRY_WRAPPER_PINS[i];
        }
    }
    return NULL;
}

entry_dispatch entry_wrapper_step(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    const entry_pin *pin;
    wrapper_commit committed = WRAPPER_REFUSED;
    uint32_t word;

    *evaluated = 0;
    if (b == NULL || b->wrapper_profile == 0u) {
        /* Every other profile stops here exactly as it did before: these words are
         * not executed, and this is an honest "no supported block" stop. */
        set_why(why, why_len,
                "PC 0x%08lx is the CreateAddressArbiter wrapper, which only the opt-in wrapper "
                "profile executes",
                (unsigned long)((b != NULL) ? b->pc : 0u));
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (b->wrapper_svc_answered == 0u) {
        set_why(why, why_len,
                "wrapper word at 0x%08lx reached before its svc #0x21 was answered",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    pin = wrapper_pin_for(b->pc);
    if (pin == NULL) {
        set_why(why, why_len, "0x%08lx is not one of the four pinned wrapper words",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    /* Re-read the real word through the guest map before decoding it. */
    if (!verify_word(b, pin->pc, pin->word, why, why_len)) {
        return ENTRY_DISPATCH_FAULT;
    }
    word = pin->word;
    if (b->wrapper_steps >= (uint8_t)ENTRY_WRAPPER_WORDS) {
        set_why(why, why_len, "all %u wrapper words were already executed at 0x%08lx",
                (unsigned int)ENTRY_WRAPPER_WORDS, (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    switch (b->pc) {
    case ENTRY_WRAPPER_LDR_PC:
        committed = wrapper_ldr(b, word, why, why_len);
        break;
    case ENTRY_WRAPPER_STR_PC:
        committed = wrapper_str(b, word, why, why_len);
        break;
    case ENTRY_WRAPPER_ADD_PC:
        committed = wrapper_add_sp(b, word, why, why_len);
        break;
    case ENTRY_WRAPPER_BX_PC:
        /* The BX reports its own stop (the target is not modelled), so it is not
         * folded into the committed flag below. */
        return wrapper_bx(b, word, evaluated, why, why_len);
    default:
        set_why(why, why_len, "0x%08lx is not a wrapper dispatch point",
                (unsigned long)b->pc);
        return ENTRY_DISPATCH_FAULT;
    }
    if (committed != WRAPPER_COMMITTED) {
        /* Refused: nothing was written, no register moved, no slot consumed. */
        return ENTRY_DISPATCH_FAULT;
    }
    b->wrapper_steps += 1u;
    *evaluated = 1;
    return ENTRY_DISPATCH_STEP;
}

entry_dispatch entry_wrapper_svc(entry_backend *b, int *evaluated, char *why, size_t why_len)
{
    entry_dispatch result;

    if (b == NULL || b->wrapper_profile == 0u) {
        *evaluated = 0;
        set_why(why, why_len, "svc #0x21 at 0x%08lx is not a wrapper-profile dispatch point",
                (unsigned long)((b != NULL) ? b->pc : 0u));
        return ENTRY_DISPATCH_UNSUPPORTED;
    }
    if (b->wrapper_svc_answered != 0u) {
        /* Sticky: the same run's svc is never answered (and never allocated) twice. */
        *evaluated = 0;
        b->svc_terminal = 1u;
        set_why(why, why_len,
                "wrapper svc #0x21 was already answered for this run; a second dispatch is refused "
                "without touching the object table");
        return ENTRY_DISPATCH_SVC_REFUSED;
    }
    result = entry_svc_kernel(b, evaluated, why, why_len);
    if (result == ENTRY_DISPATCH_STEP) {
        /* The answer really committed (registry creation + r0/r1 + PC+4).  The
         * wrapper profile is allowed to continue into the four pinned words, so the
         * terminal SVC stop is cleared -- but a repeated dispatch is still refused
         * by wrapper_svc_answered above, so this can never allocate twice. */
        b->wrapper_svc_answered = 1u;
        b->svc_terminal = 0u;
    }
    return result;
}

void entry_wrapper_witness(const entry_backend *b, gr_entry_witness *out)
{
    out->wrapper_profile = b->wrapper_profile;
    out->wrapper_svc_answered = b->wrapper_svc_answered;
    out->wrapper_outptr_valid = b->wrapper_outptr_valid;
    out->wrapper_steps = b->wrapper_steps;
    out->wrapper_outptr = b->wrapper_outptr;
}

/* Initialiser: the kernel profile's pinned prefix/stack/object-table validation,
 * plus the four wrapper words.  A wrapper word that is not the original one is a
 * pin mismatch HERE, before any guest byte can move. */
static gr_status wrapper_init_common(void **self, const gr_map *map, const gr_log *log,
                                     const gr_entry_launch *launch, char *why, size_t why_len)
{
    entry_backend *b;
    gr_status status;
    size_t i;

    status = entry_init_common(self, map, log, launch, ENTRY_MODE_PLATFORM_SVC_PREFIX, 1, why,
                               why_len);
    if (status != GR_OK) {
        return status;
    }
    b = (entry_backend *)*self;
    for (i = 0u; i < ENTRY_WRAPPER_PIN_COUNT; ++i) {
        if (!verify_word(b, ENTRY_WRAPPER_PINS[i].pc, ENTRY_WRAPPER_PINS[i].word, why, why_len)) {
            gr_backend_entry_fini(b);
            *self = NULL;
            return GR_E_BACKEND_PIN_MISMATCH;
        }
    }
    b->wrapper_profile = 1u;
    return GR_OK;
}

gr_status gr_backend_entry_arbiter_wrapper_init(void **self, const gr_map *map, const gr_log *log,
                                                char *why, size_t why_len)
{
    return wrapper_init_common(self, map, log, NULL, why, why_len);
}

gr_status gr_backend_entry_arbiter_wrapper_init_with_launch(void **self, const gr_map *map,
                                                            const gr_log *log,
                                                            const gr_entry_launch *launch,
                                                            char *why, size_t why_len)
{
    return wrapper_init_common(self, map, log, launch, why, why_len);
}

static gr_status entry_wrapper_ops_init(void **self, const gr_map *map, const gr_log *log,
                                        char *why, size_t why_len)
{
    return gr_backend_entry_arbiter_wrapper_init(self, map, log, why, why_len);
}

/* A separate builtin ops identity: the runtime's typed witness guard recognises
 * exactly this pointer before it reads the entry_backend behind it. */
const gr_backend_ops gr_backend_entry_arbiter_wrapper_ops = {
    GR_ENTRY_ARBITER_WRAPPER_BACKEND_NAME,
    entry_wrapper_ops_init,
    entry_ops_step,
    gr_backend_entry_fini,
};

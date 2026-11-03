/* Native bodies of the recovered hook / port-name / atomic / mode-callback set.
 *
 * WHAT THIS IS
 *   Ordinary native C over the typed native state in application.h: typed
 *   functions calling one another over typed native data.  There is no
 *   instruction table, no opcode decoder, no switch on instruction words, no PC
 *   stepping, no CPU register array, no per-word guest memory helper, no generic
 *   original-VA resolver and no JIT.  No original 3DS address is turned into a
 *   host pointer and no host pointer is truncated into a 32-bit game word.
 *
 * PROVENANCE (read-only)
 *   references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   12996608 bytes, sha256
 *   961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *   engine-entry-chain-v1/static-dispatch-v2          0x00100800..0x00100D00 (Thumb)
 *   engine-entry-chain-v1/static-native-dependencies-v1
 *                                                     0x002E4480..0x002E4620 (Thumb),
 *                                                     0x00100FA4..0x0013A0 family,
 *                                                     0x00100DD2..0x00100E60,
 *                                                     0x002E3D98 (ARM svc 0x23)
 *   engine-entry-chain-v1/hook-code-preimage-v1       port-name literal bytes
 *   startup-chain-v1/static-blocking-dependencies-v1  0x0012C668 / 0x0012C680
 *   The Thumb decode is authoritative for the Thumb ranges; the ARM decode over
 *   the same bytes is nonsense and is not used, and the original SVC/CP15
 *   instructions are never executed on the Vita.
 *
 * ORIGINAL FUNCTIONS RECOVERED HERE
 *   0x00100800  preferred port name        0x002E4480  pure name latch
 *   0x00100810..0x001008A4, 0x002E3DA0      the fourteen hook-slot setters
 *   0x00100B94  boot callback pair         0x0012C668 / 0x0012C680 the two
 *                                          atomic word stores
 *   0x002E4490, 0x002E449C, 0x002E3DAC, 0x00101038, 0x001010F4 the byte getters
 *   0x001010C8, 0x00101188, 0x001011E0      the three byte stores
 *   0x00100FA4, 0x00100FCC, 0x00100FE0, 0x00100FFC, 0x00101010, 0x00101044,
 *   0x00101090, 0x001010D4, 0x00101100, 0x0010113C, 0x00101168, 0x00101194
 *                                          the message / slot-dispatch family
 *   0x001008B0..0x001009A6  the mode selector, i.e. the native symbol that the
 *                           0x00100290 path registers at 0x00100B94
 *
 * WHAT IS NOT CLAIMED
 *   No game engine Main (0x001008B0 is a mode selector reached through the boot
 *   callback word, and 0x001009A8 is an event pump, not the engine Main), no GXM,
 *   no audio, no CG, no menu, no resource layer, no frame loop, no playability.
 *   The 1783 constructors of 0x00D22340..0x00D23F1C are not restored, skipped or
 *   replaced by anything here.  The dependency counts of this slice are not
 *   progress through the CG-to-menu flow.
 */
#include "application_hooks.h"

#include "application_internal.h"

/* ------------------------------------------------------------------------- */
/* Owned read-only port-name literals.                                        */
/*                                                                            */
/* These are the captured bytes at the three original read-only addresses,     */
/* taken from hook-code-preimage-v1/manifest.json: 0x00D141A9 "APT:S",         */
/* 0x00D141AF "APT:U", 0x00D141B5 "APT:A".  They are ordinary native read-only */
/* storage owned by this file: the original 32-bit words are never cast back   */
/* to character pointers, and the odd low bit of an original word does not     */
/* make it a Thumb entry point.                                                */
/* ------------------------------------------------------------------------- */
const char mhxx_app_port_name_apt_s[] = "APT:S"; /* original 0x00D141A9 */
const char mhxx_app_port_name_apt_u[] = "APT:U"; /* original 0x00D141AF */
const char mhxx_app_port_name_apt_a[] = "APT:A"; /* original 0x00D141B5 */

/* ------------------------------------------------------------------------- */
/* Port name: preferred name and pure latch.                                  */
/* ------------------------------------------------------------------------- */

/* 0x002E4480..0x002E448A:
 *   ldr r1,=0x00D40394 ; ldr r2,[r1,#8] ; cmp r2,#0 ; bne done ;
 *   str r0,[r1,#8] ; done: bx lr
 * Pure latch: the incoming pointer is stored into the +0x08 slot only when that
 * slot is empty, and R0 is returned UNCHANGED on both paths.  Nothing is
 * executed, opened or resolved here, so this is not a service connection.
 * A NULL `state` is outside the original defined input domain (the original
 * always has its static block); the store is refused and the incoming pointer is
 * still returned unchanged. */
const char *mhxx_app_latch_port_name(mhxx_app_state *state, const char *name)
{
    if (state == NULL) {
        return name;
    }
    /* The canonical native reference is the value: the raw 32-bit word of
     * mhxx_app_platform_block stays the captured pre-constructor seed and is
     * never read back as a second live pointer. */
    if (state->port_name_latched == NULL) {
        state->port_name_latched = name;
    }
    return name;
}

/* 0x00100800..0x0010080A:
 *   ldr r0,=0x00D40370 ; ldr r0,[r0,#4] ; bl 0x002E4480 ; pop {r4,pc}
 * The word it loads is the SECOND word of that two-word region, whose captured
 * target at 0x00D141AF reads "APT:U"; the native form uses the owned literal
 * instead of the original 32-bit word.  The latch returns its input unchanged,
 * so this returns the preferred name itself. */
const char *mhxx_app_preferred_port_name(mhxx_app_state *state)
{
    return mhxx_app_latch_port_name(state, mhxx_app_port_name_apt_u);
}

const char *mhxx_app_current_port_name(const mhxx_app_state *state)
{
    return (state == NULL) ? NULL : state->port_name_current;
}

const char *mhxx_app_latched_port_name(const mhxx_app_state *state)
{
    return (state == NULL) ? NULL : state->port_name_latched;
}

/* ------------------------------------------------------------------------- */
/* The two atomic word operations of the backend object.                       */
/* ------------------------------------------------------------------------- */

/* 0x0012C680..0x0012C698 (ARM): mov r1,#0 ; str r1,[r0] ; ldrex r3,[r0] ;
 * strex ip,r1,[r0] ; cmp ip,#0 ; bne retry ; bx lr.
 * The plain store and the exclusive pair are the original's atomicity
 * mechanism, not semantics to re-enact: the native form is ONE atomic 32-bit
 * store of 0, there is no DMB in the original and no wait for an old value.
 * NULL is the original 0 pointer word: no object, nothing to store, and the
 * unchanged (null) value still comes back. */
mhxx_app_backend_object *mhxx_app_backend_flag_clear(mhxx_app_backend_object *object)
{
    if (object == NULL) {
        return NULL;
    }
    atomic_store_explicit(&object->open_flag, 0u, memory_order_seq_cst);
    return object;
}

/* 0x0012C668..0x0012C67C (ARM): mov r1,#1 ; ldrex r2,[r0] ; strex ip,r1,[r0] ;
 * cmp ip,#0 ; bne retry ; bx lr.  Same reasoning: one atomic store of 1, and it
 * never waits for the word to have been 0.  This is not a mutex and not a lock;
 * the real PSV kernel mutex of startup_registry.h is a different primitive and
 * is untouched by this file. */
mhxx_app_backend_object *mhxx_app_backend_flag_set(mhxx_app_backend_object *object)
{
    if (object == NULL) {
        return NULL;
    }
    atomic_store_explicit(&object->open_flag, 1u, memory_order_seq_cst);
    return object;
}

/* ------------------------------------------------------------------------- */
/* Boot callback pair, original 0x00D40378 + 0x04 and + 0x08.                  */
/* ------------------------------------------------------------------------- */

/* 0x00100B94..0x00100B9A:
 *   ldr r2,=0x00D40378 ; str r1,[r2,#8] ; str r0,[r2,#4] ; bx lr
 * The original writes the ARGUMENT word first and the code word second, and the
 * native form keeps that order.  `callback` is a real native function pointer -
 * the recovered start path passes the compiled 0x001008B0 mode selector, never
 * the 0x001008B1 literal and never a placeholder. */
void mhxx_app_set_boot_callback(mhxx_app_state *state,
                                mhxx_app_boot_callback_fn callback,
                                uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->boot_callback_argument = argument; /* original store to +0x08 */
    state->boot_callback = callback;          /* original store to +0x04 */
}

/* ------------------------------------------------------------------------- */
/* The fourteen hook-slot setters.                                             */
/*                                                                             */
/* Slot k has its code word at 0x00D3F9D0 + 0x0C + 4k and its argument word at  */
/* 0x00D3F9D0 + 0x4C + 4k.  Thirteen setters store the argument word first and */
/* the code word second; 0x00100828 (slot 15) stores the code word first.  Each */
/* setter writes through the union member that describes its own observed       */
/* input list, so no function pointer is ever reinterpreted through another     */
/* function type.  Slots 13 and 14 have no setter, because no recovered path    */
/* writes them.                                                                 */
/* ------------------------------------------------------------------------- */

/* 0x0010085C: argument word +0x4C, then code word +0x0C (slot 0). */
void mhxx_app_hook_set_at_0010085c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_object_cycle fn,
                                   uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[0] = argument;
    state->hooks.fn[0].object_cycle = fn;
}

/* 0x0010088C: argument word +0x50, then code word +0x10 (slot 1). */
void mhxx_app_hook_set_at_0010088c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_answer fn,
                                   uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[1] = argument;
    state->hooks.fn[1].answer = fn;
}

/* 0x002E3DA0: argument word +0x54, then code word +0x14 (slot 2). */
void mhxx_app_hook_set_at_002e3da0(mhxx_app_state *state,
                                   mhxx_native_hook_fn_close_words fn,
                                   uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[2] = argument;
    state->hooks.fn[2].close_words = fn;
}

/* 0x00100838: argument word +0x58, then code word +0x18 (slot 3). */
void mhxx_app_hook_set_at_00100838(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[3] = argument;
    state->hooks.fn[3].word = fn;
}

/* 0x00100850: argument word +0x5C, then code word +0x1C (slot 4). */
void mhxx_app_hook_set_at_00100850(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[4] = argument;
    state->hooks.fn[4].word = fn;
}

/* 0x00100868: argument word +0x60, then code word +0x20 (slot 5). */
void mhxx_app_hook_set_at_00100868(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[5] = argument;
    state->hooks.fn[5].word = fn;
}

/* 0x001008A4: `str r1,[r2,#100]` (+0x64) then `str r0,[r2,#36]` (+0x24), slot 6. */
void mhxx_app_hook_set_at_001008a4(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[6] = argument;
    state->hooks.fn[6].word = fn;
}

/* 0x00100898: argument word +0x68, then code word +0x28 (slot 7). */
void mhxx_app_hook_set_at_00100898(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[7] = argument;
    state->hooks.fn[7].word = fn;
}

/* 0x00100810: argument word +0x6C, then code word +0x2C (slot 8). */
void mhxx_app_hook_set_at_00100810(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[8] = argument;
    state->hooks.fn[8].word = fn;
}

/* 0x00100844: argument word +0x70, then code word +0x30 (slot 9). */
void mhxx_app_hook_set_at_00100844(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[9] = argument;
    state->hooks.fn[9].word = fn;
}

/* 0x00100880: argument word +0x74, then code word +0x34 (slot 10). */
void mhxx_app_hook_set_at_00100880(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[10] = argument;
    state->hooks.fn[10].word = fn;
}

/* 0x00100874: argument word +0x78, then code word +0x38 (slot 11). */
void mhxx_app_hook_set_at_00100874(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[11] = argument;
    state->hooks.fn[11].word = fn;
}

/* 0x0010081C: argument word +0x7C, then code word +0x3C (slot 12). */
void mhxx_app_hook_set_at_0010081c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.argument[12] = argument;
    state->hooks.fn[12].word = fn;
}

/* 0x00100828: the one setter that stores the CODE word first (+0x48) and the
 * argument word second (+0x80 + 8 = +0x88), slot 15. */
void mhxx_app_hook_set_at_00100828(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument)
{
    if (state == NULL) {
        return;
    }
    state->hooks.fn[15].word = fn;
    state->hooks.argument[15] = argument;
}

/* ------------------------------------------------------------------------- */
/* Byte accessors of the services view at 0x00D3F9A8.                          */
/* ------------------------------------------------------------------------- */

/* 0x002E4490: `ldrb r0,[r1,#2]` - zero-extended. */
uint32_t mhxx_app_get_service_field_02a(const mhxx_app_state *state)
{
    return (uint32_t)state->globals.service_field_02a;
}

/* 0x002E449C: `ldrb r0,[r1,#3]` - zero-extended. */
uint32_t mhxx_app_get_service_field_02b(const mhxx_app_state *state)
{
    return (uint32_t)state->globals.service_field_02b;
}

/* 0x002E3DAC: `ldrb r0,[r1,#6]` - zero-extended. */
uint32_t mhxx_app_get_service_field_02e(const mhxx_app_state *state)
{
    return (uint32_t)state->globals.service_field_006;
}

/* 0x001010F4: `movs r0,#7 ; ldrsb r0,[r1,r0]` - sign-extended into the word. */
uint32_t mhxx_app_get_service_field_02f(const mhxx_app_state *state)
{
    return (uint32_t)(int32_t)(int8_t)state->globals.service_field_02f;
}

/* 0x00101038: `movs r0,#8 ; ldrsb r0,[r1,r0]` - sign-extended into the word. */
uint32_t mhxx_app_get_service_field_030(const mhxx_app_state *state)
{
    return (uint32_t)(int32_t)(int8_t)state->globals.service_field_030;
}

/* 0x001011E0: `movs r0,#0 ; strb r0,[r1,#3]`.  The original forms its own 0, so
 * every recovered call site passes 0 here; the parameter is the byte that
 * reaches the store, which is also what the sibling sites 0x001011D4 and
 * 0x001010E8 (value 1) of the same field need.  Only the low byte is stored, as
 * in the original strb. */
void mhxx_app_set_service_field_02b(mhxx_app_state *state, uint32_t value)
{
    if (state == NULL) {
        return;
    }
    state->globals.service_field_02b = (uint8_t)value;
}

/* 0x00101188: `movs r0,#0 ; strb r0,[r1,#7]` (0x001010E8 is the same field with
 * the value 1).  One byte only. */
void mhxx_app_set_service_field_02f(mhxx_app_state *state, uint32_t value)
{
    if (state == NULL) {
        return;
    }
    state->globals.service_field_02f = (uint8_t)value;
}

/* 0x001010C8: `movs r0,#0 ; strb r0,[r1,#8]` (0x0010102C is the same field with
 * the value 1).  One byte only. */
void mhxx_app_set_service_field_030(mhxx_app_state *state, uint32_t value)
{
    if (state == NULL) {
        return;
    }
    state->globals.service_field_030 = (uint8_t)value;
}

/* ------------------------------------------------------------------------- */
/* Internal plumbing of the message family.                                    */
/*                                                                             */
/* A typed binding of mhxx_app_mode_deps that is not installed (or a missing     */
/* mode table itself) is a real missing dependency: the stop token records that */
/* original callee VA, the helper returns UNSUPPORTED and the caller unwinds to */
/* mhxx_app_mode_selector, which reports has_result == 0.  Nothing is invented   */
/* on the way out: no 0 result, no fake success, no skipped call.  The hook     */
/* slots themselves are NEVER a missing dependency - an empty slot is the        */
/* original's own tested state and simply skips the call.                        */
/* ------------------------------------------------------------------------- */

static void hooks_stop(mhxx_app_stop *stop, uint32_t original_va)
{
    stop->original_va = original_va;
}

static int hooks_ready(const mhxx_app_stop *stop)
{
    return stop->original_va == 0u;
}

/* Owner pointer for a native hook call.  The original slot holds a code word
 * only, so the first parameter of the native hook types is the caller's owner
 * pointer: the same convention the typed bindings use. */
static void *hook_owner(const mhxx_app_dependencies *deps)
{
    return deps->userdata;
}

/* ------------------------------------------------------------------------- */
/* The message / slot-dispatch family the 0x001008B0 body calls, ascending      */
/* original address.  Each one is the recovered body of one original function;  */
/* `*out` is that function's original R0 word.  The first binding test of every */
/* helper also covers a NULL mode table, so the later tests need only their     */
/* own member.                                                                   */
/* ------------------------------------------------------------------------- */

/* 0x00100FA4..0x00100FC6:
 *   blx 0x0012E454(live R0) ; if (slot 8 && 0x002E50F4(slot) == 0) slot(arg 8) ;
 *   return 0x002E510C(5)
 * The slot result is dead; the returned word is the 0x002E510C one. */
static mhxx_native_status mhxx_app_msg_00100fa4(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop,
                                                uint32_t live_r0, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot;

    if ((mode == NULL) || (mode->at_0012E454 == NULL)) {
        hooks_stop(stop, 0x0012E454u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_0012E454(mode->userdata, live_r0);

    slot = state->hooks.fn[8].word; /* code +0x2C, argument +0x6C */
    if (slot != NULL) {
        if (mode->at_002E50F4 == NULL) {
            hooks_stop(stop, 0x002E50F4u);
            return MHXX_NATIVE_STATUS_UNSUPPORTED;
        }
        if (mode->at_002E50F4(mode->userdata, (uintptr_t)slot) == 0u) {
            /* 0x00100FBA reloads the code word (+0x2C) after the predicate and
             * immediately before the blx, so a callback the predicate installed
             * through its own userdata is the one that runs. */
            slot = state->hooks.fn[8].word;
            (void)slot(hook_owner(deps), state->hooks.argument[8]);
        }
    }
    if (mode->at_002E510C == NULL) {
        hooks_stop(stop, 0x002E510Cu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    *out = mode->at_002E510C(mode->userdata, 5u);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00100FCC..0x00100FD8: tail-call slot 12 (code +0x3C, argument +0x7C).  With
 * an empty slot the original returns with R0 still holding its 0x00D3F9D0
 * literal; that is an original address-space DATA word and is reproduced
 * verbatim.  Every recovered caller discards the value.  No binding, so this
 * cannot stop. */
static uint32_t mhxx_app_msg_00100fcc(const mhxx_app_state *state,
                                      const mhxx_app_dependencies *deps)
{
    mhxx_native_hook_fn_word slot = state->hooks.fn[12].word;

    if (slot == NULL) {
        return MHXX_APP_ORIGINAL_HOOK_TABLE_VA;
    }
    return slot(hook_owner(deps), state->hooks.argument[12]);
}

/* 0x00100FE0..0x00100FF6: if (slot 3) slot(arg 3) ; 0x002E5118(0) ; return 0.
 * The 0x002E5118 result is discarded and the function returns 0. */
static mhxx_native_status mhxx_app_msg_00100fe0(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot = state->hooks.fn[3].word; /* +0x18 / +0x58 */

    if (slot != NULL) {
        (void)slot(hook_owner(deps), state->hooks.argument[3]);
    }
    if ((mode == NULL) || (mode->at_002E5118 == NULL)) {
        hooks_stop(stop, 0x002E5118u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_002E5118(mode->userdata, 0u);
    *out = 0u; /* 0x00100FF4: movs r0,#0 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00100FFC..0x00101008: tail-call slot 9 (code +0x30, argument +0x70), or
 * return with the 0x00D3F9D0 word.  No binding. */
static uint32_t mhxx_app_msg_00100ffc(const mhxx_app_state *state,
                                      const mhxx_app_dependencies *deps)
{
    mhxx_native_hook_fn_word slot = state->hooks.fn[9].word;

    if (slot == NULL) {
        return MHXX_APP_ORIGINAL_HOOK_TABLE_VA;
    }
    return slot(hook_owner(deps), state->hooks.argument[9]);
}

/* 0x00101010..0x00101026: 0x002E5118(1) ; if (slot 4) slot(arg 4) ; return 0. */
static mhxx_native_status mhxx_app_msg_00101010(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot;

    if ((mode == NULL) || (mode->at_002E5118 == NULL)) {
        hooks_stop(stop, 0x002E5118u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_002E5118(mode->userdata, 1u);

    slot = state->hooks.fn[4].word; /* +0x1C / +0x5C */
    if (slot != NULL) {
        (void)slot(hook_owner(deps), state->hooks.argument[4]);
    }
    *out = 0u; /* 0x00101024: movs r0,#0 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00101044..0x0010108A.  Every path of the original ends at `movs r0,#0`, so
 * the function always returns 0; the words below only steer the control flow.
 * `live_r0` tracks the original's live R0 exactly where a callee takes it. */
static mhxx_native_status mhxx_app_msg_00101044(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop,
                                                uint32_t live_r0, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_object_cycle slot;
    uint32_t cycle_word;
    uint32_t accumulated;
    uint32_t probe;

    if ((mode == NULL) || (mode->at_002E5144 == NULL)) {
        hooks_stop(stop, 0x002E5144u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    accumulated = mode->at_002E5144(mode->userdata, live_r0); /* r4 */

    cycle_word = mhxx_app_get_service_field_02a(state);      /* r5, 0x002E4490 */
    if (mode->at_001019A0 == NULL) {
        hooks_stop(stop, 0x001019A0u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_001019A0(mode->userdata, cycle_word);

    /* Slot 0 (code +0x0C, argument +0x4C): r1 = the 0x002E5144 word, r2 = the
     * 0x002E4490 byte.  A zero slot result returns immediately. */
    slot = state->hooks.fn[0].object_cycle;
    if (slot != NULL) {
        live_r0 = slot(hook_owner(deps), state->hooks.argument[0], accumulated,
                       cycle_word);
        if (live_r0 == 0u) {
            *out = 0u;
            return MHXX_NATIVE_STATUS_COMPLETE;
        }
    } else {
        /* 0x00101056 loaded the hook-table literal into R0 and the branch below
         * keeps it there; the original passes that live word on. */
        live_r0 = MHXX_APP_ORIGINAL_HOOK_TABLE_VA;
    }
    if (accumulated == 0u) {
        *out = 0u;
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    if (mode->at_002E5150 == NULL) {
        hooks_stop(stop, 0x002E5150u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if (mode->at_002E5150(mode->userdata, live_r0) != 0u) {
        *out = 0u;
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    if (mode->at_002E515C == NULL) {
        hooks_stop(stop, 0x002E515Cu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    /* 0x00101076 `mov r0,r5` re-loads the 0x002E4490 byte for 0x002E515C; the two
     * following 0x002E5150 sites each pass the live R0 they are reached with,
     * i.e. the previous callee's own result word, not a fixed constant. */
    probe = mode->at_002E515C(mode->userdata, cycle_word);
    probe = mode->at_002E5150(mode->userdata, probe);
    if (probe == 1u) {
        *out = 0u;
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    (void)mode->at_002E5150(mode->userdata, probe);
    *out = 0u; /* 0x00101088: movs r0,#0 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00101090..0x001010BC:
 *   if (0x002E50F4(live R0) != 0) answer = 0 ;
 *   else { if (slot 5) answer = slot(arg 5) ;
 *          if (table flag byte == 0 && 0x002E5144(0) != 0) answer = 0 }
 *   return 0x002E5168(answer)
 * `live_r0` is the caller's live data word, not a hook code word. */
static mhxx_native_status mhxx_app_msg_00101090(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop,
                                                uint32_t live_r0, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot;
    uint32_t answer = 0u;

    if ((mode == NULL) || (mode->at_002E50F4 == NULL)) {
        hooks_stop(stop, 0x002E50F4u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if (mode->at_002E50F4(mode->userdata, (uintptr_t)live_r0) == 0u) {
        slot = state->hooks.fn[5].word; /* +0x20 / +0x60 */
        if (slot != NULL) {
            answer = slot(hook_owner(deps), state->hooks.argument[5]);
        }
        if (state->hooks.flag_000 == 0u) {
            if (mode->at_002E5144 == NULL) {
                hooks_stop(stop, 0x002E5144u);
                return MHXX_NATIVE_STATUS_UNSUPPORTED;
            }
            /* 0x001010B0 runs with R0 = the flag byte it has just tested, which
             * is 0 on this path (`bne` already left otherwise). */
            if (mode->at_002E5144(mode->userdata, 0u) != 0u) {
                answer = 0u;
            }
        }
    }
    if (mode->at_002E5168 == NULL) {
        hooks_stop(stop, 0x002E5168u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    *out = mode->at_002E5168(mode->userdata, answer);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x001010D4..0x001010E0: tail-call slot 10 (code +0x34, argument +0x74), or
 * return with the 0x00D3F9D0 word.  No binding. */
static uint32_t mhxx_app_msg_001010d4(const mhxx_app_state *state,
                                      const mhxx_app_dependencies *deps)
{
    mhxx_native_hook_fn_word slot = state->hooks.fn[10].word;

    if (slot == NULL) {
        return MHXX_APP_ORIGINAL_HOOK_TABLE_VA;
    }
    return slot(hook_owner(deps), state->hooks.argument[10]);
}

/* 0x00101100..0x00101136:
 *   answer = 0 ; table_word = (size >= 32) ? word at 0x00D25000 : 0 ;
 *   if (slot 1) slot(arg 1, table_word, &answer) ;
 *   0x002E5190(1, first_word, 0) ; 0x00101964(first_word, answer) ; return 0
 * The original's third register here is the literal 0x00D25000, i.e. exactly the
 * mode table's data-word binding; `size` is its second register input and its
 * fourth input is not used. */
static mhxx_native_status mhxx_app_msg_00101100(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop,
                                                uint32_t first_word, uint32_t size,
                                                uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_answer slot;
    uint32_t answer = 0u;
    uint32_t table_word = 0u;

    /* The mode table is needed by the callees below on every path, so a missing
     * table is the first refusal; each member is still tested immediately before
     * its own call, so no callee is skipped or reordered because a later one is
     * missing.  The original's third register here is the literal 0x00D25000 and
     * it is dereferenced only on the `size >= 32` path (0x0010110C). */
    if (mode == NULL) {
        hooks_stop(stop, 0x002E5190u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if (size >= 32u) {
        if (mode->table_word_00d25000 == NULL) {
            hooks_stop(stop, MHXX_APP_ORIGINAL_MODE_TABLE_WORD_VA);
            return MHXX_NATIVE_STATUS_UNSUPPORTED;
        }
        table_word = *mode->table_word_00d25000;
    }

    slot = state->hooks.fn[1].answer; /* +0x10 / +0x50 */
    if (slot != NULL) {
        /* The answer word travels by address and is reloaded afterwards, exactly
         * as the original reloads its frame word at 0x0010112C. */
        (void)slot(hook_owner(deps), state->hooks.argument[1], table_word, &answer);
    }
    if (mode->at_002E5190 == NULL) {
        hooks_stop(stop, 0x002E5190u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_002E5190(mode->userdata, 1u, first_word, 0u);
    if (mode->at_00101964 == NULL) {
        hooks_stop(stop, 0x00101964u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    /* 0x0010112C reloads the frame word, so a slot that answered is visible. */
    (void)mode->at_00101964(mode->userdata, first_word, answer);
    *out = 0u; /* 0x00101134: movs r0,#0 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x0010113C..0x00101162: 0x002E510C(4) ; if (slot 7 && 0x002E50F4(slot) == 0)
 * slot(arg 7) ; 0x001018F8(live R0) ; return 0x001019AC(live R0).  The incoming
 * R0 is not read by this function. */
static mhxx_native_status mhxx_app_msg_0010113c(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot;
    uint32_t live;

    if ((mode == NULL) || (mode->at_002E510C == NULL)) {
        hooks_stop(stop, 0x002E510Cu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    (void)mode->at_002E510C(mode->userdata, 4u);

    slot = state->hooks.fn[7].word; /* +0x28 / +0x68 */
    if (slot == NULL) {
        live = 0u; /* 0x00101146 left the zero code word in R0 */
    } else {
        if (mode->at_002E50F4 == NULL) {
            hooks_stop(stop, 0x002E50F4u);
            return MHXX_NATIVE_STATUS_UNSUPPORTED;
        }
        live = mode->at_002E50F4(mode->userdata, (uintptr_t)slot);
        if (live == 0u) {
            /* 0x00101154 reloads the code word (+0x28) after the predicate and
             * immediately before the blx, so a callback the predicate installed
             * through its own userdata is the one that runs. */
            slot = state->hooks.fn[7].word;
            live = slot(hook_owner(deps), state->hooks.argument[7]);
        }
    }
    if (mode->at_001018F8 == NULL) {
        hooks_stop(stop, 0x001018F8u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    live = mode->at_001018F8(mode->userdata, live);
    if (mode->at_001019AC == NULL) {
        hooks_stop(stop, 0x001019ACu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    *out = mode->at_001019AC(mode->userdata, live);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00101168..0x00101180: if (slot 6) { w = 0x002E50F4(slot) ;
 * if (w == 0) w = slot(arg 6) } else w = 0 ; return w.  The three paths return
 * the empty-slot 0, the 0x002E50F4 word, or the slot's own word. */
static mhxx_native_status mhxx_app_msg_00101168(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop, uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_word slot = state->hooks.fn[6].word; /* +0x24 / +0x64 */
    uint32_t word;

    if (slot == NULL) {
        *out = 0u;
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    if ((mode == NULL) || (mode->at_002E50F4 == NULL)) {
        hooks_stop(stop, 0x002E50F4u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    word = mode->at_002E50F4(mode->userdata, (uintptr_t)slot);
    if (word != 0u) {
        *out = word;
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    /* 0x0010117A reloads the code word (+0x24) after the predicate and
     * immediately before the blx, so a callback the predicate installed through
     * its own userdata is the one that runs. */
    slot = state->hooks.fn[6].word;
    *out = slot(hook_owner(deps), state->hooks.argument[6]);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00101194..0x001011C2: 0x002E5190(1, first_word, 0) ;
 * if (slot 2) slot(arg 2, first_word, second_word, third_word, fourth_word) ;
 * return 0.  Slot 2's callee sees the caller's four input words shifted by one
 * position (r1 = first, r2 = second, r3 = third, [sp] = fourth), which is the
 * input list of mhxx_native_hook_fn_close_words. */
static mhxx_native_status mhxx_app_msg_00101194(const mhxx_app_state *state,
                                                const mhxx_app_dependencies *deps,
                                                mhxx_app_stop *stop,
                                                uint32_t first_word,
                                                uint32_t second_word,
                                                uint32_t third_word,
                                                uint32_t fourth_word,
                                                uint32_t *out)
{
    const mhxx_app_mode_deps *mode = deps->mode;
    mhxx_native_hook_fn_close_words slot;

    if ((mode == NULL) || (mode->at_002E5190 == NULL)) {
        hooks_stop(stop, 0x002E5190u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    /* The first input is the literal 1 (`movs r0,#1` at 0x001011A2), the second
     * is the caller's first word (`mov r1,r6`) and the third is 0. */
    (void)mode->at_002E5190(mode->userdata, 1u, first_word, 0u);

    slot = state->hooks.fn[2].close_words; /* +0x14 / +0x54 */
    if (slot != NULL) {
        (void)slot(hook_owner(deps), state->hooks.argument[2], first_word,
                   second_word, third_word, fourth_word);
    }
    *out = 0u; /* 0x001011C0: movs r0,#0 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x001008B0..0x001009A6: the mode selector.                                   */
/*                                                                             */
/* This is the function the recovered start path registers at 0x00100B94 with   */
/* the argument word 0, so it is the native symbol behind                     */
/* mhxx_app_state.boot_callback.  Its own body reads the service bytes through  */
/* the recovered getters above, dispatches the hook slots of the message family, */
/* and stops at the first original callee that has no installed binding.        */
/* ------------------------------------------------------------------------- */

static mhxx_app_outcome mode_outcome_result(uint32_t value)
{
    mhxx_app_outcome outcome;

    outcome.status = MHXX_NATIVE_STATUS_COMPLETE;
    outcome.has_result = 1u;
    outcome.reserved0 = 0u;
    outcome.reserved1 = 0u;
    outcome.reserved2 = 0u;
    outcome.result = value;
    outcome.blocked_original_va = 0u;
    outcome.native_error = 0;
    return outcome;
}

static mhxx_app_outcome mode_outcome_blocked(const mhxx_app_stop *stop)
{
    mhxx_app_outcome outcome = mode_outcome_result(0u);

    outcome.status = MHXX_NATIVE_STATUS_UNSUPPORTED;
    outcome.has_result = 0u;
    outcome.blocked_original_va = stop->original_va;
    return outcome;
}

mhxx_app_outcome mhxx_app_mode_selector(mhxx_app_state *state,
                                        const mhxx_app_dependencies *deps,
                                        uint32_t argument)
{
    mhxx_app_stop stop;
    const mhxx_app_mode_deps *mode;
    uint32_t service_02a;
    uint32_t service_02e;
    uint32_t service_02b;
    uint32_t word = 0u;
    uint32_t answer_word = 0u;   /* original frame word [sp,#16] */
    uint32_t size_word = 0u;     /* original frame word [sp,#12] */
    uint32_t handle_word = 0u;   /* original frame word [sp,#8]  */
    uint32_t kind_word = 0u;     /* original frame word [sp,#20] */
    uint32_t returned = 1u;      /* original r4, `movs r4,#1` at 0x001008B2 */

    if ((state == NULL) || (deps == NULL)) {
        mhxx_app_outcome outcome = mode_outcome_result(0u);

        outcome.status = MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
        outcome.has_result = 0u;
        return outcome;
    }
    stop.original_va = 0u;
    mode = deps->mode;
    /* 0x001008B0 never reads the incoming R0: its first instruction pushes and
     * the next one forms #1.  The boot argument word is the pair member stored
     * by 0x00100B94, not an input of this body. */
    (void)argument;

    /* 0x001008B6..0x001008BA: r5 = 0x002E4490(). */
    service_02a = mhxx_app_get_service_field_02a(state);

    /* 0x001008BC..0x001008CA: if the 0x00D3F9B0 byte is non-zero, run the slot 9
     * tail-call and then clear that byte (0x001010C8 stores 0). */
    if (mhxx_app_get_service_field_030(state) != 0u) {
        (void)mhxx_app_msg_00100ffc(state, deps);
        mhxx_app_set_service_field_030(state, 0u);
    }

    /* 0x001008CC..0x001008D8: the 0x00D3F9AE byte selects the slot 12 path. */
    service_02e = mhxx_app_get_service_field_02e(state);
    if (service_02e != 0u) {
        (void)mhxx_app_msg_00100fcc(state, deps);
        return mode_outcome_result(returned); /* 0x001008D8 -> 0x00100992, r4 = 1 */
    }

    /* 0x001008DA..0x001008E0: r5 == 1 or r5 == 2 -> 0x00101044, with the live R0
     * of this site, i.e. the 0x002E3DAC byte read above. */
    if ((service_02a == 1u) || (service_02a == 2u)) {
        if (mhxx_app_msg_00101044(state, deps, &stop, service_02e, &word)
            != MHXX_NATIVE_STATUS_COMPLETE) {
            return mode_outcome_blocked(&stop);
        }
        return mode_outcome_result(word); /* 0x00100904: mov r4,r0 */
    }

    /* 0x001008E2..0x001008E8: the first read of the 0x00D3F9AB byte. */
    if (mhxx_app_get_service_field_02b(state) == 0u) {
        /* 0x00100926..0x00100936: the 0x00D3F9AF byte selects slot 10 + clear. */
        if (mhxx_app_get_service_field_02f(state) != 0u) {
            (void)mhxx_app_msg_001010d4(state, deps);
            mhxx_app_set_service_field_02f(state, 0u);
            return mode_outcome_result(returned);
        }
        /* 0x00100938..0x0010094E: 0x00101374 with its six original inputs.  The
         * four frame words are zero-initialised native locals, because the
         * original passes uninitialised frame words there; the original r4 (= 1)
         * is also the size input 1 << 12 = 0x1000 and stays the default result. */
        if (mode == NULL || mode->at_00101374 == NULL) {
            hooks_stop(&stop, 0x00101374u);
            return mode_outcome_blocked(&stop);
        }
        word = mode->at_00101374(mode->userdata, &answer_word, &kind_word,
                                 MHXX_APP_ORIGINAL_MODE_TABLE_WORD_VA,
                                 MHXX_APP_ORIGINAL_MODE_TABLE_SIZE_WORD, &size_word,
                                 &handle_word);
        /* 0x00100952/0x00100954: mov r1,pc ; bl 0x002E3B78 - the diagnosis
         * wrapper, which only calls 0x00101840 for a negative result word. */
        (void)mhxx_app_report_result(deps, &stop, word,
                                     MHXX_APP_ORIGINAL_SOURCE_SITE_00100952);
        if (!hooks_ready(&stop)) {
            return mode_outcome_blocked(&stop);
        }
        switch (kind_word) {
        case 2u:
            if (mhxx_app_msg_00101100(state, deps, &stop, answer_word, size_word,
                                      &word) != MHXX_NATIVE_STATUS_COMPLETE) {
                return mode_outcome_blocked(&stop);
            }
            returned = word; /* 0x00100986: mov r4,r0 */
            break;
        case 5u:
            if (mhxx_app_msg_00101194(state, deps, &stop, answer_word,
                                      MHXX_APP_ORIGINAL_MODE_TABLE_WORD_VA,
                                      size_word, handle_word,
                                      &word) != MHXX_NATIVE_STATUS_COMPLETE) {
                return mode_outcome_blocked(&stop);
            }
            returned = word;
            break;
        case 8u:
            if (mhxx_app_msg_00100fe0(state, deps, &stop, &word)
                != MHXX_NATIVE_STATUS_COMPLETE) {
                return mode_outcome_blocked(&stop);
            }
            returned = word;
            break;
        case 9u:
            if (mhxx_app_msg_00101010(state, deps, &stop, &word)
                != MHXX_NATIVE_STATUS_COMPLETE) {
                return mode_outcome_blocked(&stop);
            }
            returned = word;
            break;
        default:
            /* 0x00100968: bne 0x00100988 - no callee, r4 keeps the 1. */
            break;
        }
        /* 0x00100988..0x0010098E: the frame handle word is closed by 0x002E3D98,
         * which is ARM `svc 0x23`.  This platform has no owned-capability
         * mapping for a close, so the flow STOPS here instead of guessing a
         * generic delete or reporting a fake 0 result. */
        if (handle_word != 0u) {
            hooks_stop(&stop, 0x002E3D98u);
            return mode_outcome_blocked(&stop);
        }
        return mode_outcome_result(returned);
    }

    /* 0x001008EA..0x0010091E: the byte is read a SECOND time (the original calls
     * 0x002E449C twice, and the second value steers the switch).  Every branch,
     * including the default, falls through 0x0010091E, clears the byte and
     * returns 0. */
    service_02b = mhxx_app_get_service_field_02b(state);
    switch (service_02b) {
    case 1u:
        if (mhxx_app_msg_00101090(state, deps, &stop, service_02b, &word)
            != MHXX_NATIVE_STATUS_COMPLETE) {
            return mode_outcome_blocked(&stop);
        }
        break;
    case 2u:
        if (mhxx_app_msg_0010113c(state, deps, &stop, &word)
            != MHXX_NATIVE_STATUS_COMPLETE) {
            return mode_outcome_blocked(&stop);
        }
        break;
    case 3u:
        if (mhxx_app_msg_00100fa4(state, deps, &stop, service_02b, &word)
            != MHXX_NATIVE_STATUS_COMPLETE) {
            return mode_outcome_blocked(&stop);
        }
        break;
    case 4u:
        if (mhxx_app_msg_00101168(state, deps, &stop, &word)
            != MHXX_NATIVE_STATUS_COMPLETE) {
            return mode_outcome_blocked(&stop);
        }
        break;
    default:
        break;
    }
    mhxx_app_set_service_field_02b(state, 0u); /* 0x0010091E: bl 0x001011E0 */
    return mode_outcome_result(0u);            /* 0x00100922: movs r4,#0 */
}

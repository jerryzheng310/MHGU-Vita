/* Implementation of the recovered application start / lifecycle chain.
 *
 * PROVENANCE (read-only): the original image
 *   references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   (12996608 bytes, sha256
 *    961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018)
 * The raw instruction words are NOT copied into this file: only their recovered
 * behaviour is expressed as ordinary native C.  There is no instruction table,
 * no decoder, no opcode switch, no PC stepping, no CPU register array, no
 * per-word guest memory helper and no original-VA resolution helper here.
 *
 * Captured ranges this file implements (see
 * docs/evidence/static-native/startup-chain-v1/, all static disassembly):
 *   static-application-main-thumb-v1        0x0010004C..0x0010017A  (Thumb)
 *   static-blocking-dependencies-v1/first-12BB74
 *                                           0x0012BB74..0x0012BBFC  (ARM)
 *   static-main-dependencies-v1/app-helpers 0x00100260..0x001004F0  (Thumb)
 *   static-main-dependencies-v1/import-call-targets
 *                                           0x002E3AE0..0x002E3B9E  (Thumb)
 * The Thumb decoding above is authoritative; the ARM decode in static-entry-v1
 * over the same bytes is wrong after 0x00100048 and is not used.
 *
 * WHAT IS EXPRESSED
 *   Real native functions calling one another over real native data:
 *   mhxx_application_start -> mhxx_application_init -> the 0x00100260.. helpers
 *   and the 0x002E3Axx helpers -> mhxx_application_finalize.  Every original
 *   call edge inside the recovered ranges is one native call, in the original
 *   order, with the original out-parameters, bit extractions and early exits.
 *
 * WHAT IS NOT
 *   The callees whose bodies are outside those ranges are typed native bindings
 *   (mhxx_app_dependencies).  A NULL member STOPS the flow at that original call
 *   site and the public entry reports has_result == 0 - never a fabricated 0
 *   result, handle, allocation, service, skipped constructor or "success".
 *   Installing a binding is not an engine implementation; the unresolved VAs are
 *   listed here and in the handoff, not hidden behind a resolver.
 *
 * NOT CLAIMED: no GXM, no audio, no CG, no menu, no resource/file/save layer, no
 * native frame loop, no production service binding.  The current Vita
 * application still links its old interpreter; this file is a code slice.
 */
#include "application.h"

#include "application_hooks.h"
#include "application_internal.h"

/* 0x00100422, 0x00100476 and 0x001004C4 all execute `adds r0,#0x80` on the
 * frame base 0x002E3F10 returns before the result is used as the object. */
#define MHXX_APP_FRAME_OBJECT_BIAS_BYTES 0x80u

/* ------------------------------------------------------------------------- */
/* Call/stop plumbing.  These are native bookkeeping only: no CPU flags, no    */
/* register file, no emulated stack.  They exist so that an unimplemented      */
/* original callee ends the flow instead of returning an invented value.      */
/* ------------------------------------------------------------------------- */

static int app_ready(const mhxx_app_stop *stop)
{
    return stop->original_va == 0u;
}

static mhxx_app_call app_complete(uint32_t value)
{
    mhxx_app_call call;

    call.status = MHXX_NATIVE_STATUS_COMPLETE;
    call.value = value;
    return call;
}

static mhxx_app_call app_unsupported(void)
{
    mhxx_app_call call;

    call.status = MHXX_NATIVE_STATUS_UNSUPPORTED;
    call.value = 0u;
    return call;
}

/* Record the original callee that has no native implementation and report the
 * call as not completed.  The recorded word is a DEBUG SOURCE constant. */
static mhxx_app_call app_block(mhxx_app_stop *stop, uint32_t original_va)
{
    stop->original_va = original_va;
    return app_unsupported();
}

/* Build one public outcome.  `has_result` records only whether the original R0
 * word exists for this call; when it is 0 the result word is N/A and stays 0.
 * The status words are this platform's own domain (see svc_platform.h), never
 * 3DS Result codes. */
static mhxx_app_outcome mhxx_app_outcome_make(mhxx_native_status status, int has_result,
                                              uint32_t result, uint32_t blocked_original_va)
{
    mhxx_app_outcome outcome;

    outcome.status = status;
    outcome.has_result = (has_result != 0) ? 1u : 0u;
    outcome.reserved0 = 0u;
    outcome.reserved1 = 0u;
    outcome.reserved2 = 0u;
    outcome.result = result;
    outcome.blocked_original_va = blocked_original_va;
    outcome.native_error = 0;
    return outcome;
}

static mhxx_app_outcome app_pending(const mhxx_app_stop *stop)
{
    return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_UNSUPPORTED, 0, 0u, stop->original_va);
}

/* One native platform call failed (host storage or kernel).  There is no
 * recovered ABI word, so has_result stays 0 and the raw native code travels in
 * `native_error`; this is never turned into a 3DS Result or a fake 0. */
static mhxx_app_outcome app_native_failure(mhxx_native_status status,
                                           uint32_t blocked_original_va,
                                           int native_error)
{
    mhxx_app_outcome outcome = mhxx_app_outcome_make(status, 0, 0u, blocked_original_va);

    outcome.native_error = native_error;
    return outcome;
}

/* ------------------------------------------------------------------------- */
/* Recovered data accessors and helpers, ascending original address.          */
/* ------------------------------------------------------------------------- */

/* 0x00100260..0x00100272:
 *   ldr r0,=0x00D3F9A8 ; ldr r0,[r0,#24] ; lsls r0,r0,#29 ;
 *   lsrs r0,r0,#29 ; cmp r0,#6 ; movs r0,#0 / movs r0,#1
 * `lsls #29` + `lsrs #29` keeps bits [2:0], so the test is
 * ((service_word_018 & 7) == 6).  There is no "mode 6" name in the recovered
 * ranges, so the field keeps its offset-based name. */
uint32_t mhxx_app_service_mode_is_six(const mhxx_app_state *state)
{
    return ((state->globals.service_word_018 & 0x00000007u) == 0x00000006u) ? 1u : 0u;
}

/* 0x00100278..0x0010027C: str r0,[r1,#24] on 0x00D3F9A8 - a full 32-bit store. */
void mhxx_app_set_service_word_018(mhxx_app_state *state, uint32_t value)
{
    state->globals.service_word_018 = value;
}

/* 0x00100290..0x0010030A: fifteen two-word calls in this exact order.  None of
 * them is a binding any more: 0x00100B94 and the fourteen hook-slot setters are
 * recovered native functions (application_hooks.c), so this path no longer stops
 * on a NULL slot and no longer casts the 0x0010030C literal.  Every result is
 * still dead in the original (R0 is overwritten by `movs r1,#0 ; mov r0,r1`
 * right before the next call), so only the writes are observable. */
mhxx_native_status mhxx_app_run_startup_hooks(mhxx_app_state *state,
                                              const mhxx_app_dependencies *deps,
                                              mhxx_app_stop *stop)
{
    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if (state == NULL) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    /* Nothing below is a typed binding: the signature keeps `deps` only because
     * the recovered call chain passes it. */
    (void)deps;

    /* 0x00100296: bl 0x00100B94 with the 0x0010030C literal 0x001008B1 and 0.
     * The native form registers the COMPILED 0x001008B0 mode selector itself -
     * not the original Thumb word, not an integer VA cast, not a placeholder -
     * together with its unchanged 0 argument word. */
    mhxx_app_set_boot_callback(state, mhxx_app_mode_selector, 0u);

    /* 0x0010029A..0x0010030A: the fourteen slot clears in the original order.
     * Each setter is the recovered body of that original two-word setter and
     * writes exactly its own slot with (NULL, 0); slots 13 and 14 (the code words
     * at 0x00D3FA10 / 0x00D3FA14) are the two this path never touches and stay
     * as they are.  A native setter cannot fail, so there is nothing to test
     * between them - which is exactly what the original's dead results mean. */
    mhxx_app_hook_set_at_0010085c(state, NULL, 0u); /* 0x0010085C, slot 0  */
    mhxx_app_hook_set_at_0010088c(state, NULL, 0u); /* 0x0010088C, slot 1  */
    mhxx_app_hook_set_at_002e3da0(state, NULL, 0u); /* 0x002E3DA0, slot 2  */
    mhxx_app_hook_set_at_00100838(state, NULL, 0u); /* 0x00100838, slot 3  */
    mhxx_app_hook_set_at_00100850(state, NULL, 0u); /* 0x00100850, slot 4  */
    mhxx_app_hook_set_at_00100868(state, NULL, 0u); /* 0x00100868, slot 5  */
    mhxx_app_hook_set_at_001008a4(state, NULL, 0u); /* 0x001008A4, slot 6  */
    mhxx_app_hook_set_at_00100898(state, NULL, 0u); /* 0x00100898, slot 7  */
    mhxx_app_hook_set_at_00100810(state, NULL, 0u); /* 0x00100810, slot 8  */
    mhxx_app_hook_set_at_00100844(state, NULL, 0u); /* 0x00100844, slot 9  */
    mhxx_app_hook_set_at_00100880(state, NULL, 0u); /* 0x00100880, slot 10 */
    mhxx_app_hook_set_at_00100874(state, NULL, 0u); /* 0x00100874, slot 11 */
    mhxx_app_hook_set_at_0010081c(state, NULL, 0u); /* 0x0010081C, slot 12 */
    mhxx_app_hook_set_at_00100828(state, NULL, 0u); /* 0x00100828, slot 15 */
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00100310..0x00100328:
 *   ldr r0,[r4,#8] ; cmp r0,#0 ; bne 0x00100328
 *   r0 = 0x00D3F980 + 16 ; blx 0x0012C680 ; str r0,[r4,#8] ; blx 0x0012C668
 * 0x0012C680 and 0x0012C668 are recovered native functions now: each is ONE C11
 * atomic 32-bit store into the object word, with the pointer returned unchanged.
 * Neither is a mutex, a lock or a wait, and the native exclusive-load /
 * exclusive-store pair is not re-enacted as a per-operation reservation.
 * The store into 0x00D3F988 happens BEFORE the second call, so it stays
 * committed if the flow stops after this point - original order preserved. */
mhxx_native_status mhxx_app_ensure_backend(mhxx_app_state *state,
                                           const mhxx_app_dependencies *deps,
                                           mhxx_app_stop *stop)
{
    mhxx_app_backend_object *object;

    /* Neither recovered callee is a binding, so nothing can be missing here. */
    (void)deps;

    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    /* 0x00100314/0x00100316 test the original 0x00D3F988 pointer word.  The
     * canonical native reference replaces that word - the raw page word stays the
     * captured 0 seed and is never a second live pointer - so NULL is exactly the
     * original 0 word and non-NULL is exactly the original stored address. */
    if (state->backend_object != NULL) {
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    /* 0x00100318/0x0010031A: blx 0x0012C680 with R0 = 0x00D3F990, the address of
     * the object: one atomic store of 0 into its word, pointer returned
     * unchanged. */
    object = mhxx_app_backend_flag_clear(&state->backend_object_storage);
    /* 0x0010031E: str r0,[r4,#8]. */
    state->backend_object = object;
    /* 0x00100320/0x00100322: blx 0x0012C668: one atomic store of 1 into the same
     * word.  It never waits for the old word to be 0. */
    (void)mhxx_app_backend_flag_set(object);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00100330..0x00100334:
 *   ldr r1,[pc,#4] -> 0x00100338 literal 0x00D3F9A8 ; str r0,[r1,#20].
 * The target is 0x00D3F9BC = 0x00D3F9A8 + 0x14 = globals + 0x3C, i.e. the
 * services view's +0x14 word - NOT the platform block's +0x24 word at
 * 0x00D403B8, which is only a captured static DATA value seeded by
 * mhxx_application_state_clear and written by no recovered function. */
void mhxx_app_set_service_word_014(mhxx_app_state *state, uint32_t value)
{
    state->globals.service_word_014 = value;
}

/* 0x0010033C..0x00100340: str r0,[r1,#0] with r1 = 0x00D403A0. */
void mhxx_app_set_platform_word_00c(mhxx_app_state *state, uint32_t value)
{
    state->platform.word_00c = value;
}

/* 0x00100370..0x001003F4: framework/task registration.
 *
 * The registration table is built in the original's own frame (sp+16..sp+31)
 * with a single zero word at sp+32, and the three code pointers inside it stay
 * original 32-bit words: relocating them to native functions is the 0x0012C74C
 * binding's unresolved business, not something this slice invents.
 *
 * The eight arguments of 0x0012C74C are reproduced in the same order; that four
 * of them travelled on the ARM stack is an ABI detail, not semantics, so they
 * are ordinary native parameters here.  The eighth is the original's fourth
 * stack word [sp,#12], stored as 0 at 0x001003CE: it is a real original input,
 * not a fabricated native output. */
mhxx_native_status mhxx_app_register_task(mhxx_app_state *state,
                                          const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop,
                                          uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint32_t registrations[5];
    uint32_t table_word;
    uint32_t result;

    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }

    /* 0x0010037C/0x00100380: r0 = 0x00DBC8C4, r1 = 0, blx 0x002E3DDC */
    if (deps->at_002E3DDC == NULL) {
        (void)app_block(stop, 0x002E3DDCu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    deps->at_002E3DDC(deps->userdata, &state->framework.word_004, 0u);
    /* 0x00100384/0x00100386: bl 0x002E3E28 on the same address */
    if (deps->at_002E3E28 == NULL) {
        (void)app_block(stop, 0x002E3E28u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    deps->at_002E3E28(deps->userdata, &state->framework.word_004);
    /* 0x0010038E: str r6,[r4,#4] - a1 into 0x00DBC8C4, before the next call */
    state->framework.word_004 = a1;

    /* 0x0010038A..0x00100390: r0 = 0x00DBC8C0, r1 = 0, blx 0x002E3DDC */
    deps->at_002E3DDC(deps->userdata, &state->framework.word_000, 0u);
    /* 0x00100394/0x00100396: bl 0x002E3E28 */
    deps->at_002E3E28(deps->userdata, &state->framework.word_000);
    /* 0x001003A0: str r5,[r4,#0] - a2 into 0x00DBC8C0 */
    state->framework.word_000 = a2;

    /* 0x0010039E/0x001003A2: r0 = 0x00DBC8C8, r1 = 0, blx 0x002E3DDC */
    deps->at_002E3DDC(deps->userdata, &state->framework.word_008, 0u);

    /* 0x001003A6..0x001003AA: r0 = 0x00D4038C, r1 = 1, blx 0x002E3E3C */
    if (deps->at_002E3E3C == NULL) {
        (void)app_block(stop, 0x002E3E3Cu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    deps->at_002E3E3C(deps->userdata, state->boot.object_014, 1u);

    /* 0x001003B4..0x001003B8: r0 = 0x00D4038C - 20 = 0x00D40378, strb r1 = 0.
     * 0x001003B6 keeps that base in r4 and 0x001003C8 adds 12 to it, so the r0
     * of the 0x0012C74C call below is 0x00D40384, not this base. */
    state->boot.flag_000 = 0u;

    /* 0x001003BA..0x001003C6: the frame-built registration table.  The original
     * fills sp+16..sp+31 with the four entries below and sp+32 with one zero
     * word (0x001003C6 `str r1,[sp,#32]`), i.e. five CONTIGUOUS words.  That
     * zero fifth word is the terminator r3 addresses, so the native table is one
     * five-word array instead of four words plus an unrelated local. */
    registrations[0] = 4u;
    registrations[1] = MHXX_APP_ORIGINAL_CODE_POINTER_0012D61C;
    registrations[2] = MHXX_APP_ORIGINAL_CODE_POINTER_0012D648;
    registrations[3] = MHXX_APP_ORIGINAL_CODE_POINTER_0012D638;
    registrations[4] = 0u;
    /* 0x001003D8/0x001003DA: r5 = 1 << 12 added to the 0x00100404 literal. */
    table_word = MHXX_APP_ORIGINAL_TABLE_BASE_VA + MHXX_APP_ORIGINAL_TABLE_BASE_BIAS;

    /* 0x001003E6: blx 0x0012C74C.  The eight original inputs, in order, are
     *   r0       = 0x00D40384 = boot + 0x0C: 0x001003B4 `subs r0,#20` forms the
     *              0x00D40378 base the 0x001003B8 flag store uses, and the
     *              0x001003C8 `adds r4,#12` (mov r0,r4 at 0x001003E2) forms the
     *              0x00D40384 this call receives - NOT the boot region base,
     *   r1       = &registrations (the sp+16 table base, 0x001003E0),
     *   r2       = 0x001009A9,
     *   r3       = &registrations[4] (0x001003DE `add r3,sp,#32`: the address of
     *              the zero fifth table word).  The 0x001003C0 value
     *              `subs r3,r1,#2` = 0xFFFFFFFE is NOT this register: 0x001003D6
     *              `str r3,[sp,#8]` spills that word as the seventh input,
     *   [sp,#0]  = table_word, [sp,#4] = a0, [sp,#8] = 0xFFFFFFFE,
     *   [sp,#12] = 0 (stored at 0x001003CE).
     * Every native argument equals the proven word at its original position.
     * The five-word table stays contiguous for the duration of the call; the
     * three original code-pointer words inside it stay unrelocated because the
     * 0x0012C74C body is an unresolved dependency. */
    if (deps->at_0012C74C == NULL) {
        (void)app_block(stop, 0x0012C74Cu);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    result = deps->at_0012C74C(deps->userdata, state->boot.object_00c, registrations,
                                MHXX_APP_ORIGINAL_CODE_POINTER_001009A9, &registrations[4],
                                table_word, a0, MHXX_APP_NEGATIVE_TWO, 0u);

    /* 0x001003EA: cmp r0,#0 ; 0x001003EC: bge 0x001003F2 */
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        /* 0x001003EE: blx 0x002E3EA0 with R0 still the negative result */
        if (deps->at_002E3EA0 == NULL) {
            (void)app_block(stop, 0x002E3EA0u);
            return MHXX_NATIVE_STATUS_UNSUPPORTED;
        }
        deps->at_002E3EA0(deps->userdata, result);
    }
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x00100414..0x00100460: object kind "2".
 *
 * The original reloads the object slot from its own stack word before each use
 * (0x00100436, 0x0010045C) so a binding may legitimately replace the slot; that
 * reload is reproduced instead of caching the pointer.  `object` is rebuilt from
 * the slot after every dependency call for the same reason, and the fixed word
 * offsets (+4, +8, +12) are the recovered `str`/`ldr` offsets. */
mhxx_app_call mhxx_app_create_runtime_object_a(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop,
                                               uint32_t a0_word, uint32_t a1_word,
                                               uint32_t *out_a2, uint32_t *out_a3)
{
    uint8_t *frame;
    void *object_slot;
    uint32_t *object;
    uint32_t result;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    /* 0x0010041E: blx 0x002E3F10 with r0 = a0_word ;
     * 0x00100422: adds r0,#0x80 ; 0x00100424: str r0,[sp,#4] */
    if (deps->at_002E3F10 == NULL) {
        return app_block(stop, 0x002E3F10u);
    }
    frame = (uint8_t *)deps->at_002E3F10(deps->userdata, (uintptr_t)a0_word);
    object_slot = (void *)(frame + MHXX_APP_FRAME_OBJECT_BIAS_BYTES);

    /* 0x00100426..0x00100432: r0 = &slot, r1 = 2, r2 = 2, r3 = 0, stack word 0 */
    if (deps->at_002E3F18 == NULL) {
        return app_block(stop, 0x002E3F18u);
    }
    deps->at_002E3F18(deps->userdata, &object_slot, 2u, 2u, 0u, 0u);

    /* 0x00100436/0x00100438: reload the slot, store a1_word at object + 8 */
    object = (uint32_t *)object_slot;
    object[2] = a1_word;
    /* 0x0010043A: store a0_word at object + 4 */
    object[1] = a0_word;

    /* 0x0010043C..0x00100440: r0 = [0x00D403A4] (its VALUE, not its address),
     * then blx 0x002E3F38 */
    if (deps->at_002E3F38 == NULL) {
        return app_block(stop, 0x002E3F38u);
    }
    result = deps->at_002E3F38(deps->userdata, state->platform.object_word_010);
    /* 0x00100444: cmp r0,#0 ; 0x00100446: blt 0x00100460 */
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        return app_complete(result);
    }

    /* 0x00100448..0x00100450: *out_a2 = 0x002E3F40(&slot, 3) */
    if (deps->at_002E3F40 == NULL) {
        return app_block(stop, 0x002E3F40u);
    }
    *out_a2 = deps->at_002E3F40(deps->userdata, &object_slot, 3u);
    /* 0x00100452..0x0010045A: *out_a3 = 0x002E3F40(&slot, 4) */
    *out_a3 = deps->at_002E3F40(deps->userdata, &object_slot, 4u);

    /* 0x0010045C/0x0010045E: reload the slot and return its word at +4 */
    object = (uint32_t *)object_slot;
    return app_complete(object[1]);
}

/* 0x00100468..0x001004B4: object kind "1".
 * Same reload discipline as kind "2".  a0_addr is both an input (the address
 * itself is the 0x002E3F10 argument) and an output (0x001004AE stores through
 * it), which is why it is a pointer parameter and not a copied word. */
mhxx_app_call mhxx_app_create_runtime_object_b(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop,
                                               uint32_t *a0_addr, uint32_t a1,
                                               uint32_t *out_a2, uint32_t *out_a3)
{
    uint8_t *frame;
    void *object_slot;
    uint32_t *object;
    uint32_t result;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    /* 0x00100472: blx 0x002E3F10 with r0 = a0_addr ;
     * 0x00100476: adds r0,#0x80 */
    if (deps->at_002E3F10 == NULL) {
        return app_block(stop, 0x002E3F10u);
    }
    frame = (uint8_t *)deps->at_002E3F10(deps->userdata, (uintptr_t)(void *)a0_addr);
    object_slot = (void *)(frame + MHXX_APP_FRAME_OBJECT_BIAS_BYTES);

    /* 0x0010047A..0x00100486: r0 = &slot, r1 = 1, r2 = 1, r3 = 0, stack word 0 */
    if (deps->at_002E3F18 == NULL) {
        return app_block(stop, 0x002E3F18u);
    }
    deps->at_002E3F18(deps->userdata, &object_slot, 1u, 1u, 0u, 0u);

    /* 0x0010048A/0x0010048C: reload the slot, store a1 at object + 4 */
    object = (uint32_t *)object_slot;
    object[1] = a1;

    /* 0x0010048E..0x00100492: r0 = [0x00D403A4] VALUE, blx 0x002E3F38 */
    if (deps->at_002E3F38 == NULL) {
        return app_block(stop, 0x002E3F38u);
    }
    result = deps->at_002E3F38(deps->userdata, state->platform.object_word_010);
    /* 0x00100496: cmp r0,#0 ; 0x00100498: blt 0x001004B4 */
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        return app_complete(result);
    }

    /* 0x0010049A..0x001004A0: reload the slot, *out_a2 = object + 8 */
    object = (uint32_t *)object_slot;
    *out_a2 = object[2];
    /* 0x001004A2..0x001004A6: reload the slot again, *out_a3 = object + 12 */
    object = (uint32_t *)object_slot;
    *out_a3 = object[3];

    /* 0x001004A8..0x001004AE: *a0_addr = 0x002E3F40(&slot, 5) */
    if (deps->at_002E3F40 == NULL) {
        return app_block(stop, 0x002E3F40u);
    }
    *a0_addr = deps->at_002E3F40(deps->userdata, &object_slot, 5u);

    /* 0x001004B0/0x001004B2: reload the slot and return its word at +4 */
    object = (uint32_t *)object_slot;
    return app_complete(object[1]);
}

/* 0x001004BC..0x001004F0: the finalization object.
 *
 * 0x001004D8/0x001004DC/0x001004DE load the LOW BYTE of the spilled argument and
 * store exactly one byte at object + 4, so the returned word keeps the upper
 * three bytes the frame setup left there.  Widening that to a 32-bit store would
 * change the recovered behaviour, so it stays a byte store. */
mhxx_app_call mhxx_app_release_runtime_object(mhxx_app_state *state,
                                              const mhxx_app_dependencies *deps,
                                              mhxx_app_stop *stop,
                                              uint32_t arg)
{
    uint8_t *frame;
    void *object_slot;
    uint32_t *object;
    uint32_t result;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    /* 0x001004C0: blx 0x002E3F10 with the live r0 = arg ;
     * 0x001004C4: adds r0,#0x80 */
    if (deps->at_002E3F10 == NULL) {
        return app_block(stop, 0x002E3F10u);
    }
    frame = (uint8_t *)deps->at_002E3F10(deps->userdata, (uintptr_t)arg);
    object_slot = (void *)(frame + MHXX_APP_FRAME_OBJECT_BIAS_BYTES);

    /* 0x001004C8..0x001004D4: r0 = &slot, r1 = 0x55, r2 = 1, r3 = 0, word 0 */
    if (deps->at_002E3F18 == NULL) {
        return app_block(stop, 0x002E3F18u);
    }
    deps->at_002E3F18(deps->userdata, &object_slot, 0x00000055u, 1u, 0u, 0u);

    /* 0x001004DA..0x001004DE: strb of the argument's low byte at object + 4 */
    object = (uint32_t *)object_slot;
    ((uint8_t *)object)[4] = (uint8_t)arg;

    /* 0x001004E0..0x001004E4: r0 = [0x00D403A4] VALUE, blx 0x002E3F38 */
    if (deps->at_002E3F38 == NULL) {
        return app_block(stop, 0x002E3F38u);
    }
    result = deps->at_002E3F38(deps->userdata, state->platform.object_word_010);
    /* 0x001004E8: cmp r0,#0 ; 0x001004EA: blt 0x001004F0 */
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        return app_complete(result);
    }

    /* 0x001004EC/0x001004EE: return the word at object + 4 */
    object = (uint32_t *)object_slot;
    return app_complete(object[1]);
}

/* 0x002E3AE0..0x002E3B0C: one runtime cycle.
 * The zero byte flag at 0x00D40394 is read once at the top; the failure branch
 * clears 0x00D4039C, calls 0x00100800 and then re-runs 0x002E49A8 exactly once,
 * which is why the retry is written out instead of being folded into a loop. */
mhxx_app_call mhxx_app_runtime_cycle(mhxx_app_state *state,
                                     const mhxx_app_dependencies *deps,
                                     mhxx_app_stop *stop)
{
    uint32_t result;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    /* 0x002E3AE4: ldrb r0,[r5,#0] with r5 = 0x00D40394 ; 0x002E3AE6/0x002E3AE8 */
    if (state->platform.flag_000 != 0u) {
        /* 0x002E3AEA: r0 = 0x00D403A4 ; 0x002E3AEC: bl 0x002E49A8 */
        if (deps->at_002E49A8 == NULL) {
            return app_block(stop, 0x002E49A8u);
        }
        result = deps->at_002E49A8(deps->userdata, &state->platform.object_word_010);
        /* 0x002E3AF0: subs r4,r0,#0 ; 0x002E3AF2: bge 0x002E3B0A */
        if ((result & MHXX_APP_NEGATIVE_BIT) == 0u) {
            return app_complete(result);
        }
        /* 0x002E3AF4/0x002E3AF6: str r0,[r5,#8] with r0 = 0 -> 0x00D4039C = 0.
         * The canonical latched-name reference is cleared together with the
         * word it is the native form of; the raw 32-bit word stays the captured
         * seed and is never a second live pointer. */
        state->platform.word_008 = 0u;
        state->port_name_latched = NULL;
        /* 0x002E3AF8: bl 0x00100800 - recovered native: latch the original's
         * PREFERRED port name (the owned "APT:U" literal, the captured target of
         * the 0x00D40374 word) if nothing is latched yet.  The original discards
         * the returned pointer and nothing here can be missing any more, so
         * there is no stop to test on this edge. */
        (void)mhxx_app_preferred_port_name(state);
    }
    /* 0x002E3AFC: r0 = 0x00D403A4 ; 0x002E3AFE: bl 0x002E49A8 */
    if (deps->at_002E49A8 == NULL) {
        return app_block(stop, 0x002E49A8u);
    }
    result = deps->at_002E49A8(deps->userdata, &state->platform.object_word_010);
    /* 0x002E3B04: mov r1,pc ; 0x002E3B06: bl 0x002E3B78 */
    (void)mhxx_app_report_result(deps, stop, result, MHXX_APP_ORIGINAL_SOURCE_SITE_002E3B04);
    if (!app_ready(stop)) {
        return app_unsupported();
    }
    /* 0x002E3B0A: mov r0,r4 */
    return app_complete(result);
}

/* 0x002E3B18..0x002E3B1C: strb r0,[r1,#5] on 0x00D3F9A8 - one byte only. */
void mhxx_app_set_service_field_005(mhxx_app_state *state, uint32_t value)
{
    state->globals.service_field_005 = (uint8_t)value;
}

/* 0x002E3B24..0x002E3B28: strb r0,[r1,#6] on 0x00D3F9A8 - one byte only. */
void mhxx_app_set_service_field_006(mhxx_app_state *state, uint32_t value)
{
    state->globals.service_field_006 = (uint8_t)value;
}

/* 0x002E3B30..0x002E3B42:
 *   r0 = 0x00D403A4 ; bl 0x00100B54 ; r4 = r0 ; mov r1,pc ; bl 0x002E3B78 ;
 *   mov r0,r4
 * The callee observes the ADDRESS 0x00D403A4, so it receives the native address
 * of the word that models it - not a truncated host pointer and not a copy. */
mhxx_app_call mhxx_app_release_platform_object(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop)
{
    uint32_t result;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    if (deps->at_00100B54 == NULL) {
        return app_block(stop, 0x00100B54u);
    }
    result = deps->at_00100B54(deps->userdata, &state->platform.object_word_010);
    (void)mhxx_app_report_result(deps, stop, result, MHXX_APP_ORIGINAL_SOURCE_SITE_002E3B3A);
    if (!app_ready(stop)) {
        return app_unsupported();
    }
    return app_complete(result);
}

/* 0x00100DD2..0x00100DDA (Thumb):
 *   push {r4,lr} ; ldr r0,[r0,#0] ; blx 0x002E4C78 ; pop {r4,pc}
 * 0x002E4C78 is the ARM wait itself: `svc 0x24 ; bx lr`.  This slice owns no
 * native mapping for that OS wait, so the wrapper can perform the dereference
 * but cannot produce its source result.  It reports the wait VA and never
 * invents a negative Result, a handle or a zero success.  The 0x00100DD2 range
 * mentioned in application_hooks.c is only a provenance note; no body there
 * implements this wrapper. */
static mhxx_app_call app_wait_platform_word(mhxx_app_state *state,
                                            mhxx_app_stop *stop)
{
    uint32_t word = state->platform.word_00c; /* 0x00100DD4: ldr r0,[r0,#0] */

    (void)word; /* consumed by the original `svc 0x24`; no native mapping */
    return app_block(stop, 0x002E4C78u); /* 0x002E4C78 is the wait SVC */
}

/* 0x00100C70..0x00100C8E (Thumb), exact order:
 *   0x00100C70 LDR R0,=0x00D403A0
 *   0x00100C74 LDR R0,[R0]        the platform word is the ONLY input; the
 *                                 incoming R0 is dead and is never read
 *   0x00100C76 CMP R0,#0
 *   0x00100C78 BEQ 0x00100C8E     zero word -> the original's own data 0
 *   0x00100C7A..C80 R2 = R3 = -1  (not used by 0x00100DD2)
 *   0x00100C82 BL 0x00100DD2      R0 = &0x00D403A0; wrapper dereferences again
 *   0x00100C86 CMP R0,#0
 *   0x00100C88 BGE 0x00100C8E
 *   0x00100C8A BLX 0x002E3EA0     only with a genuine negative source RC
 *   0x00100C8E POP {R4,PC}
 * Because 0x002E4C78 is unmapped there is no genuine RC at all, so the
 * 0x002E3EA0 branch is never taken with a fabricated value. */
static mhxx_app_call app_refresh_platform_word(mhxx_app_state *state,
                                               mhxx_app_stop *stop)
{
    uint32_t word = state->platform.word_00c; /* 0x00100C74 */

    if (word == 0u) {
        return app_complete(0u); /* 0x00100C78: genuine source data 0 */
    }
    return app_wait_platform_word(state, stop); /* 0x00100C82 -> 0x002E4C78 */
}

/* 0x002E3B48..0x002E3B52: BL 0x00100C70 then BL 0x002E3AE0.  0x00100C70 takes
 * no live input word (0x00100C74 loads the platform word itself) and its result
 * is dead; the value returned here is the runtime-cycle value. */
mhxx_app_call mhxx_app_restart_runtime(mhxx_app_state *state,
                                       const mhxx_app_dependencies *deps,
                                       mhxx_app_stop *stop)
{
    mhxx_app_call refresh;

    if (!app_ready(stop)) {
        return app_unsupported();
    }
    refresh = app_refresh_platform_word(state, stop);
    if (!app_ready(stop)) {
        return app_unsupported();
    }
    (void)refresh; /* 0x00100C70 returns void; its value is dead */
    return mhxx_app_runtime_cycle(state, deps, stop);
}

/* 0x002E3B54..0x002E3B5A: ldr r1,=0x00D3F9A8 ; movs r0,#1 ; strb r0,[r1,#1] */
void mhxx_app_set_service_flag_001(mhxx_app_state *state)
{
    state->globals.service_flag_001 = 1u;
}

/* 0x002E3B60..0x002E3B64: ldr r0,[r0,#24] on 0x00D3F9A8. */
uint32_t mhxx_app_get_service_word_018(const mhxx_app_state *state)
{
    return state->globals.service_word_018;
}

/* 0x002E3B6C..0x002E3B70: ldr r0,[r0,#20] on 0x00D3F9A8 -> 0x00D3F9BC.  The
 * captured static value of that word is 0, but it is not read-only: the recovered
 * 0x00100330 setter above (mhxx_app_set_service_word_014) writes it, and
 * 0x001000F6 runs before the 0x00100124 read that lands here, so the value
 * returned is whatever that setter stored - not the static 0. */
uint32_t mhxx_app_get_service_word_014(const mhxx_app_state *state)
{
    return state->globals.service_word_014;
}

/* 0x002E3B78..0x002E3B82:
 *   lsrs r2,r0,#31 ; push {r4,lr} ; beq 0x002E3B82 ; bl 0x00101840 ; pop
 * The diagnosis callee therefore runs ONLY for a result with bit 31 set, and it
 * receives R1 as the call site left it plus R2 = result_word >> 31, the 0/1 sign
 * bit the `lsrs` formed (the branch tests R2 == 0, so a positive result takes the
 * branch and reaches no diagnosis call at all).  This wrapper keeps its
 * two-argument form because it derives that bit itself; only the external
 * 0x00101840 binding carries it as its third original argument.  The native form
 * of the R1 value is the call-site address as debug metadata, not a simulated PC.
 * This function's own R0 is not a recovered value: the original leaves whatever
 * the diagnosis callee returned and no recovered caller reads it, so the return
 * type here carries the stop status only. */
mhxx_native_status mhxx_app_report_result(const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop,
                                          uint32_t result_word,
                                          uint32_t original_source_va)
{
    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if ((result_word & MHXX_APP_NEGATIVE_BIT) == 0u) {
        return MHXX_NATIVE_STATUS_COMPLETE;
    }
    if (deps->at_00101840 == NULL) {
        (void)app_block(stop, 0x00101840u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    deps->at_00101840(deps->userdata, result_word, original_source_va,
                      result_word >> 31);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x002E3B84..0x002E3B8E: r = 0x002E3B30() ; 0x00101E00(r). */
mhxx_native_status mhxx_app_close_runtime(mhxx_app_state *state,
                                          const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop)
{
    mhxx_app_call call;

    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    call = mhxx_app_release_platform_object(state, deps, stop);
    if (!app_ready(stop)) {
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    if (deps->at_00101E00 == NULL) {
        (void)app_block(stop, 0x00101E00u);
        return MHXX_NATIVE_STATUS_UNSUPPORTED;
    }
    deps->at_00101E00(deps->userdata, call.value);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x002E3B90..0x002E3B9E:
 *   ldr r0,[r0,#24] ; lsls r0,r0,#29 ; beq -> 1, otherwise 0
 * `lsls #29` is zero exactly when the low three bits are all zero. */
uint32_t mhxx_app_service_word_018_low_bits_clear(const mhxx_app_state *state)
{
    return ((state->globals.service_word_018 & 0x00000007u) == 0u) ? 1u : 0u;
}

/* ------------------------------------------------------------------------- */
/* Public recovered functions.                                                */
/* ------------------------------------------------------------------------- */

void mhxx_application_state_clear(mhxx_app_state *state)
{
    uint8_t *bytes;
    size_t index;

    if (state == NULL) {
        /* Native safety refusal outside the original defined input domain. */
        return;
    }
    bytes = (uint8_t *)state;
    for (index = 0u; index < sizeof(*state); ++index) {
        bytes[index] = 0u;
    }

    /* The captured raw static bytes of the 0x00D3F980 page are all zero, so the
     * zeroing above reproduces that block exactly.
     *
     * These are the raw DATA/BSS SEEDS that exist BEFORE the original
     * constructors run.  Seeding them is not CRT start-up, not engine
     * initialisation and not a claim about post-constructor or already
     * initialised game state: the original constructor pass is neither skipped
     * nor replaced by this function.
     *
     * All 40 captured bytes of the 0x00D40394 block are known and exactly three
     * of its words are non-zero: the three assignments below come straight from
     * the image's static data (0x00D141B5, 0xFFFF0000, 0xFFFFFF00); every other
     * captured word of the block is 0x00000000.  0x00D141B5 is a raw
     * original-space word whose value addresses read-only static data, NOT a
     * code/function pointer: the captured bytes there read "APT:A" up to the
     * NUL, and the odd low bit does not prove a Thumb entry point.  It is kept
     * as an original 32-bit word, is never relocated into a host pointer and is
     * never cast to a code pointer; that relocation stays an explicit unresolved
     * dependency of this slice. */
    state->platform.raw_pointer_word_004 = MHXX_APP_ORIGINAL_RAW_POINTER_WORD_004;
    state->platform.word_018 = MHXX_APP_ORIGINAL_RAW_WORD_018;
    state->platform.word_024 = MHXX_APP_ORIGINAL_RAW_WORD_024;

    /* The canonical native port-name references.
     *
     * The +0x04 word of the 0x00D40394 block is a captured original READ-ONLY
     * STRING pointer whose target bytes are the NUL-terminated "APT:A"; the
     * assignment below is the one explicit relocation of that proven word onto
     * the read-only literal application_hooks.c owns.  It is not a guest memory
     * map, the original 32-bit word above stays the unrelocated capture, and no
     * second live pointer copy is created.  The +0x08 word (0x00D4039C) is
     * captured 0, so the latched name starts as NULL; mhxx_app_runtime_cycle
     * clears that reference again together with the word it belongs to. */
    state->port_name_current = mhxx_app_port_name_apt_a;
    state->port_name_latched = NULL;

    /* The backend object: the captured 0x00D3F988 word is 0, so the canonical
     * reference starts as NULL and mhxx_app_ensure_backend installs it.  The
     * object's own word is STORED rather than left to the byte loop above,
     * because it is a real _Atomic uint32_t. */
    state->backend_object = NULL;
    state->backend_object_storage.open_flag = 0u;

    /* The boot callback pair and the sixteen hook slots are native storage with
     * no captured raw seed of their own (only the 0x00D3F9D0 flag byte at +0x00
     * is proven 0 before the constructors ran), so they start empty here.  The
     * 0x00100290 reset path is what writes the fourteen slots it really writes;
     * slots 13 and 14 stay empty because nothing in the recovered ranges writes
     * them. */
    state->boot_callback = NULL;
    state->boot_callback_argument = 0u;

    /* The 0x00D40378 boot region is fully captured (28 bytes) and every one of
     * those bytes is 0x00; the 0x00DBC8C0 framework block is 12 bytes of genuine
     * BSS inside the known BSS range 0x00D64BE0..0x00DD7144, proven zero before
     * the constructors ran.  The zeroing above therefore reproduces both blocks
     * from captured facts, not from a native modelling choice.  Dependencies
     * outside these captured regions stay unrestored and are not claimed. */
}

/* 0x00100090..0x00100096 recovered verbatim:
 *   ldr r1,=0x00D3F9A8 ; movs r0,#0 ; ldrsb r0,[r1,r0] ; bx lr */
int32_t mhxx_application_already_started(const mhxx_app_state *state)
{
    return (int32_t)state->globals.already_started;
}

mhxx_app_outcome mhxx_application_start(mhxx_app_state *state,
                                        const mhxx_app_dependencies *deps,
                                        uint32_t startup_word)
{
    mhxx_app_outcome outcome;
    mhxx_app_registry_outcome registration;
    uint32_t aligned_startup_word;

    if (state == NULL || deps == NULL) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0u);
    }

    /* 0x00100050: bl 0x00100090 ; 0x00100054: cmp r0,#0 ; 0x00100056: beq.n */
    if (mhxx_application_already_started(state) != 0) {
        /* 0x00100058: movs r0,#0 ; 0x0010005A: pop {r4,pc} */
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0u);
    }

    /* 0x0010005C: ldr r1,=0x00D3F980 ; 0x0010005E: movs r0,#1 ;
     * 0x00100062: strb r0,[r1,#3] - the flag is committed BEFORE the BLX below.
     * The alignment shift pair (0x00100060 lsrs r4,#3 / 0x00100068 lsls r4,#3)
     * straddles that store in the original; neither statement aliases the other,
     * so one expression reproduces both instructions in the same position. */
    state->globals.main_started = 1u;
    aligned_startup_word = (startup_word >> 3) << 3;

    /* 0x00100064: lsls r1,r0,#8 -> 1 << 8 = 0x100 ;
     * 0x00100066: ldr r0,=0x00DB6C54 ; 0x0010006A: blx 0x0012BB74.
     * 0x0012BB74 is a recovered native function (startup_registry.h), so this edge
     * is the real body: it locks the registry's REAL kernel mutex, stores the 0x100
     * word at object + 0x0C and inserts the object into the native ring.  The
     * original's own 0x00DBB01C mutex came from an initializer outside the
     * captured ranges, so the native create happens here as explicit platform
     * set-up and must succeed BEFORE any list mutation.  The recovered R0 is dead
     * (0x0010006E overwrites it) but a failure is not: it stops the flow with
     * has_result == 0 and the raw native code in `native_error`. */
    registration = mhxx_app_registry_init(&state->registry, MHXX_APP_REGISTRY_MUTEX_NAME);
    if (registration.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return app_native_failure(registration.status, 0u, registration.native_error);
    }
    registration = mhxx_app_register_object(&state->registry, &state->registry_object,
                                            MHXX_APP_REGISTRY_FIELD_WORD_00C);
    if (registration.has_result == 0u) {
        return app_native_failure(registration.status, 0x0012BB74u,
                                  registration.native_error);
    }

    /* 0x0010006E: movs r0,#3 ; 0x00100070: movs r2,#15 ;
     * 0x00100072: lsls r0,r0,#8 ; 0x00100074: mov r1,r4 ; 0x00100076: bl */
    outcome = mhxx_application_init(state, deps, MHXX_APP_ORIGINAL_INIT_MODE_WORD,
                                    aligned_startup_word,
                                    MHXX_APP_ORIGINAL_INIT_TASK_WORD);
    if (outcome.has_result == 0u) {
        return outcome;
    }

    /* 0x0010007A: asrs r1,r0,#31 ; 0x0010007C: adds r1,r1,#1 ;
     * 0x0010007E: beq.n 0x0010005A - a result with bit 31 set is returned
     * UNCHANGED, because R0 was never modified on that path.  That includes the
     * 0xE0A0CFF9 "already initialized" literal. */
    if ((outcome.result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        return outcome;
    }

    /* 0x00100080: movs r0,#0 ; 0x00100082: bl 0x00100164.  The finalization
     * result is discarded by the original. */
    outcome = mhxx_application_finalize(state, deps, 0u);
    if (outcome.has_result == 0u) {
        return outcome;
    }
    /* 0x00100086: b.n 0x00100058 -> movs r0,#0 ; pop {r4,pc} */
    return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0u);
}

mhxx_app_outcome mhxx_application_init(mhxx_app_state *state,
                                       const mhxx_app_dependencies *deps,
                                       uint32_t mode_word,
                                       uint32_t aligned_startup_word,
                                       uint32_t task_word)
{
    mhxx_app_stop stop;
    mhxx_app_call call;
    uint32_t local_000; /* original frame word at sp+0 */
    uint32_t local_004; /* original frame word at sp+4 */
    uint32_t local_008; /* original frame word at sp+8 */
    uint32_t service_word;
    uint32_t field_word;

    if (state == NULL || deps == NULL) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0u);
    }
    stop.original_va = 0u;

    /* 0x001000A2: ldr r0,=0x00D3F980 ; 0x001000A6: ldrb r1,[r0,#2] ;
     * 0x001000A8: cmp r1,#0 ; 0x001000AA: beq.n 0x001000B0 */
    if (state->globals.init_flag != 0u) {
        /* 0x001000AC: ldr r0,=0xE0A0CFF9 ; 0x001000AE: pop
         * The literal is the original value of this branch, returned verbatim and
         * never translated into a kernel or platform error code. */
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1,
                                     MHXX_APP_ORIGINAL_ALREADY_INITIALIZED_WORD, 0u);
    }
    /* 0x001000B0/0x001000B2: movs r1,#1 ; strb r1,[r0,#2] - committed before the
     * first call, so it stays committed if a later dependency is missing. */
    state->globals.init_flag = 1u;

    /* 0x001000B4: bl 0x00100310 (its R0 is dead: 0x001000B8 overwrites it) */
    if (mhxx_app_ensure_backend(state, deps, &stop) != MHXX_NATIVE_STATUS_COMPLETE) {
        return app_pending(&stop);
    }
    /* 0x001000B8: bl 0x002E3AE0 (its value is dead: 0x001000BC loads 0 into R5) */
    call = mhxx_app_runtime_cycle(state, deps, &stop);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }

    /* 0x001000BC: movs r5,#0 ; 0x001000BE: r3 = sp+4 ; 0x001000C0: r2 = sp+8 ;
     * 0x001000C2: r1 = aligned word ; 0x001000C4: r0 = sp ;
     * 0x001000C6: str r5,[sp,#0] -> local_000 = 0 before the call.
     * local_004 and local_008 are still the spilled incoming words here; they are
     * written through the out parameters before their first read
     * (0x001000DA / 0x001000DC), which is what the original relies on too. */
    local_000 = 0u;
    call = mhxx_app_create_runtime_object_b(state, deps, &stop, &local_000,
                                            aligned_startup_word,
                                            &local_008, &local_004);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }

    /* 0x001000CC: mov r4,r0 ; 0x001000CE: asrs r0,r0,#31 ;
     * 0x001000D0: adds r0,r0,#1 ; 0x001000D2: beq.n 0x0010010A */
    if ((call.value & MHXX_APP_NEGATIVE_BIT) != 0u) {
        uint32_t negative_word = call.value;

        /* 0x0010010A: bl 0x002E3B30 ; 0x0010010E: mov r0,r4 ; 0x00100110: pop
         * R4 is callee-saved across the release call, so the negative object word
         * survives and is returned unchanged. */
        call = mhxx_app_release_platform_object(state, deps, &stop);
        if (!app_ready(&stop)) {
            return app_pending(&stop);
        }
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, negative_word, 0u);
    }

    /* 0x001000D4/0x001000D6: store the first out word at 0x00D403A0 */
    mhxx_app_set_platform_word_00c(state, local_000);
    /* 0x001000DA: ldr r0,[sp,#4] ; 0x001000DC: ldr r4,[sp,#8] */
    field_word = local_004;
    service_word = local_008;

    /* 0x001000DE/0x001000E0: lsls r0,r0,#31 then lsrs r0,r0,#31 keeps bit 0 */
    mhxx_app_set_service_field_005(state, field_word & 0x00000001u);
    /* 0x001000E6..0x001000EA: lsls r0,r0,#30 then lsrs r0,r0,#31 keeps bit 1 */
    mhxx_app_set_service_field_006(state, (field_word >> 1) & 0x00000001u);

    /* 0x001000F0: bl 0x002E3B30 */
    call = mhxx_app_release_platform_object(state, deps, &stop);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    /* 0x001000F4: mov r0,r7 (mode_word) ; 0x001000F6: bl 0x00100330, which
     * stores it at 0x00D3F9BC (services +0x14).  The 0x300 mode word therefore
     * reaches 0x002E3B6C below and, from there, the 0x002E3F10 argument of
     * 0x00100414; it never overwrites the platform raw word at 0x00D403B8, which
     * keeps its captured 0xFFFFFF00 seed. */
    mhxx_app_set_service_word_014(state, mode_word);
    /* 0x001000FA: mov r0,r4 (the sp+8 word) ; 0x001000FC: bl 0x00100278 */
    mhxx_app_set_service_word_018(state, service_word);

    /* 0x00100100: bl 0x00100260 ; 0x00100104/0x00100106: bne.n 0x00100156 */
    if (mhxx_app_service_mode_is_six(state) != 0u) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0u);
    }

    /* 0x00100112: bl 0x002E3B48.  0x00100C70 starts with
     * `LDR r0,=0x00D403A0 ; LDR r0,[r0]` and ignores its incoming R0. */
    call = mhxx_app_restart_runtime(state, deps, &stop);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    /* 0x00100116: bl 0x002E3B54 */
    mhxx_app_set_service_flag_001(state);
    /* 0x0010011A/0x0010011C: both frame words go back to zero */
    local_000 = 0u;
    local_004 = 0u;

    /* 0x0010011E: bl 0x002E3B60 -> R4 ; 0x00100124: bl 0x002E3B6C -> R0.
     * The +0x14 word read second is the word 0x00100330 stored (the 0x300 mode
     * word), and it becomes the 0x002E3F10 argument of 0x00100414 below. */
    service_word = mhxx_app_get_service_word_018(state);
    field_word = mhxx_app_get_service_word_014(state);

    /* 0x00100128: r3 = sp ; 0x0010012A: r2 = sp+4 ; 0x0010012C: r1 = R4 ;
     * 0x0010012E: bl 0x00100414 */
    call = mhxx_app_create_runtime_object_a(state, deps, &stop, field_word,
                                            service_word, &local_004, &local_000);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    /* 0x00100132: mov r1,pc ; 0x00100134: bl 0x002E3B78 */
    (void)mhxx_app_report_result(deps, &stop, call.value,
                                 MHXX_APP_ORIGINAL_SOURCE_SITE_00100132);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }

    /* 0x00100138: bl 0x00100290 */
    if (mhxx_app_run_startup_hooks(state, deps, &stop) != MHXX_NATIVE_STATUS_COMPLETE) {
        return app_pending(&stop);
    }
    /* 0x0010013C: ldr r2,[sp,#4] ; 0x0010013E: ldr r1,[sp,#0] ;
     * 0x00100140: mov r0,r6 (task_word) ; 0x00100142: bl 0x00100370 */
    if (mhxx_app_register_task(state, deps, &stop, task_word, local_000,
                               local_004) != MHXX_NATIVE_STATUS_COMPLETE) {
        return app_pending(&stop);
    }
    /* 0x00100146: bl 0x002E3B84 */
    if (mhxx_app_close_runtime(state, deps, &stop) != MHXX_NATIVE_STATUS_COMPLETE) {
        return app_pending(&stop);
    }
    /* 0x0010014A: bl 0x002E3B90 ; 0x0010014E/0x00100150: bne.n 0x00100156 */
    if (mhxx_app_service_word_018_low_bits_clear(state) != 0u) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0u);
    }
    /* 0x00100152: blx 0x0012BD3C with the live R0 = 0 (the 0x002E3B90 result) */
    if (deps->at_0012BD3C == NULL) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_UNSUPPORTED, 0, 0u, 0x0012BD3Cu);
    }
    deps->at_0012BD3C(deps->userdata, 0u);
    /* 0x00100156: movs r0,#0 ; 0x00100158: pop {r1,r2,r3,r4,r5,r6,r7,pc} */
    return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, 0u, 0u);
}

mhxx_app_outcome mhxx_application_finalize(mhxx_app_state *state,
                                           const mhxx_app_dependencies *deps,
                                           uint32_t arg)
{
    mhxx_app_stop stop;
    mhxx_app_call call;
    uint32_t final_word;

    if (state == NULL || deps == NULL) {
        return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u, 0u);
    }
    stop.original_va = 0u;

    /* 0x00100166: mov r4,r0 ; 0x00100168: bl 0x002E3B48.  The incoming R0 is
     * saved for 0x001004BC below, not for 0x00100C70: that body loads its own
     * 0x00D403A0 platform word and never reads the caller's word. */
    call = mhxx_app_restart_runtime(state, deps, &stop);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    /* 0x0010016C: mov r0,r4 ; 0x0010016E: bl 0x001004BC ;
     * 0x00100172: mov r4,r0 */
    call = mhxx_app_release_runtime_object(state, deps, &stop, arg);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    final_word = call.value;
    /* 0x00100174: bl 0x002E3B84 - discarded by 0x00100178 `mov r0,r4` */
    (void)mhxx_app_close_runtime(state, deps, &stop);
    if (!app_ready(&stop)) {
        return app_pending(&stop);
    }
    /* 0x00100178: mov r0,r4 ; 0x0010017A: pop {r4,pc} */
    return mhxx_app_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, final_word, 0u);
}

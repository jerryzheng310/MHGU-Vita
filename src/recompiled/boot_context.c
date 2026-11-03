/* Native bodies for the recovered boot-context control flow.
 *
 * This file is the implementation half of boot_context.h.  It follows the
 * original instruction order of 0x0012ACD8, 0x00127F24 and the known bodies
 * 0x0012BA10 / 0x00100B7C / 0x001012BC / 0x00100C40 / 0x00101338 /
 * 0x001001B0 / 0x001001FC / 0x001001D4 / 0x001017E0.  It is ordinary native C:
 * no instruction table, no opcode switch, no PC stepping, no register file, no
 * per-word guest-memory helper, no original-VA resolver and no JIT.  Every
 * original address below is a provenance constant or a debug blocked-site
 * word; none is turned into a host pointer, and no host pointer is truncated
 * into a 32-bit game word.
 *
 * The named operations in mhxx_boot_context_deps are REAL capabilities, not
 * fake "guard != 0 => COMPLETE" bodies.  A missing member stops the flow at the
 * original VA with INCOMPLETE and has_result == 0; every earlier store/call is
 * kept, because the original has no rollback either.
 *
 * WHAT IS NOT CLAIMED
 *   A restored constructor control flow does not initialise the game.  The
 *   concrete sFestaMain factory, its constructor, its required >=16 children,
 *   its step 0x001CBDA4 and its destructor, the 0x00127A64 root, the 1783 traced
 *   constructors, GXM, audio, CG, menu, resources and VPK output are all still
 *   unrecovered.  The zero child list below is this constructor's own starting
 *   state, not a fabricated game main.
 */
#include "boot_context.h"

#include <string.h>

#include "application_internal.h"

/* Source VAs for the individual capabilities and the real known bodies.  They
 * are DEBUG SOURCE CONSTANTS: never host pointers, never dispatch tags. */
#define MHXX_BOOT_VA_00100194 0x00100194u
#define MHXX_BOOT_VA_001001B0 0x001001B0u
#define MHXX_BOOT_VA_001001CA 0x001001CAu /* flag getter reads the payload   */
#define MHXX_BOOT_VA_001001D4 0x001001D4u
#define MHXX_BOOT_VA_001001EC 0x001001ECu /* info getter copies the payload  */
#define MHXX_BOOT_VA_001001FC 0x001001FCu
#define MHXX_BOOT_VA_0010020E 0x0010020Eu /* byte getter reads the payload   */
#define MHXX_BOOT_VA_00100F98 0x00100F98u /* required negative-result report */
#define MHXX_BOOT_VA_00100218 0x00100218u
#define MHXX_BOOT_VA_00100B7C 0x00100B7Cu
#define MHXX_BOOT_VA_00100C40 0x00100C40u
#define MHXX_BOOT_VA_00100C70 0x00100C70u
#define MHXX_BOOT_VA_001012BC 0x001012BCu
#define MHXX_BOOT_VA_00101338 0x00101338u
#define MHXX_BOOT_VA_001017E0 0x001017E0u
#define MHXX_BOOT_VA_0012B828 0x0012B828u
#define MHXX_BOOT_VA_0012B9BC 0x0012B9BCu
#define MHXX_BOOT_VA_0012BAC4 0x0012BAC4u
#define MHXX_BOOT_VA_0012BA10 0x0012BA10u
#define MHXX_BOOT_VA_0012C02C 0x0012C02Cu
#define MHXX_BOOT_VA_002E3C44 0x002E3C44u
#define MHXX_BOOT_VA_002E3C4C 0x002E3C4Cu
#define MHXX_BOOT_VA_002E3CCC 0x002E3CCCu
#define MHXX_BOOT_VA_002E3DC8 0x002E3DC8u
#define MHXX_BOOT_VA_002E3F10 0x002E3F10u
#define MHXX_BOOT_VA_002E3F18 0x002E3F18u
#define MHXX_BOOT_VA_002E3F38 0x002E3F38u
#define MHXX_BOOT_VA_002FF39A 0x002FF39Au
#define MHXX_BOOT_VA_00304EF4 0x00304EF4u

/* The original frame setup at 0x002E3F18 fills the object slot at frame +0x80;
 * every one of the four known bodies below uses the same logical bias. */
#define MHXX_BOOT_FRAME_OBJECT_BIAS 0x80u

/* ------------------------------------------------------------------------- */
/* Pure ARM `bx lr` callbacks: 0x0012BD50 and 0x0012CDB8.  They are compiled   */
/* as two distinct void no-ops, exactly as their whole bodies.  Neither is a   */
/* BX-R0 trampoline and no argument register is interpreted.                  */
/* ------------------------------------------------------------------------- */
static void mhxx_boot_shutdown_noop_12bd50(void *argument)
{
    (void)argument; /* 0x0012BD50: e12fff1e bx lr */
}

static void mhxx_boot_shutdown_noop_12cdb8(void *argument)
{
    (void)argument; /* 0x0012CDB8: e12fff1e bx lr */
}

/* 0x0012C12C..0x0012C14C (ARM):
 *   if (R1 != 0) { [R0+0x0C] = R1; [R0+0x24] = R2; }
 *   else         { [R0+0x0C] = 0x0012CDB8; [R0+0x24] = 0; }
 *   return R0 + 0x0C
 * The native interface keeps the two logical fields; the original offsets are
 * comments only.  The owned shutdown object lives in mhxx_boot_globals, not in
 * the context frame. */
static mhxx_boot_shutdown_fn *mhxx_boot_shutdown_set(mhxx_boot_shutdown *iface,
                                                     mhxx_boot_shutdown_fn fn,
                                                     void *argument)
{
    if (iface == NULL) {
        return NULL;
    }
    if (fn != NULL) {
        iface->fn = fn;              /* logical global +0x0C */
        iface->argument = argument;  /* logical global +0x24 */
    } else {
        iface->fn = mhxx_boot_shutdown_noop_12cdb8;
        iface->argument = NULL;
    }
    return &iface->fn; /* 0x0012C14C: return interface +0x0C */
}

/* 0x0012C154..0x0012C188 (ARM):
 *   0x0012C154 PUSH {R4,R5,R6,LR}
 *   0x0012C158 R4 = R0
 *   0x0012C15C/60 R0 = 0x00CEBB44; R5 = 0
 *   0x0012C164 [R4] = R0                    source vtable identity word
 *   0x0012C168 R0 = R4 + 4
 *   0x0012C16C [R4+4] = 0
 *   0x0012C170/74 R1 = -1; [R4+0xC] = R1    overwritten by 0x002E6034
 *   0x0012C178 [R4+8] = 0
 *   0x0012C17C BL 0x002E6034
 *   0x0012C180/84 R0 = R4; [R4+0x10] = 0
 *   0x0012C188 POP {R4,R5,R6,PC}
 * 0x002E6034..0x002E604C:
 *   BL 0x0012DA80 (atomically exchange 1 at self+4); then [self+8] = 0 and
 *   [self+0xC] = 0.  0x0012DA80 is `LDREX R2,[R0] / STREX IP,R1,[R0]` with
 *   R1 = 1.
 * This is an init-only C11 atomic initialization of owned storage, not an OS
 * mutex creation.  No recursive lock, SceMutex, lock/unlock or OS wait is
 * implemented or claimed.  The source vtable word 0x00CEBB44 stays a comment;
 * the native marker is a compilable enum value, never a source VA. */
static void mhxx_boot_base_construct(mhxx_boot_base *base)
{
    base->marker = MHXX_BOOT_CLASS_BASE; /* source +0x00, native marker only */
    atomic_init(&base->lock.word, 1u);   /* 0x0012DA80 atomically sets 1   */
    base->lock.owner = 0u;               /* 0x002E6044 stores 0            */
    base->lock.count = 0u;               /* 0x002E6048 stores 0            */
    base->byte_010 = 0u;                 /* 0x0012C184 stores 0            */
}

/* ------------------------------------------------------------------------- */
/* Result plumbing.  Status is always checked before has_result.              */
/* ------------------------------------------------------------------------- */
static mhxx_boot_context_result mhxx_boot_context_make(
    mhxx_native_status status,
    mhxx_boot_context_frame *this_frame,
    uint32_t blocked_original_va)
{
    mhxx_boot_context_result result;

    result.status = status;
    result.has_result =
        (status == MHXX_NATIVE_STATUS_COMPLETE && this_frame != NULL) ? 1u : 0u;
    result.prepared = 0u;
    result.reserved0 = 0u;
    result.reserved1 = 0u;
    result.blocked_original_va = blocked_original_va;
    result.this_frame =
        (result.has_result != 0u) ? this_frame : NULL;
    return result;
}

static mhxx_boot_word_op mhxx_boot_word_make(mhxx_native_status status,
                                             uint32_t value,
                                             int has_result,
                                             uint32_t blocked_original_va)
{
    mhxx_boot_word_op op;

    op.status = status;
    op.has_result =
        (status == MHXX_NATIVE_STATUS_COMPLETE && has_result != 0) ? 1u : 0u;
    op.reserved0 = 0u;
    op.reserved1 = 0u;
    op.reserved2 = 0u;
    op.blocked_original_va = blocked_original_va;
    op.value = (op.has_result != 0u) ? value : 0u;
    return op;
}

static mhxx_boot_query_result mhxx_boot_query_make(mhxx_native_status status,
                                                   uint32_t value,
                                                   int has_result,
                                                   int byte_valid,
                                                   uint32_t blocked_original_va)
{
    mhxx_boot_query_result query;

    query.status = status;
    query.has_result =
        (status == MHXX_NATIVE_STATUS_COMPLETE && has_result != 0) ? 1u : 0u;
    query.byte_valid =
        (status == MHXX_NATIVE_STATUS_COMPLETE && query.has_result != 0u &&
         byte_valid != 0) ? 1u : 0u;
    query.reserved0 = 0u;
    query.reserved1 = 0u;
    query.blocked_original_va = blocked_original_va;
    query.value = (query.has_result != 0u) ? value : 0u;
    return query;
}

static mhxx_native_status mhxx_boot_missing(mhxx_app_stop *stop,
                                            uint32_t original_va)
{
    stop->original_va = original_va;
    return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
}

static void *mhxx_boot_userdata(const mhxx_boot_context_deps *deps)
{
    return (deps != NULL) ? deps->userdata : NULL;
}

/* Individual required capability calls.  A missing member is INCOMPLETE, never
 * a default success; the callback's own status is out-of-band from any ignored
 * source R0 word. */
static mhxx_native_status mhxx_boot_call_void(const mhxx_boot_context_deps *deps,
                                              mhxx_app_stop *stop,
                                              mhxx_boot_fn_void_op fn,
                                              uint32_t original_va)
{
    mhxx_native_status status;

    if (fn == NULL) {
        return mhxx_boot_missing(stop, original_va);
    }
    status = fn(mhxx_boot_userdata(deps));
    if (status != MHXX_NATIVE_STATUS_COMPLETE && stop->original_va == 0u) {
        stop->original_va = original_va;
    }
    return status;
}

static mhxx_native_status mhxx_boot_call_void2(const mhxx_boot_context_deps *deps,
                                               mhxx_app_stop *stop,
                                               mhxx_boot_fn_void_op2 fn,
                                               uint32_t original_va,
                                               uint32_t word_000,
                                               uint32_t word_004)
{
    mhxx_native_status status;

    if (fn == NULL) {
        return mhxx_boot_missing(stop, original_va);
    }
    status = fn(mhxx_boot_userdata(deps), word_000, word_004);
    if (status != MHXX_NATIVE_STATUS_COMPLETE && stop->original_va == 0u) {
        stop->original_va = original_va;
    }
    return status;
}

static mhxx_boot_word_op mhxx_boot_call_word(const mhxx_boot_context_deps *deps,
                                             mhxx_app_stop *stop,
                                             mhxx_boot_fn_word_op fn,
                                             uint32_t original_va)
{
    mhxx_boot_word_op op;

    if (fn == NULL) {
        (void)mhxx_boot_missing(stop, original_va);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, original_va);
    }
    op = fn(mhxx_boot_userdata(deps));
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        if (op.blocked_original_va != 0u) {
            stop->original_va = op.blocked_original_va;
        } else if (stop->original_va == 0u) {
            stop->original_va = original_va;
        }
        op.has_result = 0u;
        op.value = 0u;
        return op;
    }
    if (op.has_result == 0u) {
        stop->original_va = original_va;
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, original_va);
    }
    return op;
}

/* 0x002E3DC8 is required and is called only on a genuine negative source word.
 * The source leaves R0 = word >> 31 (1 on this branch); its own return is void,
 * so the native status is separate and never a 3DS Result. */
static mhxx_native_status mhxx_boot_report_2e3dc8(
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop,
    uint32_t word_000)
{
    mhxx_native_status status;

    if (deps == NULL || deps->at_002E3DC8 == NULL) {
        return mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3DC8);
    }
    status = deps->at_002E3DC8(deps->userdata, word_000);
    if (status != MHXX_NATIVE_STATUS_COMPLETE && stop->original_va == 0u) {
        stop->original_va = MHXX_BOOT_VA_002E3DC8;
    }
    return status;
}

/* 0x002E3C44 and 0x002E3C4C are fully known bodies, so they are native code
 * here, not dependency callbacks.  0x002E3C44 is exactly `push {r4,lr}; BL
 * 0x001017E0; pop {r4,pc}`: the getters call the recovered query body directly.
 * 0x002E3C4C is `lsrs r2,r0,#31; push {r4,lr}; beq done; BL 0x00100F98; pop`:
 * R0 (the source result) stays unchanged, R1 is the caller's observed PC
 * token and R2 is the sign bit 1.  A non-negative result performs no call and
 * no report.  A missing 0x00100F98 capability is INCOMPLETE, never a default
 * acknowledgement. */
static mhxx_native_status mhxx_boot_errorcheck_2e3c4c(
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop,
    uint32_t result_word,
    uint32_t observed_pc)
{
    uint32_t sign_bit = result_word >> 31;
    mhxx_native_status status;

    if (sign_bit == 0u) {
        return MHXX_NATIVE_STATUS_COMPLETE; /* 0x002E3C50 beq */
    }
    if (deps == NULL || deps->at_00100F98 == NULL) {
        return mhxx_boot_missing(stop, MHXX_BOOT_VA_00100F98);
    }
    status = deps->at_00100F98(deps->userdata, result_word, observed_pc,
                               sign_bit);
    if (status != MHXX_NATIVE_STATUS_COMPLETE && stop->original_va == 0u) {
        stop->original_va = MHXX_BOOT_VA_00100F98;
    }
    return status;
}

/* ------------------------------------------------------------------------- */
/* Real known bodies.  These are implemented directly, never as whole getter   */
/* callbacks: their instruction order is preserved below.                     */
/* ------------------------------------------------------------------------- */

/* 0x001001B0..0x001001CE (Thumb):
 *   0x001001B8 local word = the captured READ-ONLY word at 0x00C90990;
 *   0x001001BE R0 = sp, R1 = 4, R2 = 0x000B0000; BL 0x002E3C44;
 *   0x001001C4 R1 = pc (observed 0x001001C8); BL 0x002E3C4C;
 *   0x001001CA/CC return local >> 24.
 * The source loads a read-only word, not a mutable BSS word.  Its formal raw
 * bytes are 90 09 c9 00, so the local starts with exactly 0xFFFFFFFF (four
 * bytes ff ff ff ff); no source VA is loaded at runtime.  The returned byte is
 * read only after the query provider reports four bytes actually written. */
static mhxx_boot_word_op mhxx_boot_app_flag_1001b0(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const uint32_t *query_service_word,
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop)
{
    uint32_t local = 0xFFFFFFFFu; /* exact captured 0x00C90990 word */
    mhxx_boot_query_request_result query;
    mhxx_native_status report;

    /* 0x002E3C44 is exactly push/BL 0x001017E0/pop; call it directly. */
    query = mhxx_boot_context_query_request(app, app_deps, query_service_word,
                                            &local,
                                            MHXX_BOOT_CONTEXT_APP_FLAG_BYTES,
                                            0x000B0000u); /* 0x001001B4/BA */
    if (query.word.status != MHXX_NATIVE_STATUS_COMPLETE ||
        query.word.has_result == 0u) {
        stop->original_va = query.word.blocked_original_va;
        return query.word;
    }
    report = mhxx_boot_errorcheck_2e3c4c(deps, stop, query.word.value,
                                         MHXX_BOOT_CONTEXT_PC_1001C8);
    if (report != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_word_make(report, 0u, 0, stop->original_va);
    }
    if (query.payload_bytes_written < MHXX_BOOT_CONTEXT_APP_FLAG_BYTES) {
        stop->original_va = MHXX_BOOT_VA_001001CA;
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_001001CA);
    }
    /* 0x001001CA/CC: ldr r0,[sp]; lsrs r0,#24 */
    return mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE,
                               (local >> 24) & 0xFFu, 1, 0u);
}

/* 0x001001FC..0x00100212 (Thumb):
 *   0x001001FE R2 = 0x00070001, R1 = 1, R0 = sp; BL 0x002E3C44;
 *   0x00100208 R1 = pc (observed 0x0010020C); BL 0x002E3C4C;
 *   0x0010020E/10 return ldrb [sp].
 * The source does not initialize this one-byte buffer.  The native zero below
 * is deterministic storage only: the byte is read only after the provider
 * reports one byte actually written, so it is never a default-zero result. */
static mhxx_boot_word_op mhxx_boot_app_byte_1001fc(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const uint32_t *query_service_word,
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop)
{
    uint8_t local = 0u; /* storage only; validity comes from the metadata */
    mhxx_boot_query_request_result query;
    mhxx_native_status report;

    query = mhxx_boot_context_query_request(app, app_deps, query_service_word,
                                            &local,
                                            MHXX_BOOT_CONTEXT_APP_BYTE_BYTES,
                                            0x00070001u); /* 0x001001FE */
    if (query.word.status != MHXX_NATIVE_STATUS_COMPLETE ||
        query.word.has_result == 0u) {
        stop->original_va = query.word.blocked_original_va;
        return query.word;
    }
    report = mhxx_boot_errorcheck_2e3c4c(deps, stop, query.word.value,
                                         MHXX_BOOT_CONTEXT_PC_10020C);
    if (report != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_word_make(report, 0u, 0, stop->original_va);
    }
    if (query.payload_bytes_written < MHXX_BOOT_CONTEXT_APP_BYTE_BYTES) {
        stop->original_va = MHXX_BOOT_VA_0010020E;
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_0010020E);
    }
    return mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE, local, 1, 0u);
}

/* 0x001001D4..0x001001F8 (Thumb):
 *   0x001001D6..E2 0x002E3C44(sp, 28, 0x000A0000);
 *   0x001001E6 R1 = pc (observed 0x001001EA); BL 0x002E3C4C;
 *   0x001001EC R2 = 24, R1 = sp, R0 = R4; BLX 0x002E3CCC.
 * 0x002E3CCC is the known ARM byte-copy body (standard 32-byte-block copy):
 * the native form is memcpy(dst, src, 24); its advanced R0 is dead at the
 * 0x001001F6 caller.  The 28-byte temporary is storage only and is copied only
 * after the provider reports 28 bytes actually written, so no uninitialized
 * byte reaches frame +0x2430..+0x2447 and +0x2448 stays separate. */
static mhxx_native_status mhxx_boot_app_info_1001d4(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const uint32_t *query_service_word,
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop,
    mhxx_boot_context_info *info)
{
    uint8_t temporary[MHXX_BOOT_CONTEXT_APP_TEMP_BYTES] = {0u};
    mhxx_boot_query_request_result query;
    mhxx_native_status report;

    if (info == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    query = mhxx_boot_context_query_request(app, app_deps, query_service_word,
                                            temporary,
                                            MHXX_BOOT_CONTEXT_APP_TEMP_BYTES,
                                            0x000A0000u); /* 0x001001DC/DE */
    if (query.word.status != MHXX_NATIVE_STATUS_COMPLETE ||
        query.word.has_result == 0u) {
        stop->original_va = query.word.blocked_original_va;
        return (query.word.status != MHXX_NATIVE_STATUS_COMPLETE)
                   ? query.word.status
                   : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    report = mhxx_boot_errorcheck_2e3c4c(deps, stop, query.word.value,
                                         MHXX_BOOT_CONTEXT_PC_1001EA);
    if (report != MHXX_NATIVE_STATUS_COMPLETE) {
        return report;
    }
    if (query.payload_bytes_written < MHXX_BOOT_CONTEXT_APP_TEMP_BYTES) {
        stop->original_va = MHXX_BOOT_VA_001001EC;
        return MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    }
    /* 0x001001EC..F2: exactly 24 bytes, never the 28-byte temporary. */
    memcpy(info->word, temporary, MHXX_BOOT_CONTEXT_INFO_BYTES);
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* 0x001012BC..0x001012F0 (Thumb):
 *   The 0x001012F4 literal is 0x00D403A4; this site is independent of the
 *   0x001017E0 word 0x00D3FA8C and no equality is inferred.
 *   R4 = R0 (caller's byte pointer); 0x002E3F10(R0); slot = frame + 0x80;
 *   0x002E3F18(&slot, 0x101, 0, 0, 0); R0 = platform.object_word_010;
 *   0x002E3F38(R0); if negative return that word WITHOUT writing the byte;
 *   else byte[slot+8] -> *R4, return slot[1].
 * The negative source RC is a real data word, not a native status. */
static mhxx_boot_query_result mhxx_boot_query_flag_1012bc(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    mhxx_app_stop *stop,
    uint8_t *out_byte)
{
    void *frame;
    void *object_slot;
    uint32_t result;
    uint32_t *slot_word;
    uint8_t *slot_byte;

    if (app == NULL || app_deps == NULL || out_byte == NULL) {
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u,
                                    0, 0, 0u);
    }
    if (app_deps->at_002E3F10 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F10);
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                    0, 0, MHXX_BOOT_VA_002E3F10);
    }
    /* 0x001012C0: the original passes R0 = the caller's byte pointer. */
    frame = app_deps->at_002E3F10(app_deps->userdata,
                                 (uintptr_t)(void *)out_byte);
    if (frame == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F10);
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                    0, 0, MHXX_BOOT_VA_002E3F10);
    }
    object_slot = (void *)((uint8_t *)frame + MHXX_BOOT_FRAME_OBJECT_BIAS);
    if (app_deps->at_002E3F18 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F18);
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                    0, 0, MHXX_BOOT_VA_002E3F18);
    }
    /* 0x001012D2/0x001012D6: R1 = 0x101, R2 = R3 = 0, [sp] = 0. */
    app_deps->at_002E3F18(app_deps->userdata, &object_slot,
                         0x00000101u, 0u, 0u, 0u);
    if (object_slot == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F18);
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                    0, 0, MHXX_BOOT_VA_002E3F18);
    }
    if (app_deps->at_002E3F38 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F38);
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                    0, 0, MHXX_BOOT_VA_002E3F38);
    }
    /* 0x001012DA/0x001012DE: VALUE at 0x00D403A4, BLX 0x002E3F38. */
    result = app_deps->at_002E3F38(app_deps->userdata,
                                   app->platform.object_word_010);
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        /* 0x001012E4/0x001012F0: negative source RC, no byte is written. */
        return mhxx_boot_query_make(MHXX_NATIVE_STATUS_COMPLETE, result,
                                    1, 0, 0u);
    }
    slot_word = (uint32_t *)((uint8_t *)object_slot + 4u); /* slot[1] */
    slot_byte = (uint8_t *)object_slot + 8u;              /* slot[2] byte */
    *out_byte = *slot_byte;                               /* 0x001012E8/EA */
    return mhxx_boot_query_make(MHXX_NATIVE_STATUS_COMPLETE, *slot_word,
                                1, 1, 0u);
}

/* 0x00100B7C..0x00100B92 (Thumb):
 *   R4 = R0 (local byte pointer); BL 0x002E3B48; R0 = R4; BL 0x001012BC;
 *   R4 = R0; BL 0x002E3B84; R0 = R4
 * The 0x001012BC word is saved in a native local across the close, exactly as
 * the original keeps it in R4.  0x002E3B84 is called on the negative source-RC
 * path too; a native close failure still preserves the earlier query call. */
static mhxx_boot_query_result mhxx_boot_query_wrapper_100b7c(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    mhxx_app_stop *stop,
    uint8_t *out_byte)
{
    mhxx_app_call restart;
    mhxx_boot_query_result query;
    mhxx_native_status close_status;

    restart = mhxx_app_restart_runtime(app, app_deps, stop);
    if (restart.status != MHXX_NATIVE_STATUS_COMPLETE ||
        stop->original_va != 0u) {
        return mhxx_boot_query_make(
            (restart.status != MHXX_NATIVE_STATUS_COMPLETE)
                ? restart.status
                : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            0u, 0, 0, stop->original_va);
    }
    query = mhxx_boot_query_flag_1012bc(app, app_deps, stop, out_byte);
    if (query.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return query;
    }
    close_status = mhxx_app_close_runtime(app, app_deps, stop);
    if (close_status != MHXX_NATIVE_STATUS_COMPLETE ||
        stop->original_va != 0u) {
        return mhxx_boot_query_make(
            (close_status != MHXX_NATIVE_STATUS_COMPLETE)
                ? close_status
                : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            0u, 0, 0, stop->original_va);
    }
    return query; /* 0x00100B90: R0 = the saved 0x001012BC word */
}

/* 0x0012BA10..0x0012BA6C (Thumb):
 *   0x0012BA14 R4 = 0x00D3FF20
 *   0x0012BA18 R0 = [R4+4] (guard); 0x0012BA1C TST R0,#1
 *   0x0012BA20 BNE 0x0012BA68                       -> return ldrsb [R4]
 *   0x0012BA24/28 R0 = R4+4; BLX 0x0030B604         ordinary word test/set
 *   0x0030B604: LDR R1,[R0]; CMP R1,#0; BEQ set; R0=0; BX LR;
 *               set: R1=1; STR R1,[R0]; R0=1; BX LR
 *   0x0012BA2C/30 CMP R0,#0; BEQ 0x0012BA68
 *   0x0012BA40..46 R0 = sp; BLX 0x00100B7C
 *   0x0012BA48 LSRS R0,#31; 0x0012BA4C BLNE 0x002E3DC8 (R0 = 1)
 *   0x0012BA50/54/58 R0 = ldrb [sp]; if nonzero R0 = 1; STRB R0,[R4]
 *   0x0012BA68 LDRSB R0,[R4]
 * This is NOT a CAS: the guard is an ordinary word, and the startup caller is
 * explicitly serialized.  The sticky fields prevent a native partial failure
 * (which already stored guard 1) from reading the BSS-zero cached byte as a
 * later fake COMPLETE.  A negative source RC is reported through 0x002E3DC8
 * with R0 = 1; if 0x001012BC did not write the byte, this returns INCOMPLETE
 * instead of reading an uninitialized stack byte. */
static mhxx_boot_word_op mhxx_boot_lazy_platform_byte(
    mhxx_boot_context_platform *platform,
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const mhxx_boot_context_deps *deps,
    mhxx_app_stop *stop)
{
    if (platform == NULL) {
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u,
                                   0, 0u);
    }
    if (platform->lazy_failed != 0u) {
        stop->original_va = (platform->lazy_blocked_original_va != 0u)
                                ? platform->lazy_blocked_original_va
                                : MHXX_BOOT_VA_0012BA10;
        return mhxx_boot_word_make(platform->lazy_failure_status, 0u, 0,
                                   stop->original_va);
    }
    if ((platform->lazy_guard & 1u) == 0u) {
        if (platform->lazy_guard == 0u) {
            mhxx_boot_query_result query;
            uint8_t local = 0u; /* no uninitialized read after an incomplete query */
            mhxx_native_status report;

            platform->lazy_guard = 1u; /* 0x0030B604 STR 1 */
            query = mhxx_boot_query_wrapper_100b7c(app, app_deps, stop, &local);
            if (query.status != MHXX_NATIVE_STATUS_COMPLETE ||
                query.has_result == 0u) {
                mhxx_native_status failure =
                    (query.status != MHXX_NATIVE_STATUS_COMPLETE)
                        ? query.status
                        : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
                uint32_t blocked = (stop->original_va != 0u)
                                       ? stop->original_va
                                       : MHXX_BOOT_VA_00100B7C;

                platform->lazy_failed = 1u;
                platform->lazy_failure_status = failure;
                platform->lazy_blocked_original_va = blocked;
                stop->original_va = blocked;
                return mhxx_boot_word_make(failure, 0u, 0, blocked);
            }
            /* 0x0012BA48/4C: the source tests bit 31 of the query word and
             * calls the required report with R0 = 1 on the negative branch. */
            if ((query.value & MHXX_APP_NEGATIVE_BIT) != 0u) {
                report = mhxx_boot_report_2e3dc8(deps, stop, query.value >> 31);
                if (report != MHXX_NATIVE_STATUS_COMPLETE) {
                    uint32_t blocked = (stop->original_va != 0u)
                                           ? stop->original_va
                                           : MHXX_BOOT_VA_002E3DC8;

                    platform->lazy_failed = 1u;
                    platform->lazy_failure_status = report;
                    platform->lazy_blocked_original_va = blocked;
                    stop->original_va = blocked;
                    return mhxx_boot_word_make(report, 0u, 0, blocked);
                }
            }
            if (query.byte_valid == 0u) {
                /* The source would read its local stack byte here; there is no
                 * provided byte, so the native form refuses instead of
                 * fabricating a 0/1 from uninitialized storage. */
                platform->lazy_failed = 1u;
                platform->lazy_failure_status = MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
                platform->lazy_blocked_original_va = MHXX_BOOT_VA_001012BC;
                stop->original_va = MHXX_BOOT_VA_001012BC;
                return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                           0u, 0, MHXX_BOOT_VA_001012BC);
            }
            /* 0x0012BA54..5C: any nonzero byte becomes 1, then STRB. */
            platform->lazy_value = (local != 0u) ? 1 : 0;
            platform->lazy_value_valid = 1u;
        }
        /* A nonzero guard whose bit 0 is clear makes 0x0030B604 return 0 and
         * the original skips the query; fall through to the cached read. */
    }
    if (platform->lazy_value_valid == 0u) {
        /* In-progress/partial state: never let guard 1 + BSS byte 0 become a
         * later fake COMPLETE. */
        platform->lazy_failed = 1u;
        platform->lazy_failure_status = MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        platform->lazy_blocked_original_va = MHXX_BOOT_VA_0012BA10;
        stop->original_va = MHXX_BOOT_VA_0012BA10;
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_0012BA10);
    }
    /* 0x0012BA68: LDRSB, sign-extended cached byte. */
    return mhxx_boot_word_make(
        MHXX_NATIVE_STATUS_COMPLETE,
        (uint32_t)(int32_t)(int8_t)platform->lazy_value, 1, 0u);
}

/* 0x00101338..0x0010136C (Thumb):
 *   The 0x00101370 literal is 0x00D403A4; this site is independent of the
 *   0x001017E0 word 0x00D3FA8C and no equality is inferred.
 *   R4 = R0, R5 = R1; 0x002E3F10(R0); slot = frame + 0x80;
 *   0x002E3F18(&slot, 0x4F, 2, 0, 0); slot[2] = R5; slot[1] = R4;
 *   0x002E3F38(platform.object_word_010); if negative return that word;
 *   else return slot[1].
 * The frame-base context is the original first argument (1 in the 0x00100C40
 * path), matching 0x0010133E `blx 0x002E3F10` with R0 unchanged. */
static mhxx_boot_word_op mhxx_boot_set_mode_101338(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    mhxx_app_stop *stop,
    uint32_t word_000,
    uint32_t word_004)
{
    void *frame;
    void *object_slot;
    uint32_t result;
    uint32_t *slot;

    if (app == NULL || app_deps == NULL) {
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u,
                                   0, 0u);
    }
    if (app_deps->at_002E3F10 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F10);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_002E3F10);
    }
    frame = app_deps->at_002E3F10(app_deps->userdata,
                                 (uintptr_t)word_000);
    if (frame == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F10);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_002E3F10);
    }
    object_slot = (void *)((uint8_t *)frame + MHXX_BOOT_FRAME_OBJECT_BIAS);
    if (app_deps->at_002E3F18 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F18);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_002E3F18);
    }
    app_deps->at_002E3F18(app_deps->userdata, &object_slot,
                         0x0000004Fu, 2u, 0u, 0u);
    if (object_slot == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F18);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_002E3F18);
    }
    slot = (uint32_t *)object_slot;
    slot[2] = word_004; /* 0x00101358: str r5,[r0,#8] */
    slot[1] = word_000; /* 0x0010135A: str r4,[r0,#4] */
    if (app_deps->at_002E3F38 == NULL) {
        (void)mhxx_boot_missing(stop, MHXX_BOOT_VA_002E3F38);
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
                                   0, MHXX_BOOT_VA_002E3F38);
    }
    result = app_deps->at_002E3F38(app_deps->userdata,
                                   app->platform.object_word_010);
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        return mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE, result,
                                   1, 0u);
    }
    return mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE, slot[1], 1, 0u);
}

/* 0x00100C40..0x00100C6E: 0x00100C40 is the ARM-to-Thumb bridge that turns one
 * input word into (R0 = 1, R1 = input), then:
 *   0x00100C54..5A R4 = R0 (1), R5 = R1 (mode), BL 0x002E3B48
 *   0x00100C5E..66 BL 0x00101338(1, mode); R4 = R0
 *   0x00100C68 BL 0x002E3B84; R0 = R4
 * The restart is the real no-live-word 0x002E3B48 body. */
static mhxx_boot_word_op mhxx_boot_mode_wrapper_100c40(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    mhxx_app_stop *stop,
    uint32_t mode_word)
{
    mhxx_app_call restart;
    mhxx_boot_word_op set;
    mhxx_native_status close_status;

    restart = mhxx_app_restart_runtime(app, app_deps, stop);
    if (restart.status != MHXX_NATIVE_STATUS_COMPLETE ||
        stop->original_va != 0u) {
        return mhxx_boot_word_make(
            (restart.status != MHXX_NATIVE_STATUS_COMPLETE)
                ? restart.status
                : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            0u, 0, stop->original_va);
    }
    set = mhxx_boot_set_mode_101338(app, app_deps, stop, 1u, mode_word);
    if (set.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return set;
    }
    close_status = mhxx_app_close_runtime(app, app_deps, stop);
    if (close_status != MHXX_NATIVE_STATUS_COMPLETE ||
        stop->original_va != 0u) {
        return mhxx_boot_word_make(
            (close_status != MHXX_NATIVE_STATUS_COMPLETE)
                ? close_status
                : MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
            0u, 0, stop->original_va);
    }
    return set; /* 0x00100C6C: R0 = the saved 0x00101338 word */
}

/* 0x001017E0..0x0010181E (Thumb):
 *   R4 = R1 (length), R5 = R0 (payload pointer), R6 = R2 (command);
 *   0x002E3F10(R0); slot = frame + 0x80;
 *   0x002E3F18(&slot, 1, 2, 2, 0);
 *   slot[2] = command; slot[4] = payload; slot[1] = length;
 *   slot[3] = length * 16 + 12;
 *   0x0010180E/10 load [0x00D3FA8C] (literal at 0x00101820 is 8c fa d3 00);
 *   0x002E3F38(*word); if negative return that word;
 *   else return slot[1].
 * slot[4] / original request +0x10 is a real native pointer field in
 * mhxx_app_query_request; it is never a uint32 guest address and never a
 * uintptr serialization.  The installed 0x002E3F18 provider MUST point the slot
 * at a real sizeof(mhxx_app_query_request) object; the source extent is only
 * 20 bytes on 32-bit ARM, so the native-only validity tail is outside it.
 * The service word is loaded at the original load site, AFTER the four stores,
 * and is never the independent 0x00D403A4 platform word. */
mhxx_boot_query_request_result mhxx_boot_context_query_request(
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const uint32_t *query_service_word,
    void *payload,
    uint32_t length,
    uint32_t command)
{
    mhxx_boot_query_request_result out;
    mhxx_app_stop stop;
    mhxx_app_query_request *request;
    void *frame;
    void *object_slot;
    uint32_t result;
    uint32_t service_word;

    memset(&out, 0, sizeof(out)); /* native metadata starts INVALID */
    stop.original_va = 0u;
    if (app == NULL || app_deps == NULL || query_service_word == NULL) {
        out.word = mhxx_boot_word_make(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u, 0, 0u);
        return out;
    }
    if (app_deps->at_002E3F10 == NULL) {
        (void)mhxx_boot_missing(&stop, MHXX_BOOT_VA_002E3F10);
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F10);
        return out;
    }
    frame = app_deps->at_002E3F10(app_deps->userdata,
                                  (uintptr_t)payload); /* source R0 = R5 */
    if (frame == NULL) {
        (void)mhxx_boot_missing(&stop, MHXX_BOOT_VA_002E3F10);
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F10);
        return out;
    }
    object_slot = (void *)((uint8_t *)frame + MHXX_BOOT_FRAME_OBJECT_BIAS);
    if (app_deps->at_002E3F18 == NULL) {
        (void)mhxx_boot_missing(&stop, MHXX_BOOT_VA_002E3F18);
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F18);
        return out;
    }
    app_deps->at_002E3F18(app_deps->userdata, &object_slot,
                         1u, 2u, 2u, 0u);
    if (object_slot == NULL) {
        (void)mhxx_boot_missing(&stop, MHXX_BOOT_VA_002E3F18);
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F18);
        return out;
    }
    request = (mhxx_app_query_request *)object_slot;
    request->command = command;  /* 0x00101806: slot[2] */
    request->payload = payload;  /* 0x00101808: slot[4], real native pointer */
    request->length = length;    /* 0x0010180A: slot[1] */
    request->size = (uint32_t)((length << 4) + 12u); /* 0x00101802/04/0C */
    /* Native-only validity metadata: INVALID before the 0x002E3F38 call. */
    request->reply_word_valid = 0u;
    request->payload_bytes_written = 0u;
    if (app_deps->at_002E3F38 == NULL) {
        (void)mhxx_boot_missing(&stop, MHXX_BOOT_VA_002E3F38);
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F38);
        return out;
    }
    /* 0x0010180E/10: load the OWNED independent word after the stores. */
    service_word = *query_service_word;
    result = app_deps->at_002E3F38(app_deps->userdata, service_word);
    out.reply_word_valid = request->reply_word_valid;
    out.payload_bytes_written = request->payload_bytes_written;
    if ((result & MHXX_APP_NEGATIVE_BIT) != 0u) {
        /* A negative source RC is a real result: has_result stays 1 and the
         * output bytes are allowed to be absent.  It is not a native error. */
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE, result,
                                       1, 0u);
        return out;
    }
    if (out.reply_word_valid == 0u ||
        out.payload_bytes_written < length) {
        /* Non-negative R0 without a real reply/payload is not the source's
         * slot[1] value and never becomes a default zero or byte. */
        out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                       0u, 0, MHXX_BOOT_VA_002E3F38);
        return out;
    }
    /* 0x0010181A/1C: reload slot[1], not a cached length. */
    out.word = mhxx_boot_word_make(MHXX_NATIVE_STATUS_COMPLETE,
                                   request->length, 1, 0u);
    return out;
}

/* ------------------------------------------------------------------------- */
/* Recovered 0x0012ACD8 constructor.                                          */
/* ------------------------------------------------------------------------- */
mhxx_boot_context_result mhxx_boot_context_construct(
    mhxx_boot_context_frame *frame,
    mhxx_boot_globals *globals,
    mhxx_boot_context_platform *platform,
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const mhxx_boot_context_deps *deps)
{
    mhxx_app_stop stop;
    mhxx_boot_word_op op;
    mhxx_native_status status;
    uint32_t index;

    /* Native-domain refusal BEFORE any mutation.  A NULL deps table is allowed:
     * it means every required capability is absent, and the source order below
     * still runs until the first required call. */
    if (frame == NULL || globals == NULL || platform == NULL || app == NULL ||
        app_deps == NULL) {
        return mhxx_boot_context_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION,
                                      NULL, 0u);
    }
    stop.original_va = 0u;

    /* 0x00D3FA8C is the independent DATA word and is NOT written here; the
     * caller's one-time zero initialization is its pre-constructor value. */
    /* Owned runtime view: boot_driver.c's own pointer fields, initialized to
     * point at this very object's words.  This is not a second copy and not an
     * independent mock projection. */
    globals->runtime.source_word = &globals->source_word;
    globals->runtime.target_word_014 = &globals->target_word_014;
    globals->runtime.target_word_018 = &globals->target_word_018;
    globals->runtime.exit_word = &globals->exit_word;

    /* 0x0012ACDC: BL 0x0012C154; 0x0012ACF0: native CONTEXT marker (source
     * 0x00CE9A94 is provenance only). */
    mhxx_boot_base_construct(&frame->base);
    frame->base.marker = MHXX_BOOT_CLASS_CONTEXT;

    /* 0x0012ACF4/0x0012ACF8: R0 = 0x00DB4588, R1 = 0x0012BD50, R2 = 0;
     * 0x0012C12C stores the owned shutdown pair in the global object. */
    (void)mhxx_boot_shutdown_set(&globals->shutdown,
                                 mhxx_boot_shutdown_noop_12bd50, NULL);

    /* 0x0012AD08: frame +0x2418 = 0. */
    frame->boot.instance = NULL;
    /* 0x0012AD0C: original 0x00D3EF94 = THIS (partial SOURCE publish; it is not
     * a ready/constructed result and does not affect has_result). */
    globals->published = frame;
    /* 0x0012AD14/18/1C: +0x2424 = 0, +0x2425 = 1, +0x2426 = 0. */
    frame->flag_2424 = 0u;
    frame->flag_2425 = 1u;
    frame->boot.running = 0u;
    /* 0x0012AD28: +0x414 = 0; 0x0012AD2C: 0x002E6C20 zeroes the 1024 source
     * bytes at +0x14 = 256 NATIVE pointer slots here. */
    frame->child_count = 0u;
    for (index = 0u; index < MHXX_BOOT_CONTEXT_CHILD_SLOTS; ++index) {
        frame->children[index] = NULL;
    }
    /* 0x0012AD30/34: original 0x00D3EF98 / 0x00D3EF9C = 0. */
    globals->source_word = 0u;
    globals->word_9c = 0u;
    /* 0x0012AD38: original +0x2448 exit callback word = 0 (ABSENT). */
    frame->boot.exit_callback = MHXX_BOOT_CALLBACK_ABSENT;
    frame->boot.exit_fn = NULL;
    frame->boot.exit_userdata = NULL;

    /* 0x0012AD3C/40: BL 0x0012BA10; STRB R0,[frame+0x44C]. */
    op = mhxx_boot_lazy_platform_byte(platform, app, app_deps, deps, &stop);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    frame->result_244c = (uint8_t)op.value;

    /* 0x0012AD44: required 0x0012B828. */
    status = mhxx_boot_call_void(deps, &stop,
                                 (deps != NULL) ? deps->at_0012B828 : NULL,
                                 MHXX_BOOT_VA_0012B828);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD48: required 0x0012B9BC. */
    status = mhxx_boot_call_void(deps, &stop,
                                 (deps != NULL) ? deps->at_0012B9BC : NULL,
                                 MHXX_BOOT_VA_0012B9BC);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD4C/54: required 0x0012C02C(16, 16). */
    status = mhxx_boot_call_void2(deps, &stop,
                                  (deps != NULL) ? deps->at_0012C02C : NULL,
                                  MHXX_BOOT_VA_0012C02C, 16u, 16u);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD58..60: required 0x0012BAC4; R0 = word; LSRS #31; if nonzero
     * report through 0x002E3DC8 with R0 = 1. */
    op = mhxx_boot_call_word(deps, &stop,
                             (deps != NULL) ? deps->at_0012BAC4 : NULL,
                             MHXX_BOOT_VA_0012BAC4);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    if ((op.value & MHXX_APP_NEGATIVE_BIT) != 0u) {
        status = mhxx_boot_report_2e3dc8(deps, &stop, op.value >> 31);
        if (status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_boot_context_make(status, NULL, stop.original_va);
        }
    }
    /* 0x0012AD64: required 0x002FF39A. */
    status = mhxx_boot_call_void(deps, &stop,
                                 (deps != NULL) ? deps->at_002FF39A : NULL,
                                 MHXX_BOOT_VA_002FF39A);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD68..70: required 0x00100218; same sign/report rule. */
    op = mhxx_boot_call_word(deps, &stop,
                             (deps != NULL) ? deps->at_00100218 : NULL,
                             MHXX_BOOT_VA_00100218);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    if ((op.value & MHXX_APP_NEGATIVE_BIT) != 0u) {
        status = mhxx_boot_report_2e3dc8(deps, &stop, op.value >> 31);
        if (status != MHXX_NATIVE_STATUS_COMPLETE) {
            return mhxx_boot_context_make(status, NULL, stop.original_va);
        }
    }
    /* 0x0012AD74: required 0x00100194. */
    status = mhxx_boot_call_void(deps, &stop,
                                 (deps != NULL) ? deps->at_00100194 : NULL,
                                 MHXX_BOOT_VA_00100194);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD78/7C: 0x001001B0 -> frame +0x241C. */
    op = mhxx_boot_app_flag_1001b0(app, app_deps,
                                   &globals->query_service_word, deps, &stop);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    frame->word_241c = op.value;
    /* 0x0012AD80/84: required 0x00304EF4 -> frame +0x2420. */
    op = mhxx_boot_call_word(deps, &stop,
                             (deps != NULL) ? deps->at_00304EF4 : NULL,
                             MHXX_BOOT_VA_00304EF4);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    frame->word_2420 = op.value;
    /* 0x0012AD88/8C: 0x001001FC -> frame +0x242C. */
    op = mhxx_boot_app_byte_1001fc(app, app_deps,
                                   &globals->query_service_word, deps, &stop);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }
    frame->word_242c = op.value;
    /* 0x0012AD90/98: 0x001001D4 -> frame +0x2430, 24 bytes only. */
    status = mhxx_boot_app_info_1001d4(app, app_deps,
                                       &globals->query_service_word, deps,
                                       &stop, &frame->info_2430);
    if (status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(status, NULL, stop.original_va);
    }
    /* 0x0012AD9C/A0: frame +0x2428 = 30. */
    frame->mode_2428 = 30u;
    /* 0x0012ADA4: 0x00100C40(30).  Its source result is discarded by the very
     * next `mov r0,r5` at 0x0012ADA8, so only completion matters. */
    op = mhxx_boot_mode_wrapper_100c40(app, app_deps, &stop, 30u);
    if (op.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_boot_context_make(op.status, NULL, stop.original_va);
    }

    /* 0x0012ADA8/AC: return THIS, only now. */
    return mhxx_boot_context_make(MHXX_NATIVE_STATUS_COMPLETE, frame, 0u);
}

/* Recovered 0x00127F24..0x00127F3C:
 *   0x00127F28 BL 0x0012ACD8
 *   0x00127F30 [R0] = 0x00CED85C (native PREPARED marker)
 *   0x00127F38 [0x00D308B0] = R0
 *   0x00127F3C POP {R4,PC}  (return THIS)
 * Only a constructor that reached its actual end is published as prepared. */
mhxx_boot_context_result mhxx_boot_context_prepare(
    mhxx_boot_context_frame *frame,
    mhxx_boot_globals *globals,
    mhxx_boot_context_platform *platform,
    mhxx_app_state *app,
    const mhxx_app_dependencies *app_deps,
    const mhxx_boot_context_deps *deps)
{
    mhxx_boot_context_result result;

    result = mhxx_boot_context_construct(frame, globals, platform, app,
                                        app_deps, deps);
    if (result.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return result; /* no final marker, no 0x00D308B0 publish */
    }
    if (result.has_result == 0u || result.this_frame == NULL) {
        return mhxx_boot_context_make(MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE,
                                      NULL, result.blocked_original_va);
    }
    result.this_frame->base.marker = MHXX_BOOT_CLASS_PREPARED; /* 0x00127F30 */
    globals->prepared = result.this_frame;                     /* 0x00127F38 */
    result.prepared = 1u;
    return result;
}

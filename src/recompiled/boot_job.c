/* Native bodies for the recovered boot-job child cluster.  See boot_job.h for
 * the full provenance/scope statement.  This file contains only ordinary native
 * C: no original address is executed, loaded as data, cast to a function pointer
 * or used to select code.  The constants below are comments made checkable.
 */
#include "boot_job.h"

/* The source default descriptor's name is the NUL byte at 0x00D63601 (DATA, not
 * Thumb); the native default uses an ordinary empty string with the same
 * observable content.  The root descriptor's "JobThread" text is the literal the
 * 0x008821F4 callsite stores; the const storage lives for the process lifetime. */
static const char mhxx_boot_job_empty_name[] = "";
static const char mhxx_boot_job_job_thread_name[] = "JobThread";

static mhxx_native_status mhxx_boot_job_release_entry(
    void *owner_environment, mhxx_boot_child *self);

static mhxx_boot_job_member_binding mhxx_boot_job_binding_absent(void)
{
    mhxx_boot_job_member_binding binding = {0};

    binding.kind = MHXX_BOOT_JOB_MEMBER_ABSENT;
    return binding;
}

/* A binding is copyable only when it is either the real ABSENT source state or
 * a present kind backed by its own compiled native function.  An unsupported or
 * unknown source signature has no function and is refused BEFORE the descriptor
 * copy, never replaced by a dummy or zero-argument callback.  `reserved` is the
 * native-only adjust projection slot and must stay zero. */
static int mhxx_boot_job_binding_copyable(
    const mhxx_boot_job_member_binding *binding)
{
    if (binding == NULL || binding->reserved != 0u) {
        return 0;
    }
    switch (binding->kind) {
    case MHXX_BOOT_JOB_MEMBER_ABSENT:
        return 1;
    case MHXX_BOOT_JOB_MEMBER_COUNT_READER:
        return binding->fn.count_reader != NULL;
    case MHXX_BOOT_JOB_MEMBER_COUNT_WRITER:
        return binding->fn.count_writer != NULL;
    case MHXX_BOOT_JOB_MEMBER_PREDICATE:
        return binding->fn.predicate != NULL;
    default:
        return 0;
    }
}

static int mhxx_boot_job_descriptor_copyable(
    const mhxx_boot_job_descriptor *descriptor)
{
    uint32_t index;

    if (descriptor == NULL) {
        return 0;
    }
    for (index = 0u; index < 4u; ++index) {
        if (!mhxx_boot_job_binding_copyable(&descriptor->members[index])) {
            return 0;
        }
    }
    return 1;
}

/* Object +0x48/+0x4C is the source's C++ predicate-member pair.  Only ABSENT
 * (the AOT root caller's {0,0}) or an already compiled native predicate closure
 * is copyable here; the count reader/writer signatures are the wrong role for
 * this slot, and an unsupported source pair is not fabricated. */
static int mhxx_boot_job_predicate_copyable(
    const mhxx_boot_job_member_binding *binding)
{
    if (binding == NULL || binding->reserved != 0u) {
        return 0;
    }
    if (binding->kind == MHXX_BOOT_JOB_MEMBER_ABSENT) {
        return 1;
    }
    if (binding->kind == MHXX_BOOT_JOB_MEMBER_PREDICATE) {
        return binding->fn.predicate != NULL;
    }
    return 0;
}

static mhxx_boot_job_word_reply mhxx_boot_job_word_reply_make(
    mhxx_native_status status,
    uint8_t has_result,
    uint32_t blocked_original_va,
    uint32_t word)
{
    mhxx_boot_job_word_reply reply = {0};

    reply.status = status;
    reply.has_result = has_result;
    reply.blocked_original_va = blocked_original_va;
    reply.word = word;
    return reply;
}

static mhxx_boot_job_owner_reply mhxx_boot_job_owner_reply_make(
    mhxx_native_status status,
    uint8_t has_result,
    uint32_t blocked_original_va,
    void *owner)
{
    mhxx_boot_job_owner_reply reply = {0};

    reply.status = status;
    reply.has_result = has_result;
    reply.blocked_original_va = blocked_original_va;
    reply.owner = owner;
    return reply;
}

static mhxx_boot_job_ctor_result mhxx_boot_job_ctor_result_make(
    mhxx_native_status status,
    uint8_t has_result,
    uint32_t blocked_original_va,
    mhxx_boot_job *job)
{
    mhxx_boot_job_ctor_result result = {0};

    result.status = status;
    result.has_result = has_result;
    result.blocked_original_va = blocked_original_va;
    result.job = job;
    return result;
}

/* Explicit ownership token for a partial allocation/capability failure.  The
 * storage is never automatically freed or rolled back and is never appended as
 * a placeholder child. */
static mhxx_boot_job_create_result mhxx_boot_job_create_incomplete(
    uint32_t blocked_original_va,
    void *pending_storage,
    size_t pending_storage_bytes,
    uint8_t pending_owned)
{
    mhxx_boot_job_create_result result = {0};

    result.status = MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
    result.blocked_original_va = blocked_original_va;
    result.pending_storage = pending_storage;
    result.pending_storage_bytes = pending_storage_bytes;
    result.pending_owned = pending_owned;
    return result;
}

/* ------------------------------------------------------------------------- */
/* Native scaffolding: bind the owned release table and the borrowed DTI.     */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_boot_job_env_init(
    mhxx_boot_job_env *env,
    const mhxx_type_descriptor *job_dti,
    const mhxx_boot_job_allocator *allocators)
{
    mhxx_boot_job_allocator copied[MHXX_BOOT_JOB_ALLOCATOR_SLOTS];
    uint32_t index;

    if (env == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    /* One-time lifecycle: the object must be an EXPLICITLY zero-initialized
     * owned env (all fields defined) before its FIRST call.  Refuse a
     * re-initialization BEFORE the copy/reset below so a LIVE default record
     * and the bound allocator ops/DTI are never erased. */
    if (env->metadata_ready != 0u) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    if (job_dti == NULL || job_dti->identity_word == 0u) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    /* Copy first so a caller that passes the env's own fresh slot array is safe
     * even though the env is then explicitly zeroed on this one first call. */
    for (index = 0u; index < MHXX_BOOT_JOB_ALLOCATOR_SLOTS; ++index) {
        copied[index] = (allocators != NULL)
                            ? allocators[index]
                            : (mhxx_boot_job_allocator){0};
    }

    *env = (mhxx_boot_job_env){0};
    env->job_dti = job_dti;
    for (index = 0u; index < MHXX_BOOT_JOB_ALLOCATOR_SLOTS; ++index) {
        env->allocator_slots[index] = copied[index];
    }
    env->child_ops.release = mhxx_boot_job_release_entry;
    env->child_ops.owner_environment = env;
    env->metadata_ready = 1u;
    env->default_record_ready = 0u;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x00B15F50..0x00B15F94: the actual default-record initializer.            */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_boot_job_default_record_init(mhxx_boot_job_env *env)
{
    mhxx_boot_job_descriptor record = {0};
    uint32_t index;

    /* The one-time B15F50 static-constructor projection must follow env_init:
     * no writes happen before the env is bound and no success is returned that
     * a later env zeroing could erase.  This only prevents a double static
     * reset; it does NOT freeze the owned mutable default record. */
    if (env == NULL || env->metadata_ready == 0u ||
        env->default_record_ready != 0u) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    /* Proven source writes: empty name (0x00D63601), two zero halfwords, NULL
     * owner, zero first words of the member pairs, four zero words from the
     * read-only 0x00C65804, three zero tail words.  The source's unwritten
     * second words of members 0/1 are BSS zero before this initializer; the
     * native record makes the whole pair an explicit ABSENT closure.  This is a
     * defined zero state, not a read of unknown runtime BSS. */
    record.name = mhxx_boot_job_empty_name;
    record.tag_low = 0u;
    record.tag_high = 0u;
    record.owner = NULL;
    for (index = 0u; index < 4u; ++index) {
        record.members[index] = mhxx_boot_job_binding_absent();
    }
    record.tail[0] = 0u;
    record.tail[1] = 0u;
    record.tail[2] = 0u;

    env->default_record = record;
    env->default_record_ready = 1u;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* Root record builder for the known 0x008821F4 callsite.                     */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_boot_job_root_record_init(
    mhxx_boot_job_descriptor *out,
    mhxx_boot_job_owner_view *owner)
{
    mhxx_boot_job_descriptor record = {0};
    uint32_t index;

    if (out == NULL || owner == NULL) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }

    /* Source descriptor at 0x00882200..0x00882234: "JobThread", halfword tags
     * 6 / 0x80, owner = the frame THIS, member 0 = 0x00881598, member 1 = 0,
     * member 2 = 0x00881414, member 3 = the repeated zero table pair, tail 0.
     * The two TEXT words become compiled native bodies; no source function word
     * is stored as data. */
    record.name = mhxx_boot_job_job_thread_name;
    record.tag_low = MHXX_BOOT_JOB_ROOT_TAG_LOW;
    record.tag_high = MHXX_BOOT_JOB_ROOT_TAG_HIGH;
    record.owner = owner;
    for (index = 0u; index < 4u; ++index) {
        record.members[index] = mhxx_boot_job_binding_absent();
    }
    record.members[0].kind = MHXX_BOOT_JOB_MEMBER_COUNT_READER;
    record.members[0].fn.count_reader = mhxx_boot_job_owner_count_read;
    record.members[2].kind = MHXX_BOOT_JOB_MEMBER_COUNT_WRITER;
    record.members[2].fn.count_writer = mhxx_boot_job_owner_count_write;
    record.tail[0] = 0u;
    record.tail[1] = 0u;
    record.tail[2] = 0u;

    *out = record;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x0012C4D4: allocator selection from the DTI packed word.                  */
/* ------------------------------------------------------------------------- */
uint32_t mhxx_boot_job_allocator_index(uint32_t packed_word)
{
    return (packed_word >> MHXX_BOOT_JOB_DTI_PACKED_SHIFT) &
           MHXX_BOOT_JOB_ALLOCATOR_MASK;
}

mhxx_boot_job_allocator *mhxx_boot_job_select_allocator(
    mhxx_boot_job_env *env)
{
    if (env == NULL || env->job_dti == NULL ||
        env->job_dti->identity_word == 0u) {
        return NULL;
    }
    return &env->allocator_slots[
        mhxx_boot_job_allocator_index(env->job_dti->packed_word)];
}

/* ------------------------------------------------------------------------- */
/* 0x00881598 and 0x00881414: owner count get/set.                            */
/* ------------------------------------------------------------------------- */
mhxx_boot_job_word_reply mhxx_boot_job_owner_count_read(
    const mhxx_boot_job_owner_view *owner)
{
    if (owner == NULL || owner->owner_identity == NULL ||
        owner->word_0084 == NULL) {
        return mhxx_boot_job_word_reply_make(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u, 0u, 0u);
    }
    return mhxx_boot_job_word_reply_make(MHXX_NATIVE_STATUS_COMPLETE, 1u, 0u,
                                         *owner->word_0084);
}

mhxx_boot_job_owner_reply mhxx_boot_job_owner_count_write(
    mhxx_boot_job_owner_view *owner,
    uint32_t value)
{
    uint32_t capacity;
    uint32_t stored;

    if (owner == NULL || owner->owner_identity == NULL ||
        owner->word_0084 == NULL || owner->capacity_01c0 == NULL) {
        return mhxx_boot_job_owner_reply_make(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u, 0u, NULL);
    }

    /* 0x00881414 order: load capacity first, 0 -> 1, unsigned-min, >1 -> 1,
     * store +0x84, return R0 = THIS unchanged. */
    capacity = *owner->capacity_01c0;
    stored = value;
    if (stored == 0u) {
        stored = 1u;
    }
    if (capacity < stored) {
        stored = capacity;
    }
    if (stored > 1u) {
        stored = 1u;
    }
    *owner->word_0084 = stored;

    return mhxx_boot_job_owner_reply_make(MHXX_NATIVE_STATUS_COMPLETE, 1u, 0u,
                                          owner->owner_identity);
}

/* ------------------------------------------------------------------------- */
/* 0x008357F8: child constructor.                                             */
/* ------------------------------------------------------------------------- */
mhxx_boot_job_ctor_result mhxx_boot_job_construct(
    mhxx_boot_job *job,
    mhxx_boot_job_env *env)
{
    uint32_t index;

    if (job == NULL) {
        return mhxx_boot_job_ctor_result_make(
            MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0u, 0u, NULL);
    }
    if (env == NULL || env->metadata_ready == 0u ||
        env->child_ops.release == NULL) {
        return mhxx_boot_job_ctor_result_make(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
            MHXX_BOOT_JOB_CTOR_OPS_VA, NULL);
    }

    /* 0x008357F8..0x00835824: install the compiled ops identity, the
     * provisional empty name and the zero words/pairs.  The source's
     * pre-default RO pairs C897F8/C89800 are zero, so their typed projection is
     * ABSENT.  All writes above the default copy stay committed on a later
     * missing-default failure. */
    job->base.ops = &env->child_ops;
    job->descriptor.name = mhxx_boot_job_empty_name;
    job->descriptor.tag_low = 0u;
    job->descriptor.tag_high = 0u;
    job->descriptor.owner = NULL;
    for (index = 0u; index < 4u; ++index) {
        job->descriptor.members[index] = mhxx_boot_job_binding_absent();
    }
    job->descriptor.tail[0] = 0u;
    job->descriptor.tail[1] = 0u;
    job->descriptor.tail[2] = 0u;

    /* 0x00835844..0x0083584C: clear u8 kind, then u16 key, then u8 flags. */
    job->kind = 0u;
    job->key = 0u;
    job->flags = 0u;

    /* 0x00835850: the 56-byte default record must already be explicitly
     * initialized.  There is no lazy BSS-zero guess and no implicit 1783
     * driver phase behind this check. */
    if (env->default_record_ready == 0u ||
        !mhxx_boot_job_descriptor_copyable(&env->default_record)) {
        return mhxx_boot_job_ctor_result_make(
            MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE, 0u,
            MHXX_BOOT_JOB_DEFAULT_COPY_VA, NULL);
    }
    job->descriptor = env->default_record;

    /* 0x00835864..0x0083587C: the read-only C897A8 pair at +0x40/+0x44 is
     * {0,0}, then +0x50/+0x54/+0x58 are zero (0x0083586C/70/74), then the
     * +0x48/+0x4C pair is {0,0} (0x00835878).  The +0x48 pair is overwritten
     * later only by the typed predicate append. */
    job->member_0040 = mhxx_boot_job_binding_absent();
    job->word_0050 = 0u;
    job->word_0054 = 0u;
    job->word_0058 = 0u;
    job->member_0048 = mhxx_boot_job_binding_absent();

    return mhxx_boot_job_ctor_result_make(MHXX_NATIVE_STATUS_COMPLETE, 1u, 0u,
                                          job);
}

/* ------------------------------------------------------------------------- */
/* 0x008358DC: select, allocate, construct, copy typed closures, append.      */
/* ------------------------------------------------------------------------- */
mhxx_boot_job_create_result mhxx_boot_job_create(
    mhxx_boot_job_env *env,
    mhxx_boot_job_child_slots *slots,
    uint8_t kind,
    uint16_t key,
    const mhxx_boot_job_descriptor *descriptor,
    const mhxx_boot_job_member_binding *member_0048,
    uint8_t flags_0007)
{
    mhxx_boot_job_create_result result = {0};
    mhxx_boot_job_allocator *allocator;
    mhxx_boot_job_alloc_request request;
    mhxx_boot_job_alloc_reply reply;
    mhxx_boot_job_ctor_result ctor;
    mhxx_boot_job *job;
    size_t native_align;
    uint32_t count;
    uint32_t blocked_va;

    if (slots == NULL || slots->children == NULL || slots->count == NULL) {
        result.status = MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
        return result;
    }

    /* 0x00835900..0x0083590C: count FIRST.  >= 256 is the source's NORMAL
     * provided NULL: COMPLETE with has_result == 1 and job == NULL, before any
     * allocator or descriptor work. */
    count = *slots->count;
    if (count >= MHXX_BOOT_CONTEXT_CHILD_SLOTS) {
        result.status = MHXX_NATIVE_STATUS_COMPLETE;
        result.has_result = 1u;
        result.job = NULL;
        return result;
    }

    /* The native selector needs a registered owned DTI.  A zero BSS object is
     * refused; the id is NOT required to be nonzero because a source auto-id
     * may legitimately be 0. */
    if (env == NULL || env->job_dti == NULL ||
        env->job_dti->identity_word == 0u) {
        result.status = MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
        return result;
    }

    /* 0x00835910..0x0083591C: real selector. */
    allocator = mhxx_boot_job_select_allocator(env);
    if (allocator == NULL || allocator->ops == NULL) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_SELECT_ALLOC_VA, NULL, 0u, 0u);
    }
    if (allocator->ops->allocate == NULL) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_ALLOC_CALL_VA, NULL, 0u, 0u);
    }

    /* Source call: ALLOC(allocator, 0x5C, 16, job DTI id).  The native request
     * keeps both the source numbers and the real native size/alignment so an
     * LP64 provider cannot return a 92-byte source-sized block. */
    native_align = _Alignof(mhxx_boot_job);
    if (native_align < 16u) {
        native_align = 16u;
    }
    request = (mhxx_boot_job_alloc_request){0};
    request.original_size = 0x5Cu;
    request.original_align = 16u;
    request.type_id = env->job_dti->id;
    request.native_size = sizeof(mhxx_boot_job);
    request.native_align = native_align;

    reply = allocator->ops->allocate(allocator->environment, &request);

    /* Status/result FIRST, before looking at storage.  A reply that is not
     * COMPLETE, or that has no result, is INCOMPLETE even when it carries
     * storage: keep its defined ownership metadata and its own non-COMPLETE
     * native status instead of erasing INVALID/UNSUPPORTED to the default 0. */
    if (reply.status != MHXX_NATIVE_STATUS_COMPLETE ||
        reply.has_result == 0u) {
        result = mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_ALLOC_CALL_VA, reply.storage, reply.storage_bytes,
            reply.ownership_proven);
        if (reply.status != MHXX_NATIVE_STATUS_COMPLETE) {
            result.status = reply.status;
        }
        return result;
    }

    /* Only a COMPLETE, has_result reply that provided NULL is the source's real
     * allocation failure.  The source would skip the constructor and then
     * dereference NULL at 0x00835944, so the native outcome is INCOMPLETE with
     * no node result, NOT a normal NULL success. */
    if (reply.storage == NULL) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_ALLOC_NULL_DEREF_VA, NULL, 0u, 0u);
    }
    if (reply.ownership_proven == 0u) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_ALLOC_CALL_VA, reply.storage, reply.storage_bytes,
            0u);
    }
    if (reply.storage_bytes < request.native_size ||
        ((uintptr_t)reply.storage % (uintptr_t)request.native_align) != 0u) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_ALLOC_CALL_VA, reply.storage, reply.storage_bytes,
            1u);
    }

    job = (mhxx_boot_job *)reply.storage;

    /* 0x00835940: the source calls the constructor only when the allocation
     * pointer is non-NULL.  A constructor that does not run to its own end is
     * propagated with the pending allocation retained. */
    ctor = mhxx_boot_job_construct(job, env);
    if (ctor.status != MHXX_NATIVE_STATUS_COMPLETE ||
        ctor.has_result == 0u || ctor.job != job) {
        blocked_va = (ctor.blocked_original_va != 0u)
                         ? ctor.blocked_original_va
                         : MHXX_BOOT_JOB_CTOR_CALL_VA;
        result = mhxx_boot_job_create_incomplete(
            blocked_va, reply.storage, reply.storage_bytes, 1u);
        /* Preserve a non-COMPLETE constructor status in the pending result
         * instead of collapsing it to the default INCOMPLETE.  A COMPLETE
         * constructor without has_result/THIS stays INCOMPLETE as before. */
        if (ctor.status != MHXX_NATIVE_STATUS_COMPLETE) {
            result.status = ctor.status;
        }
        return result;
    }

    /* 0x00835944 / 0x00835948: STRB kind (R1 truncated to u8), then STRH key
     * (R2 truncated to u16). */
    job->kind = kind;
    job->key = key;

    /* 0x0083594C..0x0083595C: the source LDM/STM sequence writes the whole
     * 56-byte descriptor as ONE complete block.  The descriptor preflight uses
     * the same point: a missing descriptor binding stops BEFORE any copy, while
     * allocation, constructor, kind and key writes stay committed. */
    if (!mhxx_boot_job_descriptor_copyable(descriptor)) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_DESCRIPTOR_COPY_VA, reply.storage,
            reply.storage_bytes, 1u);
    }
    /* The complete descriptor block is written BEFORE the predicate pair at
     * 0x00835964.  A later predicate failure therefore keeps the REAL
     * descriptor visible; it must not erase that status or trigger a
     * dependency pre-scan, rollback or automatic free. */
    job->descriptor = *descriptor;

    /* 0x00835960..0x00835964: only now check the typed predicate pair.  A
     * present-but-unrestored predicate stops at its own source point with the
     * same pending storage/ownership, and no append happens. */
    if (!mhxx_boot_job_predicate_copyable(member_0048)) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_PREDICATE_COPY_VA, reply.storage,
            reply.storage_bytes, 1u);
    }
    /* 0x00835964: VSTMIA writes the predicate pair (s16/s17) after the full
     * 56-byte descriptor; this is a separate copy, not part of the descriptor
     * preflight. */
    job->member_0048 = *member_0048;

    /* 0x00835968: STRB the flags byte. */
    job->flags = flags_0007;

    /* 0x0083596C: RELOAD the count.  An allocator/constructor callback may have
     * changed it; the pre-allocation count is never reused.  If the fresh count
     * is outside the native 256-slot domain, stop explicitly with the pending
     * node retained: no out-of-bounds store and no fake source error. */
    count = *slots->count;
    if (count >= MHXX_BOOT_CONTEXT_CHILD_SLOTS) {
        return mhxx_boot_job_create_incomplete(
            MHXX_BOOT_JOB_COUNT_RELOAD_VA, reply.storage, reply.storage_bytes,
            1u);
    }

    /* 0x00835974..0x00835980: compute the new count and slot from the reloaded
     * count, store the count BEFORE storing &job->base into children[count]. */
    *slots->count = count + 1u;
    slots->children[count] = &job->base;

    result.status = MHXX_NATIVE_STATUS_COMPLETE;
    result.has_result = 1u;
    result.job = job;
    return result;
}

/* ------------------------------------------------------------------------- */
/* 0x00834DE4: the hardcoded-kind wrapper.                                    */
/* ------------------------------------------------------------------------- */
mhxx_boot_job_wrapper_result mhxx_boot_job_create_wrapper(
    mhxx_boot_job_env *env,
    mhxx_boot_job_child_slots *slots,
    uint16_t key,
    const mhxx_boot_job_descriptor *descriptor,
    uint32_t predicate_word_0050,
    uint32_t range_word_0054,
    const mhxx_boot_job_member_binding *member_0048,
    uint8_t flags_0007)
{
    mhxx_boot_job_wrapper_result out = {0};

    /* 0x00834E08: MOV R1,#4 before the BL to 0x008358DC. */
    out.create = mhxx_boot_job_create(env, slots, (uint8_t)4u, key, descriptor,
                                      member_0048, flags_0007);

    /* An inner INCOMPLETE keeps has_result == 0.  It is not converted to the
     * wrapper's boolean 0, which is a real source result only on a completed
     * core call. */
    if (out.create.status != MHXX_NATIVE_STATUS_COMPLETE ||
        out.create.has_result == 0u) {
        return out;
    }

    /* 0x00834E14..0x00834E24: the source NULL result is 0; a non-NULL node gets
     * +0x50 from R3 and +0x54 (raw u32 bits) from the first stack argument,
     * then the wrapper returns 1. */
    if (out.create.job == NULL) {
        out.provided_r0 = 0u;
        return out;
    }
    out.create.job->word_0050 = predicate_word_0050;
    out.create.job->word_0054 = range_word_0054;
    out.provided_r0 = 1u;
    return out;
}

/* ------------------------------------------------------------------------- */
/* 0x008358C4: bare identity/ops reset.                                       */
/* ------------------------------------------------------------------------- */
mhxx_native_status mhxx_boot_job_reset_identity(
    mhxx_boot_job_env *env,
    mhxx_boot_child *self)
{
    if (env == NULL || self == NULL || env->metadata_ready == 0u) {
        return MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
    }
    self->ops = &env->child_ops;
    return MHXX_NATIVE_STATUS_COMPLETE;
}

/* ------------------------------------------------------------------------- */
/* 0x00835890: deleting release via the CURRENT allocator free leaf.          */
/* ------------------------------------------------------------------------- */
mhxx_boot_job_release_result mhxx_boot_job_release(
    mhxx_boot_job_env *env,
    mhxx_boot_child *self)
{
    mhxx_boot_job_release_result result = {0};
    mhxx_boot_job_allocator *allocator;
    mhxx_native_status free_status;

    if (env == NULL || self == NULL) {
        result.status = MHXX_NATIVE_STATUS_INVALID_PRECONDITION;
        return result;
    }

    /* 0x0083589C: install the native ops identity FIRST. */
    self->ops = &env->child_ops;

    /* 0x008358A0..0x008358A8: RELOAD the selector from the current DTI packed
     * word; no cached allocator and no source table address. */
    allocator = mhxx_boot_job_select_allocator(env);
    if (allocator == NULL || allocator->ops == NULL ||
        allocator->ops->free_storage == NULL) {
        result.status = MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE;
        result.blocked_original_va = (allocator == NULL || allocator->ops == NULL)
                                         ? MHXX_BOOT_JOB_RELEASE_SELECT_VA
                                         : MHXX_BOOT_JOB_RELEASE_FREE_SLOT_VA;
        return result;
    }

    /* 0x008358AC..0x008358B8: FREE(allocator, actual node pointer).  The
     * provider receives the real native allocation pointer and size, never a
     * guest UID.  Nothing below reads the node after this call. */
    free_status = allocator->ops->free_storage(
        allocator->environment, self, sizeof(mhxx_boot_job));

    if (free_status == MHXX_NATIVE_STATUS_COMPLETE) {
        result.status = MHXX_NATIVE_STATUS_COMPLETE;
        result.freed = 1u;
    } else {
        result.status = free_status;
        result.blocked_original_va = MHXX_BOOT_JOB_RELEASE_FREE_CALL_VA;
    }
    return result;
}

/* The common base ops table entry.  The env pointer is the ops table's own
 * owner_environment, so a frame finalizer can call
 * child->ops->release(child->ops->owner_environment, child) without a global. */
static mhxx_native_status mhxx_boot_job_release_entry(
    void *owner_environment,
    mhxx_boot_child *self)
{
    mhxx_boot_job_release_result result =
        mhxx_boot_job_release((mhxx_boot_job_env *)owner_environment, self);

    return result.status;
}

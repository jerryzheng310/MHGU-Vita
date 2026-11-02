/* Implementation of the recovered native platform glue.
 *
 * Provenance (read-only): the original image
 *   references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   (12996608 bytes, sha256
 *    961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018)
 * contains the two functions recovered here:
 *   * 0x0012DEF8..0x0012DF0C (6 instructions) - ConnectToPort thin wrapper;
 *   * 0x0012AC9C..0x0012ACCC (13 instructions) plus literals at 0x0012ACD0
 *     (0x00010002) and 0x0012ACD4 (0x00D41084) - Service Manager client
 *     registration / first SendSyncRequest32 sender.
 * The raw instruction words are NOT copied into this file: only their recovered
 * behaviour is expressed as ordinary native C.  There is no instruction table,
 * no decoder, no opcode switch, no PC stepping and no CPU register array here.
 *
 * Dependencies: <stdint.h>/<stddef.h> through the header only.  This file does
 * not include or link the old 3DS-facing models (guest map, PI model, endpoint
 * backend, runtime run loop, backend_entry_*) and makes no map-free claim about
 * them; it simply has no such dependency.
 */
#include "svc_platform.h"

/* Build one outcome value.  `has_result` is not a boolean shortcut for "success":
 * it records only whether the recovered ABI word exists for this call.  When it
 * is 0 the result word is documented N/A and is kept 0 so that a careless reader
 * cannot mistake an uninitialised value for a real Result. */
static mhxx_native_outcome mhxx_native_outcome_make(mhxx_native_status status, int has_result,
                                                    uint32_t result)
{
    mhxx_native_outcome outcome;

    outcome.status = status;
    outcome.has_result = (has_result != 0) ? 1u : 0u;
    outcome.reserved0 = 0u;
    outcome.reserved1 = 0u;
    outcome.reserved2 = 0u;
    outcome.result = result;
    return outcome;
}

/* Recovered A: 0x0012DEF8..0x0012DF0C.
 *
 *   e52d0004 push {r0}          the caller's out-word address is spilled
 *   ef00002d svc  #0x2D         ConnectToPort(name) -> R0 Result, R1 out word
 *   e59d2000 ldr  r2, [sp]      reload the out-word address
 *   e5821000 str  r1, [r2]      store the out word UNCONDITIONALLY
 *   e28dd004 add  sp, sp, #4    stack teardown
 *   e12fff1e bx   lr            return R0
 *
 * Native mapping: the pushed address is simply the `out_word` parameter, the SVC
 * is the typed binding call, and the unconditional store is a plain assignment
 * that is not guarded by the transport Result.  The original never tested R0
 * before storing R1, so this must not become a success-only store: a negative
 * transport Result still commits the output word the binding provided (which may
 * itself be meaningless on failure - that is exactly the original ABI shape).
 *
 * Out-of-band refusal: if the binding is absent or does not report COMPLETE,
 * the 3DS ABI output was never produced.  The function then reports has_result 0
 * and leaves *out_word alone instead of inventing a handle or a Result. */
mhxx_native_outcome mhxx_native_connect_port(mhxx_native_env *env, uint32_t *out_word,
                                             const char *port_name)
{
    mhxx_native_connect_reply reply;

    if (env == NULL || out_word == NULL || port_name == NULL) {
        return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u);
    }
    if (env->connect_port == NULL) {
        return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_UNSUPPORTED, 0, 0u);
    }

    reply = env->connect_port(port_name, env->userdata);
    if (reply.status != MHXX_NATIVE_STATUS_COMPLETE) {
        /* The binding refused to provide the 3DS ABI output.  Propagate OUR
         * platform status; do not translate it into a 3DS error code and do not
         * store anything. */
        return mhxx_native_outcome_make(reply.status, 0, 0u);
    }

    /* Recovered unconditional store, performed after the binding returned. */
    *out_word = reply.output_word;

    return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, reply.transport_result);
}

/* Recovered B: 0x0012AC9C..0x0012ACCC (+ literals 0x0012ACD0/0x0012ACD4).
 *
 *   e92d4010 push {r4, lr}          callee-saved spill
 *   ee1d4f70 mrc  p15,0,r4,c13,c0,3 thread pointer (TPIDRURO)
 *   e59f0024 ldr  r0, =0x00010002   request header literal
 *   e5a40080 str  r0, [r4, #0x80]!  store header at TLS+0x80, r4 := TLS+0x80
 *   e3a00020 mov  r0, #0x20         first translation/PID descriptor word: value 32, not a count
 *   e5840004 str  r0, [r4, #4]      store descriptor at TLS+0x84
 *   e59f0018 ldr  r0, =0x00D41084   published session global address
 *   e5900000 ldr  r0, [r0]          actual session word
 *   ef000032 svc  #0x32             SendSyncRequest32(session)
 *   e2001102 and  r1, r0, #0x80000000  transport Result bit 31
 *   e3510000 cmp  r1, #0            branch selector
 *   a5940004 ldrge r0, [r4, #4]     bit clear -> reply word1 (service Result)
 *   e8bd8010 pop  {r4, pc}          return R0
 *
 * Native mapping: the thread pointer is `env->tls` (a real native pointer to the
 * 512-byte region), the two stores are `command_pair.header/word1`, the two
 * literals are MHXX_NATIVE_REQUEST_HEADER / the published session word read
 * through `env->published_session`, the SVC is the typed binding call, and the
 * conditional LDRGE is an ordinary branch.
 *
 * The request words are committed BEFORE the binding is consulted, so the
 * recovered order holds even when the platform then refuses to run the call.
 * That statement covers a valid TLS pointer and a valid published-session
 * pointer: a NULL native precondition is refused before any store happens, and
 * that refusal sits outside the original valid-input domain.  The reply pair is
 * never modified here after the binding returns. */
mhxx_native_outcome mhxx_native_register_client(mhxx_native_env *env)
{
    mhxx_native_command_pair *pair;
    mhxx_native_ipc_reply reply;
    uint32_t session_word;

    if (env == NULL || env->tls == NULL || env->published_session == NULL) {
        return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_INVALID_PRECONDITION, 0, 0u);
    }

    pair = &env->tls->command_pair;

    /* Recovered order: header and descriptor first. */
    pair->header = MHXX_NATIVE_REQUEST_HEADER;
    pair->word1 = MHXX_NATIVE_REQUEST_DESCRIPTOR;

    if (env->send_sync == NULL) {
        /* No production SendSyncRequest32 binding on this platform.  The request
         * words stay committed above; no reply/handle/Result is fabricated. */
        return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_UNSUPPORTED, 0, 0u);
    }

    /* The actual published session word, unmodified: a legitimate 0 stays 0 and
     * is never forced to the compat layer's historical 2. */
    session_word = *env->published_session;

    reply = env->send_sync(env->userdata, session_word, pair);
    if (reply.status != MHXX_NATIVE_STATUS_COMPLETE) {
        return mhxx_native_outcome_make(reply.status, 0, 0u);
    }

    if ((reply.transport_result & MHXX_NATIVE_TRANSPORT_FAILURE_BIT) != 0u) {
        /* Bit 31 set: return the transport word itself and never read the reply
         * word.  0xFFFFFFFF is a legitimate 32-bit value, not a sentinel. */
        return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, reply.transport_result);
    }

    /* Bit 31 clear: the real service Result the binding wrote into pair word1.
     * A service Result that itself has bit 31 set is data and is returned as is:
     * the branch above tested the transport word, not this one. */
    return mhxx_native_outcome_make(MHXX_NATIVE_STATUS_COMPLETE, 1, pair->word1);
}

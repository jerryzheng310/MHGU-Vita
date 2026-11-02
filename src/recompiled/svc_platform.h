/* Recovered native C form of the two original 3DS SDK platform entry points the
 * launcher really uses to reach the Service Manager.
 *
 * WHAT THIS IS
 *   A static-native slice: two original ARM functions are recovered into typed
 *   native C functions with an explicit platform ABI boundary.  There is no
 *   instruction table, no opcode decoder, no switch on instruction words, no
 *   PC stepping, no CPU register array, no per-word guest memory helper and no
 *   original-image execution in this header or its implementation.  The
 *   original image is opened read-only by the evidence scripts only, to prove
 *   the 19 instruction words and 2 literals implemented here.
 *
 * ORIGINAL SITES (descriptive recovered names, NOT official symbols)
 *
 *   A. 0x0012DEF8..0x0012DF0C, 6 instructions:
 *        recovered "ConnectToPort thin out-parameter wrapper"
 *        -> mhxx_native_connect_port()
 *      words (little-endian raw): e52d0004 ef00002d e59d2000 e5821000
 *                                 e28dd004 e12fff1e
 *
 *   B. 0x0012AC9C..0x0012ACCC, 13 instructions, plus the two literals
 *      0x0012ACD0 = 0x00010002 and 0x0012ACD4 = 0x00D41084:
 *        recovered "Service Manager client registration / first
 *        SendSyncRequest32 sender"
 *        -> mhxx_native_register_client()
 *      words (little-endian raw): e92d4010 ee1d4f70 e59f0024 e5a40080
 *                                 e3a00020 e5840004 e59f0018 e5900000
 *                                 ef000032 e2001102 e3510000 a5940004
 *                                 e8bd8010
 *
 *   Total: 19 instructions + 2 literals = 21 words, from
 *     references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *     size 12996608 bytes, sha256
 *     961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *   The instruction bytes live in the original image and are not copied into
 *   this source; only the recovered semantics below are.
 *
 * SHARED CONTRACT
 *   Both recovered functions return mhxx_native_outcome BY VALUE (no out-result
 *   pointer parameter, so no new result-pointer aliasing surface).  `result` is
 *   meaningful only when `has_result == 1`; when `has_result == 0` the word is
 *   initialised to zero and is documented as NOT APPLICABLE - it is never a
 *   manufactured 3DS Result and must never be consumed as one.
 *
 *   `mhxx_native_status` is OUR host/platform status domain.  Its numeric values
 *   are not 3DS Result codes, are not 3DS error codes and carry no 3DS numeric
 *   meaning: a negative-looking value is never "a kernel error".
 *
 *   All words are 32-bit and are carried as uint32_t.  0xFFFFFFFF is a
 *   legitimate data value (handle, transport Result or service Result); nothing
 *   in this interface reserves it as a sentinel.
 *
 * THREAD-LOCAL COMMAND PAIR (real 512-byte native region)
 *   The original client register code obtains the thread pointer with
 *   `mrc p15, 0, r4, c13, c0, 3` (TPIDRURO) and writes the request header and
 *   descriptor at +0x80 and +0x84 of that region; the reply the kernel writes
 *   back lands in the same 8 bytes.  This header models that region as a real
 *   native struct of 512 bytes whose command pair sits at +0x80 and whose
 *   placeholder word sits at +0x88.  A native pointer to it is supplied by the
 *   caller (`mhxx_native_env::tls`): the MRC is a context binding in native C,
 *   NOT an emulated hardware TLS instruction.  The remaining 504 bytes are
 *   opaque: these functions never read or write them, and they stay whatever
 *   the owner put there (tests fill them with 0xC7 and the placeholder with
 *   0xDEADBEEF to prove that).
 */
#ifndef MHXX_RECOMPILED_SVC_PLATFORM_H
#define MHXX_RECOMPILED_SVC_PLATFORM_H

#include <stddef.h>
#include <stdint.h>

/* Real size of the original thread-local region this slice touches. */
#define MHXX_NATIVE_TLS_BYTES 512u
/* Offsets inside that region, taken from the recovered instructions:
 * `e5a40080` stores the request header at +0x80 (and write-backs r4 += 0x80),
 * `e5840004` stores the descriptor at +0x84, so the command pair is the 8 bytes
 * at +0x80 and the placeholder word is at +0x88. */
#define MHXX_NATIVE_TLS_PAIR_OFFSET 0x0080u
#define MHXX_NATIVE_PAIR_BYTES 8u
#define MHXX_NATIVE_TLS_PLACEHOLDER_OFFSET 0x0088u
/* Bytes of the region outside the command pair: 512 - 8 = 504. */
#define MHXX_NATIVE_TLS_OPAQUE_BYTES (MHXX_NATIVE_TLS_BYTES - MHXX_NATIVE_PAIR_BYTES)

/* The two request words the recovered code commits before the SVC, decoded from
 * the literals and the immediate:
 *   0x00010002 = the IPC command header: IPC command 1, 0 normal-parameter words
 *                and 2 translation-parameter words.  It is NOT a
 *                current-process priority field and it does NOT declare "two
 *                descriptors" (literal at 0x0012ACD0, loaded by `e59f0024`)
 *   0x00000020 = the first translation/PID descriptor word the original
 *                `mov r0,#0x20` (`e3a00020`) writes; its VALUE is 32 decimal
 *                (`0x20` is 32, not 20 decimal) - it is NOT a count of 32
 *                descriptors */
#define MHXX_NATIVE_REQUEST_HEADER 0x00010002u
#define MHXX_NATIVE_REQUEST_DESCRIPTOR 0x00000020u

/* The branch selector of the recovered reply path:
 * `e2001102` = `and r1, r0, #0x80000000` (imm8 0x02 ror 2), `e3510000` =
 * `cmp r1, #0`, `a5940004` = `ldrge r0, [r4, #4]`.  Bit 31 of the transport
 * Result therefore decides whether the reply word is used; this is a 32-bit
 * mask here, never a signed comparison and never a signed overflow. */
#define MHXX_NATIVE_TRANSPORT_FAILURE_BIT 0x80000000u

/* Test/owner poison for the placeholder word at +0x88 (the original code never
 * touches it; the fixture uses this value to prove it). */
#define MHXX_NATIVE_PLACEHOLDER_POISON 0xDEADBEEFu

/* The only reply shape a binding may write: the 8 bytes at TLS + 0x80.  There is
 * no CPU register, PC, opcode or flow-control field in it. */
typedef struct mhxx_native_command_pair {
    uint32_t header; /* +0x80: request header, later the reply header          */
    uint32_t word1;  /* +0x84: request descriptor, later the service Result     */
} mhxx_native_command_pair;

/* The real thread-local region.  prefix/placeholder/tail are opaque storage and
 * exist only to give the command pair its real offset inside 512 bytes. */
typedef struct mhxx_native_tls {
    uint8_t prefix[MHXX_NATIVE_TLS_PAIR_OFFSET];
    mhxx_native_command_pair command_pair;
    uint32_t placeholder;                              /* +0x88, never used      */
    uint8_t tail[MHXX_NATIVE_TLS_BYTES - MHXX_NATIVE_TLS_PLACEHOLDER_OFFSET - 4u];
} mhxx_native_tls;

_Static_assert(sizeof(mhxx_native_command_pair) == MHXX_NATIVE_PAIR_BYTES,
               "recovered command pair must stay exactly the 8 bytes the reply lands in");
_Static_assert(offsetof(mhxx_native_command_pair, word1) == 4u,
               "reply word1 must sit at pair + 4");
_Static_assert(offsetof(mhxx_native_tls, command_pair) == MHXX_NATIVE_TLS_PAIR_OFFSET,
               "command pair must sit at the recovered +0x80");
_Static_assert(offsetof(mhxx_native_tls, placeholder) == MHXX_NATIVE_TLS_PLACEHOLDER_OFFSET,
               "placeholder must sit at the recovered +0x88");
_Static_assert(sizeof(mhxx_native_tls) == MHXX_NATIVE_TLS_BYTES,
               "thread-local region must stay the real 512 bytes");
_Static_assert(MHXX_NATIVE_TLS_BYTES - MHXX_NATIVE_PAIR_BYTES == 504u,
               "opaque remainder must stay 504 bytes");
_Static_assert((MHXX_NATIVE_TLS_BYTES % 4u) == 0u && (MHXX_NATIVE_TLS_PAIR_OFFSET % 4u) == 0u,
               "pair must stay word aligned inside the region");

/* Outcome status.  OUR domain: a refusal to execute out of band is reported as a
 * platform refusal, never as a fabricated 3DS Result, handle or error code. */
typedef enum mhxx_native_status {
    /* The binding ran but handed back a zero-initialised reply (no field of it
     * was set): it did not provide the 3DS ABI output, so the recovered
     * function did not complete and no result word exists.  This is the zero
     * value on purpose - a zero-initialised reply struct must never read as
     * success, and a fake "complete" with all-zero outputs must not be silent. */
    MHXX_NATIVE_STATUS_CALLBACK_INCOMPLETE = 0,
    /* The binding supplied the complete native ABI output for this call.  The
     * only value that means "completed", and it is non-zero for that reason. */
    MHXX_NATIVE_STATUS_COMPLETE = 1,
    /* No production binding is installed for this platform operation. */
    MHXX_NATIVE_STATUS_UNSUPPORTED = 2,
    /* A pointer/state precondition outside the original defined input domain. */
    MHXX_NATIVE_STATUS_INVALID_PRECONDITION = 3
} mhxx_native_status;

/* Reply of the ConnectToPort binding.  `transport_result` and `output_word` are
 * the two recovered ABI words (R0 Result and R1 output word) and are defined
 * ONLY when `status == MHXX_NATIVE_STATUS_COMPLETE`; the recovered wrapper then
 * stores `output_word` unconditionally, even for a negative transport Result. */
typedef struct mhxx_native_connect_reply {
    mhxx_native_status status;
    uint32_t transport_result;
    uint32_t output_word;
} mhxx_native_connect_reply;

/* Reply of the SendSyncRequest32 binding.  On completion the binding owns the
 * output words: `transport_result` is the transport Result and the 8-byte
 * command pair handed to the call holds the reply header and the service
 * Result.  Handing over only those 8 bytes is a CONTRACT on the binding, not an
 * isolation guarantee: ordinary native C is not a memory sandbox, so nothing
 * here physically prevents a binding that kept another pointer from touching
 * the rest of the region.  What does hold is (a) the binding receives only
 * those 8 bytes, (b) it is required not to read or write the +0x88 placeholder
 * or any other byte of the region, and (c) the recovered native functions
 * themselves never access the other 504 bytes. */
typedef struct mhxx_native_ipc_reply {
    mhxx_native_status status;
    uint32_t transport_result;
} mhxx_native_ipc_reply;

/* Port-name pointer exactly as the caller passed it (pointer identity preserved,
 * content NOT copied and NOT validated by the wrapper: resolution is the
 * binding's job, as the SVC was the kernel's). */
typedef mhxx_native_connect_reply (*mhxx_native_connect_fn)(const char *port_name,
                                                            void *userdata);
/* Actual session word plus a pointer to ONLY the 8-byte command pair.  The
 * session word arrives unmodified (a legitimate 0 stays 0; it is never forced
 * to the compat layer's historical 2). */
typedef mhxx_native_ipc_reply (*mhxx_native_send_sync_fn)(void *userdata,
                                                          uint32_t session_word,
                                                          mhxx_native_command_pair *reply_pair);

/* One engine instance's explicit native bindings and storage.  No static global
 * state exists in the implementation, so two environments can never leak state
 * into each other.  This is NOT a guest memory map and has no map/PI coupling:
 * every slot is a native pointer or word supplied by the owner. */
typedef struct mhxx_native_env {
    /* Real 512-byte native thread-local region (see mhxx_native_tls).  Required
     * by the client register path, unused by the ConnectToPort path. */
    mhxx_native_tls *tls;
    /* Read-only view of the native published session word: the explicit named
     * mapping of the recovered global at 0x00D41084.  The production owner of
     * this word (Service Manager / srv session publication) is NOT implemented
     * in this slice; the caller must point at real storage. */
    const uint32_t *published_session;
    /* Opaque owner pointer handed back to the bindings unchanged. */
    void *userdata;
    /* Platform binding for `svc #0x2D`.  NULL = not installed on this platform. */
    mhxx_native_connect_fn connect_port;
    /* Platform binding for `svc #0x32`.  NULL = not installed on this platform. */
    mhxx_native_send_sync_fn send_sync;
} mhxx_native_env;

/* Explicit native outcome of one recovered call.  Returned by value. */
typedef struct mhxx_native_outcome {
    mhxx_native_status status;
    uint8_t has_result; /* 1 = `result` is the recovered ABI word; 0 = N/A       */
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t result; /* N/A (kept 0) whenever has_result == 0                    */
} mhxx_native_outcome;

/* Recovered A: 0x0012DEF8..0x0012DF0C.
 *
 * Original: push the caller's out-word address, call ConnectToPort with the
 * caller's name pointer, reload the out-word address, store the returned R1
 * output word into it UNCONDITIONALLY (no Result test guards that store), then
 * return R0.
 *
 * Native: on a COMPLETE binding reply, `*out_word = reply.output_word` happens
 * unconditionally - including when `reply.transport_result` has bit 31 set, so a
 * failed/unknown output word is still committed exactly as the original did.
 * `outcome.result` is `reply.transport_result` (32-bit, may be "negative").
 *
 * Refusal: a NULL env/out_word/port_name, an uninstalled binding, or a binding
 * that does not report COMPLETE leaves `*out_word` untouched and reports
 * has_result == 0.  Nothing here invents a handle, a Result or a 3DS error.
 * The defined input domain is the original one: a valid out-word address and a
 * NUL-terminated port name; outside it this function refuses instead of
 * pretending to reproduce the original arbitrary-pointer behaviour. */
mhxx_native_outcome mhxx_native_connect_port(mhxx_native_env *env, uint32_t *out_word,
                                             const char *port_name);

/* Recovered B: 0x0012AC9C..0x0012ACCC, literals 0x0012ACD0 / 0x0012ACD4.
 *
 * Original: get the thread pointer, store header 0x00010002 at TLS + 0x80 and
 * descriptor 0x20 at TLS + 0x84, load the published session word from the
 * global at 0x00D41084, issue SendSyncRequest32, mask bit 31 of the returned
 * Result, and if that bit is clear return the reply word at pair + 4, else
 * return the transport Result without reading the reply word.
 *
 * Native: validates the env, commits the request header/descriptor into
 * `env->tls->command_pair` FIRST (this order is preserved even when the platform
 * then refuses), reads the actual published session word (0 stays 0), and calls
 * the binding with that word and a pointer to only those 8 bytes.  The
 * "committed before the platform decision" order is stated for a valid TLS
 * pointer and a valid published-session pointer: a NULL native precondition may
 * refuse BEFORE any store happens, and that refusal is outside the original
 * valid-input domain (a native safety refusal, no behaviour change).
 *   * binding COMPLETE and transport bit 31 clear -> has_result 1,
 *     result = reply pair word1 (the real service Result; may itself have bit 31
 *     set - that is data, not the transport failure bit);
 *   * binding COMPLETE and transport bit 31 set -> has_result 1,
 *     result = transport word (0xFFFFFFFF stays 0xFFFFFFFF) and the reply word is
 *     not read, replaced or used;
 *   * binding missing / not COMPLETE -> has_result 0, no fabricated kernel reply,
 *     PID, handle or 3DS error.
 * The pair is never rewritten after the binding returns.
 *
 * Defined input domain: real TLS storage, a real published-session word, and a
 * binding that honours the 8-byte pair contract.  NULL preconditions are refused
 * as INVALID_PRECONDITION; that is a native safety refusal, not new 3DS
 * semantics for the original arbitrary-pointer behaviour. */
mhxx_native_outcome mhxx_native_register_client(mhxx_native_env *env);

#endif /* MHXX_RECOMPILED_SVC_PLATFORM_H */

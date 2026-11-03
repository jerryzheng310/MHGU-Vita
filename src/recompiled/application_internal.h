/* Internal map of the recovered application helpers.
 *
 * This header is the audit surface between application.h (public, typed state
 * and bindings) and application.c / application_hooks.c (the recovered bodies).
 * Every declaration
 * names the original function address it came from, so the recovered call graph
 * can be checked against the static disassembly without reading the body.
 *
 * NOTHING here is generic: there is no original-VA resolver, no opcode or
 * instruction dispatch, no PC stepping and no register file.  Each entry is one
 * native C function with a fixed signature and a fixed set of native parameters.
 *
 * PROVENANCE (read-only): original image 12996608 bytes, sha256
 *   961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 * Captured ranges used (docs/evidence/static-native/startup-chain-v1/):
 *   static-application-main-thumb-v1     0x0010004C..0x0010017A (Thumb)
 *   static-main-dependencies-v1/app-helpers   0x00100260..0x00100540 (Thumb)
 *   static-main-dependencies-v1/import-call-targets 0x002E3AE0..0x002E3BB8
 *
 * STOP PROTOCOL
 *   A dependency binding that is not installed (NULL) ends the recovered flow at
 *   that original call site: the helper records the callee's original VA in
 *   mhxx_app_stop and returns mhxx_app_call with status != COMPLETE.  Every
 *   caller therefore re-tests the stop token after each call and unwinds to the
 *   public entry, which reports has_result == 0.  Nothing is invented on the way
 *   out: no 0 result, no handle, no allocation, no skipped call reported as
 *   success.
 */
#ifndef MHXX_RECOMPILED_APPLICATION_INTERNAL_H
#define MHXX_RECOMPILED_APPLICATION_INTERNAL_H

#include <stdint.h>

#include "application.h"

/* Result of one recovered internal call.
 *   status == MHXX_NATIVE_STATUS_COMPLETE -> `value` is the original R0 word and
 *     may legitimately have bit 31 set (ordinary data, not an error code);
 *   anything else -> the call did not run to its original return, `value` is 0
 *     and the stop token names the original callee that is not implemented. */
typedef struct mhxx_app_call {
    mhxx_native_status status;
    uint32_t value;
} mhxx_app_call;

/* 0 = nothing blocked; otherwise the original callee VA where native execution
 * stopped.  This is a DEBUG SOURCE constant, never a simulated PC. */
typedef struct mhxx_app_stop {
    uint32_t original_va;
} mhxx_app_stop;

/* ------------------------------------------------------------------------- */
/* Recovered helpers, in ascending original address order.  Every one of them */
/* requires a non-NULL `state`/`deps`/`stop`: the public entries validate that */
/* precondition once, and re-deriving a made-up return value here would fabricate*/
/* data instead of refusing.                                                  */
/* ------------------------------------------------------------------------- */

/* 0x00100260..0x00100272 (Thumb):
 *   ldr r0,=0x00D3F9A8 ; ldr r0,[r0,#24] ; lsls r0,r0,#29 ; lsrs r0,r0,#29 ;
 *   cmp r0,#6 ; (== 6) ? 1 : 0
 * i.e. ((service_word_018 & 7) == 6).  Returns 0 or 1. */
uint32_t mhxx_app_service_mode_is_six(const mhxx_app_state *state);

/* 0x00100278..0x0010027C (Thumb): str r0,[0x00D3F9A8 + 24] (full 32-bit store). */
void mhxx_app_set_service_word_018(mhxx_app_state *state, uint32_t value);

/* 0x00100290..0x0010030A (Thumb): fifteen two-word hook calls, in this order:
 *   0x00100B94(0x001008B1, 0) then 0x0010085C, 0x0010088C, 0x002E3DA0,
 *   0x00100838, 0x00100850, 0x00100868, 0x001008A4, 0x00100898, 0x00100810,
 *   0x00100844, 0x00100880, 0x00100874, 0x0010081C, 0x00100828 each with (0, 0).
 * Every return value is discarded by the original (R0 is overwritten right
 * before the next call), so only completion matters here.
 *
 * All fifteen callees are recovered native functions now, not bindings: the
 * first stores the REAL compiled mode-selector symbol (mhxx_app_mode_selector,
 * the native form of 0x001008B0) plus its unchanged 0 argument word into the
 * boot callback slot, and the other fourteen are the hook-slot setters of
 * application_hooks.h, each writing its own slot with (NULL, 0).  Slots 13 and
 * 14 are the two the original start path never touches and are left alone.
 * `state` is therefore the object this reset writes; `deps` stays only because
 * it is part of the recovered signature - no callee of 0x00100290 can be NULL
 * any more, so this helper cannot stop on a missing binding. */
mhxx_native_status mhxx_app_run_startup_hooks(mhxx_app_state *state,
                                              const mhxx_app_dependencies *deps,
                                              mhxx_app_stop *stop);

/* 0x00100310..0x00100328 (Thumb):
 *   if (globals.backend_word == 0) {
 *       w = 0x0012C680(&globals.framework_object);   // address 0x00D3F990
 *       globals.backend_word = w;
 *       0x0012C668(w);
 *   }
 * The object extent 0x0012C680 writes is not captured; the binding receives the
 * native address and owns that knowledge. */
mhxx_native_status mhxx_app_ensure_backend(mhxx_app_state *state,
                                           const mhxx_app_dependencies *deps,
                                           mhxx_app_stop *stop);

/* 0x00100330..0x00100334 (Thumb): ldr r1,=0x00D3F9A8 (the 0x00100338 literal) ;
 * str r0,[r1,#20] -> 0x00D3F9BC, the services view's +0x14 word (global page
 * +0x3C).  This is NOT the platform block's +0x24 word at 0x00D403B8. */
void mhxx_app_set_service_word_014(mhxx_app_state *state, uint32_t value);

/* 0x0010033C..0x00100340 (Thumb): str r0,[0x00D403A0] (platform + 0x0C). */
void mhxx_app_set_platform_word_00c(mhxx_app_state *state, uint32_t value);

/* 0x00100370..0x001003F4 (Thumb): framework/task registration.
 *   0x002E3DDC(0x00DBC8C4, 0); 0x002E3E28(0x00DBC8C4);
 *   0x00DBC8C4 = a1;  0x002E3DDC(0x00DBC8C0, 0); 0x002E3E28(0x00DBC8C0);
 *   0x00DBC8C0 = a2;  0x002E3DDC(0x00DBC8C8, 0);
 *   0x002E3E3C(0x00D4038C, 1);  boot.flag_000 = 0;
 *   r = 0x0012C74C with eight original inputs, in order: r0 = 0x00D40384 =
 *   boot + 0x0C (0x001003B4 `subs r0,#20` forms the 0x00D40378 base for the
 *   0x001003B8 flag store, then 0x001003C8 `adds r4,#12` forms the 0x00D40384
 *   this call receives), r1 = &table = sp+16 with the five contiguous words
 *   {4, 0x0012D61C, 0x0012D648, 0x0012D638, 0}, r2 = 0x001009A9, r3 = &table[4]
 *   (0x001003DE `add r3,sp,#32`: the ADDRESS of the zero fifth table word, NOT
 *   the 0xFFFFFFFE formed by 0x001003C0 `subs r3,r1,#2` - that word is stored to
 *   [sp,#8] at 0x001003D6), then the four stack words [sp,#0] = 0x00D24000 +
 *   0x1000, [sp,#4] = a0, [sp,#8] = 0xFFFFFFFE, [sp,#12] = 0;
 *   if (bit 31 of r) 0x002E3EA0(r);
 * The native call passes exactly those eight words, each at its original
 * position.  The registration table is the five words above, contiguous for the
 * duration of the call (four entries plus the zero word r3 addresses).
 * The three code pointers inside the registration table stay original 32-bit
 * words; relocating them is the 0x0012C74C binding's unresolved business. */
mhxx_native_status mhxx_app_register_task(mhxx_app_state *state,
                                          const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop,
                                          uint32_t a0, uint32_t a1, uint32_t a2);

/* 0x00100414..0x00100460 (Thumb): object kind "2".
 *   frame = 0x002E3F10(a0_word); slot = frame + 0x80;
 *   0x002E3F18(&slot, 2, 2, 0, 0);
 *   slot[2] = a1; slot[1] = a0_word;
 *   r = 0x002E3F38(platform.object_word_010);
 *   if (bit 31 of r) return r;
 *   *out_a2 = 0x002E3F40(&slot, 3); *out_a3 = 0x002E3F40(&slot, 4);
 *   return slot[1];
 * The original reloads the object slot from its stack word before every use, so
 * the slot stays observable to the bindings; this is reproduced. */
mhxx_app_call mhxx_app_create_runtime_object_a(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop,
                                               uint32_t a0_word, uint32_t a1_word,
                                               uint32_t *out_a2, uint32_t *out_a3);

/* 0x00100468..0x001004B4 (Thumb): object kind "1".
 *   frame = 0x002E3F10(a0_addr); slot = frame + 0x80;
 *   0x002E3F18(&slot, 1, 1, 0, 0);
 *   slot[1] = a1;
 *   r = 0x002E3F38(platform.object_word_010);
 *   if (bit 31 of r) return r;
 *   *out_a2 = slot[2]; *out_a3 = slot[3]; *a0_addr = 0x002E3F40(&slot, 5);
 *   return slot[1];
 * a0_addr is both input and output: the original passes the address itself to
 * 0x002E3F10 and later stores the field read back through it. */
mhxx_app_call mhxx_app_create_runtime_object_b(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop,
                                               uint32_t *a0_addr, uint32_t a1,
                                               uint32_t *out_a2, uint32_t *out_a3);

/* 0x001004BC..0x001004F0 (Thumb): finalization object.
 *   frame = 0x002E3F10(arg); slot = frame + 0x80;
 *   0x002E3F18(&slot, 0x55, 1, 0, 0);
 *   low byte of slot[1] = low byte of arg;      // strb, one byte only
 *   r = 0x002E3F38(platform.object_word_010);
 *   if (bit 31 of r) return r;
 *   return slot[1];
 * The store is a byte store: the returned word keeps the upper three bytes the
 * frame setup left there.  That is preserved instead of being widened to a word
 * store. */
mhxx_app_call mhxx_app_release_runtime_object(mhxx_app_state *state,
                                              const mhxx_app_dependencies *deps,
                                              mhxx_app_stop *stop,
                                              uint32_t arg);

/* 0x00100090 accessor is public (mhxx_application_already_started). */

/* 0x002E3AE0..0x002E3B0C (Thumb):
 *   if (platform.flag_000 != 0) {
 *       r = 0x002E49A8(&platform.object_word_010);
 *       if (bit 31 of r == 0) return r;
 *       platform.word_008 = 0; 0x00100800();
 *   }
 *   r = 0x002E49A8(&platform.object_word_010);
 *   0x002E3B78(r, site 0x002E3B04);
 *   return r;
 * Both callers discard the value; it is still the original R0 and is carried. */
mhxx_app_call mhxx_app_runtime_cycle(mhxx_app_state *state,
                                     const mhxx_app_dependencies *deps,
                                     mhxx_app_stop *stop);

/* 0x002E3B18..0x002E3B1C (Thumb): strb r0,[0x00D3F9A8 + 5]. */
void mhxx_app_set_service_field_005(mhxx_app_state *state, uint32_t value);

/* 0x002E3B24..0x002E3B28 (Thumb): strb r0,[0x00D3F9A8 + 6]. */
void mhxx_app_set_service_field_006(mhxx_app_state *state, uint32_t value);

/* 0x002E3B30..0x002E3B42 (Thumb):
 *   r = 0x00100B54(&platform.object_word_010); 0x002E3B78(r, site 0x002E3B3A);
 *   return r; */
mhxx_app_call mhxx_app_release_platform_object(mhxx_app_state *state,
                                               const mhxx_app_dependencies *deps,
                                               mhxx_app_stop *stop);

/* 0x002E3B48..0x002E3B52 (Thumb): PUSH {r4,lr}; BL 0x00100C70; BL 0x002E3AE0;
 * POP {r4,pc}; returns the runtime-cycle value.  0x00100C70 is now the real
 * native body in application.c and starts with
 * `LDR r0,=0x00D403A0 ; LDR r0,[r0]` (0x00100C70/0x00100C74), so its incoming
 * R0 is DEAD: there is no live-word parameter any more.  Its own return is
 * dead too; the value carried here is the 0x002E3AE0 runtime-cycle word.
 * 0x00100DD2 is the native dereference wrapper; 0x002E4C78 is ARM
 * `svc 0x24 ; bx lr` and has no owned native OS-wait mapping, so a nonzero
 * 0x00D403A0 word stops honestly at that VA with has_result == 0. */
mhxx_app_call mhxx_app_restart_runtime(mhxx_app_state *state,
                                       const mhxx_app_dependencies *deps,
                                       mhxx_app_stop *stop);

/* 0x002E3B54..0x002E3B5A (Thumb): strb 1 into 0x00D3F9A8 + 1. */
void mhxx_app_set_service_flag_001(mhxx_app_state *state);

/* 0x002E3B60..0x002E3B64 (Thumb): return [0x00D3F9A8 + 24]. */
uint32_t mhxx_app_get_service_word_018(const mhxx_app_state *state);

/* 0x002E3B6C..0x002E3B70 (Thumb): return [0x00D3F9A8 + 20]. */
uint32_t mhxx_app_get_service_word_014(const mhxx_app_state *state);

/* 0x002E3B78..0x002E3B82 (Thumb):
 *   lsrs r2,r0,#31 ; push {r4,lr} ; beq -> skip ; 0x00101840(result_word, site, R2)
 * So the callee runs ONLY for a negative (bit 31 set) result, and its third
 * original input is the 0/1 sign bit R2 = result_word >> 31.  A positive result
 * takes the branch and reaches no diagnosis call at all.  This wrapper keeps its
 * two-argument form because it derives that bit itself from result_word; only
 * the external 0x00101840 binding signature carries it.
 * The marker is the value the original formed with `mov r1,pc` at the call site
 * and forwarded untouched; here it is the site address as debug metadata. */
mhxx_native_status mhxx_app_report_result(const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop,
                                          uint32_t result_word,
                                          uint32_t original_source_va);

/* 0x002E3B84..0x002E3B8E (Thumb): r = 0x002E3B30(); 0x00101E00(r); */
mhxx_native_status mhxx_app_close_runtime(mhxx_app_state *state,
                                          const mhxx_app_dependencies *deps,
                                          mhxx_app_stop *stop);

/* 0x002E3B90..0x002E3B9E (Thumb):
 *   ldr r0,[0x00D3F9A8 + 24] ; lsls r0,r0,#29 ; (result == 0) ? 1 : 0
 * i.e. returns 1 when the low three bits of service_word_018 are all zero. */
uint32_t mhxx_app_service_word_018_low_bits_clear(const mhxx_app_state *state);

/* ------------------------------------------------------------------------- */
/* Recovered 0x001008B0..0x001009A6 mode selector (body in application_hooks.c). */
/* ------------------------------------------------------------------------- */

/* The mode selector is the function the 0x0010030C literal names as
 * 0x001008B1 (0x001008B0 with the Thumb bit) and that 0x00100290 registers at
 * 0x00100B94 as the boot callback with the argument word 0.  It is declared here
 * because it is the other half of that pair: application.c stores this symbol in
 * mhxx_app_state.boot_callback (a real native function pointer, never the
 * original 32-bit word), and the signature is exactly
 * mhxx_app_boot_callback_fn.  The original body never reads the incoming R0, so
 * `argument` is the stored boot argument word and is not consumed; the returned
 * outcome carries the original R0 word (0 or 1) when the flow reaches the
 * original return, and has_result == 0 with blocked_original_va when a typed
 * callee binding is missing - including 0x002E3D98, the ARM `svc 0x23` handle
 * close, which has no owned native capability mapping here and is therefore
 * never faked. */
mhxx_app_outcome mhxx_app_mode_selector(mhxx_app_state *state,
                                        const mhxx_app_dependencies *deps,
                                        uint32_t argument);

#endif /* MHXX_RECOMPILED_APPLICATION_INTERNAL_H */

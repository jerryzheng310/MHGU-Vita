/* Native operations on the recovered hook slots, the preferred-port-name latch,
 * the two atomic word operations of the backend object and the service bytes the
 * 0x001008B0 mode body reads.
 *
 * WHAT THIS IS
 *   Ordinary native C operating on the typed native state in application.h.
 *   Every function here is the recovered behaviour of one original function
 *   whose instructions are in the captured static disassembly; the original
 *   instruction words are not copied, there is no decoder, no instruction table,
 *   no opcode switch, no CPU register file, no per-word guest memory helper, no
 *   original-VA resolver and no JIT.  No original address is turned into a host
 *   pointer and no host pointer is truncated into a 32-bit game word.
 *
 * PROVENANCE (read-only)
 *   image references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   12996608 bytes, sha256
 *   961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *   docs/evidence/static-native/engine-entry-chain-v1/static-dispatch-v2
 *   docs/evidence/static-native/engine-entry-chain-v1/static-native-dependencies-v1
 *   docs/evidence/static-native/engine-entry-chain-v1/hook-code-preimage-v1
 *   docs/evidence/static-native/startup-chain-v1/static-blocking-dependencies-v1
 *
 * ORIGINAL FUNCTIONS RECOVERED IN application_hooks.c
 *   0x00100800..0x0010080A  preferred port name -> mhxx_app_preferred_port_name()
 *   0x002E4480..0x002E448A  name latch          -> mhxx_app_latch_port_name()
 *   0x00100810..0x001008A4  thirteen hook-slot setters (see the slot table)
 *   0x002E3DA0..0x002E3DA6  one more hook-slot setter
 *   0x00100B94..0x00100B9A  boot callback setter
 *   0x0012C680..0x0012C698  atomic word = 0    -> mhxx_app_backend_flag_clear()
 *   0x0012C668..0x0012C67C  atomic word = 1    -> mhxx_app_backend_flag_set()
 *   0x002E4490..0x002E4494  byte getter 0xD3F9AA
 *   0x002E449C..0x002E44A0  byte getter 0xD3F9AB
 *   0x002E3DAC..0x002E3DB0  byte getter 0xD3F9AE
 *   0x00101038..0x0010103E  signed byte getter 0xD3F9B0
 *   0x001010F4..0x001010FA  signed byte getter 0xD3F9AF
 *   0x001010C8, 0x00101188, 0x001011E0  the three byte stores the mode body uses
 *   0x00100FA4, 0x00100FCC, 0x00100FE0, 0x00100FFC, 0x00101010, 0x00101044,
 *   0x00101090, 0x001010D4, 0x00101100, 0x0010113C, 0x00101168, 0x00101194
 *                                     the message / slot-dispatch family, kept
 *                                     file-local: they are the callees of the
 *                                     mode selector and dispatch the slots the
 *                                     setters above fill
 *   0x001008B0..0x001009A6  mode selector, declared in application_internal.h
 *                                     because it is the symbol the start path
 *                                     registers at 0x00100B94
 *
 * WHAT IS NOT CLAIMED
 *   No game engine Main, no GXM, no audio, no CG, no menu, no resource layer, no
 *   frame loop.  The 0x001008B0 body is a native slice of the recovered mode
 *   selector, not a playable application, and 0x00100800 is a port-name latch,
 *   not a service connection.
 */
#ifndef MHXX_RECOMPILED_APPLICATION_HOOKS_H
#define MHXX_RECOMPILED_APPLICATION_HOOKS_H

#include <stdint.h>

#include "application.h"

/* ------------------------------------------------------------------------- */
/* Recovered read-only port-name literals.                                    */
/*                                                                            */
/* The original 0x00D40370 region holds two 32-bit words, 0x00D141A9 and      */
/* 0x00D141AF; the captured bytes at those original addresses are the NUL-    */
/* terminated ASCII strings below.  They are ordinary native read-only        */
/* literals here: the words are NEVER cast back to character pointers, and    */
/* the odd low bit of an original word does not make it a Thumb entry point.  */
/* 0x00D141B5 ("APT:A") is the captured seed of the platform block's +0x04    */
/* word and is the same kind of explicit, typed relocation.                   */
/* ------------------------------------------------------------------------- */
extern const char mhxx_app_port_name_apt_s[];  /* original 0x00D141A9 */
extern const char mhxx_app_port_name_apt_u[];  /* original 0x00D141AF */
extern const char mhxx_app_port_name_apt_a[];  /* original 0x00D141B5 */

/* 0x00100800..0x0010080A (Thumb):
 *   ldr r0,=0x00D40370 ; ldr r0,[r0,#4] ; bl 0x002E4480 ; pop {r4,pc}
 * i.e. "latch the original's PREFERRED port name (word 1 of that two-word
 * region) if no name is latched yet, and return that name".  It is a name
 * latch, not a service connection: no service is opened here. */
const char *mhxx_app_preferred_port_name(mhxx_app_state *state);

/* 0x002E4480..0x002E448A (Thumb), pure latch:
 *   ldr r1,=0x00D40394 ; ldr r2,[r1,#8] ; cmp r2,#0 ; bne done ;
 *   str r0,[r1,#8] ; done: bx lr
 * The incoming R0 is stored in the platform block's +0x08 word ONLY when that
 * word is 0, and R0 is returned UNCHANGED on both paths, so the caller sees the
 * incoming pointer itself.  No other work happens here. */
const char *mhxx_app_latch_port_name(mhxx_app_state *state, const char *name);

/* Read-only views of the two canonical native port-name references.  The
 * original +0x04 word (0x00D40398, seed 0x00D141B5 = "APT:A") is the current
 * name; the +0x08 word (0x00D4039C) is the latched name, 0 while nothing has
 * been latched.  The raw 32-bit words of mhxx_app_platform_block stay the
 * PRE-CONSTRUCTOR static seed and are never a second live copy. */
const char *mhxx_app_current_port_name(const mhxx_app_state *state);
const char *mhxx_app_latched_port_name(const mhxx_app_state *state);

/* ------------------------------------------------------------------------- */
/* The two atomic word operations of the backend object.                      */
/* ------------------------------------------------------------------------- */

/* 0x0012C680..0x0012C698 (ARM):
 *   mov r1,#0 ; str r1,[r0] ; ldrex r3,[r0] ; strex ip,r1,[r0] ;
 *   cmp ip,#0 ; bne (retry) ; bx lr
 * One atomic 32-bit store of 0 into the object word addressed by R0, with R0
 * returned unchanged.  The plain store in front and the exclusive-store retry
 * loop are the atomicity mechanism of the original, not semantics to re-enact:
 * the native form is one C11 atomic store.  There is no DMB in the original,
 * there is no wait for an old value, and this is not a mutex or a lock. */
mhxx_app_backend_object *mhxx_app_backend_flag_clear(mhxx_app_backend_object *object);

/* 0x0012C668..0x0012C67C (ARM):
 *   mov r1,#1 ; ldrex r2,[r0] ; strex ip,r1,[r0] ; cmp ip,#0 ; bne (retry) ;
 *   bx lr
 * One atomic 32-bit store of 1 into the same word, R0 unchanged.  Again the
 * retry loop is the atomicity mechanism, not a spin on the value: the native
 * form is one C11 atomic store and it never waits for the old word to be 0. */
mhxx_app_backend_object *mhxx_app_backend_flag_set(mhxx_app_backend_object *object);

/* ------------------------------------------------------------------------- */
/* Boot callback slot: original 0x00D40378 + 0x04 (code word) and + 0x08.     */
/* ------------------------------------------------------------------------- */

/* 0x00100B94..0x00100B9A (Thumb):
 *   ldr r2,=0x00D40378 ; str r1,[r2,#8] ; str r0,[r2,#4] ; bx lr
 * The original stores the CALLBACK FIRST-INTO-THE-ARGUMENT-WORD order: the
 * argument word (+0x08) is written before the code word (+0x04).  The native
 * form takes a real native function (never a cast of an original 32-bit code
 * word) plus that unchanged argument word, and keeps the same store order.
 * 0x00100296 is the recovered call site: 0x00100B94(0x001008B1, 0). */
void mhxx_app_set_boot_callback(mhxx_app_state *state,
                                mhxx_app_boot_callback_fn callback,
                                uint32_t argument);

/* ------------------------------------------------------------------------- */
/* The fourteen hook-slot setters.                                            */
/*                                                                            */
/* The original hook table starts at 0x00D3F9D0.  Slot k (k = 0..15) has its  */
/* code word at 0x00D3F9D0 + 0x0C + 4k and its argument word at             */
/* 0x00D3F9D0 + 0x4C + 4k.  The fourteen setters below are exactly the       */
/* fourteen slots 0x00100290..0x0010030A clears, in the original order; the   */
/* two slots the original start path never touches (0x00D3FA10 / 0x00D3FA14   */
/* and 0x00D3FA50 / 0x00D3FA54, k = 13 and 14) are NOT cleared here.         */
/*                                                                            */
/* Slot / original setter / original code word offset / argument offset:      */
/*   k = 0   0x0010085C   0x0C  0x4C      k = 8   0x00100810   0x2C  0x6C     */
/*   k = 1   0x0010088C   0x10  0x50      k = 9   0x00100844   0x30  0x70     */
/*   k = 2   0x002E3DA0   0x14  0x54      k = 10  0x00100880   0x34  0x74     */
/*   k = 3   0x00100838   0x18  0x58      k = 11  0x00100874   0x38  0x78     */
/*   k = 4   0x00100850   0x1C  0x5C      k = 12  0x0010081C   0x3C  0x7C     */
/*   k = 5   0x00100868   0x20  0x60      k = 15  0x00100828   0x48  0x88     */
/*   k = 6   0x001008A4   0x24  0x64                                         */
/*   k = 7   0x00100898   0x28  0x68                                         */
/*                                                                            */
/* Thirteen of them store the argument word first and the code word second;   */
/* 0x00100828 stores the CODE word first and then the argument word at        */
/* 0x00D3F9D0 + 0x80 + 8, so its two stores keep that order here too.         */
/* Each setter takes the function type of ITS slot, so no slot function is    */
/* ever reinterpreted through a different function type.                     */
/* ------------------------------------------------------------------------- */
void mhxx_app_hook_set_at_0010085c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_object_cycle fn,
                                   uint32_t argument);
void mhxx_app_hook_set_at_0010088c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_answer fn,
                                   uint32_t argument);
void mhxx_app_hook_set_at_002e3da0(mhxx_app_state *state,
                                   mhxx_native_hook_fn_close_words fn,
                                   uint32_t argument);
void mhxx_app_hook_set_at_00100838(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100850(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100868(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_001008a4(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100898(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100810(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100844(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100880(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100874(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_0010081c(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);
void mhxx_app_hook_set_at_00100828(mhxx_app_state *state,
                                   mhxx_native_hook_fn_word fn, uint32_t argument);

/* ------------------------------------------------------------------------- */
/* Byte accessors of the original services view at 0x00D3F9A8.                */
/* ------------------------------------------------------------------------- */

/* Family precondition for the five byte getters below: `state` is non-NULL and
 * live for the whole call, exactly as the original read its always-live
 * 0x00D3F9A8 globals.  A NULL `state` is outside that original defined domain,
 * so the getters keep the plain dereference: no NULL guard, no assert, no fake
 * zero.  The setters below already guard their own state argument. */
/* 0x002E4490: ldrb r0,[0x00D3F9A8 + 2] - zero-extended. */
uint32_t mhxx_app_get_service_field_02a(const mhxx_app_state *state);
/* 0x002E449C: ldrb r0,[0x00D3F9A8 + 3] - zero-extended. */
uint32_t mhxx_app_get_service_field_02b(const mhxx_app_state *state);
/* 0x002E3DAC: ldrb r0,[0x00D3F9A8 + 6] - zero-extended. */
uint32_t mhxx_app_get_service_field_02e(const mhxx_app_state *state);
/* 0x001010F4: ldrsb r0,[0x00D3F9A8 + 7] - sign-extended into the returned word. */
uint32_t mhxx_app_get_service_field_02f(const mhxx_app_state *state);
/* 0x00101038: ldrsb r0,[0x00D3F9A8 + 8] - sign-extended into the returned word. */
uint32_t mhxx_app_get_service_field_030(const mhxx_app_state *state);

/* 0x001011E0: strb 0 into 0x00D3F9A8 + 3 (the caller passes the 0 word). */
void mhxx_app_set_service_field_02b(mhxx_app_state *state, uint32_t value);
/* 0x00101188 (and 0x001010E8 with the value 1): strb into 0x00D3F9A8 + 7. */
void mhxx_app_set_service_field_02f(mhxx_app_state *state, uint32_t value);
/* 0x001010C8: strb into 0x00D3F9A8 + 8 (the caller passes the 0 word). */
void mhxx_app_set_service_field_030(mhxx_app_state *state, uint32_t value);

#endif /* MHXX_RECOMPILED_APPLICATION_HOOKS_H */

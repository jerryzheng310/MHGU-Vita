/* Recovered native C form of the original application start / lifecycle chain.
 *
 * WHAT THIS IS
 *   A static-native slice that recovers the real application entry the original
 *   launcher reaches (0x00127B34 -> blx 0x0010004C) plus the byte accessor, the
 *   lifecycle initializer and the finalization function it calls, together with
 *   the small internal helpers whose bodies are fully inside the captured
 *   ranges.  Everything is ordinary native C: typed native functions calling
 *   each other over typed native data.  There is no instruction table, no opcode
 *   decoder, no switch on instruction words, no PC stepping, no CPU register
 *   array, no per-word guest memory helper, no generic original-VA resolver and
 *   no JIT.  The original image is never executed, mapped or reconstructed; the
 *   static disassembly under
 *   docs/evidence/static-native/startup-chain-v1/ is the only input.
 *
 * PROVENANCE (read-only)
 *   references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin
 *   size 12996608 bytes, sha256
 *   961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *
 * RESTORED ORIGINAL FUNCTIONS (descriptive names, NOT official symbols)
 *   0x0010004C..0x00100086  entry            -> mhxx_application_start()
 *   0x00100090..0x00100096  byte accessor    -> mhxx_application_already_started()
 *   0x0010009C..0x00100158  lifecycle init   -> mhxx_application_init()
 *   0x00100164..0x0010017A  finalization     -> mhxx_application_finalize()
 *   0x00100260..0x001004BC  internal helpers -> mhxx_app_* (see
 *                                                 application_internal.h)
 *   0x002E3AE0..0x002E3B9E  internal helpers -> mhxx_app_* (same header)
 *   0x0012BB74..0x0012BBFC  list registration  -> mhxx_app_register_object()
 *                                                 (startup_registry.h)
 *
 * ADDED BY THE HOOK / MODE-CALLBACK / ATOMIC-FLAG ITEM (application_hooks.[ch])
 *   0x00100800..0x0010080A  preferred port name -> mhxx_app_preferred_port_name()
 *   0x002E4480..0x002E448A  port-name latch     -> mhxx_app_latch_port_name()
 *   0x00100810..0x001008A4  thirteen hook-slot setters, native
 *   0x002E3DA0..0x002E3DA6  the fourteenth hook-slot setter, native
 *   0x00100B94..0x00100B9A  boot callback setter-> mhxx_app_set_boot_callback()
 *   0x0012C680 / 0x0012C668  atomic word = 0/1  -> mhxx_app_backend_flag_clear()
 *                                                  mhxx_app_backend_flag_set()
 *   0x001008B0..0x001009A6  mode selector       -> mhxx_app_mode_selector()
 *   The recovered start path therefore no longer stops at 0x00100B94, and the
 *   fourteen slots 0x00100290..0x0010030A clears are cleared by those setters
 *   themselves instead of by fourteen NULL callback bindings.
 *
 * ORIGINAL CALLER (NOT restored here, outside these three files)
 *   0x00127B34:  bl 0x0012ABD4 ; mov r0,#0 ; bl 0x00127E84 ; mov r0,#0 ;
 *                blx 0x0010004C ; bl 0x0012AB90
 *   The `mov r0,#0` immediately before the BLX is why the recovered entry is
 *   called with startup_word == 0 by the real chain.  The neighbouring launch
 *   functions (0x00127A64, 0x00127AAC, 0x00127AE0, 0x00127B54, 0x0012xxxx) are
 *   NOT part of this item.
 *
 * OFFSET 0x001031B8 IS NOT AN ENGINE ENTRY.  It is a relative constructor-table
 * iterator over 0x00D22340..0x00D23F1C (1783 entries: the literal pool words at
 * 0x001031D4 and 0x001031D8 are PC-relative and resolve to those two bounds),
 * not a gameMain entry, and it is not restored here.  The EMPTY table
 * 0x00D23F1C..0x00D23F1C is the one the ARM 0x00127AAC iterator walks, a
 * different table from this Thumb one.
 *
 * UNRESOLVED DEPENDENCIES
 *   Every callee whose body is not part of the captured ranges is a typed
 *   function-level native binding in mhxx_app_dependencies; a NULL member means
 *   "this platform has no implementation for that original callee yet".  Such a
 *   call STOPS the recovered flow at that original call site and produces an
 *   outcome with has_result == 0 - it never returns a fabricated 0, handle,
 *   allocation or service.  The exact original VAs are listed with each member
 *   and are repeated in the handoff, not hidden behind a resolution helper.
 *   Installing a binding is NOT itself an engine implementation: only real
 *   implementations of those original functions make the flow whole.
 *
 * ORIGINAL DATA BLOCKS (native storage, NOT a guest memory map)
 *   The recovered code touches these original data addresses.  Each one is a
 *   real native structure in mhxx_app_state with the field offsets taken from the
 *   instructions; no original 3DS address is ever turned into a host pointer and
 *   no host pointer is truncated into a 32-bit game word.
 *
 *   0x00D3F980..0x00D3F9FF (128 bytes, captured raw)  globals
 *   0x00D40378..0x00D40393 (28 bytes, captured raw,   boot region: the whole
 *                           all zero)                  capture is 0x00 bytes
 *   0x00D40394..0x00D403BB (40 bytes, captured raw)   platform block: this is
 *                                                    the whole 40-byte raw DATA
 *                                                    capture, whose +0x24 word
 *                                                    is the captured 0xFFFFFF00
 *                                                    seed value.  0x00100330 does
 *                                                    NOT write it: that setter
 *                                                    stores the GLOBAL
 *                                                    service_word_014
 *                                                    (0x00D3F9A8 + 20 =
 *                                                    0x00D3F9BC)
 *   0x00DBC8C0..0x00DBC8CB (12 bytes, genuine BSS)    framework block: inside
 *                                                    the known BSS range
 *                                                    0x00D64BE0..0x00DD7144
 *
 *   Captured means the static-seed facts.json under
 *   docs/evidence/static-native/startup-chain-v1/static-native-state-seeds-v1
 *   (image sha256 961dd77c...e30018) holds the raw static bytes; that is static
 *   file data, NOT post-constructor state.  All four blocks above are raw
 *   DATA/BSS seeds known BEFORE the original constructors ran: the 28-byte boot
 *   capture is all zero, and the 12-byte framework block is genuine BSS inside
 *   the known BSS range, so its zero content is proven rather than a modelling
 *   choice.  None of this is a claim about post-constructor or initialised
 *   state, and it does not replace CRT start-up or engine initialisation.
 *
 * NOT RESTORED AND NOT CLAIMED HERE
 *   No GXM, no audio, no CG, no menu, no file/resource loading, no save data, no
 *   production service binding, no native engine frame loop.  The current Vita
 *   application still links its old interpreter; this file is a native code
 *   slice, not a build product, not a VPK and not a playability claim.
 */
#ifndef MHXX_RECOMPILED_APPLICATION_H
#define MHXX_RECOMPILED_APPLICATION_H

/* stdint.h before stdatomic.h: VitaSDK's <stdatomic.h> needs int_least8_t and
 * does not include <stdint.h> itself (arm-vita-eabi hard error otherwise). */
#include <stddef.h>
#include <stdint.h>
#include <stdatomic.h>

#include "svc_platform.h"
#include "startup_registry.h"

/* ------------------------------------------------------------------------- */
/* Original addresses, recorded as descriptive constants.                     */
/* ------------------------------------------------------------------------- */

/* Recovered global page (0x00D3F980, 128 bytes captured, all zero in the file).
 * The services view the code uses starts at +0x28 (0x00D3F9A8). */
#define MHXX_APP_ORIGINAL_GLOBAL_PAGE_VA 0x00D3F980u
#define MHXX_APP_ORIGINAL_GLOBAL_PAGE_BYTES 128u
#define MHXX_APP_ORIGINAL_SERVICES_OFFSET 0x00000028u

/* Recovered boot region (0x00D40378) - extent modelled up to 0x00D40394. */
#define MHXX_APP_ORIGINAL_BOOT_REGION_VA 0x00D40378u
#define MHXX_APP_ORIGINAL_BOOT_REGION_BYTES 28u

/* Recovered platform block (0x00D40394).  40 bytes were captured, so the word
 * at +0x24 is INSIDE the capture and its original value is known
 * (MHXX_APP_ORIGINAL_RAW_WORD_024).  0x00100330 does NOT write that word: its
 * `str r0,[r1,#20]` has r1 = 0x00D3F9A8, so it stores at 0x00D3F9BC (the
 * services view's +0x14 word).  No recovered function writes +0x24 at all.
 * The native struct keeps its 0x28-byte size, which is exactly those 40
 * captured bytes. */
#define MHXX_APP_ORIGINAL_PLATFORM_VA 0x00D40394u
#define MHXX_APP_ORIGINAL_PLATFORM_CAPTURED_BYTES 40u

/* Recovered framework block (0x00DBC8C0); +0x00, +0x04 and +0x08 are written by
 * 0x00100370 only. */
#define MHXX_APP_ORIGINAL_FRAMEWORK_VA 0x00DBC8C0u

/* The two bytes of the global page that carry lifecycle flags. */
#define MHXX_APP_ORIGINAL_INIT_FLAG_OFFSET 0x00000002u
#define MHXX_APP_ORIGINAL_MAIN_FLAG_OFFSET 0x00000003u

/* 0x00100066 loads 0x00DB6C54 and 0x00100064 forms 1 << 8 == 0x100 before the
 * BLX at 0x0010006A.  0x00DB6C54 is the registration object 0x0012BB74 fills and
 * 0x100 is the word that body stores into object + 0x0C; the captured body never
 * uses it as a length or a count, so it is no longer called a buffer size.  Both
 * the object and the word are modelled in startup_registry.h
 * (MHXX_APP_REGISTRY_OBJECT_VA / MHXX_APP_REGISTRY_FIELD_WORD_00C). */

/* 0x001000AC loads this literal when the init flag byte is already set:
 *   ldr r0,=0xE0A0CFF9 ; pop {r1,r2,r3,r4,r5,r6,r7,pc}
 * It is the original value, reproduced verbatim.  It is NOT translated into a
 * kernel or platform error code, and bit 31 set must not be read as "an OS
 * failure" invented here. */
#define MHXX_APP_ORIGINAL_ALREADY_INITIALIZED_WORD 0xE0A0CFF9u

/* Values 0x0010004C itself forms for the init callee: 0x0010006E/0x00100072
 * (`movs r0,#3` + `lsls r0,r0,#8`) and 0x00100070 (`movs r2,#15`). */
#define MHXX_APP_ORIGINAL_INIT_MODE_WORD 0x00000300u
#define MHXX_APP_ORIGINAL_INIT_TASK_WORD 0x0000000Fu

/* Raw static words of the captured platform block that are not produced by any
 * recovered function: they come from the image's static data.  The 40-byte
 * capture holds exactly three non-zero words - +0x04, +0x18 and +0x24 - and
 * every other captured word of the block is 0x00000000.  0x00D141B5 is an
 * original-address-space word whose target lies in the image's READ-ONLY range
 * [0x00BE6000, 0x00D23F1C), where the captured bytes are exactly the
 * NUL-terminated ASCII string "APT:A".  It is therefore a raw RO STRING
 * pointer word, NOT a code/function pointer, and its odd low bit does not make
 * it a Thumb entry point.  It is kept as the unrelocated original 32-bit word
 * and is never relocated into a host pointer nor cast to a code pointer: that
 * relocation is an explicit unresolved dependency of this slice.  The same
 * warning covers +0x24: it is a captured original DATA word value, never a
 * native pointer. */
#define MHXX_APP_ORIGINAL_RAW_POINTER_WORD_004 0x00D141B5u
#define MHXX_APP_ORIGINAL_RAW_WORD_018 0xFFFF0000u
#define MHXX_APP_ORIGINAL_RAW_WORD_024 0xFFFFFF00u

/* Two's-complement helpers for the original's sign tests.  The original decides
 * "negative" with `asrs rd,r0,#31 ; adds rd,rd,#1 ; beq` (0x0010007A) and
 * `cmp r0,#0 ; blt` (0x00100498): both are exactly "bit 31 of R0 set".  Using a
 * mask keeps the recovered tests free of signed overflow. */
#define MHXX_APP_NEGATIVE_BIT 0x80000000u
/* 0x001003C0 forms 0xFFFFFFFE with `subs r3,r1,#2` (r1 = 0) and 0x001003D6
 * `str r3,[sp,#8]` stores it: it is the SEVENTH input (the [sp,#8] word) of the
 * eight-input 0x0012C74C call, not that call's r3 - 0x001003DE reloads r3 with
 * the address of the zero table terminator. */
#define MHXX_APP_NEGATIVE_TWO 0xFFFFFFFEu

/* Debug-source constants.  At 0x00100132 / 0x002E3B04 / 0x002E3B3A the original
 * executes `mov r1,pc` and forwards R1 to the diagnosis callee.  The native form
 * passes the call-SITE address as explicit debug metadata: it is a source
 * constant, NOT a simulated PC, and the exact `pc + 4` bias of the original is
 * deliberately not reproduced because the diagnosis callee is unresolved. */
#define MHXX_APP_ORIGINAL_SOURCE_SITE_00100132 0x00100132u
#define MHXX_APP_ORIGINAL_SOURCE_SITE_002E3B04 0x002E3B04u
#define MHXX_APP_ORIGINAL_SOURCE_SITE_002E3B3A 0x002E3B3Au

/* Original-address-space code pointers that appear as ARGUMENTS/DATA of the
 * recovered code.  They stay 32-bit original words: the bindings that consume
 * them own the (unresolved) relocation to native code. */
#define MHXX_APP_ORIGINAL_CODE_POINTER_001008B1 0x001008B1u /* 0x0010030C literal */
#define MHXX_APP_ORIGINAL_CODE_POINTER_001009A9 0x001009A9u /* 0x00100400 literal */
#define MHXX_APP_ORIGINAL_CODE_POINTER_0012D61C 0x0012D61Cu /* 0x00100408 literal */
#define MHXX_APP_ORIGINAL_CODE_POINTER_0012D648 0x0012D648u /* 0x0010040C literal */
#define MHXX_APP_ORIGINAL_CODE_POINTER_0012D638 0x0012D638u /* 0x00100410 literal */

/* 0x00100404 loads 0x00D24000 and 0x001003D8/0x001003DA add 1 << 12 to it. */
#define MHXX_APP_ORIGINAL_TABLE_BASE_VA 0x00D24000u
#define MHXX_APP_ORIGINAL_TABLE_BASE_BIAS 0x00001000u

/* 0x001008B0 is the mode selector the 0x001009A6 chain reaches through the boot
 * callback word 0x00100B94 installs; the literal 0x001008B1 the start path
 * passes is that same address with the Thumb bit set, and the native form
 * registers the native symbol instead of casting the original word. */
#define MHXX_APP_ORIGINAL_MODE_SELECTOR_VA 0x001008B0u
/* The original 0x00D3F9D0 hook table: 12 bytes of prologue (only the byte at
 * +0x00 is read, by 0x001010AA) then 16 code words at +0x0C..+0x48 and 16
 * argument words at +0x4C..+0x88.  The captured 144 bytes hold one further word
 * at +0x8C (0xFF000000) that is OUTSIDE this logical table and is not modelled.*/
#define MHXX_APP_ORIGINAL_HOOK_TABLE_VA 0x00D3F9D0u
#define MHXX_APP_ORIGINAL_HOOK_CODE_BASE_OFFSET 0x0000000Cu
#define MHXX_APP_ORIGINAL_HOOK_ARGUMENT_BASE_OFFSET 0x0000004Cu
#define MHXX_APP_HOOK_SLOT_COUNT 16u
/* 0x00D40370 holds the two preferred port-name words; 0x00100800 loads +0x04. */
#define MHXX_APP_ORIGINAL_PORT_NAME_TABLE_VA 0x00D40370u
/* The boot callback pair 0x00100B94 writes into the 0x00D40378 boot region. */
#define MHXX_APP_ORIGINAL_BOOT_CALLBACK_OFFSET 0x00000004u
#define MHXX_APP_ORIGINAL_BOOT_CALLBACK_ARGUMENT_OFFSET 0x00000008u
/* 0x00100942 loads 0x00D25000 and 0x00100944 forms 1 << 12 for the 0x00101374
 * call; 0x0010110C additionally reads the 32-bit word AT 0x00D25000 when the
 * size input is 32 or more, which is a data word outside every captured range. */
#define MHXX_APP_ORIGINAL_MODE_TABLE_WORD_VA 0x00D25000u
#define MHXX_APP_ORIGINAL_MODE_TABLE_SIZE_WORD 0x00001000u
/* 0x00100952 `mov r1,pc` forwards the call-site word to 0x002E3B78. */
#define MHXX_APP_ORIGINAL_SOURCE_SITE_00100952 0x00100952u

/* ------------------------------------------------------------------------- */
/* Recovered data layout.  Field offsets come from the instructions; a field   */
/* whose meaning is not proven keeps an offset-based name.                     */
/* ------------------------------------------------------------------------- */

/* Native storage for original 0x00D3F980..0x00D3F9FF (128 bytes).
 * The raw static capture is all zero, so zeroing this structure reproduces the
 * proven static content.  Fields at +0x28.. are the services view at
 * 0x00D3F9A8.  Nothing here is a guest address: the structure is real native
 * storage and its extents are the captured extent. */
typedef struct mhxx_app_global_page {
    uint8_t reserved_000[2];        /* +0x00, never touched by recovered code  */
    uint8_t init_flag;              /* +0x02  0x001000A6 / 0x001000B2          */
    uint8_t main_started;           /* +0x03  0x00100062                       */
    uint32_t reserved_004;          /* +0x04, never touched by recovered code  */
    uint32_t backend_word;          /* +0x08  0x00100314 / 0x00100322          */
    uint8_t reserved_00c[4];        /* +0x0C, never touched by recovered code  */
    uint8_t framework_object[24];   /* +0x10  address handed to 0x0012C680;     */
                                    /*        the extent that callee writes is  */
                                    /*        NOT captured, so this native      */
                                    /*        model stops at the next observed  */
                                    /*        field (+0x28)                     */
    int8_t already_started;         /* +0x28  0x00100094 (ldrsb, sign-extended) */
    uint8_t service_flag_001;       /* +0x29  0x002E3B58                       */
    uint8_t service_field_02a;      /* +0x2A  0x002E4490 loads it (ldrb)        */
    uint8_t service_field_02b;      /* +0x2B  0x002E449C loads it (ldrb),       */
                                    /*        0x001011E0 clears it             */
    uint8_t service_field_02c;      /* +0x2C  0x001011C8 stores a byte there;   */
                                    /*        the mode body never reads it      */
    uint8_t service_field_005;      /* +0x2D  0x002E3B1A                       */
    uint8_t service_field_006;      /* +0x2E  0x002E3B26 stores, 0x002E3DAC     */
                                    /*        loads it (ldrb)                   */
    uint8_t service_field_02f;      /* +0x2F  0x001010E8 stores, 0x001010F4     */
                                    /*        loads it (ldrsb), 0x00101188      */
                                    /*        clears it                         */
    uint8_t service_field_030;      /* +0x30  0x0010102C stores 1, 0x00101038    */
                                    /*        loads it (ldrsb), 0x001010C8      */
                                    /*        clears it                         */
    uint8_t reserved_031[11];       /* +0x31..+0x3B, never touched             */
    uint32_t service_word_014;      /* +0x3C  0x00100332 stores it,             */
                                    /*        0x002E3B6E reads it              */
    uint32_t service_word_018;      /* +0x40  0x002E3B62 / 0x0010027A, bit      */
                                    /*        tests at 0x00100264 / 0x002E3B92  */
    uint8_t reserved_044[60];       /* +0x44..+0x7F, never touched             */
} mhxx_app_global_page;

/* Native storage for original 0x00D40378..0x00D40393 (28 bytes).
 * The 28 raw static bytes are captured and every one of them is 0x00, so the
 * zero seed in mhxx_application_state_clear reproduces that block exactly. */
typedef struct mhxx_app_boot_region {
    uint8_t flag_000;               /* +0x00  0x001003B8 stores 0              */
    uint8_t reserved_001[11];       /* +0x01..+0x0B                            */
    uint32_t object_00c[2];         /* +0x0C  address 0x00D40384 -> 0x0012C74C */
    uint32_t object_014[2];         /* +0x14  address 0x00D4038C -> 0x002E3E3C */
} mhxx_app_boot_region;

/* Native storage for original 0x00D40394..0x00D403BB: the full 40-byte capture,
 * whose +0x24 word is a captured static DATA word (0xFFFFFF00) that no
 * recovered function writes. */
typedef struct mhxx_app_platform_block {
    uint8_t flag_000;               /* +0x00  0x002E3AE4 (ldrb)                */
    uint8_t reserved_001[3];        /* +0x01..+0x03                            */
    uint32_t raw_pointer_word_004;  /* +0x04  proven 0x00D141B5, an original   */
                                    /*        RO string word, never written    */
    uint32_t word_008;              /* +0x08  0x002E3AF6 stores 0              */
    uint32_t word_00c;              /* +0x0C  0x0010033C stores a word         */
    uint32_t object_word_010;       /* +0x10  address 0x00D403A4: passed by     */
                                    /*        address to 0x002E49A8 and         */
                                    /*        0x00100B54, and its VALUE is      */
                                    /*        passed to 0x002E3F38 at those     */
                                    /*        sites.  No recovered function     */
                                    /*        writes it.  This word is          */
                                    /*        INDEPENDENT of the 0x001017E0     */
                                    /*        literal 0x00D3FA8C; both seed to   */
                                    /*        zero but no equality is inferred. */
    uint32_t word_014;              /* +0x14  proven 0, never read here        */
    uint32_t word_018;              /* +0x18  proven 0xFFFF0000, never read    */
    uint32_t word_01c;              /* +0x1C  proven 0, never read here        */
    uint32_t word_020;              /* +0x20  proven 0                         */
    uint32_t word_024;              /* +0x24  proven 0xFFFFFF00, a CAPTURED     */
                                    /*        static DATA word; no recovered    */
                                    /*        function writes it               */
} mhxx_app_platform_block;

/* Native storage for original 0x00DBC8C0..0x00DBC8CB.
 * The 12 raw static bytes are captured: this block is genuine BSS inside the
 * known BSS range 0x00D64BE0..0x00DD7144 and is proven zero before the
 * constructors ran.  The extent beyond +0x08 is unproven and no recovered
 * function touches it. */
typedef struct mhxx_app_framework_block {
    uint32_t word_000;              /* +0x00  0x001003A0 stores a1              */
    uint32_t word_004;              /* +0x04  0x0010038E stores a0              */
    uint32_t word_008;              /* +0x08  0x001003A2 init only              */
} mhxx_app_framework_block;

_Static_assert(sizeof(mhxx_app_global_page) == MHXX_APP_ORIGINAL_GLOBAL_PAGE_BYTES,
               "global page must stay the 128 captured bytes");
_Static_assert(offsetof(mhxx_app_global_page, init_flag) == MHXX_APP_ORIGINAL_INIT_FLAG_OFFSET,
               "init flag must stay at 0x00D3F982");
_Static_assert(offsetof(mhxx_app_global_page, main_started) == MHXX_APP_ORIGINAL_MAIN_FLAG_OFFSET,
               "main flag must stay at 0x00D3F983");
_Static_assert(offsetof(mhxx_app_global_page, backend_word) == 0x08u,
               "backend word must stay at 0x00D3F988");
_Static_assert(offsetof(mhxx_app_global_page, framework_object) == 0x10u,
               "0x0012C680 must receive 0x00D3F990");
_Static_assert(offsetof(mhxx_app_global_page, already_started) == MHXX_APP_ORIGINAL_SERVICES_OFFSET,
               "services view must start at 0x00D3F9A8");
_Static_assert(offsetof(mhxx_app_global_page, service_flag_001) == 0x29u,
               "0x002E3B56 must store at 0x00D3F9A9");
_Static_assert(offsetof(mhxx_app_global_page, service_field_005) == 0x2Du,
               "0x002E3B1A must store at 0x00D3F9AD");
_Static_assert(offsetof(mhxx_app_global_page, service_field_006) == 0x2Eu,
               "0x002E3B26 must store at 0x00D3F9AE");
_Static_assert(offsetof(mhxx_app_global_page, service_field_02a) == 0x2Au,
               "0x002E4490 must load 0x00D3F9AA");
_Static_assert(offsetof(mhxx_app_global_page, service_field_02b) == 0x2Bu,
               "0x002E449C must load 0x00D3F9AB");
_Static_assert(offsetof(mhxx_app_global_page, service_field_02c) == 0x2Cu,
               "0x001011C8 must store at 0x00D3F9AC");
_Static_assert(offsetof(mhxx_app_global_page, service_field_02f) == 0x2Fu,
               "0x001010F4 must load 0x00D3F9AF");
_Static_assert(offsetof(mhxx_app_global_page, service_field_030) == 0x30u,
               "0x00101038 must load 0x00D3F9B0");
_Static_assert(offsetof(mhxx_app_global_page, service_word_014) == 0x3Cu,
               "0x002E3B6E must load 0x00D3F9BC");
_Static_assert(offsetof(mhxx_app_global_page, service_word_018) == 0x40u,
               "0x002E3B62 must load 0x00D3F9C0");
_Static_assert(sizeof(mhxx_app_boot_region) == MHXX_APP_ORIGINAL_BOOT_REGION_BYTES,
               "boot region must span 0x00D40378..0x00D40393");
_Static_assert(offsetof(mhxx_app_boot_region, object_00c) == 0x0Cu,
               "0x0012C74C must receive 0x00D40384");
_Static_assert(offsetof(mhxx_app_boot_region, object_014) == 0x14u,
               "0x002E3E3C must receive 0x00D4038C");
_Static_assert(sizeof(mhxx_app_platform_block) == 0x28u,
               "platform block must stay the 40 captured bytes");
_Static_assert(offsetof(mhxx_app_platform_block, raw_pointer_word_004) == 0x04u,
               "the proven raw pointer word must stay at 0x00D40398");
_Static_assert(offsetof(mhxx_app_platform_block, word_008) == 0x08u,
               "0x002E3AF6 must clear 0x00D4039C");
_Static_assert(offsetof(mhxx_app_platform_block, word_00c) == 0x0Cu,
               "0x0010033E must store at 0x00D403A0");
_Static_assert(offsetof(mhxx_app_platform_block, object_word_010) == 0x10u,
               "the object addressed as 0x00D403A4 must stay at +0x10");
_Static_assert(offsetof(mhxx_app_platform_block, word_018) == 0x18u,
               "the proven 0xFFFF0000 word must stay at 0x00D403AC");
_Static_assert(offsetof(mhxx_app_platform_block, word_024) == 0x24u,
               "the captured static 0xFFFFFF00 word must stay at 0x00D403B8");
_Static_assert(sizeof(mhxx_app_framework_block) == 12u,
               "framework block model must stay the three observed words");

/* Native ownership of the object 0x0012C680 / 0x0012C668 address.  The original
 * word 0x00D3F988 holds the 32-bit address of that object (0x00D3F990, i.e. the
 * 0x00D3F980 page + 0x10) and both functions write ONE word of it; the extent
 * beyond that word is not captured and is not claimed.  A host pointer is wider
 * than 32 bits, so the object lives here as real native storage and the original
 * 32-bit pointer word is NOT used to carry it: the canonical live reference is
 * mhxx_app_state.backend_object and the raw 32-bit words stay the captured
 * pre-constructor seed.  The word is a genuine _Atomic uint32_t: the original
 * uses an exclusive store, which is one atomic 32-bit store, so the native form
 * is a C11 atomic and never a cast of ordinary storage. */
typedef struct mhxx_app_backend_object {
    _Atomic uint32_t open_flag;     /* original object word 0 (0x00D3F990)     */
    uint8_t reserved_004[20];       /* extent never observed                  */
} mhxx_app_backend_object;

_Static_assert(sizeof(_Atomic uint32_t) == 4u,
               "the original object word is exactly four bytes");
_Static_assert(_Alignof(_Atomic uint32_t) == 4u,
               "the original object word is four-byte aligned");
_Static_assert(offsetof(mhxx_app_backend_object, open_flag) == 0u,
               "the atomic word must stay at the start of the object");
_Static_assert(sizeof(mhxx_app_backend_object) == 24u,
               "the object keeps the 24 captured bytes of 0x00D3F990..0x00D3F9A7");

/* ------------------------------------------------------------------------- */
/* Native hook slots.  The original slot holds one 32-bit code word plus one  */
/* 32-bit argument word; the native slot holds a real native function pointer */
/* plus the SAME argument word.  The captured dispatch sites do NOT pass the  */
/* same input list to every slot, so each slot stores the function in the     */
/* union member that describes its own observed input list and is always      */
/* written and read through that same member - no function pointer is ever    */
/* reinterpreted through another function type.                              */
/* ------------------------------------------------------------------------- */

/* Slots 3..10 and 12 (and the slots with no captured dispatch site, 11, 13,
 * 14, 15): the sites load the argument word into R0, load the code word, test
 * it and tail-call -> exactly one input word. */
/* The leading `userdata` parameter of every hook type below is a NATIVE one: the
 * original slot holds a 32-bit code word only, and the captured dispatch sites
 * load that word and call it, so the native site supplies the owner pointer the
 * typed bindings already use (mhxx_app_dependencies.userdata) as that first
 * argument.  Everything after it is exactly the observed original input list of
 * that slot, in the original order. */
typedef uint32_t (*mhxx_native_hook_fn_word)(void *userdata, uint32_t argument);
/* Slot 0 at 0x00101064: r0 = argument word, r1 = the 0x002E5144 result,
 * r2 = the 0x002E4490 byte. */
typedef uint32_t (*mhxx_native_hook_fn_object_cycle)(void *userdata, uint32_t argument,
                                                     uint32_t object_word,
                                                     uint32_t cycle_word);
/* Slot 1 at 0x0010111E: r0 = argument word, r1 = the 0x00D25000 word or 0,
 * r2 = the address of the recovered call frame's own word. */
typedef uint32_t (*mhxx_native_hook_fn_answer)(void *userdata, uint32_t argument,
                                               uint32_t table_word, uint32_t *answer);
/* Slot 2 at 0x001011BC: r0 = argument word, r1 = the caller's first word,
 * r2 = the caller's second word, r3 = the caller's third word, [sp] = the
 * caller's fourth word. */
typedef uint32_t (*mhxx_native_hook_fn_close_words)(void *userdata, uint32_t argument,
                                                    uint32_t word_004, uint32_t word_008,
                                                    uint32_t word_00c, uint32_t word_010);

typedef union mhxx_native_hook_fn {
    mhxx_native_hook_fn_word word;
    mhxx_native_hook_fn_object_cycle object_cycle;
    mhxx_native_hook_fn_answer answer;
    mhxx_native_hook_fn_close_words close_words;
} mhxx_native_hook_fn;

/* Original 0x00D3F9D0 .. 0x00D3FA53 as native storage.  fn[k] is the code word
 * of original 0x00D3F9D0 + 0x0C + 4k and argument[k] the argument word at
 * 0x00D3F9D0 + 0x4C + 4k, so the slot MAPPING is preserved even though a native
 * function pointer is wider than the original 32-bit code word.  flag_000 is
 * the byte 0x001010AA loads; it is proven 0 before the constructors ran and no
 * recovered function writes it. */
typedef struct mhxx_app_hook_table {
    uint8_t flag_000;
    uint8_t reserved_001[11];
    mhxx_native_hook_fn fn[MHXX_APP_HOOK_SLOT_COUNT];
    uint32_t argument[MHXX_APP_HOOK_SLOT_COUNT];
} mhxx_app_hook_table;

/* Forward declarations so the boot callback type below can name the struct types
 * this header defines further down.  `struct mhxx_app_state` has to be declared
 * HERE, at file scope: a tag first written inside the callback prototype below
 * would belong to that prototype's scope (C11 6.2.1p7) and would therefore be a
 * different, incomplete type from the mhxx_app_state defined under it, and the
 * recovered native mode callback could not be stored in a
 * mhxx_app_boot_callback_fn slot without an incompatible-pointer diagnostic. */
struct mhxx_app_state;
struct mhxx_app_dependencies;
struct mhxx_app_outcome;

/* Original boot callback pair: word +0x04 is the code word 0x00100B94 stores and
 * word +0x08 its argument word.  The INVOKER of that pair is not part of any
 * captured range of this item, so no original invocation register list is
 * asserted here: the native slot holds a native function and the unchanged
 * argument word, and the native entry receives the owner pointers this slice
 * needs (the same first-parameter convention mhxx_app_dependencies.userdata
 * already uses) followed by that argument word. */
typedef struct mhxx_app_outcome (*mhxx_app_boot_callback_fn)(
    struct mhxx_app_state *state,
    const struct mhxx_app_dependencies *deps,
    uint32_t argument);

/* One application's recovered native state.  Separate instances share nothing:
 * the implementation has no static mutable state, so two states cannot leak into
 * each other. */
typedef struct mhxx_app_state {
    mhxx_app_global_page globals;      /* original 0x00D3F980 */
    mhxx_app_boot_region boot;         /* original 0x00D40378 */
    mhxx_app_platform_block platform;  /* original 0x00D40394 */
    mhxx_app_framework_block framework;/* original 0x00DBC8C0 */

    /* Native ownership of the two registration blocks the recovered 0x0012BB74
     * touches.  The registry holds a REAL kernel mutex handle (original
     * 0x00DBB01C), so this state is not a plain byte block any more: it must not
     * be copied, memcpy'd or zeroed while that handle is live.  The registration
     * object is the original 0x00DB6C54 BSS block; only the fields the recovered
     * body reads/writes are modelled, the rest of the block's extent is unproven
     * and is not claimed. */
    mhxx_app_registry registry;              /* original 0x00DBB000 +0x18 / +0x1C */
    mhxx_app_registry_object registry_object;/* original 0x00DB6C54 (known BSS) */

    /* Canonical native reference to what the original word 0x00D3F988 (page
     * +0x08) holds: the ADDRESS of the object 0x0012C680 / 0x0012C668 write at
     * 0x00D3F990.  The native reference is a real pointer, so it is never
     * truncated into a 32-bit game word and never read back out of the raw seed
     * view; NULL means exactly what the original 0 word means. */
    mhxx_app_backend_object backend_object_storage; /* the object itself */
    mhxx_app_backend_object *backend_object;        /* original 0x00D3F988 */

    /* Canonical native port-name references.  port_name_current is the original
     * +0x04 word (0x00D40398, static seed 0x00D141B5 = "APT:A") and
     * port_name_latched the original +0x08 word (0x00D4039C), which
     * 0x002E4480 fills and 0x002E3AF6 clears.  These fields own the values; the
     * 32-bit words inside mhxx_app_platform_block stay the captured
     * pre-constructor seed and are not a second live copy. */
    const char *port_name_current;   /* original 0x00D40398 */
    const char *port_name_latched;   /* original 0x00D4039C */

    /* Native hook slots, original 0x00D3F9D0 .. 0x00D3FA53. */
    mhxx_app_hook_table hooks;

    /* Successor of the original boot callback pair 0x00D40378 + 0x04 / + 0x08. */
    mhxx_app_boot_callback_fn boot_callback;
    uint32_t boot_callback_argument;
} mhxx_app_state;

/* ------------------------------------------------------------------------- */
/* Typed bindings for the original callees whose bodies are not captured.      */
/* Every binding receives the owner pointer first and then exactly the inputs  */
/* the recovered call site provides, in order.                                */
/* ------------------------------------------------------------------------- */

/* 0x0012BB74 is deliberately NOT a binding: its original body is recovered as
 * mhxx_app_register_object() in startup_registry.h, so mhxx_app_dependencies has
 * no `at_0012BB74` member and the start path cannot stop there on a NULL slot. */
/* Callees that receive one live word (0x0012BD3C, 0x002E3EA0, 0x00101E00). */
typedef void (*mhxx_app_fn_live_word)(void *userdata, uint32_t live_word);
/* 0x002E49A8 / 0x00100B54: a real pointer to recovered native storage (the
 * word the original addresses as 0x00D403A4). */
typedef uint32_t (*mhxx_app_fn_addr_result)(void *userdata, void *native_addr);
/* 0x0012C74C: 4 register arguments plus the 4 the original passed on the stack
 * (the ARM ABI detail is not semantics: all eight are plain native parameters).
 * Parameter by parameter: `boot_object` is the original r0 = 0x00D40384 = boot
 * region + 0x0C; `registrations` is r1, the table base; `terminator` is r3, the
 * address of that table's zero fifth word; `negative_two` is the [sp,#8] word
 * (the 0x001003C0 `subs r3,r1,#2` value spilled at 0x001003D6), NOT r3.  The
 * table is five contiguous native words - four entries plus that zero word - and
 * stays contiguous for the duration of the call.
 * The eighth is the original's fourth stack word [sp,#12], which 0x001003CE
 * stores as 0 (`str r1,[sp,#12]` with r1 = 0). */
typedef uint32_t (*mhxx_app_fn_task_registration)(void *userdata,
                                                  void *boot_object,
                                                  const uint32_t *registrations,
                                                  uint32_t registration_va,
                                                  const uint32_t *terminator,
                                                  uint32_t table_word,
                                                  uint32_t first_arg,
                                                  uint32_t negative_two,
                                                  uint32_t originalstackword_0c);
/* 0x002E3DDC / 0x002E3E3C: store a word into recovered native storage. */
typedef void (*mhxx_app_fn_store_word)(void *userdata, void *native_addr, uint32_t value);
/* 0x002E3E28: initialize one recovered native address. */
typedef void (*mhxx_app_fn_init_addr)(void *userdata, void *native_addr);
/* 0x002E3F10: returns the frame base the original immediately biases by 0x80.
 * The argument is address-class at 0x00100468 (the address of a stack word) and
 * is 0 at the two other sites, so the native parameter is uintptr_t: a real host
 * address is never truncated.  The returned pointer must be word-aligned. */
typedef void *(*mhxx_app_fn_frame_base)(void *userdata, uintptr_t context);
/* 0x002E3F18: fills the object slot at (frame base + 0x80).  For the
 * 0x001017E0 query kind the exact arg pattern is (1, 2, 2, 0), and the
 * provider MUST point *object_slot at a real native
 * sizeof(mhxx_app_query_request) object - never a 20-byte source image and
 * never a raw uint32 scratch word.  The legacy frame sites keep their existing
 * arg patterns and object types; this note does not change their API. */
typedef void (*mhxx_app_fn_frame_setup)(void *userdata, void **object_slot,
                                        uint32_t arg1, uint32_t arg2,
                                        uint32_t arg3, uint32_t arg4);
/* 0x001017E0 request object at the frame slot.  The 0x002E3F18 provider points
 * the slot at this typed native storage; the body then stores +0x08 (command),
 * +0x10 (a REAL native pointer to the caller's borrowed 1/4/28-byte buffer),
 * +0x04 (length) and +0x0C (length * 16 + 12).  +0x10 is never a uint32 guest
 * address and never a uintptr serialization: it is the caller's native pointer,
 * valid only for the duration of the query call.  The 24-byte copy limit of
 * 0x001001D4 belongs to a different body and is not this request record.
 *
 * The provider MUST allocate this whole native struct; the 20-byte 32-bit ARM
 * source extent does NOT include the native-only tail below, and a raw uint32
 * scratch word is not acceptable storage.  The caller initializes the tail to
 * invalid before 0x002E3F38; the installed provider marks reply_word_valid and
 * payload_bytes_written only after the real operation.  A non-negative source
 * R0 requires reply_word_valid and payload_bytes_written >= the requested
 * length, otherwise the recovered flow stops as native INCOMPLETE with
 * has_result == 0 at 0x002E3F38.  A negative source R0 is still a real result
 * with has_result == 1 and may have zero output bytes. */
typedef struct mhxx_app_query_request {
    uint32_t word_000;              /* +0x00, provider-owned reply word       */
    uint32_t length;                /* +0x04  caller's buffer span (1/4/28)   */
    uint32_t command;               /* +0x08  query command word              */
    uint32_t size;                  /* +0x0C  length * 16 + 12                */
    void *payload;                  /* +0x10  borrowed native buffer          */
    /* Native-only output metadata: not original guest offsets, never
     * serialized. */
    uint8_t reply_word_valid;       /* provider authored word_000 after op    */
    uint8_t reserved_reply[3];      /* deterministic padding, never used      */
    uint32_t payload_bytes_written; /* actual bytes written into payload      */
} mhxx_app_query_request;

_Static_assert(offsetof(mhxx_app_query_request, length) == 0x04u,
               "query request length must stay at +0x04");
_Static_assert(offsetof(mhxx_app_query_request, command) == 0x08u,
               "query request command must stay at +0x08");
_Static_assert(offsetof(mhxx_app_query_request, size) == 0x0Cu,
               "query request size must stay at +0x0C");
_Static_assert(offsetof(mhxx_app_query_request, payload) == 0x10u,
               "query request payload must stay a native pointer at +0x10");
_Static_assert(sizeof(((mhxx_app_query_request *)0)->payload) == sizeof(void *),
               "query request payload must be a real native pointer");
_Static_assert(offsetof(mhxx_app_query_request, reply_word_valid) >= 20u,
               "native-only reply metadata must follow the 20-byte source extent");
_Static_assert(offsetof(mhxx_app_query_request, payload_bytes_written) >= 24u,
               "payload byte count must stay in the native-only tail");
/* 0x002E3F38: result word for one object word.  For the 0x001017E0 query kind
 * the installed provider performs the real operation and updates the typed
 * request's native-only reply/payload metadata through its own stored request
 * object; it returns the actual source R0 word, including a negative word.
 * This legacy signature is unchanged, and non-query frame sites keep their
 * existing object types and metadata-free use. */
typedef uint32_t (*mhxx_app_fn_object_result)(void *userdata, uint32_t object_word);
/* 0x002E3F40: one object field by index, read through the slot. */
typedef uint32_t (*mhxx_app_fn_object_field)(void *userdata, void *const *object_slot,
                                             uint32_t index);
/* 0x00101840: diagnosis report.  The original site 0x002E3B78..0x002E3B82 leaves
 * the result word in R0, the call-site word in R1 and forms `lsrs r2,r0,#31` -
 * the result's 0/1 sign bit - in R2 before the BL, so all three are real
 * original inputs of this callee. */
typedef void (*mhxx_app_fn_report)(void *userdata, uint32_t result_word,
                                   uint32_t original_source_va, uint32_t sign_bit);
/* ------------------------------------------------------------------------- */
/* Callees of the recovered 0x001008B0 mode body.  Every one of them has its   */
/* own body OUTSIDE the captured ranges, so each is a typed native interface   */
/* with exactly the inputs its call site leaves in the registers - no invented */
/* outputs and no fabricated success.  A NULL member (or a NULL `mode` table)  */
/* STOPS the recovered flow at that original address with has_result == 0.     */
/* The backward slice of every argument below includes the writes between the  */
/* producing instruction and the call, so no intermediate definition is used   */
/* as if it were the final argument.                                          */
/* ------------------------------------------------------------------------- */
typedef struct mhxx_app_mode_deps {
    void *userdata;

    /* 0x0012E454: one live word (R0 at 0x00100FA6). */
    uint32_t (*at_0012E454)(void *userdata, uint32_t word_000);
    /* 0x002E50F4: R0 as the site leaves it.  At 0x00100FB2, 0x0010114C and
     * 0x00101172 that word is a hook CODE word, which is a native function
     * pointer here, so the parameter is pointer-sized (uintptr_t) and is never
     * truncated; at 0x00101094 it is the caller's live data word. */
    uint32_t (*at_002E50F4)(void *userdata, uintptr_t word_000);
    /* 0x002E510C: one word (4 at 0x00101140, 5 at 0x00100FC2). */
    uint32_t (*at_002E510C)(void *userdata, uint32_t word_000);
    /* 0x002E5118: one word (1 at 0x00101014, 0 at 0x00100FF0). */
    uint32_t (*at_002E5118)(void *userdata, uint32_t word_000);
    /* 0x002E5144: one word (the site's live R0). */
    uint32_t (*at_002E5144)(void *userdata, uint32_t word_000);
    /* 0x002E5150: one word (the site's live R0). */
    uint32_t (*at_002E5150)(void *userdata, uint32_t word_000);
    /* 0x002E515C: one word (the 0x002E4490 byte kept in R5). */
    uint32_t (*at_002E515C)(void *userdata, uint32_t word_000);
    /* 0x002E5168: one word (the accumulated slot result). */
    uint32_t (*at_002E5168)(void *userdata, uint32_t word_000);
    /* 0x002E5190: three words (1, then the site's first word, then 0). */
    uint32_t (*at_002E5190)(void *userdata, uint32_t word_000, uint32_t word_004,
                            uint32_t word_008);
    /* 0x001018F8 / 0x001019AC / 0x001019A0: one word (the site's live R0). */
    uint32_t (*at_001018F8)(void *userdata, uint32_t word_000);
    uint32_t (*at_001019AC)(void *userdata, uint32_t word_000);
    uint32_t (*at_001019A0)(void *userdata, uint32_t word_000);
    /* 0x00101964: two words (the site's live R0 and the frame word). */
    uint32_t (*at_00101964)(void *userdata, uint32_t word_000, uint32_t word_004);
    /* 0x00101374: six inputs, two of them out-parameters; the body is NOT in
     * the captured range (the range stops at 0x001013A0 in its prologue), so it
     * stays an interface.  The four pointers are the original's own frame
     * words; the native form owns four zero-initialised locals because the
     * original passes uninitialised frame words there. */
    uint32_t (*at_00101374)(void *userdata, uint32_t *out_000, uint32_t *out_004,
                            uint32_t table_va, uint32_t table_size,
                            uint32_t *out_008, uint32_t *out_00c);
    /* 0x00D25000: the original data word 0x0010110C loads when the size input is
     * 32 or more.  No captured range holds it, so the native form requires this
     * explicit binding instead of reading a fabricated 0. */
    const uint32_t *table_word_00d25000;

    /* 0x002E3D98 is ARM `svc 0x23`, i.e. a handle close.  This platform has no
     * owned-capability mapping for it, so it deliberately has NO member here:
     * the mode body stops at 0x002E3D98 instead of faking a close result. */
} mhxx_app_mode_deps;

/* The unresolved callee set, ordered by original address.  NULL means "no native
 * implementation installed"; the recovered flow then stops at that original call
 * site with has_result == 0.  Filling these in does not by itself implement the
 * engine - they are the module boundary of this slice. */
typedef struct mhxx_app_dependencies {
    void *userdata;                                       /* opaque owner pointer */

    /* 0x00100800, 0x00100810..0x001008A4, 0x00100B94 and 0x002E3DA0 are NOT
     * members: they are recovered native functions now (mhxx_app_preferred_
     * port_name, the fourteen hook-slot setters and mhxx_app_set_boot_callback),
     * so the start path cannot stop on them any more.  0x0012C668 and
     * 0x0012C680 are recovered native atomic stores for the same reason. */
    mhxx_app_fn_addr_result at_00100B54;                  /* 0x00100B54 */
    mhxx_app_fn_report at_00101840;                       /* 0x00101840 */
    mhxx_app_fn_live_word at_00101E00;                    /* 0x00101E00 */
    mhxx_app_fn_live_word at_0012BD3C;                    /* 0x0012BD3C */
    mhxx_app_fn_task_registration at_0012C74C;            /* 0x0012C74C */
    mhxx_app_fn_store_word at_002E3DDC;                   /* 0x002E3DDC */
    mhxx_app_fn_init_addr at_002E3E28;                    /* 0x002E3E28 */
    mhxx_app_fn_store_word at_002E3E3C;                   /* 0x002E3E3C */
    mhxx_app_fn_live_word at_002E3EA0;                    /* 0x002E3EA0 */
    mhxx_app_fn_frame_base at_002E3F10;                   /* 0x002E3F10 */
    mhxx_app_fn_frame_setup at_002E3F18;                  /* 0x002E3F18 */
    mhxx_app_fn_object_result at_002E3F38;                /* 0x002E3F38 */
    mhxx_app_fn_object_field at_002E3F40;                 /* 0x002E3F40 */
    mhxx_app_fn_addr_result at_002E49A8;                  /* 0x002E49A8 */
    /* Callees of the recovered 0x001008B0 mode body (see mhxx_app_mode_deps).  A
     * NULL table or a NULL member stops the mode body at that original address. */
    const mhxx_app_mode_deps *mode;                       /* 0x001008B0 callees */
} mhxx_app_dependencies;

/* ------------------------------------------------------------------------- */
/* Outcome of one recovered public function.                                  */
/* ------------------------------------------------------------------------- */

/* `status` uses this platform's own domain (see svc_platform.h): the numeric
 * values are not 3DS Result codes and a negative-looking word is never a kernel
 * error.  `result` is the original R0 word and EXISTS ONLY when has_result == 1;
 * when has_result == 0 it is kept 0 and documented N/A, so a missing
 * implementation can never be read as "the original returned 0". */
typedef struct mhxx_app_outcome {
    mhxx_native_status status;
    uint8_t has_result;
    uint8_t reserved0;
    uint8_t reserved1;
    uint8_t reserved2;
    uint32_t result;
    /* 0 when nothing stopped the flow; otherwise the original callee VA where
     * native execution stopped because no implementation is installed.  This is
     * a DEBUG SOURCE constant, not a simulated PC. */
    uint32_t blocked_original_va;
    /* Raw native SceKernel return code of the platform call that ended the flow
     * (0 when no native call failed).  A NATIVE diagnostic only: it is not a 3DS
     * Result, it is never written into recovered original data and it is never
     * turned into a fake success. */
    int native_error;
} mhxx_app_outcome;

/* ------------------------------------------------------------------------- */
/* Public recovered API                                                      */
/* ------------------------------------------------------------------------- */

/* Re-establish the proven raw DATA/BSS SEED content of one state instance.
 * These are the bytes that exist BEFORE the original constructors run: the seed
 * is what the original constructors start from, it is not CRT start-up, not
 * engine initialisation, and not a claim about post-constructor or already
 * initialised game state.
 *   0x00D3F980 page: the captured raw bytes are all zero -> zeroed here.
 *   0x00D40378 boot region: all 28 bytes are captured and all zero -> zeroed
 *     here, which reproduces that block exactly.
 *   0x00D40394 block: all 40 bytes are captured and exactly three words are
 *     non-zero (+0x04 = 0x00D141B5, +0x18 = 0xFFFF0000, +0x24 = 0xFFFFFF00) ->
 *     those three words are seeded; every other captured word is zero.
 *   0x00DBC8C0 framework block: 12 bytes of genuine BSS inside the known BSS
 *     range 0x00D64BE0..0x00DD7144, proven zero before the constructors ran.
 * Dependencies outside these captured regions are still not restored.
 * The seeded +0x04 word is an original-space code pointer that is deliberately
 * NOT relocated: resolving it is an unresolved dependency, not zero data.
 *
 * The registry fields are cleared as well: the native mutex handle becomes NULL
 * (not created) and the 0x00DB6C54 registration object returns to its genuine
 * BSS-zero state.  PRECONDITION: the state must be quiescent - no live registry
 * mutex may be dropped (call mhxx_app_registry_fini first) and no other thread
 * may be registering; this function does not delete kernel objects. */
void mhxx_application_state_clear(mhxx_app_state *state);

/* Recovered 0x00100090..0x00100096 (reached from 0x00100050):
 *   ldr r1,=0x00D3F9A8 ; movs r0,#0 ; ldrsb r0,[r1,r0] ; bx lr
 * Returns the sign-extended byte at 0x00D3F9A8.  `state` must be non-NULL. */
int32_t mhxx_application_already_started(const mhxx_app_state *state);

/* Recovered 0x0010004C..0x00100086 - the real application entry the original
 * launcher reaches with startup_word == 0.
 *
 *   if (already_started() != 0) return 0;            (0x00100050..0x0010005A)
 *   D3F980[3] = 1;                                   (0x00100062)
 *   aligned = (startup_word >> 3) << 3;              (0x00100060 / 0x00100068)
 *   registry_init(); register(0x00DB6C54, 0x100);     (0x0010006A, BLX)
 *     - the native kernel-mutex create must succeed and the recovered
 *       0x0012BB74 body must run; neither is a callback slot
 *   r = init(0x300, aligned, 15);                     (0x0010006E..0x00100078)
 *   if (bit 31 of r set) return r;                    (0x0010007A..0x0010005A)
 *   finalize(0); return 0;                            (0x00100080..0x00100058)
 *
 * The 0 on return is the original's own value on those two paths; on a blocked
 * dependency the outcome carries has_result == 0 instead.
 *
 * 0x0012BB74 is now the recovered native body (startup_registry.h): it locks a
 * real kernel mutex, stores the 0x100 word at object + 0x0C and inserts the
 * object into the native ring.  A native set-up or registration failure stops the
 * flow with has_result == 0 and, for a kernel failure, the raw code in
 * `native_error`; it is never reported as a 0 result. */
mhxx_app_outcome mhxx_application_start(mhxx_app_state *state,
                                        const mhxx_app_dependencies *deps,
                                        uint32_t startup_word);

/* Recovered 0x0010009C..0x00100158 (lifecycle initializer).
 *
 *   if (D3F980[2] != 0) return 0xE0A0CFF9;           (0x001000A6..0x001000AE)
 *   D3F980[2] = 1;                                   (0x001000B2)
 *   ensure_backend(); runtime_cycle();               (0x001000B4/0x001000B8)
 *   a = create_object_b(&l0, aligned, &l2, &l1);     (0x001000BE..0x001000CC)
 *   if (bit 31 of a) { release(); return a; }         (0x001000CE..0x00100110)
 *   D403A0 = l0;                                     (0x001000D4)
 *   D3F9AD = l1 & 1; D3F9AE = (l1 >> 1) & 1;         (0x001000E2 / 0x001000EC)
 *   release(); D403B8 = mode_word; D3F9C0 = l2;      (0x001000F0..0x001000FC)
 *   if (((l2 & 7) == 6)) return 0;                    (0x00100100..0x00100106)
 *   restart(0); D3F9A9 = 1; l0 = l1 = 0;              (0x00100112..0x0010011C)
 *   b = create_object_a(D3F9BC, D3F9C0, &l1, &l0);   (0x0010011E..0x0010012E)
 *   report(b); run_startup_hooks();                  (0x00100134 / 0x00100138)
 *   0x00100370(task_word, l0, l1); close_runtime();   (0x00100142 / 0x00100146)
 *   if (((D3F9C0 & 7) == 0)) return 0;                (0x0010014A..0x00100150)
 *   0x0012BD3C(0); return 0;                         (0x00100152..0x00100158)
 *
 * The literal 0xE0A0CFF9 is the original value for the "already initialized"
 * branch and is returned verbatim, not translated into any error code.  mode_word
 * (0x300) and task_word (15) are the values the recovered caller forms. */
mhxx_app_outcome mhxx_application_init(mhxx_app_state *state,
                                       const mhxx_app_dependencies *deps,
                                       uint32_t mode_word,
                                       uint32_t aligned_startup_word,
                                       uint32_t task_word);

/* Recovered 0x00100164..0x0010017A (finalization):
 *   restart(live r0 = arg); r = release_object(arg); close_runtime(); return r;
 * The 0x0010004C caller passes 0 and discards the result; the returned value is
 * still the original R0 of this function. */
mhxx_app_outcome mhxx_application_finalize(mhxx_app_state *state,
                                           const mhxx_app_dependencies *deps,
                                           uint32_t arg);

#endif /* MHXX_RECOMPILED_APPLICATION_H */

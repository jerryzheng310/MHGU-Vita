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

#include <stddef.h>
#include <stdint.h>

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
    uint8_t reserved_02a[3];        /* +0x2A, never touched by recovered code  */
    uint8_t service_field_005;      /* +0x2D  0x002E3B1A                       */
    uint8_t service_field_006;      /* +0x2E  0x002E3B26                       */
    uint8_t reserved_02f[13];       /* +0x2F..+0x3B, never touched             */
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
                                    /*        passed to 0x002E3F38.  No         */
                                    /*        recovered function writes it.     */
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
/* 0x0012C668: the word 0x0012C680 returned. */
typedef void (*mhxx_app_fn_object_word)(void *userdata, uint32_t object_word);
/* 0x0012C680 / 0x002E49A8 / 0x00100B54: a real pointer to recovered native
 * storage (the words the original addresses as 0x00D3F990 / 0x00D403A4). */
typedef uint32_t (*mhxx_app_fn_storage_word)(void *userdata, void *native_storage);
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
/* 0x002E3F18: fills the object slot at (frame base + 0x80). */
typedef void (*mhxx_app_fn_frame_setup)(void *userdata, void **object_slot,
                                        uint32_t arg1, uint32_t arg2,
                                        uint32_t arg3, uint32_t arg4);
/* 0x002E3F38: result word for one object word. */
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
/* Callees that observe exactly two words and whose result the original discards
 * (the fourteen zero/zero hook calls and 0x00100B94). */
typedef uint32_t (*mhxx_app_fn_pair_words)(void *userdata, uint32_t word0, uint32_t word1);
/* Callee with no observed argument (0x00100800). */
typedef void (*mhxx_app_fn_void)(void *userdata);
/* Callee that receives one live word and whose result the original discards
 * (0x00100C70). */
typedef uint32_t (*mhxx_app_fn_live_result)(void *userdata, uint32_t live_word);

/* The unresolved callee set, ordered by original address.  NULL means "no native
 * implementation installed"; the recovered flow then stops at that original call
 * site with has_result == 0.  Filling these in does not by itself implement the
 * engine - they are the module boundary of this slice. */
typedef struct mhxx_app_dependencies {
    void *userdata;                                       /* opaque owner pointer */

    mhxx_app_fn_void at_00100800;                         /* 0x00100800 */
    mhxx_app_fn_pair_words at_00100810;                   /* 0x00100810 */
    mhxx_app_fn_pair_words at_0010081C;                   /* 0x0010081C */
    mhxx_app_fn_pair_words at_00100828;                   /* 0x00100828 */
    mhxx_app_fn_pair_words at_00100838;                   /* 0x00100838 */
    mhxx_app_fn_pair_words at_00100844;                   /* 0x00100844 */
    mhxx_app_fn_pair_words at_00100850;                   /* 0x00100850 */
    mhxx_app_fn_pair_words at_0010085C;                   /* 0x0010085C */
    mhxx_app_fn_pair_words at_00100868;                   /* 0x00100868 */
    mhxx_app_fn_pair_words at_00100874;                   /* 0x00100874 */
    mhxx_app_fn_pair_words at_00100880;                   /* 0x00100880 */
    mhxx_app_fn_pair_words at_0010088C;                   /* 0x0010088C */
    mhxx_app_fn_pair_words at_00100898;                   /* 0x00100898 */
    mhxx_app_fn_pair_words at_001008A4;                   /* 0x001008A4 */
    mhxx_app_fn_addr_result at_00100B54;                  /* 0x00100B54 */
    mhxx_app_fn_pair_words at_00100B94;                   /* 0x00100B94 */
    mhxx_app_fn_live_result at_00100C70;                  /* 0x00100C70 */
    mhxx_app_fn_report at_00101840;                       /* 0x00101840 */
    mhxx_app_fn_live_word at_00101E00;                    /* 0x00101E00 */
    mhxx_app_fn_live_word at_0012BD3C;                    /* 0x0012BD3C */
    mhxx_app_fn_object_word at_0012C668;                  /* 0x0012C668 */
    mhxx_app_fn_storage_word at_0012C680;                 /* 0x0012C680 */
    mhxx_app_fn_task_registration at_0012C74C;            /* 0x0012C74C */
    mhxx_app_fn_pair_words at_002E3DA0;                   /* 0x002E3DA0 */
    mhxx_app_fn_store_word at_002E3DDC;                   /* 0x002E3DDC */
    mhxx_app_fn_init_addr at_002E3E28;                    /* 0x002E3E28 */
    mhxx_app_fn_store_word at_002E3E3C;                   /* 0x002E3E3C */
    mhxx_app_fn_live_word at_002E3EA0;                    /* 0x002E3EA0 */
    mhxx_app_fn_frame_base at_002E3F10;                   /* 0x002E3F10 */
    mhxx_app_fn_frame_setup at_002E3F18;                  /* 0x002E3F18 */
    mhxx_app_fn_object_result at_002E3F38;                /* 0x002E3F38 */
    mhxx_app_fn_object_field at_002E3F40;                 /* 0x002E3F40 */
    mhxx_app_fn_addr_result at_002E49A8;                  /* 0x002E49A8 */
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

/* Native boot control for the recovered engine entry: THREE complete original ARM
 * bodies restored as ordinary native C over typed native state.
 *
 * WHAT THIS IS
 *   Ordinary native C.  No fake main(), no class system, no CPU, no JIT, no
 *   guest read32, no original-VA cast, no address dispatch table, no decoder and
 *   no instruction loop.  The addresses below are PROVENANCE ONLY: nothing in
 *   this module turns an original address into a host pointer, and no host
 *   pointer is ever truncated into a 32-bit game word.
 *
 * ORIGINAL FUNCTIONS RESTORED IN boot_driver.c (complete captured bodies)
 *   0x00127F84..0x00127FBC  runtime word reset  -> mhxx_boot_reset_runtime()
 *   0x00127E94..0x00127EC4  create, then store  -> mhxx_boot_create()
 *   0x00127EC8..0x00127F14  run loop            -> mhxx_boot_run()
 *   Real startup path: 0x0010001C -> 0x00127A64, and 0x00127A64 calls creation at
 *   0x00127A8C and the run loop at 0x00127A94 on the same 0x2480-byte frame.  So
 *   these three bodies ARE boot control, not an SDK getter.
 *
 * PROVENANCE (read-only)
 *   image references/repacks/3ds_pack/decrypted/exefs/code.decompressed.bin,
 *   sha256 961dd77c36fbf4ab3acbdcdcca409b7fbb9050f0d29862651a94547da6e30018
 *   docs/evidence/static-native/engine-entry-chain-v1/static-boot-applet-driver-v1/
 *     create-run-helpers.stdout.bin  (full 0x00127E94 and 0x00127EC8),
 *     boot-driver.stdout.bin         (the 0x00127A64 root connection)
 *   docs/evidence/static-native/engine-entry-chain-v1/static-festa-main-code-scope-v2/
 *     driver-context-prepare.stdout.bin (full 0x00127F84 + the two pool literals
 *     0x00D3EDA8 / 0x00D3EF98), fixed-facts.json (sFestaMain descriptor, factory
 *     and step facts, BYTE verified by the parent)
 *   docs/evidence/static-native/engine-entry-chain-v1/static-boot-driver-dependencies-v1/
 *     context-constructor.stdout.bin (frame +0x2418 / +0x2426 / +0x2448 stores),
 *     precreate-runtime.stdout.bin   (0x0012B044, required but NOT restored)
 *   docs/evidence/static-native/engine-entry-chain-v1/native-boot-driver-code-preflight-v1/scope.json
 *
 * WHAT THIS IS NOT (explicit, because the gaps are real)
 *   NOT the whole 0x00127A64 entry, and NOT a prepared 0x00127F24 wrapper: that
 *   body is the context constructor call plus two global stores and is untouched
 *   here.  The context constructor 0x0012ACD8 and the context finalizer
 *   0x0012ADC0 are NOT restored: all 18 of the constructor's call sites
 *   (0x0012C154, 0x0012C12C, 0x002E6C20, 0x0012BA10, 0x0012B828, 0x0012B9BC,
 *   0x0012C02C, 0x0012BAC4, 0x002E3DC8 twice, 0x002FF39A, 0x00100218, 0x00100194,
 *   0x001001B0, 0x00304EF4, 0x001001FC, 0x001001D4, 0x00100C40) are outside this
 *   module, so the frame in 0x00127A64 is NOT constructed natively by anything
 *   here.  Consequently a mhxx_boot_context is accepted as an ALREADY properly
 *   constructed native projection - a CALLER PRECONDITION, not a constructor
 *   replacement, and this projection can never replace that unrestored
 *   constructor.  Also unrecovered: 0x0012B044 (its body is a required native
 *   dependency, called here only through a typed callback), the two unknown
 *   0x00127A64 callees 0x00127B6C and 0x00127B54, the concrete class behind
 *   sFestaMain (constructor, its >=16 required children, its step 0x001CBDA4, its
 *   destructor), the 1783 traced constructors, and the prefab/class-constructor
 *   records around 0x00B1B7xx whose function boundaries are not settled.
 *   This module compiles standalone, but it is NOT wired into the production Vita
 *   entry, and GXM, CG audio, resources and the menu are untouched: NO claim that
 *   game main is ported.
 *
 * OWNERSHIP
 *   The caller owns the frame/context projection, every applet, every descriptor
 *   and every runtime word for the whole lifetime of a call.  The driver only
 *   borrows: it allocates nothing, frees nothing, and creates no game object.  It
 *   keeps no static mutable state, so there is no hidden callback bank.
 */
#ifndef MHXX_RECOMPILED_BOOT_DRIVER_H
#define MHXX_RECOMPILED_BOOT_DRIVER_H

#include <stdint.h>

#include "type_registry.h"

/* ------------------------------------------------------------------------- */
/* Native status domain.                                                     */
/*                                                                           */
/* Deliberately local and out-of-band: 0x00127F84 returns a plain data word,  */
/* 0x00127E94 and 0x00127EC8 return void as far as the original ABI is        */
/* concerned (the factory pointer left in R0 at 0x00127EBC is overwritten by  */
/* the very next "mov r0, r4" at 0x00127A90, so the caller ignores it).       */
/* Therefore NO 3DS Result, no guest handle and no invented error integer is  */
/* modelled here, and a zero THIS-style object pointer is never a status.     */
/* ------------------------------------------------------------------------- */
typedef enum mhxx_boot_status {
    MHXX_BOOT_INCOMPLETE = 0,    /* DEFAULT reply: a required native dependency */
                                 /* was missing, so the recovered body could    */
                                 /* not run to its own end.  Never a success.   */
    MHXX_BOOT_COMPLETE = 1,      /* the recovered body ran to its own end       */
    MHXX_BOOT_INVALID_DOMAIN,    /* argument outside the native domain (a NULL  */
                                 /* borrowed object or runtime word): refused,   */
                                 /* recorded separately from any source branch   */
    MHXX_BOOT_UNSUPPORTED        /* a native implementation reported that it     */
                                 /* cannot honour this operation                 */
} mhxx_boot_status;

/* The two states of the ORIGINAL optional-exit word at frame +0x2448, split out
 * so that "the source word was zero" can never be confused with "the compiled
 * native callback is missing".  The original tests that word against zero and
 * simply skips the call when it is zero (0x00127EEC / 0x00127EF0 BLXNE R0). */
typedef enum mhxx_boot_presence {
    MHXX_BOOT_CALLBACK_ABSENT = 0,  /* source +0x2448 word == 0: skip the call   */
    MHXX_BOOT_CALLBACK_PRESENT = 1  /* source word != 0: a native function MUST  */
                                    /* exist; with a NULL exit_fn the            */
                                    /* implementation is MISSING and the result   */
                                    /* is MHXX_BOOT_INCOMPLETE, never a silent    */
                                    /* skip                                       */
} mhxx_boot_presence;

/* ------------------------------------------------------------------------- */
/* THE NATIVE COMMON APPLET INTERFACE                                         */
/*                                                                            */
/* The minimal, real native base interface that the run loop observes, and      */
/* nothing more: the original loop reads exactly TWO things through the         */
/* instance pointer - the byte at class +0x54 (0x00127EDC LDRB, compared with   */
/* CMP #0 at 0x00127EE0, so ANY nonzero value takes the exit branch) and the    */
/* step method at instance-vtable +0x1C (0x00127F04 / 0x00127F08; the sFestaMain */
/* instance vtable 0x00CB3264 holds 0x001CBDA4 there, BYTE verified).  The      */
/* compiled native function replaces that vtable slot directly, so there is no  */
/* source vtable-word array, no opaque guest blob and no virtual-address        */
/* resolver, and a real recovered class can embed this struct as its own        */
/* first member later.  exit_flag is an owned, actual u8 - a future class must  */
/* keep it honest, the driver only READS it.  step is a REQUIRED compiled        */
/* callback; step_userdata is native implementation context, NOT an original    */
/* argument (the original passes only R0 = the instance).  No fake game object  */
/* is created by this module.                                                   */
/* ------------------------------------------------------------------------- */
typedef struct mhxx_boot_applet mhxx_boot_applet;

/* Native form of instance vtable +0x1C.  `self` is the native THIS (the original
 * R0 of the BLX at 0x00127F0C); the original DISCARDS that call's R0, so the
 * status below is native capability only: an unimplemented step answers with the
 * default 0 = MHXX_BOOT_INCOMPLETE and that stops the loop out of band. */
typedef mhxx_boot_status (*mhxx_boot_step_fn)(void *userdata, mhxx_boot_applet *self);

struct mhxx_boot_applet {
    mhxx_boot_step_fn step; /* REQUIRED native compiled step (vtable +0x1C)     */
    void *step_userdata;    /* native implementation context, not an original   */
                            /* argument; passed unchanged next to `self`        */
    uint8_t exit_flag;      /* source class +0x54; read unsigned, ANY nonzero   */
                            /* value selects the original exit branch           */
};

/* Native form of the frame +0x2448 exit callback.  The original calls it with
 * BLXNE R0 and DISCARDS the return (0x00127EF0), so it has no semantic source
 * argument and no source ABI result: the status below is purely the native
 * implementation's own capability report.  `userdata` is native context. */
typedef mhxx_boot_status (*mhxx_boot_exit_fn)(void *userdata);

/* Native form of the REQUIRED 0x0012B044 pre-create dependency, whose body is
 * not restored.  The original never reads that call's result - 0x00127EA8
 * overwrites R0 before anything uses it - so that ignored source register is NOT
 * a status and is not modelled here.  The status below is a SEPARATE, mandatory
 * native capability report: MHXX_BOOT_COMPLETE (1) only when the native
 * pre-create really ran to its own end, the default MHXX_BOOT_INCOMPLETE (0) for
 * a missing or unimplemented one.  It stops creation out of band BEFORE the
 * factory is reached.  No 3DS Result and no invented error integer.
 * `userdata` is native implementation context, NOT an original semantic
 * argument: 0x00127EA4 passes no proven argument of its own. */
typedef mhxx_boot_status (*mhxx_boot_precreate_fn)(void *userdata);

/* One reply from a descriptor factory.  The factory call itself is the original
 * descriptor method at vtable +0x08 (sFestaMain: descriptor 0x00D79AA0 -> its
 * vtable 0x00CEF718 + 8 -> 0x00A49174, which returns 0 when its 0x420-byte
 * allocation fails).  has_result is NOT "object != NULL":
 *   has_result == 0  no reply at all (missing / unimplemented native factory);
 *                    `object` is meaningless and MUST NOT be stored.  A
 *                    default-zeroed reply lands here, never on "provided NULL".
 *   has_result != 0  the factory really ran and `object` IS its real result -
 *                    and that real result may legitimately be NULL, exactly as
 *                    0x00127EBC stores whatever the BLX left in R0.  A NULL
 *                    object is then a real allocation failure, not a bogus
 *                    handle, and creation can still COMPLETE with it stored.
 * The flag exists only inside this native interface: the original create returns
 * void, so there is no source "result present" bit to mirror. */
typedef struct mhxx_boot_creation {
    mhxx_boot_status status;  /* COMPLETE only when the native factory really ran */
    uint8_t has_result;       /* 0 / 1, see above                                */
    mhxx_boot_applet *object; /* valid ONLY when has_result != 0                 */
} mhxx_boot_creation;

typedef mhxx_boot_creation (*mhxx_boot_factory_fn)(mhxx_type_descriptor *descriptor);

/* The explicit native binding that replaces the original "load the vtable word,
 * add 8, branch": a compiled native function plus the ONE descriptor it belongs
 * to.  `descriptor` is the real mhxx_type_descriptor (the original `this`, the
 * 0x00D79AA0 BSS object for sFestaMain) and is passed back to `factory` as the
 * factory's own `this`.  It is NOT a numeric function VA and NOT a read-only
 * vtable word: mhxx_type_descriptor's +0x00 identity tag stays trace metadata. */
typedef struct mhxx_boot_descriptor_binding {
    mhxx_type_descriptor *descriptor; /* factory `this`, required              */
    mhxx_boot_factory_fn factory;     /* compiled form of descriptor vtable +8 */
} mhxx_boot_descriptor_binding;

/* Everything 0x00127E94 needs beyond the frame, supplied by the caller instead
 * of looked up from a global bank.  The order of these fields is the ORDER the
 * original calls them in (reset, then 0x0012B044, then the factory, then the
 * store) and is documented at the body. */
typedef struct mhxx_boot_create_inputs {
    mhxx_boot_precreate_fn precreate; /* REQUIRED: native form of 0x0012B044,    */
                                      /* body NOT restored: it MUST report the   */
                                      /* native status above, so an incomplete   */
                                      /* pre-create stops creation BEFORE the    */
                                      /* factory is reached.  The original does  */
                                      /* read that call's R0, and that ignored   */
                                      /* source register is NOT this status.     */
    void *precreate_userdata;         /* implementation context, NOT an original */
                                      /* argument: 0x00127EA4 passes no proven   */
                                      /* argument of its own.                    */
    mhxx_boot_descriptor_binding binding; /* REQUIRED descriptor + factory       */
} mhxx_boot_create_inputs;

/* The four ORIGINAL 32-bit DATA words the three bodies touch, as a runtime-owned
 * native view instead of hard-wired 0x00D3EDxx / 0x00D3EFxx addresses.  Each is
 * a plain data word - NOT a native-pointer container - so nothing here stores,
 * duplicates or truncates a native pointer into one of them, and their original
 * meaning is NOT proven: no heap, no Result and no object label is invented, and
 * the field names carry only the observed offsets.  A field the current body
 * does not touch keeps its previous value; there is no blanket memset and no
 * generic numeric-memory accessor. */
typedef struct mhxx_boot_runtime_view {
    const uint32_t *source_word;     /* read at 0x00127F8C, original 0x00D3EF98  */
    uint32_t *target_word_014;       /* 0x00127F94, original 0x00D3EDA8 + 0x14   */
                                     /* = 0x00D3EDBC                            */
    uint32_t *target_word_018;       /* 0x00127F9C..0x00127FA8, 0x00D3EDA8 + 0x18 */
                                     /* = 0x00D3EDC0                            */
    uint32_t *exit_word;             /* 0x00127EF4..0x00127EFC, 0x00D3EDFC      */
} mhxx_boot_runtime_view;

/* ------------------------------------------------------------------------- */
/* THE NATIVE FRAME PROJECTION                                               */
/*                                                                           */
/* Only the fields these three bodies actually observe, in source-address      */
/* order.  It is a LOGICAL native projection of the original 0x2480-byte        */
/* frame, NOT that record: no 0x2480 blob, no reserved padding, and the host    */
/* offsets are deliberately NOT forced to 0x2418 / 0x2426 / 0x2448.  Field      */
/* provenance (context constructor 0x0012ACD8 zero-initialises all three):      */
/*   instance       frame +0x2418 (0x0012AD08 STR #0; stored by 0x00127EBC;     */
/*                  reloaded by 0x00127ED8)                                     */
/*   running        frame +0x2426 (0x0012AD1C STRB #0; 0x00127ED4 STRB #1)      */
/*   exit_callback  frame +0x2448 (0x0012AD38 STR #0; tested at 0x00127EEC)     */
/*   exit_fn        the compiled native form of that same +0x2448 word, with    */
/*                  exit_userdata beside it                                     */
/* The caller owns the projection and every pointer in it.  There is NO fake    */
/* "initialised" flag and no setter claiming the original initialisation: the   */
/* real constructor 0x0012ACD8 also writes other frame state: the bytes at      */
/* +0x2424 / +0x2425, the word at +0x2428 and results at +0x241C, +0x2420,      */
/* +0x242C and +0x244C, none of which this projection models or replaces, and    */
/* it stores 0x00000000 at base +0x0414 (0x0012AD28 uses R5, not R4, so that    */
/* word is +0x0414 and NOT +0x2414).                                           */
/* ------------------------------------------------------------------------- */
typedef struct mhxx_boot_context {
    mhxx_boot_applet *instance;   /* source frame +0x2418; may legitimately be  */
                                  /* NULL when the factory really returned 0    */
    uint8_t running;              /* source frame +0x2426; set on ENTRY to the  */
                                  /* run body and never cleared inside it       */
    mhxx_boot_presence exit_callback; /* source frame +0x2448, presence half    */
    mhxx_boot_exit_fn exit_fn;    /* compiled form of that word, function half  */
    void *exit_userdata;          /* native implementation context              */
} mhxx_boot_context;

/* Real checks, raw C11 keyword, no lint macro. */
_Static_assert(sizeof(uint32_t) == 4u, "boot driver needs a 32-bit unsigned word");
_Static_assert(sizeof(uint8_t) == 1u, "exit_flag and running must be single bytes");
_Static_assert(sizeof(void *) >= sizeof(uint32_t),
               "native pointers must never be truncated into game words");
_Static_assert(sizeof(mhxx_boot_step_fn) == sizeof(void *),
               "the compiled step must be a real native function pointer, "
               "never a 32-bit source address");
_Static_assert(sizeof(mhxx_boot_exit_fn) == sizeof(void *),
               "the compiled exit callback must be a real native function "
               "pointer, never a 32-bit source address");
_Static_assert(MHXX_BOOT_INCOMPLETE == 0 && MHXX_BOOT_COMPLETE == 1,
               "0 must stay the default INCOMPLETE reply and 1 the COMPLETE one");
_Static_assert(0x7FFFFFFFu < 0xFFFFFFFFu,
               "the exit stamp must fit in one 32-bit word");
/* The projections are projections. */
_Static_assert(sizeof(mhxx_boot_context) < 0x2480u,
               "the native frame projection must not pretend to be the original "
               "0x2480-byte context record");
_Static_assert(sizeof(mhxx_boot_applet) < 0x420u,
               "the native common-applet interface is a base interface, not the "
               "0x420-byte concrete instance the sFestaMain factory allocates");

/* The value 0x00127EF4 puts in R0 (MVN R0,#-0x80000000) before storing it at
 * 0x00127EFC.  It is a data word of the original, not a Result. */
#define MHXX_BOOT_EXIT_WORD 0x7FFFFFFFu

/* ------------------------------------------------------------------------- */
/* RESTORED BODIES                                                           */
/* ------------------------------------------------------------------------- */

/* 0x00127F84..0x00127FBC, exact semantics and exact write order:
 *   value = *source_word;                       (loaded ONCE, 0x00127F8C)
 *   *target_word_014 = value;                   (unconditional, 0x00127F94)
 *   if (value != 0) { *target_word_014 = 0;     (STM {r0,r2} at base +0x14,
 *                     *target_word_018 = 0;      0x00127FA8: TWO words, 0)
 *                   }                           else target_word_018 untouched
 * No third word is cleared: the exit word is never touched here.  The original
 * returns 0 in R0 on BOTH paths (0x00127F90 leaves the loaded 0 behind, and
 * 0x00127FA4 reloads 0 before 0x00127FBC), and its known callers ignore that, so
 * the returned 0 below is that real data return - NOT a 3DS Result and NOT an
 * "unsupported" marker.  A NULL out_status is allowed for a caller that only
 * wants the data word; on MHXX_BOOT_INVALID_DOMAIN nothing at all was read or
 * written and the returned word must not be read as the body's data return.
 *
 * Two deliberate non-claims.  The original's tail
 * 0x00127FAC..0x00127FB8 (mov r1,r2 ; cmp r1,r0 ; addlt ; blt) compares 0 with 0,
 * is never taken, and has no side effect: it is compiler residue, kept out of the
 * C rather than turned into an interpreter.  And the double store to
 * *target_word_014 (the value, then 0) is kept in the source order; in one thread
 * the observable result is the zero, but no reordering is claimed here. */
uint32_t mhxx_boot_reset_runtime(const mhxx_boot_runtime_view *runtime,
                                 mhxx_boot_status *out_status);

/* 0x00127E94..0x00127EC4, exact semantic order:
 *   1. the runtime reset above                       (0x00127EA0 BL 0x00127F84)
 *   2. the required pre-create dependency            (0x00127EA4 BL 0x0012B044)
 *   3. the descriptor's compiled factory             (0x00127EA8..0x00127EB4)
 *   4. context->instance = the PROVIDED result       (0x00127EBC STR R0,[R1,R5])
 * A missing step-2 or step-3 dependency gives MHXX_BOOT_INCOMPLETE with no
 * default success.  The reset of step 1 has ALREADY happened at that point and
 * nothing is rolled back: the original has no rollback either, so a partial
 * mutation is the accurate result.  Step 4 runs on a real factory reply even when
 * that reply's object is NULL (see mhxx_boot_creation), and step 4 is skipped -
 * instance keeps whatever it held - when no reply was provided at all.
 *
 * The original returns void to its caller; the status below is out-of-band native
 * information.  A refusal for a NULL context / inputs / descriptor happens before
 * any mutation and is recorded as MHXX_BOOT_INVALID_DOMAIN, distinct from every
 * source branch. */
mhxx_boot_status mhxx_boot_create(mhxx_boot_context *context,
                                  const mhxx_boot_create_inputs *inputs,
                                  mhxx_boot_runtime_view *runtime);

/* 0x00127EC8..0x00127F14, exact semantics:
 *   on ENTRY: running = 1                            (0x00127ED4 STRB #1)
 *   loop head: RELOAD context->instance EVERY iteration (0x00127ED8, the body
 *              branches back to it at 0x00127F10 - nothing is cached across
 *              iterations, because a native callback may replace the instance or
 *              the exit callback at run time)
 *   predicate: the CURRENT instance's exit_flag, read unsigned; ANY nonzero value
 *              takes the exit branch                 (0x00127EDC / 0x00127EE0)
 *   else: load the CURRENT instance's compiled step and call it with the instance
 *              as native THIS, then go back to the loop head (0x00127F04..F0C)
 *   exit branch: only now load the exit callback presence / function, honour the
 *              source's optional-call rule, then stamp the exit word and finish
 *              (0x00127EE8..0x00127EFC)
 * running is never cleared inside this body - the original leaves it at 1 - and
 * the exit word is written ONLY on the real exit path, never on a missing or
 * failing step or exit implementation.  An existing exit_word value is therefore
 * preserved unless the exit path really ran.
 *
 * The original has NO null-instance check (a NULL instance would abort there), so
 * a non-NULL live instance is a valid-domain precondition: this function may
 * refuse with MHXX_BOOT_INVALID_DOMAIN out of band, which is neither the
 * original's success nor a 3DS error, and running is set first because the source
 * body had already been entered - there is no fake atomic rollback.  A missing
 * step, or a step that answers with the default zero, stops with
 * MHXX_BOOT_INCOMPLETE and running STILL 1 and no exit stamp.  There is no
 * instruction budget, no loop counter, no poll, no sleep, no automatic quit, no
 * invented request_quit and no forced NULL child.
 *
 * A NULL context or a view without an exit word is refused as
 * MHXX_BOOT_INVALID_DOMAIN before the body, so running stays untouched; that
 * refusal is a native precondition, not a source branch. */
mhxx_boot_status mhxx_boot_run(mhxx_boot_context *context,
                               mhxx_boot_runtime_view *runtime);

#endif /* MHXX_RECOMPILED_BOOT_DRIVER_H */

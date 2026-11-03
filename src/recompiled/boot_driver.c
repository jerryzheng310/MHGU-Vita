/* Three complete original ARM bodies restored as ordinary native C, plus the
 * typed native state they observe.  The instruction order of each capture is
 * preserved and nothing else is called:
 *   0x00127F84..0x00127FBC  runtime word reset  -> mhxx_boot_reset_runtime()
 *   0x00127E94..0x00127EC4  create, then store  -> mhxx_boot_create()
 *   0x00127EC8..0x00127F14  run loop            -> mhxx_boot_run()
 * Evidence, provenance and the full list of what is NOT restored are documented
 * in boot_driver.h; this file only adds the bodies and the address-by-address
 * mapping.
 *
 * What is deliberately NOT here: no copy of any original instruction, no
 * decoder, no CPU register file, no guest-memory read/write helper, no
 * original-VA resolver, no JIT, no static mutable global, no allocation and no
 * free.  This module is not wired into the production Vita entry, the context
 * constructor 0x0012ACD8 and finalizer 0x0012ADC0 are not restored, 0x0012B044
 * is called only through a caller-supplied native callback, and the concrete
 * class behind sFestaMain (its constructor, its required children, its step
 * 0x001CBDA4, its destructor) is unrecovered: NO "game main ported" claim.
 */
#include "boot_driver.h"

#include <stddef.h>

/* Borrowed-view precondition of the reset body, expressed as the words that body
 * actually reads or writes.  The original needs no such test - it uses the fixed
 * literals 0x00D3EF98 and 0x00D3EDA8 - so this is a native-domain check, reported
 * as MHXX_BOOT_INVALID_DOMAIN and never confused with a source branch.  The exit
 * word is deliberately NOT part of it: 0x00127F84 never touches it, so a view
 * with a NULL exit word is still perfectly usable here. */
static int mhxx_boot_reset_view_ready(const mhxx_boot_runtime_view *runtime)
{
    return runtime != NULL && runtime->source_word != NULL &&
           runtime->target_word_014 != NULL && runtime->target_word_018 != NULL;
}

/* 0x00127F84..0x00127FBC.
 *
 *   0x00127F84 LDR R0,[pc,#56]   literal 0x00127FC4 = 0x00D3EF98  source word
 *   0x00127F88 LDR R1,[pc,#48]   literal 0x00127FC0 = 0x00D3EDA8  pool base
 *   0x00127F8C LDR R0,[R0]       load the data word ONCE
 *   0x00127F90 CMP R0,#0         flags set BEFORE the first store
 *   0x00127F94 STR R0,[R1,#20]   *target_word_014 = value, unconditional
 *   0x00127F98 BEQ 0x00127FBC    value == 0 -> return, target_word_018 untouched
 *   0x00127F9C MOV R2,#0         \
 *   0x00127FA0 ADD R1,R1,#20      | base + 0x14
 *   0x00127FA4 MOV R0,R2          | both stores write 0
 *   0x00127FA8 STM R1,{R0,R2}    *target_word_014 = 0; *target_word_018 = 0
 *   0x00127FAC..0x00127FB8 MOV/CMPS/ADDLT/BLT on 0 vs 0: never taken, no effect
 *   0x00127FBC BX LR              R0 == 0 here on BOTH paths
 *
 * Two writes to *target_word_014 are kept because the original performs two
 * writes: value first, then zero.  No third word is cleared.  The data word is
 * moved as a uint32_t, never as a pointer, because none of these four words is
 * proven to hold an address. */
uint32_t mhxx_boot_reset_runtime(const mhxx_boot_runtime_view *runtime,
                                 mhxx_boot_status *out_status)
{
    uint32_t value;

    if (mhxx_boot_reset_view_ready(runtime) == 0) {
        if (out_status != NULL) {
            *out_status = MHXX_BOOT_INVALID_DOMAIN;
        }
        return 0u; /* nothing ran: not the body's data return, see the header */
    }

    value = *runtime->source_word;      /* 0x00127F8C */
    *runtime->target_word_014 = value;  /* 0x00127F94 */

    if (value != 0u) {                  /* 0x00127F98, flags from 0x00127F90 */
        *runtime->target_word_014 = 0u; /* 0x00127FA8, STM word 0 */
        *runtime->target_word_018 = 0u; /* 0x00127FA8, STM word 1 */
    }

    if (out_status != NULL) {
        *out_status = MHXX_BOOT_COMPLETE;
    }

    return 0u; /* 0x00127FBC: the original's own data return, 0 on both paths */
}

/* 0x00127E94..0x00127EC4.
 *
 *   0x00127E94 PUSH {R4,R5,R6,LR}
 *   0x00127E98 MOV R4,R1   R4 = the descriptor pointer (0x00127A84 loads
 *   0x00127E9C MOV R5,R0       0x00D79AA0 for sFestaMain)
 *   0x00127EA0 BL 0x00127F84   reset, above
 *   0x00127EA4 BL 0x0012B044   the required pre-create dependency, body NOT
 *                              restored; the original never reads that call's
 *                              R0, but the native callback MUST report a
 *                              separate capability status (see the header)
 *   0x00127EA8 LDR R0,[R4]     the descriptor's vtable word
 *   0x00127EAC LDR R1,[R0,#8]  the factory method (sFestaMain: vtable
 *                              0x00CEF718 + 8 = 0x00A49174)
 *   0x00127EB0 MOV R0,R4       the factory's THIS is the DESCRIPTOR itself
 *   0x00127EB4 BLX R1
 *   0x00127EB8 LDR R1,[pc,#4]  literal 0x00127EC4 = 0x00002418
 *   0x00127EBC STR R0,[R1,R5]  frame +0x2418 = whatever the factory returned
 *   0x00127EC0 POP {R4,R5,R6,PC}
 *
 * In the native form the pair "load vtable word, add 8, branch" becomes the one
 * explicit binding the caller supplied, so the factory is a real compiled native
 * function that receives the same mhxx_type_descriptor pointer as its THIS -
 * never a function VA and never a numeric vtable word.  The store happens for any
 * PROVIDED reply, including a real NULL (0x00A49174 returns 0 when its 0x420-byte
 * allocation fails), and never for a reply that was not provided at all. */
mhxx_boot_status mhxx_boot_create(mhxx_boot_context *context,
                                  const mhxx_boot_create_inputs *inputs,
                                  mhxx_boot_runtime_view *runtime)
{
    mhxx_boot_creation result;
    mhxx_boot_status status;

    /* Native-domain refusal BEFORE any mutation: no reset, no store. */
    if (context == NULL || inputs == NULL || inputs->binding.descriptor == NULL ||
        mhxx_boot_reset_view_ready(runtime) == 0) {
        return MHXX_BOOT_INVALID_DOMAIN;
    }

    (void)mhxx_boot_reset_runtime(runtime, &status); /* 0x00127EA0 */
    if (status != MHXX_BOOT_COMPLETE) {
        return status;
    }

    /* 0x00127EA4: REQUIRED.  Its body is unrecovered, so an absent callback means
     * the boot control cannot honestly claim the step happened: no default
     * success.  The callback also reports its own native capability status out of
     * band - the original never reads that call's R0, so that ignored source
     * register is NOT the status - and any answer other than COMPLETE stops here,
     * BEFORE the factory check and the factory call: no factory runs and
     * context->instance keeps exactly what it held.  The reset above already
     * mutated the runtime words and the original has no rollback, so nothing here
     * rolls it back either. */
    if (inputs->precreate == NULL) {
        return MHXX_BOOT_INCOMPLETE;
    }
    status = inputs->precreate(inputs->precreate_userdata);
    if (status != MHXX_BOOT_COMPLETE) {
        return status; /* native incomplete: no factory, no store */
    }

    /* 0x00127EA8..0x00127EB4: REQUIRED compiled factory.  Without it there is no
     * reply, so frame +0x2418 keeps what it held instead of a fake NULL. */
    if (inputs->binding.factory == NULL) {
        return MHXX_BOOT_INCOMPLETE;
    }
    result = inputs->binding.factory(inputs->binding.descriptor);

    /* Native status FIRST: a factory that really ran but answered with a
     * non-COMPLETE status reports a native error or an incomplete operation, and
     * its object must NOT be stored.  Only then is the has_result half examined. */
    if (result.status != MHXX_BOOT_COMPLETE) {
        return result.status; /* native error / incomplete: no store */
    }
    /* A default-zeroed reply is "no reply", never "a provided NULL object": the
     * status check above already caught it, this is the has_result half.  A
     * COMPLETE reply with has_result set stores its object even when that object
     * is NULL, exactly as 0x00127EBC stores the factory's R0. */
    if (result.has_result == 0u) {
        return MHXX_BOOT_INCOMPLETE;
    }

    context->instance = result.object; /* 0x00127EBC, NULL included */

    /* 0x00127EC0: the original returns void to 0x00127A64, which overwrites R0 at
     * 0x00127A90; COMPLETE below is native out-of-band information only. */
    return MHXX_BOOT_COMPLETE;
}

/* 0x00127EC8..0x00127F14.
 *
 *   0x00127EC8 PUSH {R4,LR}
 *   0x00127ECC ADD R4,R0,#0x2000          R4 = frame + 0x2000
 *   0x00127ED0 MOV R1,#1
 *   0x00127ED4 STRB R1,[R4,#0x426]        frame +0x2426 = 1, on ENTRY only
 *   0x00127ED8 LDR R0,[R4,#0x418]         LOOP HEAD: reload frame +0x2418
 *   0x00127EDC LDRB R1,[R0,#0x54]         exit_flag, read UNSIGNED
 *   0x00127EE0 CMP R1,#0
 *   0x00127EE4 BEQ 0x00127F04             zero -> step
 *   0x00127EE8 LDR R0,[R4,#0x448]         EXIT branch: exit callback, loaded
 *   0x00127EEC CMP R0,#0                      only AFTER the predicate
 *   0x00127EF0 BLXNE R0                   optional call, R0 result DISCARDED
 *   0x00127EF4 MVN R0,#-0x80000000        R0 = 0x7FFFFFFF
 *   0x00127EF8 LDR R1,[pc,#20]            literal 0x00127F14 = 0x00D3EDFC
 *   0x00127EFC STR R0,[R1]                exit word = 0x7FFFFFFF
 *   0x00127F00 POP {R4,PC}
 *   0x00127F04 LDR R1,[R0]                \ instance vtable, then
 *   0x00127F08 LDR R1,[R1,#0x1C]           | step slot (sFestaMain: vtable
 *   0x00127F0C BLX R1                          0x00CB3264 +0x1C = 0x001CBDA4)
 *   0x00127F10 B 0x00127ED8               back to the RELOAD, always
 *
 * Nothing is cached across an iteration: the instance, its exit_flag, its step,
 * and the frame's exit callback are all re-read where the original re-reads them,
 * so a native callback that replaces frame +0x2418 or the exit callback is seen
 * on the next pass.  running is set once on entry and is never cleared here. */
mhxx_boot_status mhxx_boot_run(mhxx_boot_context *context,
                               mhxx_boot_runtime_view *runtime)
{
    /* Native-domain refusal BEFORE the body, so running stays untouched; the
     * reset words are not required here because this body only writes the exit
     * word.  This refusal is not one of the source's branches. */
    if (context == NULL || runtime == NULL || runtime->exit_word == NULL) {
        return MHXX_BOOT_INVALID_DOMAIN;
    }

    context->running = 1u; /* 0x00127ED4 */

    for (;;) {
        mhxx_boot_applet *instance = context->instance; /* 0x00127ED8 */
        mhxx_boot_status step_status;

        /* The original has NO null-instance test; a NULL instance would abort
         * there.  Refusing is a native out-of-band answer - neither the
         * original's success nor a 3DS error - and running keeps the 1 the source
         * body already wrote: no atomic rollback is invented. */
        if (instance == NULL) {
            return MHXX_BOOT_INVALID_DOMAIN;
        }

        if (instance->exit_flag != 0u) { /* 0x00127EDC / 0x00127EE0 / 0x00127EE4 */
            break;                       /* any nonzero value exits */
        }

        /* The step is REQUIRED native state: the original would branch to whatever
         * its vtable slot held.  A missing step, or the default zero reply of an
         * unimplemented step, stops here with running STILL 1 and no exit stamp.
         * The BLX's own ABI return is discarded by the original, so the status
         * below is native capability only. */
        if (instance->step == NULL) {
            return MHXX_BOOT_INCOMPLETE;
        }
        step_status = instance->step(instance->step_userdata, instance);
        if (step_status != MHXX_BOOT_COMPLETE) {
            return step_status;
        }
        /* 0x00127F10: fall back to the loop head and reload. */
    }

    /* Exit branch: presence and function are loaded here, after the predicate
     * (0x00127EE8 / 0x00127EEC), never cached before the loop. */
    if (context->exit_callback == MHXX_BOOT_CALLBACK_PRESENT) {
        mhxx_boot_status exit_status;

        /* Present in the source but no compiled native function: MISSING, so the
         * result is INCOMPLETE - it is never silently skipped like the source's
         * own zero word was. */
        if (context->exit_fn == NULL) {
            return MHXX_BOOT_INCOMPLETE;
        }
        /* 0x00127EF0: the original has no semantic argument for this call and
         * discards its return; userdata is native context, the status below is
         * native capability. */
        exit_status = context->exit_fn(context->exit_userdata);
        if (exit_status != MHXX_BOOT_COMPLETE) {
            return exit_status; /* no exit stamp on a failed exit callback */
        }
    }

    /* 0x00127EF4..0x00127EFC: reached only on the real exit path, so any previous
     * content of the exit word survives every earlier refusal above. */
    *runtime->exit_word = MHXX_BOOT_EXIT_WORD;

    return MHXX_BOOT_COMPLETE;
}

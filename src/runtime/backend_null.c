/* The only backend that exists today: an explicit "not implemented".
 *
 * It is deliberately incapable of pretending.  init() refuses, so no step() can
 * ever run, and the reason string names exactly what is missing.  Replacing this
 * with a real ARM/Thumb interpreter or a recompiled dispatcher is the next
 * batch of work; nothing in the loader or the map has to change for that.
 */
#include "backend.h"

#include <stddef.h>
#include <string.h>

static void set_why(char *why, size_t why_len, const char *text)
{
    if (why == NULL || why_len == 0u) {
        return;
    }
    strncpy(why, text, why_len - 1u);
    why[why_len - 1u] = '\0';
}

static gr_status null_init(void **self, const gr_map *map, const gr_log *log, char *why,
                           size_t why_len)
{
    (void)map;
    (void)log;
    if (self == NULL) {
        return GR_E_INVALID_ARG;
    }
    *self = NULL;
    set_why(why, why_len,
            "no guest execution backend: ARM/Thumb interpreter or recompiled dispatcher not built");
    return GR_E_BACKEND_NOT_IMPLEMENTED;
}

static gr_status null_step(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                           size_t why_len)
{
    (void)self;
    (void)budget;
    (void)pc;
    if (executed != NULL) {
        /* A backend that cannot run must never report progress. */
        *executed = 0u;
    }
    set_why(why, why_len, "step() called with no backend installed");
    return GR_E_BACKEND_NOT_IMPLEMENTED;
}

static void null_fini(void *self)
{
    (void)self;
}

const gr_backend_ops gr_backend_null_ops = {
    "null-unsupported",
    null_init,
    null_step,
    null_fini,
};

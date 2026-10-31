/* Execution backend + platform-service HLE seams.
 *
 * This round has NO execution backend: the only implementation is
 * gr_backend_null_ops, which reports GR_E_BACKEND_NOT_IMPLEMENTED and never
 * claims to have executed anything.  The interface exists so the next batch can
 * plug in an ARM/Thumb interpreter or a recompiled-code dispatcher without
 * changing the loader, the map, or the entry point.
 *
 * Hard rule carried over from docs/psv-port-plan.md §4: a 3DS `svc` must never
 * reach the Vita kernel.  Every platform call must arrive at gr_hle_invoke(),
 * which is implemented fail closed (GR_HLE_UNIMPLEMENTED) — it never returns a
 * fabricated Result 0.
 */
#ifndef MHXX_BACKEND_H
#define MHXX_BACKEND_H

#include "guest_map.h"
#include "log.h"
#include "runtime.h"

#include <stddef.h>
#include <stdint.h>

typedef struct {
    const char *name;
    /* Returns GR_OK only if the backend is genuinely ready to execute. */
    gr_status (*init)(void **self, const gr_map *map, const gr_log *log, char *why, size_t why_len);
    /* Executes at most `budget` guest instructions from *pc.  A backend reports
     * *executed and updates *pc for every stop reason, including a stop that is
     * not GR_OK: the entry backend returns an honest stop (budget exhausted /
     * entry complete / unsupported / fault) after doing real work, and reporting
     * zero there would hide the work.  The count may never exceed the number of
     * semantic steps actually evaluated.  A backend that cannot execute at all
     * (the null backend) returns GR_E_BACKEND_NOT_IMPLEMENTED with *executed == 0. */
    gr_status (*step)(void *self, uint32_t budget, uint32_t *executed, uint32_t *pc, char *why,
                      size_t why_len);
    void (*fini)(void *self);
} gr_backend_ops;

extern const gr_backend_ops gr_backend_null_ops;

/* State carried across one 3DS SVC boundary.  r[0..3] are the ARM argument
 * registers; the HLE layer fills *ret only when it genuinely handled the call. */
typedef struct {
    uint32_t svc_number;
    uint32_t r[4];
} gr_svc_request;

typedef enum {
    GR_HLE_UNIMPLEMENTED = 0, /* no 3DS-side implementation exists yet        */
    GR_HLE_HANDLED = 1,       /* a real 3DS-HLE implementation answered       */
    GR_HLE_FAIL_CLOSED = 2    /* implementation declined; guest must see an error */
} gr_hle_result;

gr_hle_result gr_hle_invoke(const gr_svc_request *request, uint32_t *ret, char *why, size_t why_len);

#endif /* MHXX_BACKEND_H */

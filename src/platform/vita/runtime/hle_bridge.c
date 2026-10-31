/* 3DS platform-service HLE seam.
 *
 * Requirement from docs/psv-port-plan.md §4: the original `svc` instructions
 * must be taken over in user mode and routed to a 3DS-side HLE implementation.
 * They must never be executed as Vita kernel calls, and a missing 3DS-side
 * implementation must fail closed instead of returning a plausible Result 0.
 *
 * No service is implemented yet, so every request lands in the
 * GR_HLE_UNIMPLEMENTED branch.  The first real services to land here — in the
 * order the host model established them — are fs:USER SetPriority (0x862) and
 * the CONFIG_MEMORY unit_info read at 0x1FF80014.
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

gr_hle_result gr_hle_invoke(const gr_svc_request *request, uint32_t *ret, char *why, size_t why_len)
{
    /* *ret is deliberately NEVER written here.
     *
     * A 3DS Result of 0 is ResultSuccess, so zeroing the caller's register
     * would hand the guest a fabricated "success" for a service that does not
     * exist yet -- exactly what backend.h forbids ("fills *ret only when it
     * genuinely handled the call") and what README.md rules out.  A caller that
     * takes the return value without checking gr_hle_result therefore sees its
     * own untouched register, including the sentinel value, and not success. */
    (void)ret;
    if (request == NULL) {
        set_why(why, why_len, "hle: null svc request");
        return GR_HLE_FAIL_CLOSED;
    }
    set_why(why, why_len, "hle: no 3DS service implementation for this svc number");
    return GR_HLE_UNIMPLEMENTED;
}

/* Private runtime-memory TU, split out of runtime_run.c by the CODE size gate only.
 *
 * The session-owned guest segment allocation/mapping (text, ro, data, bss, the
 * explicit main stack, CONFIG_MEMORY and the TLS slot registrations) and the ONE
 * release path live in runtime_memory.c.  The split is mechanical: same bodies,
 * same order, same status/why/log text, same single cleanup on every failure path.
 *
 * This header is NOT public API: the only caller is runtime_run.c.  It includes
 * runtime_run.h in ONE direction to reach gr_session/gr_outcome and the guest-map
 * types, and runtime_run.h never includes this file back, so there is no cycle.
 */
#ifndef MHXX_RUNTIME_MEMORY_H
#define MHXX_RUNTIME_MEMORY_H

#include "runtime_run.h"

/* Register this session's segments in its own map.  Same body, same behaviour and
 * the same log/reason strings as the former file-static map_segments(); renamed to
 * a distinct gr_session_* internal name because it now crosses TU boundaries. */
gr_status gr_session_map_segments(gr_session *session, gr_outcome *outcome, const gr_log *log);

/* Free every segment buffer this session owns, exactly once.  Same body as the
 * former file-static release_segments(); still called only from gr_session_close(),
 * after the backend fini and the service/ledger finalisation and BEFORE the map is
 * re-initialised, so the context never outlives a live mapping. */
void gr_session_release_segments(gr_session *session);

#endif /* MHXX_RUNTIME_MEMORY_H */

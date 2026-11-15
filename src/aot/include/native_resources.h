/* Original ARC resource-factory entry bridge for the native CPU LMT profile.
 *
 * Installs exactly one function hook at the original main-module factory entry
 * 0xdca65c (raw 0xbca65c).  The hook acts only when the factory was called from
 * the original ARC loader return address 0xd3a7c0; every other caller is run
 * through the untouched original function.  A matched call reads the original
 * 80-byte entry metadata from r3, opens the reviewed native CPU store by that
 * key, verifies the complete member, and temporarily substitutes an original
 * MtMemoryStream over a guest buffer allocated with the game's own _Znwj.
 * The original factory still runs via fnhook_call_original with the real
 * manager/typehandler/name/SP flags/cache/refcount and the original fifth
 * stack argument.  The bridge owns only the store handle, the guest buffer and
 * the temporary stream; it never frees a resource private buffer and never
 * changes the factory cache/refcount.
 *
 * This is a native CPU file bridge for LMT only.  Missing/unsupported/bad
 * native data returns 0 (NOTREADY); there is no compressed ARC, inflate,
 * virtual RomFS or new namespace fallback, and no RootReady/GPU/queue claim.
 */
#ifndef MHGU_VITA_NATIVE_RESOURCES_H
#define MHGU_VITA_NATIVE_RESOURCES_H

#include <stdbool.h>

/* One-shot boot installation: preflights every original entry and the
 * _Znwj/_ZdlPv pair, registers the detour and hooks 0xdca65c.  Returns false
 * (nothing installed) when any required original function is unavailable. */
bool native_resources_install(void);

#endif /* MHGU_VITA_NATIVE_RESOURCES_H */

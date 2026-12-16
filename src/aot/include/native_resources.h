/* Boot resource hooks for the ARC factory, stream Read, rTexture Load and
 * low texture destruction. The factory hook at 0xdca65c acts only at the
 * original ARC loader return address 0xd3a7c0. Other callers are run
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
 * SPK and pinned ADPCM use the borrowed stream Read hook. Single-level TTX uses a scoped
 * texture binding. Other boot streams require the pinned kind 7 catalog
 * subset and the original loader's own return value. Missing or unsupported
 * native data returns 0 (NOTREADY); there is no compressed ARC, inflate,
 * virtual RomFS or new namespace fallback, and no RootReady/GPU/queue claim.
 */
#ifndef MHGU_VITA_NATIVE_RESOURCES_H
#define MHGU_VITA_NATIVE_RESOURCES_H

#include <stdbool.h>

/* Preflight original entry points and install once during boot. */
bool native_resources_install(void);

#endif /* MHGU_VITA_NATIVE_RESOURCES_H */

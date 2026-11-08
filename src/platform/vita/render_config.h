/* The one place the render target's memory-affecting parameters are decided.
 *
 * MSAA is OFF, deliberately and permanently until the VRAM ledger says otherwise.  The reason is arithmetic
 * against the measured device budget (112 MiB of CDRAM, from the crash dump's BUDGET_INFO note):
 *
 *   960 x 544 x 4 bytes = 2.09 MB per surface
 *   MSAA 4x turns every one of those surfaces into 4x that size:
 *     colour 2.09 -> 8.36 MB, depth 2.09 -> 8.36 MB, so one colour+depth pair costs 16.7 MB instead of 4.2 MB
 *   with a 16 MiB reserve the texture budget is 96 MiB; at 4x MSAA the same reserve becomes ~30 MiB and the
 *   texture budget drops to ~82 MiB, which is below the heaviest modelled scene (84.0 MB).
 *
 * So a multisampled target does not "cost a bit more": it pushes the texture budget under the requirement.
 * Anything that wants MSAA must first re-measure the real reserve (free CDRAM delta across ngx_start) and
 * update docs/vita-resource-budget.md; changing this constant alone is not enough.
 *
 * The fragment programs are compiled with the same mode because a multisampled render target rejects a
 * fragment program built for SCE_GXM_MULTISAMPLE_NONE and vice versa -- the two must agree.
 */
#ifndef MHGU_RENDER_CONFIG_H
#define MHGU_RENDER_CONFIG_H

#include <psp2/gxm.h>

/* Order 0 = no multisampling.  Every render target and every fragment program in this port uses this value. */
#define MHGU_RENDER_MSAA SCE_GXM_MULTISAMPLE_NONE

/* Native frame size: the Vita display panel, matching the game's own 16:9 output. */
#define MHGU_RENDER_WIDTH 960u
#define MHGU_RENDER_HEIGHT 544u

/* Bytes one surface of the above size occupies, and what a colour+depth pair costs at the current MSAA mode. */
#define MHGU_RENDER_SURFACE_BYTES (MHGU_RENDER_WIDTH * MHGU_RENDER_HEIGHT * 4u)
#define MHGU_RENDER_PAIR_BYTES (2u * MHGU_RENDER_SURFACE_BYTES)

#endif /* MHGU_RENDER_CONFIG_H */

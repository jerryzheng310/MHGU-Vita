/* Glyph observation seam: observe only, never render.
 *
 * The glyph/particle draw reaches the host through the existing
 * nvnCommandBufferDrawElementsBaseVertex entry from exactly two reviewed guest return
 * addresses inside the original consumer 0xdbe9c8 (MHGU 1.4.0 main addresses):
 *   - the per-command flush  0xdbf734 blx r6  -> LR 0xdbf738;
 *   - the merged-batch flush 0xdc039c blx r7 -> LR 0xdc03a0.
 * Both cells are the GOT 0x1a41810 -> 0x1b1fcd8 entry (nvnCommandBufferDrawElementsBaseVertex);
 * the plain nvnCommandBufferDrawElements cell is never loaded by this consumer.  This module
 * installs no fnhook of its own: the observation point is that existing HLE entry, and nvn.c
 * decides the LR gate.  The 2D consumer seam at LR 0xdc0150 (nvnCommandBufferDrawArrays) stays
 * exactly as title_gui_capture.* documents it and is not touched, widened or re-gated here.
 *
 * Command body.  The record the original draw consumes is the same command-body shape the 2D
 * seam reviewed (docs/formats/title-font-resident.md): +0xc mode descriptor, +0x10 the
 * vertex/index map (its +0 first-stream buffer record, its +0x28 index-buffer record, and
 * +0x20 in both cases the NVNbuffer guest pointer), +0x14 count, +0x18 first index, +0x1c
 * baseVertex.  Which register holds it differs per LR and is proven from the disassembly:
 *   - at 0xdbf738 it is R11: the straight-line block 0xdbf6dc..0xdbf734 reads [r11+0xc],
 *     [r11+0x10], [r11+0x18] and [r11+0x1c] and writes no r11; R11 is callee-saved across the
 *     0xdbf704 blx (BufferGetAddress) inside that block.
 *   - at 0xdc03a0 it is R6: 0xdc0344/0xdc0354/0xdc0368/0xdc0370 read [r6+0x18], [r6+0x10],
 *     [r6+0x1c] and [r6+0x18], and 0xdc02b4 reads [r6+0xc] for the mode; R6 is callee-saved
 *     across the 0xdc0360 blx.  R11 must NOT be used there: 0xdc0294 ldr r11,[r5,#4] already
 *     reloaded it with the next record that broke the merge, so R11 names a different batch.
 * nvn.c passes the register this proof selects; the observer never re-derives it.
 *
 * What the observer is.  A pure, host-side record of what the two LRs actually consumed.  It
 * writes no guest byte, calls no GXM, creates no NVN or GXM object, decodes no index buffer,
 * applies no primitive restart, renders nothing and changes no caller's return value, tally or
 * span note.  Its own mutex protects only its own counters; the copied TitleGuiLiveState was
 * produced by nvn.c under the NVN g_lock and is already released by the time this observer runs,
 * so no log line is ever emitted inside that lock.
 *
 * Counters and log.  Counting classifies by LR, by primitive mode (fixed histogram, modes above
 * the last bucket share one "other" bucket), by whether the recording is clean
 * (recording != 0 && recording_failed == 0) and by whether the copied IA layout is exactly
 * IAGPUParticle: the first five packed attribute words {0x22, 0x18025, 0x2002c, 0x30013,
 * 0x3800a}, the remaining eleven words zero, and stream-0 stride 32.  That classification is a
 * label only: it is never a gate, and nothing here refuses, accepts or drops a draw.
 * The log is rate-limited to the first 4 observations and then every 64th, and reports the raw
 * draw arguments, the live-state flags, the bound program guest, the attribute count with the
 * first five IA words, the stream-0 stride/divisor, the stream-0 VB source receipt
 * (base/size/resolved) and the sampler-receipt validity flag, followed by the counter snapshot.
 *
 * Evidence value.  This is the input for a later self-written GXP and for one device run: which
 * program is really bound, whether the live IA really is IAGPUParticle, what the consumed VB/IB
 * spans and baseVertex actually are, and whether the recording is clean at the glyph draw.  It
 * claims no program identity, no CB content, no PS bank and no device acceptance.
 */
#ifndef MHGU_VITA_TITLE_GLYPH_CAPTURE_H
#define MHGU_VITA_TITLE_GLYPH_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

#include "title_gui_capture.h" /* TitleGuiLiveState, TITLE_GUI_ATTRIB_COUNT, TITLE_GUI_STREAM_COUNT */

/* The two reviewed glyph return addresses (see the header comment).  No other LR is observed. */
#define TITLE_GLYPH_LR_FLUSH 0xDBF738u
#define TITLE_GLYPH_LR_MERGED 0xDC03A0u

/* IAGPUParticle's runtime IA: 5 packed attribute words, the other 11 of the live 16 zero, and
 * stream-0 stride 32.  Static derivation in docs/formats/title-font-resident.md. */
#define TITLE_GLYPH_IA_PARTICLE_WORDS 5u
#define TITLE_GLYPH_IA_STRIDE0 32u

/* One-time opening of the observation gate.  There is nothing to preflight and no hook to
 * register, so this cannot fail; it clears the counters on the first call and a repeated call
 * returns true without clearing them again (the recorded evidence is never thrown away).
 * Intended to run on the boot thread before guest threads exist. */
bool title_glyph_capture_install(void);

bool title_glyph_capture_installed(void);

/* Called only from the nvnCommandBufferDrawElementsBaseVertex HLE when its guest LR is exactly
 * TITLE_GLYPH_LR_FLUSH or TITLE_GLYPH_LR_MERGED.  cmd_buffer/mode/type/count/index_buffer/
 * base_vertex are the raw guest call arguments (index_buffer is the full 64-bit stack pair,
 * count and base_vertex keep their signed meaning); lr is the return address that selected the
 * observation.  `state` is the value-only live state nvn.c copied under g_lock, and may be NULL
 * or carry valid = 0 when the command buffer could not be read -- the observation is still
 * recorded.  The function only updates its own counters under its own lock and logs after
 * releasing it; it writes no guest memory, calls no GXM, and returns nothing. */
void title_glyph_capture_observe_draw_elements(uint32_t cmd_buffer, uint32_t mode, uint32_t type,
                                               int32_t count, uint64_t index_buffer,
                                               int32_t base_vertex, uint32_t lr,
                                               const TitleGuiLiveState *state);

#endif /* MHGU_VITA_TITLE_GLYPH_CAPTURE_H */

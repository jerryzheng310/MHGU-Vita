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

#include "title_gui_capture.h"   /* TitleGuiLiveState, TITLE_GUI_ATTRIB_COUNT, TITLE_GUI_STREAM_COUNT */
#include "../../platform/vita/title_font_atlas.h" /* TitleFontAtlasBinding, title_font_atlas_lookup */

/* The two SPK programs this round renders.  Their two vertex stages are byte-identical (1144 B,
 * SHA 22949659f356643d...) and their two fragment stages are semantically identical because that
 * shared vertex stage pins v1.rgb = 0 and v2.rgb = 1, so one self-written GXP pair covers both
 * (evidence title-spk-glyph-programs-v1 and title-glyph-remaining-sass-v1). */
#define TITLE_GLYPH_PROGRAM_PARTICLE 547u
#define TITLE_GLYPH_PROGRAM_PARTICLE_HDR 6240u

/* The three constant blocks a glyph draw consumes, in floats: the two vertex banks
 * (CBGPUParticleTex 48 B, CBViewProjection 432 B) and the fragment bank (CBHDRFactor 16 B). */
#define TITLE_GLYPH_PARTICLE_FLOATS 12u
#define TITLE_GLYPH_VIEW_PROJ_FLOATS 108u
#define TITLE_GLYPH_HDR_FLOATS 4u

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

/* ---------------------------------------------------------------------------
 * Issue side: the same two LRs, now also a render candidate.
 *
 * What a TitleGlyphIssue is.  The observer resolves, at the exact draw and while the original
 * consumer scope is still live, everything a native glyph draw needs, and hands it to the issue
 * sink as a borrowed value.  It is the original-semantic candidate only: it is not a draw, not a
 * GPU binding and not device acceptance, and the sink must not retain the pointer.
 *
 * Identity, in the order it is proven (every step fail-closed, never a guess):
 *   - the live consumer scope (title_gui_capture_current_consumer) supplies the renderer and its
 *     one-frame queue interval, read with the reviewed rule (slot = [renderer+0x33f4c] ^
 *     [renderer+0x1f], base = [renderer+0x43bb10+slot*4], count = [renderer+0x43bb18+slot*4]);
 *     queue_begin is the frame identity the sink uses to interleave glyph and 2D issues in one
 *     ordered queue.  A missing or unreadable scope leaves queue_begin 0 and refuses;
 *   - [command+0xc] is the binding record (its word 0 bits 21..28 are the primitive mode the
 *     draw passed, 0xdbf6e8/0xdc0338) and [record+8] is the live SPK program; the SPK index is
 *     (program - (meta+0x4028)) / 0x48 with exact divisibility, over the reviewed root SPK chain
 *     GOT 0x1a41b88 -> cell 0x2326afc -> [manager+0x4313c] -> [root+0x90] -> meta;
 *   - the program's immutable words (0x800002 / 0x401002), its binding count 5, its relocated
 *     desc/ID pool pointers (desc index 1250, ID index 2156), the five descriptor words and the
 *     five MFX IDs (0x2f6 CBGPUParticleTex, 0x16f CBViewProjection, 0x177 CBHDRFactor,
 *     0x17b SSLinear, 0x33c tBaseMap), the 16-byte key record of that index, [program+0x38] + 8
 *     == the program bound at the draw, and [program+0x3c]'s IA equal to the IAGPUParticle
 *     layout AND to the live state copied at this draw;
 *   - the three constant blocks through the reviewed read rule (record+0xc+4*((w0>>6)&0x3ff),
 *     address &~0xf, declared length >= the bytes read); a float is accepted only when every
 *     value this shader actually reads is finite.  The 432-byte block is still copied whole,
 *     because the original reads the same memory, including the bytes this program never
 *     touches;
 *   - the sampled low: the reviewed consumer path 0xdc1f9c reads the texture descriptor's w0 as
 *     `low slot = w0>>16` and `sampler slot = (w0>>6)&0x3ff` and dereferences
 *     [record+0xc+4*slot] unbounded (0xdc1fa4..0xdc1fb0).  For this program family w0 is
 *     0x01b00000, i.e. low slot 432 and sampler slot 0 -- an index space far above the program's
 *     binding count of 5, so the only bounds this build asserts are the 10-bit field itself,
 *     a successful 32-bit guest read, the low's vptr being exactly 0x19914a8 and a live
 *     title_font_atlas_lookup hit for that low.  A wrong array therefore cannot render a wrong
 *     texture: it fails closed, counted;
 *   - the consumed spans: the stream-0 vertex chain command+0x10 -> [map+0] -> [+0x20] with the
 *     live bind address and size (as the 2D seam proves them), the index-buffer record at
 *     [map+0x28] whose declared size must cover the drawn count, and the raw baseVertex.
 *
 * What the sink gets.  Exactly the fields below, all values.  `atlas` is the live atlas binding
 * whose descriptor the draw samples; it is borrowed under the font atlas' own contract (valid
 * until the frame owner's collect after the real GPU finish).  `state` is the same live state
 * the 2D path receives, so the sink can apply its own reviewed fixed-function, viewport,
 * scissor and sampler predicates without re-reading anything.
 * ------------------------------------------------------------------------- */
typedef struct TitleGlyphIssue {
    uint32_t renderer;                 /* r0 of the live 0xdbe9c8 consumer scope */
    uint32_t cmd_buffer;               /* [renderer+0x94] as the scope recorded it */
    uint32_t command;                  /* the command body this LR consumed */
    uint32_t lr;                       /* TITLE_GLYPH_LR_FLUSH or TITLE_GLYPH_LR_MERGED */
    uint32_t queue_begin;              /* the frame's sorted queue base; frame identity */
    uint32_t queue_end;
    uint32_t sequence;                 /* +1 per published glyph issue (wraps at 2^32) */
    uint32_t program_index;            /* TITLE_GLYPH_PROGRAM_PARTICLE or ..._HDR */
    uint32_t record;                   /* [command+0xc], the live binding record */
    uint32_t prog;                     /* [record+8], the live SPK program record */
    uint32_t binding_bound;            /* [program+0x44], proven 5 for this family */
    uint32_t low_record;               /* [record+0xc+4*432]: the NVNtextureLow guest pointer */
    uint32_t sampler_record;           /* [record+0xc+4*0]; 0 when that slot does not name the
                                        * live sampler receipt, which does not refuse the draw */
    uint32_t sampler_matched;          /* the descriptor's sampler slot named that receipt */
    uint32_t low_id;                   /* [low_record+0x34], unmodified */
    uint32_t sampler_id;               /* [sampler_record+0x30], only when sampler_matched */
    uint32_t mode;                     /* the NVN mode word the draw passed */
    uint32_t type;                     /* the NVN index type word; 1 is u16 */
    uint32_t count;                    /* the raw index count of this draw */
    uint32_t base_vertex;              /* the raw baseVertex, non-negative when published */
    uint32_t ib_address;               /* the 32-bit address the draw indexes from */
    uint32_t ib_record;                /* [command+0x10 + 0x28], the index buffer record */
    uint32_t ib_size;                  /* [ib_record+0x14], its declared size */
    uint32_t vb_address;               /* the captured stream-0 bind address */
    uint32_t vb_size;                  /* the checked span of that source */
    float particle[TITLE_GLYPH_PARTICLE_FLOATS];   /* CBGPUParticleTex, 48 bytes */
    float view_proj[TITLE_GLYPH_VIEW_PROJ_FLOATS]; /* CBViewProjection, 432 bytes */
    float hdr[TITLE_GLYPH_HDR_FLOATS];             /* CBHDRFactor, 16 bytes */
    TitleFontAtlasBinding atlas;       /* the live atlas entry this draw samples */
    TitleGuiSamplerReceipt sampler;    /* the live sampler receipt; required to be valid */
    TitleGuiLiveState state;           /* the same live state the 2D sink receives */
} TitleGlyphIssue;

/* Called on the consuming host thread, synchronously from the draw, with the issue borrowed
 * only for the call.  It must not write guest memory; the observer writes none either. */
typedef void (*TitleGlyphIssueSink)(const TitleGlyphIssue *issue);

/* Install the render sink.  NULL clears it, which returns this unit to pure observation: with no
 * sink nothing is parsed beyond the counters and nothing is ever rendered.  The intended caller
 * is the boot path (title_gui_present registers its own sink before guest threads exist).
 * Observation itself never depends on a sink being present. */
void title_glyph_capture_set_issue_sink(TitleGlyphIssueSink sink);

/* Why a glyph draw did not reach the sink.  Every counter is independent and only ever
 * increases; `published` counts the issues handed to the sink. */
typedef struct TitleGlyphStats {
    uint32_t published;
    uint32_t no_sink;
    uint32_t candidate_other;   /* a reviewed glyph program this round does not render */
    uint32_t program_unknown;   /* a program that is not one of the reviewed glyph candidates */
    uint32_t scope_missing;     /* no live 0xdbe9c8 consumer scope or unreadable queue interval */
    uint32_t state_missing;     /* no clean recording / no live program in the copied state */
    uint32_t identity_refused;  /* SPK chain, descriptors, IDs, key, IA or wrapper mismatch */
    uint32_t draw_refused;      /* mode, index type, count, baseVertex or address shape */
    uint32_t span_refused;      /* vertex or index span could not be proven */
    uint32_t cb_refused;        /* a constant block was unreadable or carried a non-finite read */
    uint32_t texture_refused;   /* low slot, low vptr, the live atlas lookup, or no live sampler
                                 * receipt for this draw (there would be nothing to bind) */
    uint32_t sink_reentered;    /* a draw from inside the sink: refused, never recursed */
} TitleGlyphStats;

void title_glyph_capture_get_stats(TitleGlyphStats *out);

#endif /* MHGU_VITA_TITLE_GLYPH_CAPTURE_H */

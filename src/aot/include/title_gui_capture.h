/* Raw capture of the original textured GUI quad, without GXM or frames.
 *
 * The bridge covers two original guest entries.  It scopes 0xc4feb4 only when
 * the caller is the texture draw (LR 0xc4fe48, r0 = GUI object, r1 = GUI ctx,
 * [ctx+4] = original draw context), then observes 0xb3eff4 only for that draw
 * context (LR 0xc50238, r1 = 4, r2 = 0).  Both detours call the original.
 *
 * A snapshot is published only after the original submit returned and its
 * ctx+0x6c draw serial advanced by exactly one.  Every guest read goes through
 * mhgu_aot_read with an explicit uint64 span check.  Unknown layouts reject the
 * snapshot: the reviewed ring flag/cell/vertex offset, TGUI 0xb18, the
 * rTexture vptr 0x19936dc, its nonzero +0xd0 equal to draw ctx+0x2054, and the
 * original c4ec94..c4eca4 matrix address are all required.  The four 24-byte
 * vertices, the 64-byte matrix and the six CBGUICoord floats are opaque raw
 * values; no colour, projection, endianness or matrix multiplication is
 * guessed.  The coord buffer is read only when the original DTI entry+4 bit 2
 * (0x4) is set, and a failed read rejects the snapshot instead of publishing a
 * partial one.
 *
 * Capture scope is TLS and bounded to four nested calls.  A deeper call sets an
 * independent overflow marker for its whole subtree, so its submits are
 * rejected and never fall back to the parent scope.
 *
 * The sink runs on the host thread that executed the original submit, inside
 * that same host call.  Its snapshot and all pointers are borrowed only for the
 * callback; guest_* fields are guest addresses, never host pointers.  Sink
 * installation is expected before guest threads exist.
 */
#ifndef MHGU_VITA_TITLE_GUI_CAPTURE_H
#define MHGU_VITA_TITLE_GUI_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

/* The original 24-byte GUI vertex: x/y/z, packed colour, u/v.  packed_color
 * and the float bit patterns are copied verbatim. */
typedef struct TitleGuiVertex {
    float x;
    float y;
    float z;
    uint32_t packed_color;
    float u;
    float v;
} TitleGuiVertex;

typedef struct TitleGuiSnapshot {
    uint32_t guest_gui;      /* r0 at 0xc4feb4 */
    uint32_t guest_gui_ctx;  /* r1 at 0xc4feb4 */
    uint32_t guest_draw_ctx; /* [gui_ctx+4], r0 at 0xb3eff4 */
    uint32_t guest_texture;  /* [[gui+0x104]+0x28] */
    uint32_t guest_low_texture; /* [guest_texture+0xd0], nonzero and == draw+0x2054 */
    uint32_t guest_vertices; /* ring base + ctx+0x138 offset */
    uint32_t vertex_base;    /* [[[0x1a38eb8]]+0xb0] ring vertex base */
    uint32_t vertex_offset;  /* ctx+0x138 == [gui+0xbc] */
    uint32_t guest_matrix;   /* [draw_ctx+0x18bc], c4ec94..c4eca4 path */
    uint32_t guest_coord;    /* [draw_ctx+0x18dc] when entry+4 bit 2 is set */
    uint32_t shader_selector; /* (ctx+0x168 >> 8) & 0xff, raw */
    uint32_t draw_serial;     /* ctx+0x6c before the original submit */
    uint32_t draw_serial_after; /* ctx+0x6c after the original submit */
    uint32_t serial_low;      /* draw_serial & 0x7fff, as the original packs it */
    uint32_t draw_state_raw;  /* raw ctx+0x54 before the original submit; not blend */
    uint32_t gui_flags56;     /* raw byte gui+0x56 (bit 0x40 selects non-matrix path) */
    bool has_matrix;          /* gui+0x56 bit 0x40 clear and all 64 bytes read */
    bool has_coord;           /* DTI entry+4 bit 0x4 set and all 24 bytes read; else rejected */
    TitleGuiVertex vertices[4];
    float matrix[16];         /* raw 64 bytes, no conversion */
    float coord[6];           /* raw six floats, no conversion */
    uint32_t sequence;        /* +1 per published snapshot (wraps modulo 2^32) */
} TitleGuiSnapshot;

/* Called on the original submit's host thread.  Must not write guest memory. */
typedef void (*TitleGuiCaptureSink)(void *user, const TitleGuiSnapshot *snapshot);

/* One-shot installation: preflight both entries, register both detours, then
 * install both hooks or roll back the one already installed.  sink may be NULL. */
bool title_gui_capture_install(TitleGuiCaptureSink sink, void *user);

/* Replace the sink.  Intended for boot before guest threads start. */
void title_gui_capture_set_sink(TitleGuiCaptureSink sink, void *user);

bool title_gui_capture_installed(void);

#endif /* MHGU_VITA_TITLE_GUI_CAPTURE_H */

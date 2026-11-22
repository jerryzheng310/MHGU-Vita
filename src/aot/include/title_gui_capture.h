/* Original textured GUI quad: submit observation at 0xb3eff4 and consumption observation at
 * 0xdbe9c8.  Both ends of the original path are observed independently; this module does not
 * pair them, replace them or enable them.
 *   - scope 0xc4feb4 (only LR 0xc4fe48, r0 = GUI, r1 = GUI ctx, [ctx+4] = draw ctx);
 *   - submit 0xb3eff4 (only LR 0xc50238, r1 = 4, r2 = 0) for that same draw ctx;
 *   - consumer 0xdbe9c8 (only LR 0xdbe718, r0 = renderer, [renderer+0x94] = cmd buffer),
 *     whose exact command dispatch reaches nvnCommandBufferDrawArrays with LR 0xdc0150.
 * Every detour runs the original function.  Nothing here creates a frame, a GXM object or
 * an NVN translation, and no callback is installed by this header.
 *
 * Snapshot side.  After the original submit returned, ctx+0x6c (draw serial) and ctx+0x40
 * (queue count) must both have advanced by exactly one and ctx+0x3c (queue base) must be
 * unchanged.  The 8-byte queue entry at queue_base + old_count*8 is read only then, so its
 * word 1 is the command pointer b3f0fc writes and word 0 is the original sort key.  The slot
 * is never read before the submit and no stale generation is retained.  The sort key is not a
 * submission order.  The first 0x1c bytes of the command are read and kept only when kind
 * bits16..19 are 0, command word 0 bits 0..14 carry the same serial low 15 bits, and command
 * +0x14/+0x18 are 4/0.  The vertex, texture and low-texture identities stay the reviewed
 * ones: tag [draw+0x1d8] must be exactly 0xd7376b18 and the selector must be 1, the value
 * c4fd88 reads through GOT 0x1a3efb4 -> 0x1992628 +4 (the second TGUI/VS-PS_GUI_Texture
 * pass).  The texture object is still required to have vptr 0x19936dc and a nonzero +0xd0
 * equal to draw+0x2054.
 *
 * Matrix and coord.  Both original writer paths into draw+0x18bc are copied: 0xc4eb9c when
 * gui+0x56 bit 0x40 is clear (it applies the z offset) and 0xc3e3b0 when the bit is set (no z
 * offset).  The 64 bytes are the original's current writer copy, not proof that an execution
 * side has been bound to it.  The six CBGUICoord floats at draw+0x18dc are still read only
 * when the original DTI entry + 4 bit 0x4 requests them, and a failed read rejects the whole
 * snapshot rather than publishing a partial one.  Colours, blend state and the UV shader are
 * not derived here.
 *
 * Issue side.  The consumer scope is TLS, bounded to four nested calls and never borrowed
 * from a parent.  At the original LR the renderer's one-frame queue interval is read exactly
 * as the original does at 0xdbea08..0xdbea4c: slot = (u32 [renderer+0x33f4c]) ^
 * (u8 [renderer+0x1f]), only 0 or 1 accepted; queue_begin = [renderer+0x43bb10+slot*4];
 * item count = [renderer+0x43bb18+slot*4]; queue_end = queue_begin + count*8 computed in
 * u64.  An unread, empty or overflowing interval rejects the issue.  The queue is not
 * scanned and the command pointer is not treated as a queue-slot address.  This interval is
 * the original frame's sort input for a future composer; cross-frame ownership is not part
 * of this module.  A TitleGuiIssue reports only the original-semantic candidate: renderer,
 * cmd buffer, command pointer, the seven raw words and their serial low 15 bits,
 * mode/first/count and that interval, plus its own sequence counter.  It carries no
 * recorded-snapshot, GUI or texture association and does not claim a match.  It is not by
 * itself GUI success or a GPU draw.
 *
 * Texture 2D side.  title_gui_capture_texture2d() is valid only while the issue sink is
 * borrowing the exact TitleGuiIssue pointer it received.  It re-reads that command, follows
 * the live original record/program and root SPK metadata, accepts only the four reviewed
 * GUI Texture 2D variants, and copies their original constant-buffer values into the
 * caller's own TitleGuiTexture2D.  A rejected call leaves the output untouched.  It does
 * not write guest memory, install a hook, create GXM/NVN objects, translate a draw, or
 * claim that a live NVN shader bind or GPU draw was verified.
 */
#ifndef MHGU_VITA_TITLE_GUI_CAPTURE_H
#define MHGU_VITA_TITLE_GUI_CAPTURE_H

#include <stdbool.h>
#include <stdint.h>

/* The original command body is allocated as 0x20 bytes; only the reviewed first 0x1c bytes
 * are read and checked, because the command ABI ends at command+0x18. */
#define TITLE_GUI_COMMAND_WORDS 7u

/* The original 24-byte GUI vertex: x/y/z, packed colour, u/v.  packed_color and the float
 * bit patterns are copied verbatim. */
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
    uint32_t guest_texture_tag; /* [draw_ctx+0x1d8], exactly 0xd7376b18 when published */
    uint32_t guest_vertices; /* ring base + ctx+0x138 offset */
    uint32_t vertex_base;    /* [[[0x1a38eb8]]+0xb0] ring vertex base */
    uint32_t vertex_offset;  /* ctx+0x138 == [gui+0xbc] */
    uint32_t guest_matrix;   /* [draw_ctx+0x18bc]; see matrix_writer */
    uint32_t guest_coord;    /* [draw_ctx+0x18dc] when entry+4 bit 2 is set */
    uint32_t shader_selector; /* (ctx+0x168 >> 8) & 0xff, exactly 1 */
    uint32_t matrix_writer;  /* 0xc4eb9c (z offset) or 0xc3e3b0 (no z offset) */
    uint32_t draw_serial;    /* ctx+0x6c before the original submit */
    uint32_t draw_serial_after; /* ctx+0x6c after; exactly before + 1 */
    uint32_t serial_low;     /* draw_serial & 0x7fff, as the original packs it */
    uint32_t draw_state_raw; /* raw ctx+0x54 before the original submit; not blend */
    uint32_t gui_flags56;    /* raw byte gui+0x56 (bit 0x40 selects the matrix writer) */
    uint32_t queue_base;     /* [ctx+0x3c] before the original submit */
    uint32_t queue_entry;    /* queue_base + old_count*8, the slot written by the submit */
    uint32_t queue_count;    /* ctx+0x40 before the original submit */
    uint32_t queue_count_after; /* ctx+0x40 after; exactly before + 1 */
    uint32_t queue_sort_key; /* queue entry word 0 read after the original submit */
    uint32_t guest_command;  /* queue entry word 1 read after; b3f0fc wrote the body pointer */
    uint32_t command_words[TITLE_GUI_COMMAND_WORDS]; /* first 0x1c bytes after the submit */
    bool has_matrix;         /* [draw+0x18bc] nonzero and all 64 bytes read */
    bool has_coord;          /* DTI entry+4 bit 0x4 set and all 24 bytes read */
    TitleGuiVertex vertices[4];
    float matrix[16];        /* raw 64 bytes, no conversion; current writer copy only */
    float coord[6];          /* raw six floats, no conversion */
    uint32_t sequence;       /* +1 per published snapshot (wraps modulo 2^32) */
} TitleGuiSnapshot;

/* A consumer-side candidate observation of the original draw command.  It is emitted on the
 * consuming host thread from the reviewed LR only; it is not matched to a snapshot and is
 * not evidence of GUI success or a GPU draw. */
typedef struct TitleGuiIssue {
    uint32_t renderer;       /* r0 at 0xdbe9c8 */
    uint32_t cmd_buffer;     /* [renderer+0x94] captured before the original consumer ran */
    uint32_t command;        /* r11 at 0xdc014c, the command body pointer */
    uint32_t mode;           /* r1 at 0xdc014c */
    uint32_t first;          /* r2 at 0xdc014c; exactly 0 */
    uint32_t count;          /* r3 at 0xdc014c; exactly 4 */
    uint32_t command_words[TITLE_GUI_COMMAND_WORDS]; /* re-read at consumption */
    uint32_t serial_low;     /* command word 0 bits 0..14 */
    uint32_t queue_begin;    /* [renderer+0x43bb10+slot*4], original one-frame queue base */
    uint32_t queue_end;      /* queue_begin + item_count*8, computed in u64; nonempty */
    uint32_t sequence;       /* +1 per emitted issue (wraps modulo 2^32) */
} TitleGuiIssue;

/* The UV interpretation of the original PS_GUI_Texture variant.  These are the only three
 * modes the reviewed GUI evidence covers. */
#define TITLE_GUI_UV_BASIC 0u
#define TITLE_GUI_UV_WRAP 1u
#define TITLE_GUI_UV_CLAMP 2u

/* An owned, value-only copy of the original GUI Texture 2D constants.  It is produced only
 * by title_gui_capture_texture2d() from the exact live issue; it is not a draw, a GPU
 * binding, or a texture record. */
typedef struct TitleGuiTexture2D {
    uint32_t program_id;    /* reviewed SPK program index: 3688, 2952, 2550 or 4035 */
    uint32_t uv_mode;       /* TITLE_GUI_UV_BASIC / WRAP / CLAMP */
    float matrix[16];       /* CBGUIMatrix fGUIMatrix, all 64 original bytes */
    float world[4];         /* CBGUIGlobal fGUIWMatrix first 16 bytes */
    float proj[4];          /* CBViewProjection bytes +0x118,+0x11c,+0x128,+0x12c */
    float inv_size[2];      /* CBGUICoord +0x10,+0x14 */
    float uv_rect[4];       /* CBGUICoord +0x0,+0x4,+0x8,+0xc: lo_u,lo_v,hi_u,hi_v */
    float scale[4];         /* CBGUIColor fGUIColorScale; unity when no colour variant */
    float ambient[4];       /* CBGUIColor fGUIAmbientColor; zero when no colour variant */
} TitleGuiTexture2D;

/* Called on the original submit's host thread, after the original returned.  Must not write
 * guest memory.  The snapshot and its pointers are borrowed only for the callback. */
typedef void (*TitleGuiCaptureSink)(void *user, const TitleGuiSnapshot *snapshot);

/* Called on the consuming host thread when the original LR's candidate command and queue
 * interval were read.  Must not write guest memory.  The issue is borrowed only for the
 * callback. */
typedef void (*TitleGuiIssueSink)(void *user, const TitleGuiIssue *issue);

/* One-shot installation: verify the original instruction words, require all three entries to
 * be recompiled functions with no existing hook, register the detours, then install all three
 * hooks or roll back the ones already installed.  Both sinks may be NULL; they share user.
 * Intended to run before guest threads exist. */
bool title_gui_capture_install(TitleGuiCaptureSink sink, TitleGuiIssueSink issue_sink, void *user);

/* Replace the snapshot sink (and the shared user).  The issue sink is left unchanged. */
void title_gui_capture_set_sink(TitleGuiCaptureSink sink, void *user);

/* Replace the issue sink without changing the shared user. */
void title_gui_capture_set_issue_sink(TitleGuiIssueSink issue_sink);

bool title_gui_capture_installed(void);

/* Called only from the nvnCommandBufferDrawArrays HLE when its guest LR is exactly 0xdc0150.
 * Arguments are guest cmd buffer, mode, first, count and the original command pointer R11.
 * This function only reads guest memory and reports that candidate; it never matches it to a
 * snapshot, never writes guest memory and never changes the caller's return value or
 * counters. */
void title_gui_capture_observe_draw_arrays(uint32_t cmd_buffer, uint32_t mode, uint32_t first,
                                           uint32_t count, uint32_t command);

/* Called only synchronously from inside the issue sink, passing the exact TitleGuiIssue
 * pointer that sink received.  Rejects a copied or stale issue, an unknown key/program, a
 * non-reviewed NVN state, and every other original GUI path.  On success writes a complete
 * own-value copy to *out; on failure *out is untouched.  Never writes guest memory, never
 * retains a pointer after the sink returns, and is not a draw or GPU-bind claim. */
bool title_gui_capture_texture2d(const TitleGuiIssue *issue, TitleGuiTexture2D *out);

#endif /* MHGU_VITA_TITLE_GUI_CAPTURE_H */

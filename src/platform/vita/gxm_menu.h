/* Full GXM on-screen menu: the one real GXM text path in the port.  C only, no C++ guard.
 *
 * gxm_menu_show borrows the context owned by the native_gxm provider, draws the message with
 * the precompiled GXP pair from debug_ui_gxp.h and the offline font mask from
 * res_screen_font.h, and holds the frame on screen until L+R+Start is pressed together
 * (edge-detected) or the frame budget runs out.  It unwinds exactly what it created and
 * leaves the provider's rings and context exactly as the next consumer expects them.
 *
 * Every character is folded to uppercase and must lie in 32..95 (printable ASCII); anything
 * else becomes a space, which breaks a glyph run.  At most 12 rows of at most 96 cells of
 * 10x22 pixels are laid out, starting at a fixed margin. */
#ifndef MHGU_GXM_MENU_H
#define MHGU_GXM_MENU_H

#include <stdbool.h>

typedef enum { GXM_MENU_SHOWN = 0, GXM_MENU_UNAVAILABLE = 1 } GxmMenuStatus;

/* True when one real sceCtrlPeekBufferPositive on port 0 reports the ORIGINAL skip buttons:
 * CIRCLE (the Switch A position, decide) or START (the Switch +).  No invented chord.  A failed
 * peek is logged once and counts as not held, never as held. */
bool gxm_menu_skip_held(void);

/* Draws up to 12 lines (nlines is clamped to 12, NULL lines count as empty) on a real GXM
 * frame, presented with sceGxmFinish + sceDisplaySetFrameBuf because the device refused the
 * display queue, and returns once the combo is pressed together or 600 frames have passed.
 * SHOWN means at least one frame was actually presented; UNAVAILABLE means a real setup
 * failure was logged (the console record is the message, exactly as in res_screen). */
GxmMenuStatus gxm_menu_show(const char *const *lines, unsigned int nlines);

/* Diagnostic v15 -- the ETC1-native verification display: etc1_data points at a fully
 * loaded, byte-exact ETC1 blob (level 0 first, the encoder's plain block stream) in
 * GPU-reachable memory; w/h are the converted level-0 dims; mip_count is 1 for this
 * build (the GPU-side ETC1 mip layout stays open until the render boundary lands).
 * The texture is initialised with sceGxmTextureInitSwizzled and
 * SCE_GXM_TEXTURE_FORMAT_ETC1_1BGR, drawn through the same GXP pair and font path as
 * gxm_menu_show, with label (folded like any menu text) naming the source member.
 * SHOWN means at least one frame with the texture was presented.  The GXM context
 * must be initialised with SCE_GXM_INITIALIZE_FLAG_EXTENDED_FORMAT, which ETC1
 * requires -- gxm_menu.c checks and reports this, never silently. */
GxmMenuStatus gxm_menu_show_etc1(const void *etc1_data, int w, int h,
                                 unsigned int mip_count, const char *label);

/* Diagnostic v26 -- the UBC pass-through probe: original Switch BC3 (DXT5) level-0
 * bytes displayed through the same pipeline as a UBC3_1BGR texture, no EXTENDED_FORMAT
 * gate (the SDK header lists UBC1/2/3 as user-accessible base formats).  SHOWN means
 * the bytes reached the screen through the GPU's own block decoder. */
GxmMenuStatus gxm_menu_show_ubc(const void *ubc_data, int w, int h, const char *label);

/* The native title-menu entry: reads the offline pack at pack_path and draws the original
 * menu with the same GXM setup, vertex format and per-draw uniform lifecycle as
 * gxm_menu_show, then holds the frame until L+R+Start is pressed together (edge-detected)
 * or the frame budget runs out.
 *
 * The pack is little-endian and self-describing:
 *   header 36 B: char[4]="MENU", u32 version=1, u32 screen_w, u32 screen_h, u32 tex_count,
 *                u32 quad_count, u32 tex_table_off(=36), u32 quad_table_off, u32 coord_mode(0)
 *   tex table  tex_count * 20 B: u32 width, height, format(0=BC1, 1=BC3, 2=RGBA8),
 *                payload_bytes, payload_off   (block-swizzled level 0, power-of-two dims)
 *   quad table quad_count * 48 B: f32 x,y,w,h; f32 u0,v0,u1,v1; u32 rgba(0xRRGGBBAA);
 *                u32 tex_index (0xFFFFFFFF = tint-only quad); u32 flags (bit0 = visible)
 *                (the named fields occupy bytes 0..43; 44..47 are package padding)
 *   payloads   the texture bytes the table's offsets point at
 * Quads arrive in ascending priority (a later quad covers an earlier one) and in the
 * authored 1280x720 screen pixels, so each corner is prescaled to the 960x544 target
 * (px = x*960/screen_w, py = y*544/screen_h) before the /543 and /959 vertex convention.
 *
 * Failure is never silent and never fatal: a missing file, a magic/version/coord_mode this
 * reader does not implement, a table or payload that runs past the end of the file, a
 * dimension that is not a power of two (the block-swizzle layout both the packer and this
 * reader assume), a quad naming a texture the pack does not carry, or a frame that would
 * submit more draws than the GXM parameter buffer carries all return GXM_MENU_UNAVAILABLE
 * with a console + aot.log line carrying the offending numbers.  No partial pack is drawn
 * and no substitute geometry is invented.
 *
 * The frame is OPERABLE: while it is up, the real port-0 control sample moves a cursor
 * through the pack's selectable quads (visible, at least 24x16 px, not a near-full-screen
 * backdrop -- the pack carries no item semantics, so the cursor is reported by quad index
 * only and no item name is ever invented), CROSS flashes the selected quad, and L+R+START
 * together leaves the menu and returns to the caller.  The interactive budget is 30 minutes
 * of vblanks, not the 10-second text budget. */
GxmMenuStatus gxm_menu_show_ui(const char *pack_path);

/* v238: ONE original screen on the caller's clock, through the FULL show path (no stage
 * window).  The boot screens are split by GUI root node offline -- title_flow.gui's roots
 * attention_bg / caution_bg / capcom_logo / caution2_bg are each one screen, a Polygon
 * backdrop plus its own textured quad -- so each is a self-contained pack shown here for
 * frame_budget vblanks.  This replaces the stage-window variant for the boot sequence: that
 * variant is the only renderer path never accepted on the device (every flow draw answered
 * 0x805b001f, a code absent from both the VitaSDK and Vita3K enums) while the full path draws
 * the title menu 25/25.  A zero frame_budget falls back to the default budget. */
GxmMenuStatus gxm_menu_show_ui_timed(const char *pack_path, unsigned int frame_budget);

/* A boot STAGE: draws only quads [first_quad, first_quad + quad_count) of the same pack as a
 * still (no cursor), for frame_budget vblank frames (~4 s = 240), and returns.  This is how a
 * multi-screen flow pack (the legal-warning / logo screens of eng/GUI/03_title/title_flow.gui,
 * two quads per stage in authored priority order) is shown one screen at a time.  A zero
 * frame_budget falls back to the 10-second text budget.  Failure is the same honest
 * UNAVAILABLE with a logged reason; a window outside the pack draws nothing and says so. */
GxmMenuStatus gxm_menu_show_ui_stage(const char *pack_path, unsigned int first_quad,
                                     unsigned int quad_count, unsigned int frame_budget);

#endif /* MHGU_GXM_MENU_H */

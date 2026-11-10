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

/* True when one real sceCtrlPeekBufferPositive on port 0 reports LTRIGGER+RTRIGGER+START all
 * set.  A failed peek is logged once and counts as not held, never as held. */
bool gxm_menu_combo_held(void);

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

#endif /* MHGU_GXM_MENU_H */

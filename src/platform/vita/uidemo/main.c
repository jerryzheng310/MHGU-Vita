/* P1D PSV single-screen demo: real pad -> semantic actions -> 960x544 HUD/menu.
 * It consumes src/input/hunter_input.c and src/ui/single_screen.c unchanged.
 * No second-screen dependency: the UI renders one RGBA framebuffer uploaded to
 * a vita2d texture each frame. L+R+START exits; 3600 frames is a safety stop.
 *
 * SDK conventions verified against the installed VitaSDK (disassembly of
 * libvita2d.a, headers in arm-wita-eabi/include):
 *  - vita2d_init() returns 1 on success (every exit path loads r0=1), so a
 *    zero return is the failure case.
 *  - vita2d_texture_get_stride() returns the row pitch in bytes (width
 *    rounded up to 4, times bytes-per-pixel of the format).
 *  - The buffer is byte order R,G,B,A per pixel (vita2d RGBA8 keeps R in the
 *    low byte on little-endian). GXM's 4-byte format NAMES list the 32-bit
 *    word's channels (A=most-significant byte ... R=least-significant byte),
 *    NOT the memory byte order: on the little-endian Vita the word
 *    A:MSB..R:LSB is stored as [R][G][B][A] in memory. So the R,G,B,A buffer
 *    matches SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR (0x0C000000, the identity
 *    swizzle, legacy name A8B8G8R8) - NOT U8U8U8U8_RGBA (0x0C002000).
 *    Verified independently, not from the RGBA8 macro: disassembly of
 *    libvita2d.a shows vita2d_create_empty_texture calls
 *    sceGxmTextureInitLinear with 0x0C000000 (ABGR), and across the whole
 *    library there are 23 references to ABGR and 0 to RGBA. vita2d renders
 *    correctly on-device using RGBA8() into these ABGR textures.
 *  - Before the CPU writes the next frame into the texture we must wait for
 *    the GPU to finish the previous frame (vita2d_wait_rendering_done, which
 *    blocks on sceGxmFinish), otherwise the upload races the render read.
 *  - The same wait must also run once after the LAST frame is presented and
 *    before vita2d_free_texture(fb): vita2d_free_texture performs no GPU sync
 *    (it goes straight to sceGxmDestroyRenderTarget + gpu_free), so freeing a
 *    texture the GPU is still sampling would be a use-after-free. vita2d_fini
 *    does call sceGxmFinish, but only after the texture is already freed.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/ctrl.h>
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <vita2d.h>

#include "../../../input/hunter_input.h"
#include "../../../ui/single_screen.h"

static void map_pad(const SceCtrlData *pad, HunterRawPad *raw) {
    unsigned held = 0;
    if (pad->buttons & SCE_CTRL_TRIANGLE) held |= HI_RAW_TRIANGLE;
    if (pad->buttons & SCE_CTRL_CIRCLE) held |= HI_RAW_CIRCLE;
    if (pad->buttons & SCE_CTRL_CROSS) held |= HI_RAW_CROSS;
    if (pad->buttons & SCE_CTRL_SQUARE) held |= HI_RAW_SQUARE;
    if (pad->buttons & SCE_CTRL_UP) held |= HI_RAW_UP;
    if (pad->buttons & SCE_CTRL_RIGHT) held |= HI_RAW_RIGHT;
    if (pad->buttons & SCE_CTRL_DOWN) held |= HI_RAW_DOWN;
    if (pad->buttons & SCE_CTRL_LEFT) held |= HI_RAW_LEFT;
    if (pad->buttons & SCE_CTRL_LTRIGGER) held |= HI_RAW_L;
    if (pad->buttons & SCE_CTRL_RTRIGGER) held |= HI_RAW_R;
    if (pad->buttons & SCE_CTRL_START) held |= HI_RAW_START;
    if (pad->buttons & SCE_CTRL_SELECT) held |= HI_RAW_SELECT;
    raw->held = held;
    raw->lx = ((float)pad->lx - 128.0f) / 128.0f;
    raw->ly = ((float)pad->ly - 128.0f) / 128.0f;
    raw->rx = ((float)pad->rx - 128.0f) / 128.0f;
    raw->ry = ((float)pad->ry - 128.0f) / 128.0f;
}

static unsigned pressed_mask(void) {
    unsigned mask = 0;
    for (int a = 0; a < HIA_COUNT; a++) {
        const HunterActionState *state = hunter_input_action((HunterAction)a);
        if (state != NULL && state->pressed) mask |= 1u << (unsigned)a;
    }
    return mask;
}

int main(void) {
    if (vita2d_init() == 0) {
        sceKernelExitProcess(1);
        return 1;
    }
    vita2d_pgf *font = vita2d_load_default_pgf();
    vita2d_texture *fb = vita2d_create_empty_texture_format(
        SS_WIDTH, SS_HEIGHT, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR);
    if (fb == NULL) {
        if (font != NULL) vita2d_free_pgf(font);
        vita2d_fini();
        sceKernelExitProcess(1);
        return 1;
    }
    vita2d_texture_set_filters(fb, SCE_GXM_TEXTURE_FILTER_POINT,
                               SCE_GXM_TEXTURE_FILTER_POINT);
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    hunter_input_init();
    single_screen_init();
    single_screen_set_hp(100, 100);
    single_screen_set_stamina(100, 100);
    {
        const int items[8] = {1, 2, 3, 4, 5, 6, 7, 8};
        single_screen_set_items(items);
    }

    SceCtrlData pad;
    memset(&pad, 0, sizeof(pad));
    pad.lx = 128;
    pad.ly = 128;
    pad.rx = 128;
    pad.ry = 128;
    for (int frame = 0; frame < 3600; frame++) {
        sceCtrlPeekBufferPositive(0, &pad, 1);
        hunter_input_set_context(single_screen_menu_open() ? HIC_MENU : HIC_FIELD);
        HunterRawPad raw;
        map_pad(&pad, &raw);
        hunter_input_update(&raw);
        const HunterActionState *move = hunter_input_action(HIA_MOVE);
        SingleScreenInput in;
        in.pressed = pressed_mask();
        in.lx = move != NULL ? move->x : 0.0f;
        in.ly = move != NULL ? move->y : 0.0f;
        single_screen_update(&in);
        single_screen_render();
        vita2d_wait_rendering_done(); /* GPU must be done reading before the CPU rewrites it */
        const unsigned char *rgba = single_screen_rgba();
        if (rgba != NULL) {
            unsigned stride = vita2d_texture_get_stride(fb); /* bytes per row */
            unsigned char *dst = (unsigned char *)vita2d_texture_get_datap(fb);
            for (int y = 0; y < SS_HEIGHT; y++) {
                memcpy(dst + (size_t)y * stride, rgba + (size_t)y * SS_WIDTH * 4,
                       SS_WIDTH * 4);
            }
        }
        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_draw_texture(fb, 0, 0);
        vita2d_draw_rectangle(0, SS_HEIGHT - 26, SS_WIDTH, 26,
                              RGBA8(0, 0, 0, 190));
        if (font != NULL) {
            vita2d_pgf_draw_text(font, 12, SS_HEIGHT - 8,
                                 RGBA8(220, 230, 245, 255), 0.8f,
                                 "PSV single-screen prototype  START menu  L/R sprint/dodge  dpad skills/field  L+R+START exit");
        }
        vita2d_end_drawing();
        vita2d_swap_buffers();
        if ((pad.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START)) ==
            (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START)) {
            break;
        }
    }
    vita2d_wait_rendering_done(); /* last frame may still be on the GPU; drain before freeing */
    if (font != NULL) vita2d_free_pgf(font);
    vita2d_free_texture(fb);
    vita2d_fini();
    sceKernelExitProcess(0);
    return 0;
}

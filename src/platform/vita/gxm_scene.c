/* UBC3 scene probe: real Switch MOD geometry + original BC block bytes through GXM.
 *
 * See gxm_scene.h for the question this answers and the pack layout.  The setup below is
 * the sequence src/platform/vita/gxm_menu.c already proved on hardware (provider start,
 * borrow, our own uncached blocks, patcher, the two precompiled debug-ui GXP programs,
 * 960x544 render target), plus the two things a 3D scene needs: a real depth surface and
 * a depth-tested draw of indexed meshes.
 *
 * Texture data comes straight out of the pack (level 0 of the original Switch BC bytes).
 * The layout is tried TWICE on purpose: `sceGxmTextureInitLinear` matches the bytes as
 * stored (block-linear), `sceGxmTextureInitSwizzled` matches a twiddled block order.  Both
 * rcs are logged, so the device readout says which one this hardware accepts; whichever
 * came back 0 is what the draw uses.
 */
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/sysmem.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "debug_ui_gxp.h"
#include "gxm_scene.h"
#include "native_gxm.h"
#include "render_config.h"

#define GS_W 960u
#define GS_H 544u
#define GS_FB_BYTES (GS_W * GS_H * 4u)
#define GS_DEPTH_W ((GS_W + SCE_GXM_TILE_SIZEX - 1u) & ~(SCE_GXM_TILE_SIZEX - 1u))
#define GS_DEPTH_H ((GS_H + SCE_GXM_TILE_SIZEY - 1u) & ~(SCE_GXM_TILE_SIZEY - 1u))
#define GS_DEPTH_BYTES (GS_DEPTH_W * GS_DEPTH_H * 4u) /* S8D24: 4 bytes per pixel */
#define GS_UBUF_BYTES 0x4000u
#define GS_USSE_BYTES 0x10000u
#define GS_HOST_BYTES 0x10000u
#define GS_ORBIT_RADIUS 1.10f /* the actor is 0.30 model units tall, the stage spans 2.0 */
#define GS_PITCH_MIN 0.05f
#define GS_PITCH_MAX 1.45f
#define GS_BG 0x1Eu

extern void mhgu_aot_log_line(const char *line);

static void gs_log(const char *fmt, ...) {
    char line[192];
    va_list ap;
    size_t n;

    va_start(ap, fmt);
    (void)sceClibVsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    line[sizeof line - 1] = '\0';
    for (n = 0; n < sizeof line && line[n] != '\0'; n++) {
    }
    sceClibPrintf("%.*s\n", (int)n, line);
    if (n + 1u < sizeof line && line[n] != '\n') {
        line[n] = '\n';
        line[n + 1u] = '\0';
    }
    mhgu_aot_log_line(line);
}

typedef enum {
    GS_BLK_NONE = 0,
    GS_BLK_PLAIN,
    GS_BLK_GXM,
    GS_BLK_VUSSE,
    GS_BLK_FUSSE
} GsBlkKind;

typedef struct GsBlk {
    SceUID uid;
    void *base;
    SceSize bytes;
    GsBlkKind kind;
    bool acquired;
    unsigned int usse_offset;
} GsBlk;

enum {
    GS_IDX_COLOR = 0,
    GS_IDX_DEPTH,
    GS_IDX_PACK,
    GS_IDX_UBUF,
    GS_IDX_VUSSE,
    GS_IDX_FUSSE,
    GS_IDX_HOST,
    GS_IDX_COUNT
};

static GsBlk s_blks[GS_IDX_COUNT];
static bool s_borrowed;
static SceGxmContext *s_ctx;
static SceGxmShaderPatcher *s_patcher;
static SceGxmVertexProgram *s_vp;
static SceGxmFragmentProgram *s_fp;
static SceGxmRenderTarget *s_rt;
static SceGxmColorSurface s_color;
static SceGxmDepthStencilSurface s_depth;
static const SceGxmProgramParameter *s_mvp_param;
static const SceGxmProgramParameter *s_tint_param;
static unsigned int s_mvp_comp;
static unsigned int s_tint_comp;
static const float gs_white[4] = {1.0f, 1.0f, 1.0f, 1.0f};
static bool s_ctrl_fail_logged;
static bool s_stick_first;

/* The provider requires a real callback; this one only marks the queue as drained. */
static void gs_display_queue_cb(const void *cb_data) {
    (void)cb_data;
}

typedef struct GsHostAlloc {
    unsigned char *base;
    size_t size;
    size_t used;
} GsHostAlloc;

static GsHostAlloc s_host_alloc;

static void *gs_host_alloc(void *user, SceSize size) {
    GsHostAlloc *a = (GsHostAlloc *)user;
    size_t aligned = (a->used + 15u) & ~(size_t)15u;

    if (a->base == NULL || aligned + size > a->size) {
        return NULL;
    }
    a->used = aligned + size;
    return a->base + aligned;
}

static void gs_host_free(void *user, void *mem) {
    (void)user;
    (void)mem;
}

static bool gs_blk_alloc(GsBlk *b, const char *name, SceSize bytes, GsBlkKind kind) {
    SceUID uid;

    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, bytes, NULL);
    if (uid < 0) {
        gs_log("[gxm-scene] alloc %s failed rc=0x%x", name, (unsigned)uid);
        return false;
    }
    if (sceKernelGetMemBlockBase(uid, &b->base) != 0 || b->base == NULL) {
        gs_log("[gxm-scene] getbase %s failed", name);
        (void)sceKernelFreeMemBlock(uid);
        return false;
    }
    b->uid = uid;
    b->bytes = bytes;
    b->kind = kind;
    b->acquired = true;
    return true;
}

static bool gs_blk_map(GsBlk *b, const char *label, SceGxmMemoryAttribFlags attrib) {
    int rc = sceGxmMapMemory(b->base, b->bytes, attrib);

    if (rc != 0) {
        gs_log("[gxm-scene] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    b->kind = GS_BLK_GXM;
    return true;
}

static bool gs_blk_map_usse(GsBlk *b, bool vertex_stage, const char *label) {
    int rc = vertex_stage ? sceGxmMapVertexUsseMemory(b->base, b->bytes, &b->usse_offset)
                          : sceGxmMapFragmentUsseMemory(b->base, b->bytes, &b->usse_offset);

    if (rc != 0) {
        gs_log("[gxm-scene] %s failed rc=0x%x", label, (unsigned)rc);
        return false;
    }
    b->kind = vertex_stage ? GS_BLK_VUSSE : GS_BLK_FUSSE;
    return true;
}

/* ---- 4x4 row-major matrix math (clip = M * [x y z 1]) -------------------------------- */

static void gs_mat_mul(float out[16], const float a[16], const float b[16]) {
    float r[16];
    unsigned int i;
    unsigned int j;

    for (i = 0u; i < 4u; i++) {
        for (j = 0u; j < 4u; j++) {
            r[i * 4u + j] = a[i * 4u + 0u] * b[0u * 4u + j] + a[i * 4u + 1u] * b[1u * 4u + j] +
                            a[i * 4u + 2u] * b[2u * 4u + j] + a[i * 4u + 3u] * b[3u * 4u + j];
        }
    }
    for (i = 0u; i < 16u; i++) {
        out[i] = r[i];
    }
}

static void gs_mat_perspective(float m[16], float fovy_rad, float aspect, float zn, float zf) {
    float f = 1.0f / tanf(fovy_rad * 0.5f);
    unsigned int i;

    for (i = 0u; i < 16u; i++) {
        m[i] = 0.0f;
    }
    m[0] = f / aspect;
    m[5] = f;
    m[10] = (zf + zn) / (zn - zf);
    m[11] = (2.0f * zf * zn) / (zn - zf);
    m[14] = -1.0f;
}

static void gs_vec3_cross(float out[3], const float a[3], const float b[3]) {
    float r[3];
    r[0] = a[1] * b[2] - a[2] * b[1];
    r[1] = a[2] * b[0] - a[0] * b[2];
    r[2] = a[0] * b[1] - a[1] * b[0];
    out[0] = r[0];
    out[1] = r[1];
    out[2] = r[2];
}

static float gs_vec3_dot(const float a[3], const float b[3]) {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

static void gs_vec3_norm(float v[3]) {
    float len = sqrtf(gs_vec3_dot(v, v));
    if (len > 0.0f) {
        v[0] /= len;
        v[1] /= len;
        v[2] /= len;
    }
}

static void gs_mat_lookat(float m[16], const float eye[3], const float at[3], const float up[3]) {
    float f[3];
    float s[3];
    float u[3];
    unsigned int i;

    for (i = 0u; i < 3u; i++) {
        f[i] = at[i] - eye[i];
    }
    gs_vec3_norm(f);
    gs_vec3_cross(s, f, up);
    gs_vec3_norm(s);
    gs_vec3_cross(u, s, f);

    m[0] = s[0];  m[1] = s[1];  m[2] = s[2];  m[3] = -gs_vec3_dot(s, eye);
    m[4] = u[0];  m[5] = u[1];  m[6] = u[2];  m[7] = -gs_vec3_dot(u, eye);
    m[8] = -f[0]; m[9] = -f[1]; m[10] = -f[2]; m[11] = gs_vec3_dot(f, eye);
    m[12] = 0.0f; m[13] = 0.0f; m[14] = 0.0f; m[15] = 1.0f;
}

/* ---- camera ------------------------------------------------------------------------- */

/* Frames the actor: eye orbits the target at `radius`, yaw around +Y, pitch above the
   horizon.  The stick only changes yaw/pitch, so the view never drifts off the actor. */
static void gs_camera_orbit(float view[16], const float target[3], float yaw, float pitch,
                            float radius, const float up[3]) {
    const float eye[3] = {
        target[0] + radius * cosf(pitch) * sinf(yaw),
        target[1] + radius * sinf(pitch),
        target[2] + radius * cosf(pitch) * cosf(yaw),
    };
    gs_mat_lookat(view, eye, target, up);
}

/* Right stick -> (yaw delta, pitch delta) in radians.  Deadzone first, then a fixed
   angular rate scaled by deflection; left stick is untouched. */
static void gs_stick_delta(float *yaw_delta, float *pitch_delta) {
    SceCtrlData data;
    float rx;
    float ry;
    static bool signalled;

    *yaw_delta = 0.0f;
    *pitch_delta = 0.0f;
    memset(&data, 0, sizeof data);
    if (sceCtrlPeekBufferPositive(0, &data, 1) < 0) {
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gs_log("[gxm-scene] ctrl peek failed (camera stays put)");
        }
        return;
    }
    if (!s_stick_first) {
        s_stick_first = true;
        gs_log("[gxm-scene] stick sample lx=%u ly=%u rx=%u ry=%u",
               (unsigned)data.lx, (unsigned)data.ly, (unsigned)data.rx, (unsigned)data.ry);
    }
    rx = ((float)data.rx - 128.0f) / 127.0f;
    ry = ((float)data.ry - 128.0f) / 127.0f;
    /* One line the first time the right stick actually leaves centre: without it a silent
     * "no rotation" cannot be told apart from "input never arrived". */
    if (!signalled && (fabsf(rx) > 0.15f || fabsf(ry) > 0.15f)) {
        signalled = true;
        gs_log("[gxm-scene] right stick live: rx=%u ry=%u", (unsigned)data.rx,
               (unsigned)data.ry);
    }
    if (fabsf(rx) > 0.15f) {
        *yaw_delta += rx * 0.035f; /* ~1.2 deg per frame at full deflection */
    }
    if (fabsf(ry) > 0.15f) {
        *pitch_delta += ry * 0.025f;
    }
}

/* The actor's centre in model space: its own vertices transformed by its model matrix.
   The pack does not carry a bbox, and the model matrix only speaks about the raw origin,
   so the centre is measured here instead of being guessed. */
static void gs_mesh_centre(const GxmScenePack *pack, unsigned int index, float centre[3]) {
    const GxmSceneMesh *m = &pack->meshes[index];
    const float *v = (const float *)(const void *)(pack->blob + m->vertex_offset);
    float lo[3] = {1e30f, 1e30f, 1e30f};
    float hi[3] = {-1e30f, -1e30f, -1e30f};
    unsigned int i;
    unsigned int k;

    /* Row-major: row k is model[4k .. 4k+3], so x = m0*x + m1*y + m2*z + m3, and the
       translation lives at indices 3 / 7 / 11. */
    for (i = 0u; i < m->vertex_count; i++) {
        for (k = 0u; k < 3u; k++) {
            float model_x = m->model[4u * k + 0u] * v[i * 6u + 0u] +
                            m->model[4u * k + 1u] * v[i * 6u + 1u] +
                            m->model[4u * k + 2u] * v[i * 6u + 2u] +
                            m->model[4u * k + 3u];
            if (model_x < lo[k]) {
                lo[k] = model_x;
            }
            if (model_x > hi[k]) {
                hi[k] = model_x;
            }
        }
    }
    for (k = 0u; k < 3u; k++) {
        centre[k] = (lo[k] + hi[k]) * 0.5f;
    }
}

/* ---- textures ----------------------------------------------------------------------- */

static SceGxmTextureFormat gs_tex_format(unsigned int format) {
    return format == 1u ? SCE_GXM_TEXTURE_FORMAT_UBC1_1BGR : SCE_GXM_TEXTURE_FORMAT_UBC3_1BGR;
}

static bool gs_tex_init(SceGxmTexture *tex, const GxmSceneTexture *t, unsigned int index,
                        const unsigned char *blob) {
    const unsigned char *data = blob + t->data_offset;
    SceGxmTextureFormat fmt = gs_tex_format(t->format);
    int rc_linear;
    int rc_swizzled = 0;
    int rc;

    memset(tex, 0, sizeof *tex);
    gs_log("[gxm-scene] tex%u data=%08x %ux%u bytes=%u format=%s",
           index, (unsigned)(uintptr_t)data, (unsigned)t->width, (unsigned)t->height,
           t->byte_count, t->format == 1u ? "UBC1_1BGR" : "UBC3_1BGR");

    rc_linear = sceGxmTextureInitLinear(tex, data, fmt, t->width, t->height, 1u);
    gs_log("[gxm-scene] tex%u init linear rc=0x%x", index, (unsigned)rc_linear);
    if (rc_linear != 0) {
        rc_swizzled = sceGxmTextureInitSwizzled(tex, data, fmt, t->width, t->height, 1u);
        gs_log("[gxm-scene] tex%u init swizzled rc=0x%x", index, (unsigned)rc_swizzled);
        if (rc_swizzled != 0) {
            return false;
        }
    }
    rc = sceGxmTextureSetMinFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] tex%u min filter rc=0x%x", index, (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetMagFilter(tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    if (rc != 0) {
        gs_log("[gxm-scene] tex%u mag filter rc=0x%x", index, (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetUAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] tex%u u addr rc=0x%x", index, (unsigned)rc);
        return false;
    }
    rc = sceGxmTextureSetVAddrMode(tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    if (rc != 0) {
        gs_log("[gxm-scene] tex%u v addr rc=0x%x", index, (unsigned)rc);
        return false;
    }
    return true;
}

/* ---- per-draw state ----------------------------------------------------------------- */

static int gs_scene_abort(int rc) {
    int rc2 = sceGxmEndScene(s_ctx, NULL, NULL);

    if (rc2 != 0) {
        gs_log("[gxm-scene] abort end scene rc=0x%x (after rc=0x%x)", (unsigned)rc2, (unsigned)rc);
    }
    return rc;
}

static int gs_draw_mesh(const GxmScenePack *pack, unsigned int index, const float viewproj[16],
                        const SceGxmTexture *textures) {
    const GxmSceneMesh *m = &pack->meshes[index];
    const unsigned char *base = (const unsigned char *)s_blks[GS_IDX_PACK].base;
    float mvp[16];
    void *vbuf = NULL;
    void *fbuf = NULL;
    int rc;

    gs_mat_mul(mvp, viewproj, m->model);

    rc = sceGxmReserveVertexDefaultUniformBuffer(s_ctx, &vbuf);
    if (rc != 0 || vbuf == NULL) {
        gs_log("[gxm-scene] mesh%u reserve vertex uniform rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc != 0 ? rc : (int)SCE_GXM_ERROR_DRIVER);
    }
    rc = sceGxmSetUniformDataF(vbuf, s_mvp_param, 0u, s_mvp_comp, mvp);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set mvp rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetVertexDefaultUniformBuffer(s_ctx, vbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u bind vertex uniform rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmReserveFragmentDefaultUniformBuffer(s_ctx, &fbuf);
    if (rc != 0 || fbuf == NULL) {
        gs_log("[gxm-scene] mesh%u reserve fragment uniform rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc != 0 ? rc : (int)SCE_GXM_ERROR_DRIVER);
    }
    rc = sceGxmSetUniformDataF(fbuf, s_tint_param, 0u, s_tint_comp, gs_white);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set tint rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentDefaultUniformBuffer(s_ctx, fbuf);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u bind fragment uniform rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetVertexStream(s_ctx, 0u, base + m->vertex_offset);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set vertex stream rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmSetFragmentTexture(s_ctx, 0u, &textures[m->texture_index]);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u set texture rc=0x%x", index, (unsigned)rc);
        return gs_scene_abort(rc);
    }
    rc = sceGxmDraw(s_ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16,
                    (const unsigned short *)(const void *)(base + m->index_offset),
                    m->index_count);
    if (rc != 0) {
        gs_log("[gxm-scene] mesh%u draw rc=0x%x (%u indices)", index, (unsigned)rc,
               m->index_count);
        return gs_scene_abort(rc);
    }
    return 0;
}

static int gs_render_frame(const GxmScenePack *pack, const float viewproj[16],
                           const SceGxmTexture *textures) {
    unsigned int i;
    int rc;

    memset(s_blks[GS_IDX_COLOR].base, (int)GS_BG, GS_FB_BYTES);
    rc = sceGxmBeginScene(s_ctx, 0u, s_rt, NULL, NULL, NULL, &s_color, &s_depth);
    if (rc != 0) {
        gs_log("[gxm-scene] begin scene rc=0x%x", (unsigned)rc);
        return rc;
    }
    sceGxmSetVertexProgram(s_ctx, s_vp);
    sceGxmSetFragmentProgram(s_ctx, s_fp);
    sceGxmSetCullMode(s_ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetFrontDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthFunc(s_ctx, SCE_GXM_DEPTH_FUNC_LESS);
    sceGxmSetBackDepthWriteEnable(s_ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    /* window = offset + scale * clip; a full 960x544 panel with ndc in [-1,1] and z in
       [-1,1] mapped to [0,1] (the biko3-vita / libvita2d shape). */
    sceGxmSetViewport(s_ctx, 480.0f, 480.0f, 272.0f, 272.0f, 0.5f, 0.5f);

    for (i = 0u; i < pack->mesh_count; i++) {
        rc = gs_draw_mesh(pack, i, viewproj, textures);
        if (rc != 0) {
            return rc; /* gs_draw_mesh already ended the scene */
        }
    }
    rc = sceGxmEndScene(s_ctx, NULL, NULL);
    if (rc != 0) {
        gs_log("[gxm-scene] end scene rc=0x%x", (unsigned)rc);
        return rc;
    }
    sceGxmFinish(s_ctx);
    {
        SceDisplayFrameBuf fb;
        memset(&fb, 0, sizeof fb);
        fb.size = sizeof fb;
        fb.base = s_blks[GS_IDX_COLOR].base;
        fb.pitch = GS_W;
        fb.width = GS_W;
        fb.height = GS_H;
        fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
        rc = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
        if (rc != 0) {
            gs_log("[gxm-scene] set frame buffer rc=0x%x", (unsigned)rc);
            return rc;
        }
    }
    return 0;
}

static bool gs_combo_held(void) {
    SceCtrlData data;
    int rc;

    memset(&data, 0, sizeof data);
    rc = sceCtrlPeekBufferPositive(0, &data, 1);
    if (rc < 0) {
        if (!s_ctrl_fail_logged) {
            s_ctrl_fail_logged = true;
            gs_log("[gxm-scene] ctrl peek failed rc=0x%x", (unsigned)rc);
        }
        return false;
    }
    return (data.buttons & (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START)) ==
           (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_START);
}

static GxmSceneStatus gs_teardown(bool any_presented) {
    unsigned int i;
    int rc;
    mhgu_aot_result r;

    if (s_fp != NULL) {
        rc = sceGxmShaderPatcherReleaseFragmentProgram(s_patcher, s_fp);
        if (rc != 0) {
            gs_log("[gxm-scene] release fragment program rc=0x%x", (unsigned)rc);
        }
        s_fp = NULL;
    }
    if (s_vp != NULL) {
        rc = sceGxmShaderPatcherReleaseVertexProgram(s_patcher, s_vp);
        if (rc != 0) {
            gs_log("[gxm-scene] release vertex program rc=0x%x", (unsigned)rc);
        }
        s_vp = NULL;
    }
    if (s_rt != NULL) {
        rc = sceGxmDestroyRenderTarget(s_rt);
        if (rc != 0) {
            gs_log("[gxm-scene] destroy render target rc=0x%x", (unsigned)rc);
        }
        s_rt = NULL;
    }
    if (s_patcher != NULL) {
        rc = sceGxmShaderPatcherDestroy(s_patcher);
        if (rc != 0) {
            gs_log("[gxm-scene] destroy patcher rc=0x%x", (unsigned)rc);
        }
        s_patcher = NULL;
    }
    for (i = GS_IDX_COUNT; i > 0u; i--) {
        GsBlk *b = &s_blks[i - 1u];
        if (!b->acquired) {
            continue;
        }
        if (b->kind == GS_BLK_GXM) {
            rc = sceGxmUnmapMemory(b->base);
        } else if (b->kind == GS_BLK_VUSSE) {
            rc = sceGxmUnmapVertexUsseMemory(b->base);
        } else if (b->kind == GS_BLK_FUSSE) {
            rc = sceGxmUnmapFragmentUsseMemory(b->base);
        } else {
            rc = 0;
        }
        if (rc != 0) {
            gs_log("[gxm-scene] unmap block %u rc=0x%x", i - 1u, (unsigned)rc);
        }
        rc = sceKernelFreeMemBlock(b->uid);
        if (rc != 0) {
            gs_log("[gxm-scene] free block %u rc=0x%x", i - 1u, (unsigned)rc);
        }
        b->acquired = false;
    }
    if (s_borrowed) {
        r = ngx_borrow_end();
        if (r.status != MHGU_AOT_OK) {
            gs_log("[gxm-scene] borrow_end status=%d rc=0x%x", (int)r.status,
                   (unsigned)r.platform_error);
        }
        s_borrowed = false;
    }
    return any_presented ? GXM_SCENE_SHOWN : GXM_SCENE_UNAVAILABLE;
}

GxmSceneStatus gxm_scene_show(const GxmScenePack *pack) {
    NgxConfig cfg;
    NgxInfo info;
    mhgu_aot_result r;
    SceGxmShaderPatcherParams pp;
    SceGxmShaderPatcherId vs_id;
    SceGxmShaderPatcherId fs_id;
    SceGxmVertexAttribute attrs[2];
    SceGxmVertexStream streams[1];
    SceGxmRenderTargetParams rt;
    SceGxmTexture textures[8];
    float proj[16];
    float view[16];
    float viewproj[16];
    float target[3] = {0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;
    float pitch = 0.35f;
    const float up[3] = {0.0f, 1.0f, 0.0f};
    unsigned int presented = 0u;
    unsigned int i;
    bool combo_was;
    bool combo_now;
    int rc;

    if (pack == NULL || pack->blob == NULL || pack->meshes == NULL || pack->mesh_count == 0u ||
        pack->textures == NULL || pack->texture_count == 0u ||
        pack->mesh_count > 8u || pack->texture_count > 8u) {
        gs_log("[gxm-scene] invalid pack (meshes=%u textures=%u)", pack != NULL ? pack->mesh_count : 0u,
               pack != NULL ? pack->texture_count : 0u);
        return GXM_SCENE_UNAVAILABLE;
    }

    memset(s_blks, 0, sizeof s_blks);
    s_borrowed = false;
    s_ctx = NULL;
    s_patcher = NULL;
    s_vp = NULL;
    s_fp = NULL;
    s_rt = NULL;
    s_ctrl_fail_logged = false;
    memset(&s_host_alloc, 0, sizeof s_host_alloc);

    /* 1. Provider: DEFAULT context (UBC needs no extended format), 1 MiB parameter buffer
       (0x40000 drew SCE_GXM_ERROR_DRIVER on hardware), SDK-default rings in USER_RW. */
    memset(&cfg, 0, sizeof cfg);
    cfg.init.flags = (unsigned int)SCE_GXM_INITIALIZE_FLAG_DEFAULT;
    cfg.init.displayQueueMaxPendingCount = 2u;
    cfg.init.displayQueueCallback = gs_display_queue_cb;
    cfg.init.displayQueueCallbackDataSize = sizeof(void *);
    cfg.init.parameterBufferSize = 0x100000;
    cfg.blocks[NGX_BLOCK_HOST].bytes = 0x1000u;
    cfg.blocks[NGX_BLOCK_HOST].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VDM].bytes = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VDM].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_VERTEX].bytes = SCE_GXM_DEFAULT_VERTEX_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_VERTEX].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_FRAGMENT].bytes = SCE_GXM_DEFAULT_FRAGMENT_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_FRAGMENT].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.blocks[NGX_BLOCK_USSE].bytes = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    cfg.blocks[NGX_BLOCK_USSE].type = SCE_KERNEL_MEMBLOCK_TYPE_USER_RW;
    cfg.attrs[0] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[1] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    cfg.attrs[2] = (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE);
    r = ngx_start(&cfg);
    if (r.status != MHGU_AOT_OK && r.status != MHGU_AOT_ERR_ALREADY) {
        if (ngx_query(&info).status == MHGU_AOT_OK && info.snapshot_valid) {
            gs_log("[gxm-scene] ngx_start failed rc=0x%x step=%d block=%d",
                   (unsigned)r.platform_error, (int)info.last_step, (unsigned)info.last_block);
        } else {
            gs_log("[gxm-scene] ngx_start failed rc=0x%x", (unsigned)r.platform_error);
        }
        return GXM_SCENE_UNAVAILABLE;
    }
    r = ngx_borrow_begin(&s_ctx);
    if (r.status != MHGU_AOT_OK) {
        gs_log("[gxm-scene] borrow_begin failed rc=0x%x", (unsigned)r.platform_error);
        return GXM_SCENE_UNAVAILABLE;
    }
    s_borrowed = true;

    /* 2. Our blocks.  Colours and depth are written by the GPU, the pack is read by it. */
    if (!gs_blk_alloc(&s_blks[GS_IDX_COLOR], "gs_color", GS_FB_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_COLOR], "map color",
                    (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                              SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        return gs_teardown(false);
    }
    if (!gs_blk_alloc(&s_blks[GS_IDX_DEPTH], "gs_depth", GS_DEPTH_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_DEPTH], "map depth",
                    (SceGxmMemoryAttribFlags)(SCE_GXM_MEMORY_ATTRIB_READ |
                                              SCE_GXM_MEMORY_ATTRIB_WRITE))) {
        return gs_teardown(false);
    }
    if (!gs_blk_alloc(&s_blks[GS_IDX_PACK], "gs_pack", (SceSize)((pack->blob_bytes + 0xFFFu) & ~0xFFFu),
                      GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_PACK], "map pack", SCE_GXM_MEMORY_ATTRIB_READ)) {
        return gs_teardown(false);
    }
    sceClibMemcpy(s_blks[GS_IDX_PACK].base, pack->blob, pack->blob_bytes);
    gs_log("[gxm-scene] pack staged base=%08x bytes=%u (meshes=%u textures=%u)",
           (unsigned)(uintptr_t)s_blks[GS_IDX_PACK].base, pack->blob_bytes, pack->mesh_count,
           pack->texture_count);

    if (!gs_blk_alloc(&s_blks[GS_IDX_UBUF], "gs_ubuf", GS_UBUF_BYTES, GS_BLK_NONE) ||
        !gs_blk_map(&s_blks[GS_IDX_UBUF], "map uniform", SCE_GXM_MEMORY_ATTRIB_READ) ||
        !gs_blk_alloc(&s_blks[GS_IDX_VUSSE], "gs_vus", GS_USSE_BYTES, GS_BLK_NONE) ||
        !gs_blk_map_usse(&s_blks[GS_IDX_VUSSE], true, "map vertex usse") ||
        !gs_blk_alloc(&s_blks[GS_IDX_FUSSE], "gs_fus", GS_USSE_BYTES, GS_BLK_NONE) ||
        !gs_blk_map_usse(&s_blks[GS_IDX_FUSSE], false, "map fragment usse") ||
        !gs_blk_alloc(&s_blks[GS_IDX_HOST], "gs_host", GS_HOST_BYTES, GS_BLK_PLAIN)) {
        return gs_teardown(false);
    }
    s_host_alloc.base = (unsigned char *)s_blks[GS_IDX_HOST].base;
    s_host_alloc.size = s_blks[GS_IDX_HOST].bytes;
    s_host_alloc.used = 0u;

    /* 3. Patcher and the two precompiled programs (the debug-ui GXP pair: mvp * float4
       position, uv passthrough, tex2D * tint). */
    memset(&pp, 0, sizeof pp);
    pp.userData = &s_host_alloc;
    pp.hostAllocCallback = gs_host_alloc;
    pp.hostFreeCallback = gs_host_free;
    pp.bufferMem = s_blks[GS_IDX_UBUF].base;
    pp.bufferMemSize = s_blks[GS_IDX_UBUF].bytes;
    pp.vertexUsseMem = s_blks[GS_IDX_VUSSE].base;
    pp.vertexUsseMemSize = s_blks[GS_IDX_VUSSE].bytes;
    pp.vertexUsseOffset = s_blks[GS_IDX_VUSSE].usse_offset;
    pp.fragmentUsseMem = s_blks[GS_IDX_FUSSE].base;
    pp.fragmentUsseMemSize = s_blks[GS_IDX_FUSSE].bytes;
    pp.fragmentUsseOffset = s_blks[GS_IDX_FUSSE].usse_offset;
    rc = sceGxmShaderPatcherCreate(&pp, &s_patcher);
    if (rc != 0) {
        gs_log("[gxm-scene] patcher create rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp,
                                            &vs_id);
    if (rc != 0) {
        gs_log("[gxm-scene] register vs rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmShaderPatcherRegisterProgram(s_patcher,
                                            (const SceGxmProgram *)(const void *)debug_ui_fs_gxp,
                                            &fs_id);
    if (rc != 0) {
        gs_log("[gxm-scene] register fs rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    {
        const SceGxmProgramParameter *p_pos = sceGxmProgramFindParameterByName(
            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_pos");
        const SceGxmProgramParameter *p_uv = sceGxmProgramFindParameterByName(
            (const SceGxmProgram *)(const void *)debug_ui_vs_gxp, "in_uv");
        if (p_pos == NULL || p_uv == NULL) {
            gs_log("[gxm-scene] vertex inputs missing from the GXP");
            return gs_teardown(false);
        }
        memset(attrs, 0, sizeof attrs);
        attrs[0].streamIndex = 0u;
        attrs[0].offset = 0u;
        attrs[0].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[0].componentCount = 4u;
        attrs[0].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_pos);
        attrs[1].streamIndex = 0u;
        attrs[1].offset = 16u;
        attrs[1].format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
        attrs[1].componentCount = 2u;
        attrs[1].regIndex = (uint16_t)sceGxmProgramParameterGetResourceIndex(p_uv);
        gs_log("[gxm-scene] vertex regs: in_pos=%u in_uv=%u", (unsigned)attrs[0].regIndex,
               (unsigned)attrs[1].regIndex);
    }
    streams[0].stride = 24u;
    streams[0].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    rc = sceGxmShaderPatcherCreateVertexProgram(s_patcher, vs_id, attrs, 2u, streams, 1u, &s_vp);
    if (rc != 0) {
        gs_log("[gxm-scene] create vertex program rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        s_patcher, fs_id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, MHGU_RENDER_MSAA, NULL,
        sceGxmVertexProgramGetProgram(s_vp), &s_fp);
    if (rc != 0) {
        gs_log("[gxm-scene] create fragment program rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    {
        const SceGxmProgram *vprog = sceGxmVertexProgramGetProgram(s_vp);
        const SceGxmProgram *fprog = sceGxmFragmentProgramGetProgram(s_fp);
        s_mvp_param = vprog != NULL ? sceGxmProgramFindParameterByName(vprog, "mvp") : NULL;
        s_tint_param = fprog != NULL ? sceGxmProgramFindParameterByName(fprog, "tint") : NULL;
        if (s_mvp_param == NULL || s_tint_param == NULL) {
            gs_log("[gxm-scene] uniforms missing (mvp=%d tint=%d)", s_mvp_param != NULL,
                   s_tint_param != NULL);
            return gs_teardown(false);
        }
        s_mvp_comp = sceGxmProgramParameterGetComponentCount(s_mvp_param);
        s_tint_comp = sceGxmProgramParameterGetComponentCount(s_tint_param);
        /* A matrix parameter reports 4 components (one row); the upload still writes all 16
         * floats, which is what the SDK expects.  Anything else is forced to the sizes this
         * shader pair was compiled with and named in the log. */
        gs_log("[gxm-scene] uniform sizes mvp=%u (matrix rows) tint=%u", s_mvp_comp, s_tint_comp);
        if (s_mvp_comp != 4u || s_tint_comp != 4u) {
            gs_log("[gxm-scene] WARNING uniform sizes differ from the compiled shader; "
                   "uploading 16/4 floats anyway");
        }
        s_mvp_comp = 16u;
        s_tint_comp = 4u;
    }

    /* 4. Textures: level 0 of the packed original BC bytes. */
    for (i = 0u; i < pack->texture_count; i++) {
        if (!gs_tex_init(&textures[i], &pack->textures[i], i, pack->blob)) {
            return gs_teardown(false);
        }
    }

    /* 5. Render target, colour surface and a real tiled depth surface. */
    memset(&rt, 0, sizeof rt);
    rt.width = (uint16_t)GS_W;
    rt.height = (uint16_t)GS_H;
    rt.scenesPerFrame = 1u;
    rt.multisampleMode = MHGU_RENDER_MSAA;
    rt.driverMemBlock = (SceUID)-1;
    rc = sceGxmCreateRenderTarget(&rt, &s_rt);
    if (rc != 0) {
        gs_log("[gxm-scene] create render target rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmColorSurfaceInit(&s_color, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                SCE_GXM_COLOR_SURFACE_SCALE_NONE, SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT,
                                GS_W, GS_H, GS_W, s_blks[GS_IDX_COLOR].base);
    if (rc != 0) {
        gs_log("[gxm-scene] color surface rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    rc = sceGxmDepthStencilSurfaceInit(&s_depth, SCE_GXM_DEPTH_STENCIL_FORMAT_S8D24,
                                       SCE_GXM_DEPTH_STENCIL_SURFACE_TILED, GS_DEPTH_W,
                                       s_blks[GS_IDX_DEPTH].base, NULL);
    if (rc != 0) {
        gs_log("[gxm-scene] depth surface rc=0x%x", (unsigned)rc);
        return gs_teardown(false);
    }
    sceGxmDepthStencilSurfaceSetBackgroundDepth(&s_depth, 1.0f);
    gs_log("[gxm-scene] rt %ux%u depth %ux%u S8D24 tiled", (unsigned)GS_W, (unsigned)GS_H,
           (unsigned)GS_DEPTH_W, (unsigned)GS_DEPTH_H);

    /* 6. Camera: orbits the actor (mesh 0).  The centre comes from the pack (the packer knows
     * the model bbox exactly); the runtime scan is only a fallback for a pack that predates the
     * field. */
    target[0] = pack->meshes[0].centre[0];
    target[1] = pack->meshes[0].centre[1];
    target[2] = pack->meshes[0].centre[2];
    if (target[0] == 0.0f && target[1] == 0.0f && target[2] == 0.0f) {
        gs_mesh_centre(pack, 0u, target);
        gs_log("[gxm-scene] pack has no centre; measured one from the vertices");
    }
    gs_log("[gxm-scene] orbit target %.3f %.3f %.3f radius=%s", target[0], target[1],
           target[2], "1.10");
    gs_mat_perspective(proj, 45.0f * 3.14159265f / 180.0f, (float)GS_W / (float)GS_H, 0.02f, 100.0f);
    gs_camera_orbit(view, target, yaw, pitch, GS_ORBIT_RADIUS, up);
    gs_mat_mul(viewproj, proj, view);

    /* 7. Draw until L+R+Start.  No frame budget and no automatic exit: the scene is the
       thing being looked at, so it keeps running; the combo is the only way out. */
    /* The input HLE is not running in this entry, so nothing has put the pad into analog
     * mode yet.  Without it the stick bytes stay neutral and the camera never moves.
     * sceCtrlSetSamplingMode returns the PREVIOUS mode, so >= 0 is success. */
    rc = sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    gs_log("[gxm-scene] pad sampling mode analog rc=%d", rc);
    combo_was = gs_combo_held();
    for (unsigned int frame = 0u;; frame++) {
        float dy = 0.0f;
        float dp = 0.0f;

        gs_stick_delta(&dy, &dp);
        if (dy != 0.0f || dp != 0.0f) {
            yaw += dy;
            pitch += dp;
            if (pitch > GS_PITCH_MAX) {
                pitch = GS_PITCH_MAX;
            }
            if (pitch < GS_PITCH_MIN) {
                pitch = GS_PITCH_MIN;
            }
            gs_camera_orbit(view, target, yaw, pitch, GS_ORBIT_RADIUS, up);
            gs_mat_mul(viewproj, proj, view);
        }
        rc = gs_render_frame(pack, viewproj, textures);
        if (rc == 0) {
            presented++;
        } else {
            gs_log("[gxm-scene] frame %u rc=0x%x", frame, (unsigned)rc);
            break;
        }
        rc = sceDisplayWaitVblankStart();
        if (rc != 0) {
            gs_log("[gxm-scene] wait vblank rc=0x%x", (unsigned)rc);
        }
        if ((frame % 60u) == 0u) {
            gs_log("[gxm-scene] frame %u yaw=%.2f pitch=%.2f", frame, (double)yaw,
                   (double)pitch);
        }
        combo_now = gs_combo_held();
        if (combo_now && !combo_was) {
            break;
        }
        combo_was = combo_now;
    }
    gs_log("[gxm-scene] presented %u frames, exit yaw=%.2f pitch=%.2f", presented,
           (double)yaw, (double)pitch);
    return gs_teardown(presented > 0u);
}

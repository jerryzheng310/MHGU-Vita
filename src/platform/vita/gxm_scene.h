/* On-device UBC3 scene validation: draws the packed monster + map meshes.
 *
 * The point of the probe is one question the offline tools cannot answer: does this
 * hardware sample original Switch BC block bytes through GXM, on real game geometry,
 * with depth?  Everything else here exists to make that answer readable in
 * ux0:/data/mhxx/aot.log: the texture init rc, the layout that was accepted (linear
 * first, swizzled as the fallback), the draw rc, and the presented-frame count.
 *
 * Deliberately self-contained: it re-uses native_gxm's provider/borrow contract and the
 * precompiled debug-ui GXP pair (float4 position + float2 uv in, mvp transform, textured
 * fragment), and duplicates the small block/patcher setup the menu already proved on
 * hardware.  It does not touch the menu's pipeline.
 */
#ifndef MHGU_GXM_SCENE_H
#define MHGU_GXM_SCENE_H

#include <stdbool.h>

/* The pack layout is produced by tools/mhxx/ubc_pack.py; keep the field order in sync. */
typedef struct GxmSceneMesh {
    unsigned int vertex_offset; /* bytes from scene_pack_blob, 64-byte aligned */
    unsigned int vertex_count;
    unsigned int index_offset;  /* bytes from scene_pack_blob, 64-byte aligned */
    unsigned int index_count;   /* u16 indices, triangle list */
    unsigned int texture_index;
    unsigned int reserved;
    float centre[3];            /* model-space bbox centre: the orbit target */
    float pad;
    float model[16];            /* row-major; clip = mvp * model * [x,y,z,1] */
} GxmSceneMesh;

typedef struct GxmSceneTexture {
    unsigned int data_offset;   /* bytes from scene_pack_blob, 4096-byte aligned */
    unsigned int byte_count;
    unsigned short width;
    unsigned short height;
    unsigned int format;        /* 0 = UBC3 (1.0 B/px), 1 = UBC1 (0.5 B/px) */
} GxmSceneTexture;

typedef struct GxmScenePack {
    const unsigned char *blob;
    unsigned int blob_bytes;
    const GxmSceneMesh *meshes;
    unsigned int mesh_count;
    const GxmSceneTexture *textures;
    unsigned int texture_count;
} GxmScenePack;

typedef enum GxmSceneStatus {
    GXM_SCENE_SHOWN = 0,
    GXM_SCENE_UNAVAILABLE = 1
} GxmSceneStatus;

/* Draws the pack until L+R+Start (or the frame budget) and returns SHOWN only when at
 * least one frame was really presented.  Logs every SDK rc it met. */
GxmSceneStatus gxm_scene_show(const GxmScenePack *pack);

#endif /* MHGU_GXM_SCENE_H */

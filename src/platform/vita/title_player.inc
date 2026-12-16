/* Private to title_frame.c. Player draws share its GXM context, depth buffer
 * and end-of-scene fence. No guest pointers are retained for presentation. */
#include "title_player.h"
#include "title_player_gxp.h"
#include "aot_memory.h"
#include "../../runtime/sha256.h"
#include <psp2/io/fcntl.h>
#include <string.h>
#include <pthread.h>

extern void mhgu_aot_log_line(const char *line);
enum { PM_ROWS = 1200, PM_MAX = 48, PM_BYTES = 1024*1024, PM_PARTS = 7 };
typedef struct {
    uint32_t first, count, stride, part, joints, offset, bytes, vertices,
             indices, pixels, width, height, format, model;
    float scale;
    uint8_t vb[16], hash[32];
} PmRow;
_Static_assert(sizeof(PmRow) == 108, "VPM2 record");

typedef struct {
    uint32_t model;
    float bones[72*4], camera[16];
} PmPose;

typedef struct {
    uint32_t row, offset;
    SceGxmTexture tex;
} PmMesh;

static struct {
    PmRow rows[PM_ROWS];
    unsigned n, payload, count, resident, mask, published;
    bool attempted, bad, configured;
    SceUID fd;
    PmPose pose[PM_PARTS];
    uint32_t wanted[PM_MAX];
    float tint[PM_MAX][3], uv_offset[PM_MAX][2];
    PmMesh meshes[PM_MAX];
    TfBlock storage;
    SceGxmShaderPatcherId vs, fs;
    SceGxmVertexProgram *vp;
    SceGxmFragmentProgram *fp;
    const SceGxmProgramParameter *palette, *camera, *material, *uv_uniform;
} pm = {.fd=-1};
static pthread_mutex_t pm_lock = PTHREAD_MUTEX_INITIALIZER;

static bool pm_hash(const void *data, unsigned bytes, const uint8_t expected[32])
{
    gr_sha256_ctx ctx;
    uint8_t digest[32];
    gr_sha256_init(&ctx);
    gr_sha256_update(&ctx,data,bytes);
    gr_sha256_final(&ctx,digest);
    return !memcmp(digest,expected,32);
}

static bool pm_read(void *data, uint32_t size, uint32_t off)
{
    uint8_t *out = data;
    while (size) {
        int n = sceIoPread(pm.fd,out,size,off);
        if (n <= 0 || (unsigned)n > size) return false;
        size -= n;
        off += n;
        out += n;
    }
    return true;
}

static bool pm_open(void)
{
    struct { char magic[4]; uint32_t n, stride, bytes; uint8_t hash[32], pad[16]; } h;
    pm.fd = sceIoOpen("ux0:/data/mhxx/data/native/player/creation.vpm",SCE_O_RDONLY,0);
    if (pm.fd < 0 || !pm_read(&h,sizeof h,0) || memcmp(h.magic,"VPM2",4) ||
        !h.n || h.n > PM_ROWS || h.stride != sizeof(PmRow) || h.bytes > 32u*1024u*1024u)
        return false;
    pm.payload = sizeof h + h.n*h.stride;
    if (sceIoLseek(pm.fd,0,SCE_SEEK_END) != (SceOff)(pm.payload+h.bytes) ||
        !pm_read(pm.rows,h.n*h.stride,sizeof h) || !pm_hash(pm.rows,h.n*h.stride,h.hash))
        return false;
    for (unsigned i=0;i<h.n;i++) {
        PmRow *r = &pm.rows[i];
        /* pack_creation sorts little-endian records lexicographically.
         * Verify the ordering used by the first-index lookup. */
        if (i && (pm.rows[i-1].first & 255u) > (r->first & 255u)) return false;
        if (r->count<3 || r->count>65535 || r->first>UINT32_MAX-r->count) return false;
        if (r->part >= PM_PARTS || !r->model || !r->joints || r->joints>24 ||
            !r->vertices || r->vertices>65535 || !r->indices || r->indices>65535 ||
            r->indices%3 || !r->width || !r->height || r->width>512 || r->height>512 ||
            ((r->format & 255u)!=1 && (r->format & 255u)!=3) || (r->format>>8)>4u || (r->format>>8)==3u || ((r->format & 1024u) && r->part!=4u) || r->bytes>PM_BYTES || r->pixels>r->bytes ||
            (r->pixels&63) || r->pixels<r->vertices*64+r->indices*2 ||
            r->bytes-r->pixels!=r->width*r->height/((r->format&255u)==1?2:1) ||
            r->bytes>h.bytes || r->offset>h.bytes-r->bytes ||
            !(r->scale>0 && r->scale<1000)) return false;
    }
    pm.n=h.n;
    return true;
}

static bool pm_guest(uint32_t base, unsigned offset, unsigned bytes, void *out)
{
    if (!base || (uint64_t)base + offset + bytes > 0x100000000ull) return false;
    mhgu_aot_result res = mhgu_aot_read(base+offset,bytes,out);
    return res.status==MHGU_AOT_OK && res.bytes_completed==bytes;
}

/* CB0 provides the palette texel pitch. Creation places float3x4 rows
 * after its aligned constant block. Only admit the measured layouts when
 * the scale in the matrix agrees with the selected MOD's inverse bind. */
static bool pm_pose(PmPose *pose, const PmRow *r, uint32_t record)
{
    uint32_t cb[2], pitch;
    if (!pm_guest(record,12,sizeof cb,cb) || ((cb[0]|cb[1])&255) ||
        !pm_guest(cb[0],0,sizeof pitch,&pitch) || pitch!=0x3b400000u ||
        !pm_guest(cb[1],0,64,pose->camera) || !tf_gui_finite_array(pose->camera,16))
        return false;
    // Different passes insert aligned blocks before the palette. Keep
    // known positions first and check every row of a candidate below.
    static const unsigned starts[]={0x100,0x300,0x400,0x200,0x500,0x600,0x700,0x800};
    for (unsigned j=0;j<sizeof starts/sizeof starts[0];j++) {
        unsigned off=starts[j];
        float *m=pose->bones;
        if (!pm_guest(cb[0],off,48*r->joints,m) || !tf_gui_finite_array(m,12*r->joints))
            continue;
        float s2=r->scale*r->scale;
        unsigned k=0;
        for (;k<r->joints*3;k++) {
            const float *v=m+4*k;
            float len=v[0]*v[0]+v[1]*v[1]+v[2]*v[2];
            if (!(len>s2*0.88f && len<s2*1.12f)) break;
        }
        if (k!=r->joints*3) continue;
        pose->model=r->model;
        return true;
    }
    return false;
}

/* Several face variants have identical stream prefixes. The command
 * identifies the first primitive even when its GPU draw merges neighbours.
 * Anchor the variant on that exact range before accepting any neighbours. */
static unsigned pm_first_row(uint32_t first, uint32_t count, uint32_t stride,
                             const uint32_t signature[4])
{
    unsigned lo=0, hi=pm.n, match=pm.n;
    while (lo<hi) {
        unsigned mid=lo+(hi-lo)/2;
        if ((pm.rows[mid].first & 255u)<(first & 255u)) lo=mid+1;
        else hi=mid;
    }
    for (unsigned i=lo;i<pm.n;i++) {
        const PmRow *r=&pm.rows[i];
        if ((r->first & 255u)!=(first & 255u)) break;
        if (r->first!=first || r->count!=count || r->stride!=stride ||
            memcmp(r->vb,signature,sizeof r->vb)) continue;
        if ((pm.mask & (1u<<r->part)) && pm.pose[r->part].model!=r->model) continue;
        if (match!=pm.n) return pm.n;
        match=i;
    }
    return match;
}

void title_player_capture(uint32_t body, uint32_t vb, uint32_t stride,
                          uint32_t count, uint32_t first_ib_address)
{
    uint32_t w[8], signature[4];
    if (!first_ib_address || count<3 || count>65535 || !pm_guest(body,0,sizeof w,w) ||
        !w[3] || !w[4] || w[7] || !w[5] || w[5]>count ||
        !pm_guest(vb,0,sizeof signature,signature)) return;
    pthread_mutex_lock(&pm_lock);
    if (!pm.attempted) {
        pm.attempted=true;
        if (!pm_open()) {
            mhgu_aot_log_line("[player] missing or invalid native/player/creation.vpm");
            if (pm.fd>=0) sceIoClose(pm.fd);
            pm.fd=-1;
        }
    }
    unsigned anchor=pm_first_row(w[6],w[5],stride,signature);
    if (anchor<pm.n) {
        const PmRow *first=&pm.rows[anchor];
        PmPose *p=&pm.pose[first->part];
        if (!(pm.mask & (1u<<first->part)) && pm_pose(p,first,w[3]))
            pm.mask |= 1u<<first->part;
        if ((pm.mask & (1u<<first->part)) && p->model==first->model) {
            /* Single draws need only the exact match. For merged draws,
             * keep the original range limit and the same model and stream. */
            unsigned begin=count==w[5] ? anchor : 0;
            unsigned end=count==w[5] ? anchor+1 : pm.n;
            for (unsigned i=begin;i<end && pm.count<PM_MAX;i++) {
                const PmRow *r=&pm.rows[i];
                if (r->model!=first->model || r->part!=first->part ||
                    r->stride!=stride || r->first<w[6] ||
                    (uint64_t)r->first+r->count>(uint64_t)w[6]+count ||
                    memcmp(r->vb,signature,sizeof signature)) continue;
                unsigned j=0;
                while (j<pm.count && pm.wanted[j]!=i) j++;
                if (j==pm.count) {
                    // Material CB at record+0x24, RGB at +4. Capture by
                    // value before the game's stream buffer rotates.
                    uint32_t cb;
                    float *t=pm.tint[j];
                    if (!pm_guest(w[3],36,4,&cb) || (cb&255u) ||
                        !pm_guest(cb,4,12,t) || !tf_gui_finite_array(t,3) ||
                        t[0]<0 || t[1]<0 || t[2]<0 || t[0]>2 || t[1]>2 || t[2]>2)
                        t[0]=t[1]=t[2]=1.f;
                    float *uv=pm.uv_offset[j];
                    uv[0]=uv[1]=0;
                    // Eye color uses a 4x4 atlas, row-major UV translations.
                    if (r->format & 512u) {
                        float m[8];
                        if (pm_guest(w[3],20,4,&cb) && !(cb & 255u) &&
                            pm_guest(cb,32,sizeof m,m) && m[0]==1 && m[5]==1 &&
                            m[3]>=0 && m[3]<=0.75f && m[7]>=0 && m[7]<=0.75f) {
                            uv[0]=m[3]; uv[1]=m[7];
                        }
                    }
                    pm.wanted[pm.count++]=i;
                }
            }
        }
    }
    pthread_mutex_unlock(&pm_lock);
}

static bool pm_setup(void)
{
    const SceGxmProgram *vs=(const SceGxmProgram *)title_player_v_gxp;
    const SceGxmProgram *fs=(const SceGxmProgram *)title_player_f_gxp;
    const char *names[]={"in_pos","in_uv","in_normal","in_bone","in_weight"};
    const uint8_t fields[]={3,2,3,4,4}, offsets[]={0,12,20,32,48};
    SceGxmVertexAttribute a[5]={0};
    SceGxmVertexStream stream={0};
    SceGxmBlendInfo blend={0};
    int err=0;
    if (sceGxmProgramCheck(vs) || sceGxmProgramCheck(fs)) return false;
    for (unsigned i=0;i<5;i++) {
        const SceGxmProgramParameter *attr=sceGxmProgramFindParameterByName(vs,names[i]);
        if (!attr || sceGxmProgramParameterGetCategory(attr)!=SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE)
            return false;
        a[i].regIndex=(uint16_t)sceGxmProgramParameterGetResourceIndex(attr);
        a[i].format=SCE_GXM_ATTRIBUTE_FORMAT_F32;
        a[i].componentCount=fields[i];
        a[i].offset=offsets[i];
    }
    pm.palette=sceGxmProgramFindParameterByName(vs,"palette");
    pm.camera=sceGxmProgramFindParameterByName(vs,"camera");
    pm.material=sceGxmProgramFindParameterByName(vs,"material");
    pm.uv_uniform=sceGxmProgramFindParameterByName(vs,"uvShift");
    if (!pm.palette || !pm.camera || !pm.material || !pm.uv_uniform) return false;
    stream.stride=64;
    stream.indexSource=SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    blend.colorMask=SCE_GXM_COLOR_MASK_ALL;
    blend.colorFunc=blend.alphaFunc=SCE_GXM_BLEND_FUNC_NONE;
    if (tf_block_alloc(&pm.storage,"player_mesh",PM_BYTES,
            SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE,&err) ||
        tf_block_map(&pm.storage,"player_mesh",SCE_GXM_MEMORY_ATTRIB_READ,TF_BLK_GXM) ||
        sceGxmShaderPatcherRegisterProgram(s_tf.patcher,vs,&pm.vs) ||
        sceGxmShaderPatcherRegisterProgram(s_tf.patcher,fs,&pm.fs) ||
        sceGxmShaderPatcherCreateVertexProgram(s_tf.patcher,pm.vs,a,5,&stream,1,&pm.vp) ||
        sceGxmShaderPatcherCreateFragmentProgram(s_tf.patcher,pm.fs,
            SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,MHGU_RENDER_MSAA,&blend,vs,&pm.fp))
        return false;
    return true;
}

/* Rebuild only when the original set of submitted parts changes. The
 * previous frame's Finish is the fence protecting this mapped block. */
static bool pm_load(void)
{
    unsigned off=0;
    if (pm.count==pm.resident) {
        unsigned j=0;
        while (j<pm.count && pm.wanted[j]==pm.meshes[j].row) j++;
        if (j==pm.count) return true;
    }
    pm.resident=0;
    for (unsigned i=0;i<pm.count;i++) {
        PmMesh *mesh=&pm.meshes[i];
        mesh->row=pm.wanted[i];
        mesh->offset=off;
        const PmRow *r=&pm.rows[mesh->row];
        if (off>PM_BYTES-r->bytes) return false;
        uint8_t *base=(uint8_t *)pm.storage.base+off;
        if (!pm_read(base,r->bytes,pm.payload+r->offset) ||
            !pm_hash(base,r->bytes,r->hash)) return false;
        const uint16_t *idx=(const uint16_t *)(base+r->vertices*64);
        for (unsigned j=0;j<r->indices;j++) if (idx[j]>=r->vertices) return false;
        const float *verts=(const float *)base;
        for (unsigned j=0;j<r->vertices;j++)
            for (unsigned k=8;k<12;k++) {
                float row=verts[j*16+k];
                if (!(row>=0 && row<=r->joints*3-3)) return false;
            }
        if (sceGxmTextureInitSwizzled(&mesh->tex,base+r->pixels,
                (r->format&255u)==1?SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR:SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR,
                r->width,r->height,1) ||
            sceGxmTextureSetMinFilter(&mesh->tex,SCE_GXM_TEXTURE_FILTER_LINEAR) ||
            sceGxmTextureSetMagFilter(&mesh->tex,SCE_GXM_TEXTURE_FILTER_LINEAR) ||
            sceGxmTextureValidate(&mesh->tex)) return false;
        off+=(r->bytes+63u)&~63u;
    }
    if (pm.published==0) {
        unsigned triangles=0,max_w=0,max_h=0;
        for (unsigned i=0;i<pm.count;i++) {
            const PmRow *r=&pm.rows[pm.wanted[i]];
            triangles+=r->indices/3;
            if (r->width>max_w) max_w=r->width;
            if (r->height>max_h) max_h=r->height;
        }
        char info[150];
        sceClibSnprintf(info,sizeof info,"[player] %u triangles %u bytes max texture %ux%u\n",
                  triangles,off,max_w,max_h);
        mhgu_aot_log_line(info);
    }
    pm.resident=pm.count;
    return true;
}

static int pm_render(void)
{
    if (!pm.configured) {
        if (!pm_setup()) {
            mhgu_aot_log_line("[player] GXM player programs or mesh block unavailable");
            pm.bad=true;
            return 0;
        }
        pm.configured=true;
    }
    if (!pm_load()) {
        mhgu_aot_log_line("[player] mesh, texture, index or stream verification failed");
        pm.bad=true;
        return 0;
    }
    TitleFrameClip full={0,0,TF_W,TF_H};
    tf_apply_clip(&full);
    sceGxmSetFrontDepthFunc(s_tf.ctx,SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
    sceGxmSetBackDepthFunc(s_tf.ctx,SCE_GXM_DEPTH_FUNC_LESS_EQUAL);
    sceGxmSetFrontDepthWriteEnable(s_tf.ctx,SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetBackDepthWriteEnable(s_tf.ctx,SCE_GXM_DEPTH_WRITE_ENABLED);
    sceGxmSetVertexProgram(s_tf.ctx,pm.vp);
    sceGxmSetFragmentProgram(s_tf.ctx,pm.fp);
    /* XfBA lip geometry shares the face base map. Its own colour is
     * white even with dark skin. Match the largest submitted skin surface
     * of this face, leaving eyes and cosmetic layers independent. */
    unsigned skin=pm.count, largest=0;
    for (unsigned i=0;i<pm.count;i++) {
        const PmRow *r=&pm.rows[pm.wanted[i]];
        if (r->part==4 && r->format<256 && r->indices>largest) {
            largest=r->indices;
            skin=i;
        }
    }
    for (unsigned pass=0;pass<2;pass++)
    for (unsigned i=0;i<pm.count;i++) {
        PmMesh *m=&pm.meshes[i];
        const PmRow *r=&pm.rows[m->row];
        const PmPose *pose=&pm.pose[r->part];
        uint8_t *base=(uint8_t *)pm.storage.base+m->offset;
        bool decal=(r->format & 256u)!=0;
        if (decal!=pass) continue;
        unsigned tint=(r->format & 1024u) && skin<pm.count ? skin : i;
        float material[4]={pm.tint[tint][0],pm.tint[tint][1],pm.tint[tint][2],
                           decal ? 0.35f : r->part==3 ? 0.2f : 0.f};
        void *u=NULL;
        int rc=sceGxmReserveVertexDefaultUniformBuffer(s_tf.ctx,&u);
        if (!rc) rc=sceGxmSetUniformDataF(u,pm.palette,0,r->joints*12,pose->bones);
        if (!rc) rc=sceGxmSetUniformDataF(u,pm.camera,0,16,pose->camera);
        if (!rc) rc=sceGxmSetUniformDataF(u,pm.material,0,4,material);
        if (!rc) rc=sceGxmSetUniformDataF(u,pm.uv_uniform,0,2,pm.uv_offset[i]);
        if (!rc) rc=sceGxmSetVertexStream(s_tf.ctx,0,base);
        if (!rc) rc=sceGxmSetFragmentTexture(s_tf.ctx,0,&m->tex);
        if (!rc) rc=sceGxmDraw(s_tf.ctx,SCE_GXM_PRIMITIVE_TRIANGLES,
                                SCE_GXM_INDEX_FORMAT_U16,base+64*r->vertices,r->indices);
        if (rc) return rc;
    }
    if (!pm.published++) {
        char buf[112];
        sceClibSnprintf(buf,sizeof buf,"[player] submitted %u GXM draws, live part mask %02x\n",
                        pm.count,pm.mask);
        mhgu_aot_log_line(buf);
    }
    return 0;
}

void title_player_discard(void)
{
    pthread_mutex_lock(&pm_lock);
    pm.mask=pm.count=0;
    pthread_mutex_unlock(&pm_lock);
}

static int pm_end_frame(void)
{
    pthread_mutex_lock(&pm_lock);
    int rc=0;
    if (!pm.bad && pm.count) { perf.chars++; rc=pm_render(); }
    pm.mask=pm.count=0;
    pthread_mutex_unlock(&pm_lock);
    return rc;
}

static bool pm_cleanup(int *err)
{
    if (pm.fd>=0) { sceIoClose(pm.fd); pm.fd=-1; }
    if (pm.fp && sceGxmShaderPatcherReleaseFragmentProgram(s_tf.patcher,pm.fp)) return false;
    pm.fp=NULL;
    if (pm.vp && sceGxmShaderPatcherReleaseVertexProgram(s_tf.patcher,pm.vp)) return false;
    pm.vp=NULL;
    if (pm.fs && sceGxmShaderPatcherUnregisterProgram(s_tf.patcher,pm.fs)) return false;
    pm.fs=NULL;
    if (pm.vs && sceGxmShaderPatcherUnregisterProgram(s_tf.patcher,pm.vs)) return false;
    pm.vs=NULL;
    if (pm.storage.owned && !tf_block_release(&pm.storage,"player_mesh",err)) return false;
    memset(&pm,0,sizeof pm);
    pm.fd=-1;
    return true;
}

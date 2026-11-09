/* etc1enc.c -- offline ETC1 encoder for the Vita texture pipeline.
 *
 * One invocation handles one source texture completely:
 *   etc1enc <width> <height> <in.rgba> <out_color.etc1> [out_alpha.etc1] [--max-side N]
 *
 *   in.rgba        level-0 RGBA8, decoded from the Switch TEX by the Python driver
 *   out_color.etc1 the colour map: downsampled to --max-side, ETC1, full mip chain
 *   out_alpha.etc1 (optional) the alpha twin: R=G=B=A of the same pixels, same tier, same mips
 *
 * The output is level data only (no container): level 0's blocks first, then every halved level
 * down to 1x1, each level ceil(w/4)*ceil(h/4)*8 bytes, in Vita GXM's linear block order.  The
 * Python driver records the exact per-level byte counts for the build-time VRAM ledger; this tool
 * also prints them to stdout as "levels <n> bytes <total> alpha <0|1>" so the two never disagree.
 *
 * Block coding follows the same bit layout tools/mhxx/tex.py decodes (the 3DS-proven reference):
 *   word0 bits  0-15 : per-pixel index LSBs, bit i = pixel i's low bit
 *   word0 bits 16-31 : per-pixel index MSBs, bit i+15 = pixel i's high bit
 *   word1 bit 0      : flip (0 = top/bottom 4x2 halves, 1 = left/right 2x4 halves)
 *   word1 bit 1      : diff (1 = 5-bit base + 3-bit signed deltas)
 *   word1 bits 2-4   : intensity table for subblock 2, bits 5-7 for subblock 1
 *   word1 bits 8-31  : base colours, per tex.py's shifts
 * Pixel i is raster order inside the 4x4 block (i = y*4 + x).
 *
 * The encoder searches flip x {individual, differential} x 8 table rows exactly, with per-pixel
 * nearest modifiers; base colours come from subblock means (the classic fast tier).  Quality is
 * measured by the roundtrip test in the driver, not asserted here.
 */
/* This host has a broken /usr/include (no sys/cdefs.h), so the tool compiles freestanding:
   -nostdinc -ffreestanding with its own declarations.  Everything it needs from libc is
   declared below; the linker resolves them against the real libc. */
typedef unsigned char uint8_t;
typedef unsigned int uint32_t;
typedef long ssize_t_;
typedef unsigned long size_t_;
struct _IO_FILE;
typedef struct _IO_FILE FILE;
extern FILE *fopen(const char *, const char *);
extern int fclose(FILE *);
extern size_t_ fread(void *, size_t_, size_t_, FILE *);
extern size_t_ fwrite(const void *, size_t_, size_t_, FILE *);
extern int printf(const char *, ...);
extern int fprintf(FILE *, const char *, ...);
extern void perror(const char *);
extern void *malloc(size_t_);
extern void free(void *);
extern void *memcpy(void *, const void *, size_t_);
extern int strcmp(const char *, const char *);
extern int atoi(const char *);
extern void exit(int);
#define NULL ((void *)0)
extern FILE *stderr;   /* libc exports it; the header that names it is missing here */

static const int MODIFIERS[8][4] = {
    {2, 8, -2, -8}, {5, 17, -5, -17}, {9, 29, -9, -29}, {13, 42, -13, -42},
    {18, 60, -18, -60}, {24, 80, -24, -80}, {33, 106, -33, -106}, {47, 183, -47, -183},
};

static uint8_t clamp8(int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); }
static int expand4(int v) { return v * 17; }
static int expand5(int v) { return (v << 3) | (v >> 2); }
static int quant5(int v) { return (v * 31 + 127) / 255; }   /* 0..255 -> 0..31, round */
static int quant4(int v) { return (v * 15 + 127) / 255; }   /* 0..255 -> 0..15, round */

/* ---- one 4x4 block ------------------------------------------------------- */
static void encode_block(const uint8_t *px, int stride, uint8_t out[8]) {
    /* px points at the block's top-left pixel; stride is the row stride in bytes (w*4). */
    int rgb[16][3];
    /* Pixel i is (x = i >> 2, y = i & 3) -- COLUMN-major, the standard ETC1 numbering and the one
       tools/mhxx/tex.py decodes (its loop reads x = i >> 2, y = i & 3).  A row-major read here was
       the first version's bug: flat blocks survived it, anything with structure failed roundtrip. */
    for (int i = 0; i < 16; i++) {
        const uint8_t *p = px + (i & 3) * stride + (i >> 2) * 4;
        rgb[i][0] = p[0]; rgb[i][1] = p[1]; rgb[i][2] = p[2];
    }
    long best_err = -1;
    uint32_t best_w0 = 0, best_w1 = 0;
    for (int flip = 0; flip <= 1; flip++) {
        int sub[16];   /* 0 or 1 per pixel */
        for (int i = 0; i < 16; i++) sub[i] = flip ? (i % 4 < 2 ? 0 : 1) : (i < 8 ? 0 : 1);
        for (int diff = 0; diff <= 1; diff++) {
            int mean[2][3] = {{0}};
            int count[2] = {0, 0};
            for (int i = 0; i < 16; i++) {
                mean[sub[i]][0] += rgb[i][0]; mean[sub[i]][1] += rgb[i][1]; mean[sub[i]][2] += rgb[i][2];
                count[sub[i]]++;
            }
            for (int s = 0; s < 2; s++)
                for (int c = 0; c < 3; c++) mean[s][c] = (mean[s][c] + count[s] / 2) / count[s];
            int base[2][3];    /* the stored 5-bit (diff) or 4-bit (ind) values */
            if (diff) {
                for (int c = 0; c < 3; c++) base[0][c] = quant5(mean[0][c]);
                for (int c = 0; c < 3; c++) {
                    int target = quant5(mean[1][c]);
                    int lo = base[0][c] - 4, hi = base[0][c] + 3;   /* 3-bit delta range -4..3 */
                    if (target < lo) target = lo;
                    if (target > hi) target = hi;
                    if (target < 0) target = 0;
                    if (target > 31) target = 31;
                    base[1][c] = target;
                }
            } else {
                for (int s = 0; s < 2; s++)
                    for (int c = 0; c < 3; c++) base[s][c] = quant4(mean[s][c]);
            }
            int dec[2][3];     /* the decoded 8-bit base the modifiers add to */
            if (diff) {
                for (int c = 0; c < 3; c++) {
                    int d = base[1][c] - base[0][c];
                    dec[0][c] = expand5(base[0][c]);
                    int v5 = base[0][c] + d;   /* == base[1][c], in range by construction */
                    dec[1][c] = clamp8(expand5(v5));
                }
            } else {
                for (int s = 0; s < 2; s++)
                    for (int c = 0; c < 3; c++) dec[s][c] = expand4(base[s][c]);
            }
            for (int row1 = 0; row1 < 8; row1++) {
                for (int row2 = 0; row2 < 8; row2++) {
                    long err = 0;
                    uint32_t w0 = 0;
                    for (int i = 0; i < 16; i++) {
                        int s = sub[i];
                        const int *m = MODIFIERS[s == 0 ? row1 : row2];
                        int best_m = 0, best_d = 1 << 30;
                        for (int k = 0; k < 4; k++) {
                            int d = 0;
                            for (int c = 0; c < 3; c++) {
                                /* compare against the CLAMPED decoded value: the decoder clamps, so
                                   a modifier that pushes past 0/255 is exact where the raw value is not */
                                int e = rgb[i][c] - clamp8(dec[s][c] + m[k]);
                                d += e * e;
                            }
                            if (d < best_d) { best_d = d; best_m = k; }
                        }
                        err += best_d;
                        /* tex.py reads mi = (idx>>i & 1) + (idx>>(i+15) & 2): the &2 mask occupies
                           its own bit, so pixel i's high index bit lives at word0 bit i+16.  An
                           earlier version wrote it at i+15 -- one position off, scrambling every
                           block whose pixels were not uniform. */
                        w0 |= (uint32_t)(best_m & 1) << i;
                        w0 |= (uint32_t)(best_m >> 1) << (i + 16);
                    }
                    if (best_err < 0 || err < best_err) {
                        best_err = err;
                        best_w0 = w0;
                        uint32_t w1 = (uint32_t)flip | (diff ? 2u : 0u)
                                    | ((uint32_t)row1 << 5) | ((uint32_t)row2 << 2);
                        if (diff) {
                            /* a negative delta cast to uint32_t sign-extends: (-1)<<24 is 0xff000000,
                               which ORs the whole high word to 1 and turns the base white.  Mask each
                               delta to its 3 bits before the shift; the decoder reads d>3 as d-8, the
                               same two's-complement value. */
                            w1 |= (uint32_t)base[0][0] << 27;
                            w1 |= (uint32_t)((base[1][0] - base[0][0]) & 7) << 24;
                            w1 |= (uint32_t)base[0][1] << 19;
                            w1 |= (uint32_t)((base[1][1] - base[0][1]) & 7) << 16;
                            w1 |= (uint32_t)base[0][2] << 11;
                            w1 |= (uint32_t)((base[1][2] - base[0][2]) & 7) << 8;
                        } else {
                            w1 |= (uint32_t)base[0][0] << 28;
                            w1 |= (uint32_t)base[1][0] << 24;
                            w1 |= (uint32_t)base[0][1] << 20;
                            w1 |= (uint32_t)base[1][1] << 16;
                            w1 |= (uint32_t)base[0][2] << 12;
                            w1 |= (uint32_t)base[1][2] << 8;
                        }
                        best_w1 = w1;
                    }
                }
            }
        }
    }
    uint32_t words[2] = { best_w0, best_w1 };
    memcpy(out, words, 8);
}

/* ---- whole-image encode: writes levels[] sizes and returns total bytes --- */
static long encode_image(const uint8_t *rgba, int w, int h, FILE *out, int *levels) {
    int n = 0;
    long total = 0;
    int cw = w, ch = h;
    const uint8_t *cur = rgba;
    uint8_t *halved = NULL;
    while (1) {
        int bw = (cw + 3) / 4, bh = (ch + 3) / 4;
        uint8_t *blocks = malloc((size_t_)bw * bh * 8);
        if (!blocks) { fprintf(stderr, "etc1enc: out of memory\n"); exit(90); }
        for (int by = 0; by < bh; by++)
            for (int bx = 0; bx < bw; bx++) {
                uint8_t blk[8];
                /* clamp reads at the right/bottom edge so padded pixels repeat the last ones */
                uint8_t patch[64];
                for (int i = 0; i < 16; i++) {
                    int x = bx * 4 + i % 4, y = by * 4 + i / 4;
                    if (x >= cw) x = cw - 1;
                    if (y >= ch) y = ch - 1;
                    memcpy(patch + i * 4, cur + (size_t_)y * cw * 4 + (size_t_)x * 4, 4);
                }
                encode_block(patch, 16, blk);
                memcpy(blocks + ((size_t_)by * bw + bx) * 8, blk, 8);
            }
        fwrite(blocks, 1, (size_t_)bw * bh * 8, out);
        total += (long)bw * bh * 8;
        if (levels) levels[n] = (int)((long)bw * bh * 8);  /* this level's byte size */
        n++;
        free(blocks);
        if (cw == 1 && ch == 1) { if (halved) free(halved); break; }
        int nw = cw > 1 ? cw / 2 : 1, nh = ch > 1 ? ch / 2 : 1;
        uint8_t *next = malloc((size_t_)nw * nh * 4);
        if (!next) { fprintf(stderr, "etc1enc: out of memory\n"); exit(90); }
        for (int y = 0; y < nh; y++)
            for (int x = 0; x < nw; x++) {
                /* 2x2 box; odd edges clamp so every source pixel counts once */
                int x0 = x * 2, y0 = y * 2, x1 = x0 + 1 < cw ? x0 + 1 : x0, y1 = y0 + 1 < ch ? y0 + 1 : y0;
                const uint8_t *a = cur + ((size_t_)y0 * cw + x0) * 4;
                const uint8_t *b = cur + ((size_t_)y0 * cw + x1) * 4;
                const uint8_t *c = cur + ((size_t_)y1 * cw + x0) * 4;
                const uint8_t *d = cur + ((size_t_)y1 * cw + x1) * 4;
                uint8_t *o = next + ((size_t_)y * nw + x) * 4;
                o[0] = (uint8_t)((a[0] + b[0] + c[0] + d[0] + 2) / 4);
                o[1] = (uint8_t)((a[1] + b[1] + c[1] + d[1] + 2) / 4);
                o[2] = (uint8_t)((a[2] + b[2] + c[2] + d[2] + 2) / 4);
                o[3] = (uint8_t)((a[3] + b[3] + c[3] + d[3] + 2) / 4);
            }
        if (halved) free(halved);
        halved = next;
        cur = next;
        cw = nw; ch = nh;
    }
    return total;
}

/* ---- area-average downsample to a max side ------------------------------- */
static uint8_t *downsample(const uint8_t *src, int w, int h, int max_side, int *ow, int *oh) {
    int side = w > h ? w : h;
    if (side <= max_side) {   /* already inside the tier: hand it back unchanged */
        uint8_t *copy = malloc((size_t_)w * h * 4);
        memcpy(copy, src, (size_t_)w * h * 4);
        *ow = w; *oh = h;
        return copy;
    }
    long scale = ((long)side << 16) / max_side;    /* 16.16 fixed-point ratio */
    int tw = (int)(((long)w << 16) / scale), th = (int)(((long)h << 16) / scale);
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    uint8_t *dst = malloc((size_t_)tw * th * 4);
    if (!dst) { fprintf(stderr, "etc1enc: out of memory\n"); exit(90); }
    for (int ty = 0; ty < th; ty++)
        for (int tx = 0; tx < tw; tx++) {
            /* source box [sx0, sx1) x [sy0, sy1) in 16.16 fixed point */
            long fx0 = ((long)tx << 16) * w / tw, fx1 = ((long)(tx + 1) << 16) * w / tw;
            long fy0 = ((long)ty << 16) * h / th, fy1 = ((long)(ty + 1) << 16) * h / th;
            long sr = 0, sg = 0, sb = 0, sa = 0, area = 0;
            for (long y = fy0 >> 16; y <= (fy1 - 1) >> 16; y++) {
                long wy = (long)0x10000;
                if ((y << 16) < fy0) wy = ((y + 1) << 16) - fy0;
                if (((y + 1) << 16) > fy1) wy = fy1 - (y << 16);
                for (long x = fx0 >> 16; x <= (fx1 - 1) >> 16; x++) {
                    long wx = 0x10000;
                    if ((x << 16) < fx0) wx = ((x + 1) << 16) - fx0;
                    if (((x + 1) << 16) > fx1) wx = fx1 - (x << 16);
                    const uint8_t *p = src + (size_t_)y * w * 4 + (size_t_)x * 4;
                    long wt = wx * wy / 0x10000;
                    sr += (long)p[0] * wt; sg += (long)p[1] * wt; sb += (long)p[2] * wt; sa += (long)p[3] * wt;
                    area += wt;
                }
            }
            uint8_t *o = dst + ((size_t_)ty * tw + tx) * 4;
            o[0] = (uint8_t)((sr + area / 2) / area);
            o[1] = (uint8_t)((sg + area / 2) / area);
            o[2] = (uint8_t)((sb + area / 2) / area);
            o[3] = (uint8_t)((sa + area / 2) / area);
        }
    *ow = tw; *oh = th;
    return dst;
}

int main(int argc, char **argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: etc1enc <width> <height> <in.rgba> <out_color.etc1> [out_alpha.etc1] [--max-side N]\n");
        return 2;
    }
    int w = atoi(argv[1]), h = atoi(argv[2]);
    int max_side = 512;   /* the policy default: everything but ui/glyph is 512 */
    const char *alpha_out = NULL;
    for (int i = 5; i < argc; i++) {
        if (!strcmp(argv[i], "--max-side") && i + 1 < argc) { max_side = atoi(argv[++i]); }
        else if (i == 5) { alpha_out = argv[i]; }
        else { fprintf(stderr, "etc1enc: bad argument %s\n", argv[i]); return 2; }
    }
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) { fprintf(stderr, "etc1enc: bad size %dx%d\n", w, h); return 2; }
    FILE *in = fopen(argv[3], "rb");
    if (!in) { perror(argv[3]); return 90; }
    size_t_ need = (size_t_)w * h * 4;
    uint8_t *rgba = malloc(need);
    if (!rgba || fread(rgba, 1, need, in) != need) { fprintf(stderr, "etc1enc: short read %s\n", argv[3]); return 90; }
    fclose(in);

    int tw, th;
    uint8_t *tiered = downsample(rgba, w, h, max_side, &tw, &th);

    /* does the source carry real alpha?  the twin is only written when some pixel is not opaque */
    int has_alpha = 0;
    for (size_t_ i = 3; i < (size_t_)w * h * 4; i += 4)
        if (rgba[i] != 255) { has_alpha = 1; break; }

    int levels[32];
    long total = 0;
    FILE *out = fopen(argv[4], "wb");
    if (!out) { perror(argv[4]); return 90; }
    total = encode_image(tiered, tw, th, out, levels);
    fclose(out);

    long alpha_total = 0;
    if (alpha_out && has_alpha) {
        uint8_t *gray = malloc((size_t_)tw * th * 4);
        for (size_t_ i = 0; i < (size_t_)tw * th; i++) {
            gray[i * 4 + 0] = gray[i * 4 + 1] = gray[i * 4 + 2] = tiered[i * 4 + 3];
            gray[i * 4 + 3] = 255;
        }
        FILE *ao = fopen(alpha_out, "wb");
        if (!ao) { perror(alpha_out); return 90; }
        alpha_total = encode_image(gray, tw, th, ao, NULL);
        fclose(ao);
        free(gray);
    }
    printf("levels %d bytes %ld alpha %d alpha_bytes %ld side %dx%d tier %d\n",
           0, total, has_alpha ? 1 : 0, alpha_total, tw, th, max_side);
    free(tiered);
    free(rgba);
    return 0;
}

/* ==========================================================
   texture.c : procedural surfaces generated at load.

   A line-for-line port of the browser build's surface recipes. Each
   recipe is a height function plus a shade function, evaluated exactly
   as buildSurface() does: fill a height field first, then shade from it.

   Only the colour map is produced. The browser build also derives a
   normal map and a roughness map from the same height field and feeds
   them to a PBR material; the Vita draws through the fixed-function
   pipeline with lighting baked into vertex colours, so there is no
   per-pixel lighting for those maps to drive.

   Arithmetic is done in `treal` (double) to match the browser's numbers
   bit for bit - the recipes threshold on noise (chips, pits, flecks,
   knots), so a float rounding difference does not just shift a value,
   it flips a feature on or off.
   ========================================================== */
#include "texture.h"
#include <stdlib.h>
#include <math.h>
#include <string.h>

typedef double treal;

#define TPI 3.14159265358979323846

static treal cl01(treal v) { return v < 0 ? 0 : (v > 1 ? 1 : v); }
static treal tmin2(treal a, treal b) { return a < b ? a : b; }

/* ---------------- noise ---------------- */
/* integer hash, matching the browser's Math.imul chain exactly: the
   result is the full 32-bit word scaled by 2^32-1, not a truncation */
static treal ihash(int x, int y, int s) {
    unsigned int h = (unsigned int)x * 374761393u
                   ^ (unsigned int)y * 668265263u
                   ^ (unsigned int)s * 1274126177u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return (treal)(h ^ (h >> 16)) / 4294967295.0;
}
static treal smooth5(treal t) { return t * t * t * (t * (t * 6 - 15) + 10); }

/* the hash of every lattice point, kept per (period, seed) while a batch of
   surfaces is generated: the same values ihash gives, looked up instead of
   recomputed per texel. lattice_clear() frees them afterwards. */
#define LAT_SLOTS 1024
static struct { int key; treal *t; } sLat[LAT_SLOTS];
static const treal *lattice(int p, int seed) {
    int key, k, x, y;
    unsigned int h;
    if (p >= 1024 || seed < 0 || seed >= 65536) return NULL;
    key = seed * 1024 + p;
    h = ((unsigned int)key * 2654435761u) >> 22;
    for (k = 0; k < LAT_SLOTS; k++) {
        int s = (int)((h + (unsigned int)k) & (LAT_SLOTS - 1));
        if (sLat[s].t && sLat[s].key == key) return sLat[s].t;
        if (!sLat[s].t) {
            treal *t = (treal *)malloc(sizeof(treal) * (size_t)p * p);
            if (!t) return NULL;
            for (y = 0; y < p; y++) for (x = 0; x < p; x++) t[y * p + x] = ihash(x, y, seed);
            sLat[s].key = key; sLat[s].t = t;
            return t;
        }
    }
    return NULL;
}
static void lattice_clear(void) {
    int s;
    for (s = 0; s < LAT_SLOTS; s++) { free(sLat[s].t); sLat[s].t = NULL; }
}

static int per_of(treal per) {
    treal r = floor(per + 0.5);      /* Math.round */
    int p = (int)r;
    return p < 1 ? 1 : p;
}

/* periodic value noise, so every texture tiles without a visible seam */
static treal pnoise(treal x, treal y, treal per, int seed) {
    int xi = (int)floor(x), yi = (int)floor(y);
    treal xf = x - xi, yf = y - yi;
    int p = per_of(per);
    int x0 = ((xi % p) + p) % p, x1 = ((xi + 1) % p + p) % p;
    int y0 = ((yi % p) + p) % p, y1 = ((yi + 1) % p + p) % p;
    treal u = smooth5(xf), v = smooth5(yf);
    const treal *L = lattice(p, seed);
    treal a, b, c, d;
    if (L) {
        a = L[y0 * p + x0]; b = L[y0 * p + x1];
        c = L[y1 * p + x0]; d = L[y1 * p + x1];
    } else {
        a = ihash(x0, y0, seed); b = ihash(x1, y0, seed);
        c = ihash(x0, y1, seed); d = ihash(x1, y1, seed);
    }
    return (a * (1 - u) + b * u) * (1 - v) + (c * (1 - u) + d * u) * v;
}
static treal pfbm(treal x, treal y, treal per, int oct, int seed) {
    treal amp = 0.5, f = 1, sum = 0, norm = 0;
    int i;
    for (i = 0; i < oct; i++) {
        sum += pnoise(x * f, y * f, per * f, seed + i * 17) * amp;
        norm += amp; amp *= 0.5; f *= 2;
    }
    return sum / norm;
}
/* ridged noise reads as cracks and fractures */
static treal pridge(treal x, treal y, treal per, int oct, int seed) {
    return 1 - fabs(pfbm(x, y, per, oct, seed) * 2 - 1);
}
/* cellular noise: distance to the nearest scattered feature point */
static treal worley(treal x, treal y, treal per, int seed) {
    int xi = (int)floor(x), yi = (int)floor(y);
    int p = per_of(per);
    treal best = 9;
    const treal *LX = lattice(p, seed), *LY = lattice(p, seed + 91);
    int ox, oy;
    for (ox = -1; ox <= 1; ox++) {
        for (oy = -1; oy <= 1; oy++) {
            int cx = xi + ox, cy = yi + oy;
            int wx = ((cx % p) + p) % p, wy = ((cy % p) + p) % p;
            treal fx = cx + (LX ? LX[wy * p + wx] : ihash(wx, wy, seed));
            treal fy = cy + (LY ? LY[wy * p + wx] : ihash(wx, wy, seed + 91));
            treal dx = fx - x, dy = fy - y;
            treal d = dx * dx + dy * dy;
            if (d < best) best = d;
        }
    }
    return cl01(sqrt(best));
}

/* Uint8ClampedArray assignment semantics: clamp, then round half to even */
static unsigned char to_u8(treal v) {
    treal f, d;
    long i;
    if (!(v > 0)) return 0;          /* also catches NaN */
    if (v >= 255) return 255;
    f = floor(v); d = v - f; i = (long)f;
    if (d > 0.5) return (unsigned char)(i + 1);
    if (d < 0.5) return (unsigned char)i;
    return (unsigned char)((i & 1) ? i + 1 : i);
}
static void tint(treal k, treal r, treal g, treal b, unsigned char *out) {
    out[0] = to_u8(cl01(k * r / 255) * 255);
    out[1] = to_u8(cl01(k * g / 255) * 255);
    out[2] = to_u8(cl01(k * b / 255) * 255);
    out[3] = 255;
}

/* ---------------- recipes ----------------
   All are near-white so the vertex colour does the tinting. */

/* ---- stoneFloorSurface ---- */
static treal h_floor(treal u, treal v, int seed, int coarse) {
    treal edge = tmin2(tmin2(u, v), tmin2(1 - u, 1 - v));
    treal grout = edge < 0.055 ? -0.9 * (1 - edge / 0.055) : 0;
    treal slab  = pfbm(u * 5, v * 5, 5, 4, seed) * 0.55;
    treal grain = pfbm(u * 34, v * 34, 34, 2, seed + 5) * 0.13;
    treal chip  = (1 - worley(u * 7, v * 7, 7, seed + 11)) > 0.82 ? -0.28 : 0;
    treal crack = pridge(u * 4, v * 4, 4, 3, seed + 23);
    (void)coarse;
    crack = crack > 0.86 ? -(crack - 0.86) * 4.2 : 0;
    return grout + slab + grain + chip + crack;
}
static void s_floor(treal h, treal u, treal v, int seed, int coarse, int size,
                    unsigned char *out) {
    treal edge = tmin2(tmin2(u, v), tmin2(1 - u, 1 - v));
    treal k = 0.72 + h * 0.5;
    (void)coarse;
    if (edge < 0.055) k *= 0.44;                  /* grout line, trodden dirt */
    if (h < -0.15) k *= 0.7;                      /* crevices hold grime */
    if (ihash((int)(u * size), (int)(v * size), seed + 3) > 0.986) k += 0.26;
    tint(k, 220, 214, 206, out);
}

/* ---- masonrySurface ---- */
#define MASON_ROWS 5
#define MASON_COLS 3
static void brick_of(treal u, treal v, int *rx, int *ry, treal *fx, treal *fy) {
    int r = (int)floor(v * MASON_ROWS);
    treal off = (r % 2) * 0.5;
    treal t = u * MASON_COLS + off;
    *ry = r;
    *rx = (int)floor(t);
    *fx = t - floor(t);
    *fy = v * MASON_ROWS - r;
}
static treal mason_m(treal fx, treal fy) {
    return tmin2(tmin2(fx, 1 - fx), tmin2(fy, 1 - fy));
}
static treal h_mason(treal u, treal v, int seed, int coarse) {
    int rx, ry; treal fx, fy, m, mortar, face, pit;
    (void)coarse;
    brick_of(u, v, &rx, &ry, &fx, &fy);
    m = mason_m(fx, fy);
    mortar = m < 0.06 ? -1.0 * (1 - m / 0.06) : 0;
    face = pfbm(u * 10, v * 10, 10, 4, seed) * 0.5;
    pit = (1 - worley(u * 12, v * 12, 12, seed + 7)) > 0.86 ? -0.3 : 0;
    return mortar + face + pit;
}
static void s_mason(treal h, treal u, treal v, int seed, int coarse, int size,
                    unsigned char *out) {
    int rx, ry; treal fx, fy, m, tone, streak, k;
    (void)coarse; (void)size;
    brick_of(u, v, &rx, &ry, &fx, &fy);
    m = mason_m(fx, fy);
    tone = 0.86 + ihash(rx, ry, seed + 31) * 0.34;   /* every block differs */
    streak = pfbm(u * 3, v * 14, 14, 2, seed + 41) * 0.16;
    k = (0.6 + h * 0.55) * tone - streak;
    if (m < 0.06) k *= 0.52;
    tint(k, 218, 213, 208, out);
}

/* ---- rockSurface ---- */
static treal h_rock(treal u, treal v, int seed, int coarse) {
    treal mass = pfbm(u * 6, v * 6, 6, 4, seed) * 0.8;
    treal frac = pridge(u * 5, v * 5, 5, 3, seed + 9);
    (void)coarse;
    return mass + (frac > 0.8 ? -(frac - 0.8) * 3.0 : 0);
}
static void s_rock(treal h, treal u, treal v, int seed, int coarse, int size,
                   unsigned char *out) {
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    tint(0.66 + h * 0.6, 216, 214, 214, out);
}

/* ---- boneSurface ---- */
static treal h_bone(treal u, treal v, int seed, int coarse) {
    treal stri = pfbm(u * 3, v * 22, 22, 3, seed) * 0.6;   /* lengthwise striation */
    treal pore = (1 - worley(u * 16, v * 16, 16, seed + 13)) > 0.8 ? -0.35 : 0;
    (void)coarse;
    return stri + pore;
}
static void s_bone(treal h, treal u, treal v, int seed, int coarse, int size,
                   unsigned char *out) {
    treal k = 0.82 + h * 0.34;
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    if (h < -0.1) k *= 0.78;
    tint(k, 232, 226, 205, out);
}

/* ---- clothSurface ---- */
static treal h_cloth(treal u, treal v, int seed, int coarse) {
    treal warp = sin(u * TPI * 2 * 26) * 0.5 + 0.5;
    treal weft = sin(v * TPI * 2 * 26) * 0.5 + 0.5;
    treal weave = warp * weft * 0.5;
    treal fibre = pfbm(u * 30, v * 30, 30, 2, seed) * 0.28;
    treal fold = pfbm(u * 3, v * 3, 3, 3, seed + 19) * 0.3;
    (void)coarse;
    return weave + fibre + fold;
}
static void s_cloth(treal h, treal u, treal v, int seed, int coarse, int size,
                    unsigned char *out) {
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    tint(0.74 + h * 0.42, 222, 218, 210, out);
}

/* ---- leatherSurface ---- */
static treal h_leather(treal u, treal v, int seed, int coarse) {
    treal grain = worley(u * 14, v * 14, 14, seed) * 0.55;   /* pebbled hide */
    treal crease = pridge(u * 4, v * 4, 4, 2, seed + 27);
    (void)coarse;
    return grain + (crease > 0.84 ? -(crease - 0.84) * 2.4 : 0)
         + pfbm(u * 20, v * 20, 20, 2, seed + 5) * 0.16;
}
static void s_leather(treal h, treal u, treal v, int seed, int coarse, int size,
                      unsigned char *out) {
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    tint(0.66 + h * 0.5, 220, 210, 198, out);
}

/* ---- metalSurface ---- */
static treal h_metal(treal u, treal v, int seed, int coarse) {
    treal brush = sin(v * 260 + pfbm(u * 4, v * 4, 4, 2, seed) * 14);
    treal scratch = brush > 0.94 ? -0.4 : 0;                 /* brushed lines */
    treal pit = (1 - worley(u * 18, v * 18, 18, seed + 3)) > 0.9 ? -0.5 : 0;
    (void)coarse;
    return scratch + pit + pfbm(u * 9, v * 9, 9, 3, seed + 7) * 0.3;
}
static void s_metal(treal h, treal u, treal v, int seed, int coarse, int size,
                    unsigned char *out) {
    treal k = 0.78 + h * 0.42;
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    if (h < -0.2) k *= 0.72;                                 /* pits read darker */
    tint(k, 224, 226, 230, out);
}

/* ---- woodSurface ---- */
static treal h_wood(treal u, treal v, int seed, int coarse) {
    treal rings = fabs(sin((v * 9 + pfbm(u * 2, v * 2, 2, 2, seed) * 2.4) * TPI));
    treal grain = pfbm(u * 4, v * 40, 40, 2, seed + 11) * 0.3;
    treal knot = worley(u * 3, v * 3, 3, seed + 17) < 0.16 ? -0.4 : 0;
    (void)coarse;
    return rings * 0.45 + grain + knot;
}
static void s_wood(treal h, treal u, treal v, int seed, int coarse, int size,
                   unsigned char *out) {
    (void)u; (void)v; (void)seed; (void)coarse; (void)size;
    tint(0.62 + h * 0.55, 226, 205, 176, out);
}

/* ---- skinSurface(seed, coarse) ---- */
static treal h_skin(treal u, treal v, int seed, int coarse) {
    treal sc = coarse ? 26 : 40;
    treal pore = (1 - worley(u * sc, v * sc, sc, seed)) * 0.3;
    treal mottle = pfbm(u * 6, v * 6, 6, 3, seed + 9) * 0.6;
    return pore + mottle;
}
static void s_skin(treal h, treal u, treal v, int seed, int coarse, int size,
                   unsigned char *out) {
    (void)u; (void)v; (void)seed; (void)size;
    tint((coarse ? 0.72 : 0.8) + h * (coarse ? 0.46 : 0.34), 236, 222, 212, out);
}

/* ---------------- recipe table ---------------- */
typedef treal (*HeightFn)(treal u, treal v, int seed, int coarse);
typedef void  (*ShadeFn)(treal h, treal u, treal v, int seed, int coarse,
                         int size, unsigned char *out);

typedef struct {
    HeightFn height;
    ShadeFn  shade;
    int      seed;
    int      size;
    int      coarse;
} Recipe;

/* same order and seeds as the browser build's buildSurfaces() */
static const Recipe kRecipe[SURF_COUNT] = {
    { h_floor,   s_floor,   101, TEX_WORLD, 0 },
    { h_mason,   s_mason,   111, TEX_WORLD, 0 },
    { h_rock,    s_rock,     71, TEX_ACTOR, 0 },
    { h_bone,    s_bone,     21, TEX_ACTOR, 0 },
    { h_cloth,   s_cloth,    31, TEX_ACTOR, 0 },
    { h_leather, s_leather,  41, TEX_ACTOR, 0 },
    { h_metal,   s_metal,    51, TEX_ACTOR, 0 },
    { h_wood,    s_wood,     61, TEX_ACTOR, 0 },
    { h_skin,    s_skin,      3, TEX_ACTOR, 0 },
    { h_skin,    s_skin,     11, TEX_ACTOR, 1 }
};

int tex_size_of(int surf) {
    if (surf < 0 || surf >= SURF_COUNT) return 0;
    return kRecipe[surf].size;
}

void tex_gen(int surf, unsigned char *rgba) {
    const Recipe *rc;
    int S, x, y;
    treal *H;
    if (surf < 0 || surf >= SURF_COUNT) return;
    rc = &kRecipe[surf];
    S = rc->size;
    H = (treal *)malloc(sizeof(treal) * (size_t)S * S);
    if (!H) return;
    for (y = 0; y < S; y++)
        for (x = 0; x < S; x++)
            H[y * S + x] = rc->height((treal)x / S, (treal)y / S,
                                      rc->seed, rc->coarse);
    for (y = 0; y < S; y++)
        for (x = 0; x < S; x++) {
            int i = y * S + x;
            rc->shade(H[i], (treal)x / S, (treal)y / S, rc->seed, rc->coarse,
                      S, &rgba[i * 4]);
        }
    free(H);
    lattice_clear();
}


/* ==========================================================
   Per-floor stone sets: a port of the browser build's PART 0b.

   Each floor has its own floor, upper-wall and lower-wall surfaces,
   plus a glow map for the Emberdeep's lava seams. Like the recipes
   above, every expression follows the browser's order of operations in
   double precision, so the colour bytes match it exactly (make texcheck).
   Only the colour and glow paths are ported; the browser's height,
   roughness and normal maps feed lighting the Vita bakes instead.
   ========================================================== */

static treal tmax2(treal a, treal b) { return a > b ? a : b; }
static treal sstep(treal a, treal b, treal x) {
    treal t = cl01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
static treal mixc(treal a, treal b, treal t) { return a + (b - a) * t; }
static int wrapi(int i, int n) { return ((i % n) + n) % n; }
static int jsround(treal x) { return (int)floor(x + 0.5); }   /* Math.round */

/* a coarse periodic grid of low-frequency noise, read back bilinearly.
   Stored as float because the browser keeps it in a Float32Array. */
typedef struct { int res; float *d; } Field;
typedef treal (*FieldFn)(treal u, treal v, int seed);
static int field_make(Field *f, int res, FieldFn fn, int seed) {
    int x, y;
    f->res = res;
    f->d = (float *)malloc(sizeof(float) * (size_t)res * res);
    if (!f->d) return 0;
    for (y = 0; y < res; y++)
        for (x = 0; x < res; x++)
            f->d[y * res + x] = (float)fn((treal)x / res, (treal)y / res, seed);
    return 1;
}
static void field_free(Field *f) { free(f->d); f->d = NULL; }
static treal fat(const Field *f, treal u, treal v) {
    int r = f->res;
    treal x = u * r, y = v * r;
    int xi = (int)floor(x), yi = (int)floor(y);
    treal xf = x - xi, yf = y - yi;
    int x0 = wrapi(xi, r), y0 = wrapi(yi, r);
    int x1 = (x0 + 1) % r, y1 = (y0 + 1) % r;
    const float *d = f->d;
    return ((treal)d[y0 * r + x0] * (1 - xf) + (treal)d[y0 * r + x1] * xf) * (1 - yf) +
           ((treal)d[y1 * r + x0] * (1 - xf) + (treal)d[y1 * r + x1] * xf) * yf;
}

static void glow_rgb(treal e, unsigned char *out) {
    treal k = sstep(0, 0.35, e);
    out[0] = to_u8(255 * k * cl01(0.35 + e * 1.4));
    out[1] = to_u8(255 * k * sstep(0.2, 1.0, e) * 0.82);
    out[2] = to_u8(255 * k * sstep(0.75, 1.0, e) * 0.45);
}

static treal grit(treal u, treal v, treal f, int seed) {
    return pnoise(u * f, v * f, f, seed) * 0.55 +
           pnoise(u * f * 2.5, v * f * 2.5, f * 2.5, seed + 1) * 0.45;
}

typedef struct { treal e, cu, cv; int id; } Slab;
static void slab_at(treal u, treal v, int seed, treal wob,
                    const Field *warpU, const Field *warpV, Slab *S) {
    int qx = u < 0.5 ? 0 : 1, qy = v < 0.5 ? 0 : 1;
    treal lu = u * 2 - qx, lv = v * 2 - qy;
    treal wu = lu + (fat(warpU, u, v) - 0.5) * wob;
    treal wv = lv + (fat(warpV, u, v) - 0.5) * wob;
    int kind = (int)floor(ihash(qx, qy, seed + 5) * 3);
    treal sx = 0.5 + (ihash(qx, qy, seed + 6) - 0.5) * 0.3;
    treal sy = 0.5 + (ihash(qx, qy, seed + 7) - 0.5) * 0.3;
    treal x0 = 0, x1 = 1, y0 = 0, y1 = 1, e;
    int id = qx + qy * 2;
    if (kind >= 1) { if (wv < sy) y1 = sy; else { y0 = sy; id += 4; } }
    if (kind == 2) { if (wu < sx) x1 = sx; else { x0 = sx; id += 8; } }
    e = tmin2(tmin2(tmin2(wu - x0, x1 - wu), wv - y0), y1 - wv);
    S->e = tmin2(tmin2(tmin2(tmin2(e, lu), 1 - lu), lv), 1 - lv);
    S->id = id;
    S->cu = (wu - x0) / (x1 - x0) - 0.5;
    S->cv = (wv - y0) / (y1 - y0) - 0.5;
}

typedef struct { treal e; int id, row; } Course;
static void course_at(treal u, treal v, int rows, int seed, treal wob,
                      const Field *warp, Course *C) {
    treal vv = v + (fat(warp, u, v) - 0.5) * wob;
    treal rf = vv * rows;
    int ry = (int)floor(rf);
    treal fy = rf - ry;
    int row = wrapi(ry, rows);
    int n = 2 + (int)floor(ihash(row, 1, seed) * 3);
    treal uu = u + ihash(row, 2, seed) + (fat(warp, v, u) - 0.5) * wob * 0.6;
    treal t = uu * n;
    int bx = (int)floor(t);
    treal fx = t - bx;
    treal ex = tmin2(fx, 1 - fx) / n * 2.3;
    treal ey = tmin2(fy, 1 - fy) / rows * 1.75;
    C->e = tmin2(ex, ey);
    C->id = wrapi(bx, n) * 7 + row * 31;
    C->row = row;
}

static treal bone_scatter(treal u, treal v, int N, int seed, treal density) {
    treal x = u * N, y = v * N, best = 0;
    int xi = (int)floor(x), yi = (int)floor(y), ox, oy;
    for (oy = -1; oy <= 1; oy++) {
        for (ox = -1; ox <= 1; ox++) {
            int cx = xi + ox, cy = yi + oy, wx = wrapi(cx, N), wy = wrapi(cy, N);
            treal l0 = ihash(wx, wy, seed), l1, l2, l3, l4;
            treal px, py, ang, ca, sa, len, rad, dx, dy, a, b, ta, knob, dd;
            if (l0 > density) continue;
            l1 = ihash(wx, wy, seed + 1); l2 = ihash(wx, wy, seed + 2);
            l3 = ihash(wx, wy, seed + 3); l4 = ihash(wx, wy, seed + 4);
            px = cx + 0.2 + l1 * 0.6; py = cy + 0.2 + l2 * 0.6;
            ang = l3 * TPI; ca = cos(ang); sa = sin(ang);
            len = 0.1 + l4 * 0.32; rad = 0.045 + l2 * 0.04;
            dx = x - px; dy = y - py;
            a = dx * ca + dy * sa; b = -dx * sa + dy * ca;
            ta = a < -len ? -len : (a > len ? len : a);
            knob = 1 + (l4 > 0.45 ? 0.6 : 0.15) * sstep(0.6, 1, fabs(ta) / len);
            dd = sqrt((a - ta) * (a - ta) + b * b) / (rad * knob);
            if (dd < 1) best = tmax2(best, sqrt(1 - dd * dd));
        }
    }
    return best;
}

/* one texel's sample: colour and glow (height kept where colour reads it) */
typedef struct { treal r, g, b, e; } Px;

/* ---------- field generators (each a pfbm with fixed frequency) ---------- */
#define FIELD_FN(name, freq, oct) \
    static treal name(treal u, treal v, int seed) { return pfbm(u * freq, v * freq, freq, oct, seed); }
FIELD_FN(ff_8_2, 8, 2)   FIELD_FN(ff_6_4, 6, 4)   FIELD_FN(ff_5_4, 5, 4)
FIELD_FN(ff_3_3, 3, 3)   FIELD_FN(ff_5_2, 5, 2)   FIELD_FN(ff_9_4, 9, 4)
FIELD_FN(ff_4_3, 4, 3)   FIELD_FN(ff_7_2, 7, 2)   FIELD_FN(ff_16_3, 16, 3)
FIELD_FN(ff_6_3, 6, 3)   FIELD_FN(ff_9_2, 9, 2)   FIELD_FN(ff_6_2, 6, 2)
FIELD_FN(ff_8_4, 8, 4)   FIELD_FN(ff_5_3, 5, 3)
/* the undercroft's water streaks stretch the noise: x * 28, y * 2, period 28 */
static treal ff_streak(treal u, treal v, int seed) { return pfbm(u * 28, v * 2, 28, 2, seed); }

/* ---------- the Undercroft ---------- */
typedef struct {
    int seed;
    Field wU, wV, big, moss, damp, warp, wbig, wmoss, streak, dust, lumps, wgrime, obs, lava, ash;
} SetCtx;

static void uc_floor(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    Slab S; treal e, GR = 0.022, tone, tone2, B, grain, bevel, tilt, h, pit, pitR, pitOn, cr, crack;
    treal shade, r, g, b, M, nearj, ma, wet;
    int grout;
    slab_at(u, v, seed, 0.05, &c->wU, &c->wV, &S);
    e = S.e;
    tone = ihash(S.id, 3, seed); tone2 = ihash(S.id, 9, seed);
    B = fat(&c->big, u, v);
    grain = grit(u, v, 80, seed + 12);
    bevel = sstep(GR, GR + 0.05, e);
    tilt = S.cu * (tone - 0.5) * 0.3 + S.cv * (tone2 - 0.5) * 0.3;
    h = bevel * 0.45 + B * 0.42 + grain * 0.08 + tilt;
    pit = worley(u * 26, v * 26, 26, seed + 13);
    pitR = 0.05 + ihash((int)floor(u * 26), (int)floor(v * 26), seed + 14) * 0.12;
    pitOn = (pit < pitR && B > 0.55) ? 1 - pit / pitR : 0;
    h -= pitOn * 0.2;
    cr = pridge(u * 6, v * 6, 6, 3, seed + 23);
    crack = sstep(0.935, 0.975, cr) * sstep(0.35, 0.55, B);
    h -= crack * 0.35;
    if (e < 0.06 && B < 0.4) h -= (0.06 - e) * 5;
    grout = e < GR;
    if (grout) h = -0.55 + grain * 0.1;
    shade = (0.74 + h * 0.42) * (0.9 + grain * 0.2);
    r = mixc(118, 100, tone) * shade; g = mixc(108, 100, tone) * shade; b = mixc(94, 103, tone) * shade;
    M = fat(&c->moss, u, v);
    nearj = 1 - sstep(GR, GR + 0.09, e);
    ma = sstep(0.5, 0.68, M) * tmax2(tmax2(nearj, crack), pitOn * 0.7);
    if (grout) ma = tmax2(ma, sstep(0.42, 0.6, M));
    if (grout && ma < 0.3) { r = 38 + grain * 10; g = 34 + grain * 9; b = 30 + grain * 8; }
    if (ma > 0) {
        treal tuft = pnoise(u * 160, v * 160, 160, seed + 61);
        treal mm = ma * (0.55 + tuft * 0.45);
        r = mixc(r, 56 + tuft * 26, mm); g = mixc(g, 76 + tuft * 30, mm); b = mixc(b, 34 + tuft * 12, mm);
    }
    wet = sstep(0.56, 0.7, fat(&c->damp, u, v));
    if (wet > 0) {
        r *= 1 - wet * 0.32; g *= 1 - wet * 0.3; b *= 1 - wet * 0.26;
        if (!grout) {
            treal pd = sstep(0.6, 0.9, wet) * sstep(0.42, 0.32, B);
            if (pd > 0) { r *= 1 - pd * 0.25; g *= 1 - pd * 0.22; b *= 1 - pd * 0.14; }
        }
    }
    s->r = r; s->g = g; s->b = b; s->e = 0;
}

static void uc_wall(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    Course C; treal tone, B, grain, pil, h, pit, shade, r, g, b, wl, ma;
    course_at(u, v, 4, seed, 0.03, &c->warp, &C);
    tone = ihash(C.id, 3, seed);
    B = fat(&c->wbig, u, v);
    grain = grit(u, v, 48, seed + 17);
    pil = sstep(0.02, 0.1, C.e);
    h = pil * 0.5 + B * 0.5 + grain * 0.1;
    pit = worley(u * 16, v * 16, 16, seed + 19);
    if (pit < 0.13 && B > 0.5) h -= (1 - pit / 0.13) * 0.25;
    shade = (0.7 + h * 0.45) * (0.9 + grain * 0.2);
    r = mixc(92, 80, tone) * shade; g = mixc(86, 80, tone) * shade; b = mixc(80, 86, tone) * shade;
    if (C.e < 0.02) { r = 44 + grain * 9; g = 40 + grain * 8; b = 36 + grain * 7; }
    wl = sstep(0.6, 0.8, fat(&c->streak, u, v)) * sstep(0.45, 0.7, fat(&c->wmoss, v, u)) * (0.3 + v * 0.7);
    r *= 1 - wl * 0.26; g *= 1 - wl * 0.23; b *= 1 - wl * 0.18;
    ma = sstep(0.52, 0.7, fat(&c->wmoss, u, v)) * (1 - sstep(0.02, 0.06, C.e));
    if (ma > 0) {
        treal tuft = pnoise(u * 120, v * 120, 120, seed + 23);
        treal mm = ma * (0.5 + tuft * 0.5);
        r = mixc(r, 54 + tuft * 22, mm); g = mixc(g, 74 + tuft * 26, mm); b = mixc(b, 34 + tuft * 10, mm);
    }
    s->r = r; s->g = g; s->b = b; s->e = 0;
}

static void uc_low(SetCtx *c, treal u, treal v, Px *t) {
    treal up = sstep(0.4, 1.0, v), n, grime, mm;
    if (up <= 0) return;
    n = fat(&c->wmoss, u * 1, v);
    grime = up * (0.5 + n * 0.5);
    t->r *= 1 - grime * 0.42; t->g *= 1 - grime * 0.38; t->b *= 1 - grime * 0.34;
    mm = sstep(0.42, 0.62, n) * up * 0.85;
    t->r = mixc(t->r, 50, mm); t->g = mixc(t->g, 70, mm); t->b = mixc(t->b, 32, mm);
}

/* ---------- the Ossuary ---------- */
static void os_floor(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    Slab S; treal e, GR = 0.018, tone, tone2, B, grain, bevel, tilt, h, cr, crack, shade, r, g, b, D, da, bn;
    int grout;
    slab_at(u, v, seed, 0.035, &c->wU, &c->wV, &S);
    e = S.e;
    tone = ihash(S.id, 3, seed); tone2 = ihash(S.id, 9, seed);
    B = fat(&c->big, u, v);
    grain = grit(u, v, 96, seed + 12);
    bevel = sstep(GR, GR + 0.07, e);
    tilt = S.cu * (tone - 0.5) * 0.24 + S.cv * (tone2 - 0.5) * 0.24;
    h = bevel * 0.38 + B * 0.32 + grain * 0.06 + tilt;
    cr = pridge(u * 5, v * 5, 5, 4, seed + 23);
    crack = sstep(0.95, 0.982, cr);
    h -= crack * 0.4;
    grout = e < GR;
    shade = (0.78 + h * 0.36) * (0.93 + grain * 0.14);
    r = mixc(132, 118, tone) * shade; g = mixc(126, 116, tone) * shade; b = mixc(110, 108, tone) * shade;
    if (crack > 0) { treal cd = 1 - crack * 0.38; r *= cd; g *= cd; b *= cd; }
    if (grout) { r = 66 + grain * 10; g = 62 + grain * 9; b = 54 + grain * 8; }
    D = fat(&c->dust, u, v);
    da = sstep(0.5, 0.7, D) * tmax2(tmax2(1 - sstep(GR, GR + 0.08, e), sstep(0.45, 0.3, B)), crack);
    if (da > 0) {
        r = mixc(r, 150, da * 0.8); g = mixc(g, 144, da * 0.8); b = mixc(b, 128, da * 0.8);
    }
    bn = bone_scatter(u, v, 16, seed + 500, 0.075);
    if (bn > 0) {
        treal bt = (0.6 + bn * 0.3) * (0.9 + grain * 0.2), bc = sstep(0, 0.3, bn) * 0.85;
        r = mixc(r, 168 * bt, bc); g = mixc(g, 158 * bt, bc); b = mixc(b, 132 * bt, bc);
    }
    s->r = r; s->g = g; s->b = b; s->e = 0;
}

#define OS_BR  0.12
#define OS_BSP (2.3 / 16)
#define OS_SK  0.64
#define OS_SKH 0.36
#define OS_SSP (2.3 / 7)
typedef struct { treal tone, hole; } BoneOut;
static treal os_bone_end(int seed, treal X, treal Y, treal top, int idxSalt, BoneOut *out) {
    int row = (int)floor((Y - top) / OS_BR), rr;
    treal best = 0, tone = 0;
    for (rr = row - 1; rr <= row + 1; rr++) {
        treal cy, off;
        int k, kk;
        if (rr < 0 || rr > 3) continue;
        cy = top + rr * OS_BR + OS_BR / 2; off = (rr % 2) * OS_BSP / 2;
        k = jsround((X - off) / OS_BSP);
        for (kk = k - 1; kk <= k + 1; kk++) {
            int kw = wrapi(kk, 16), salt = idxSalt + rr * 16 + kw;
            treal jx = (ihash(salt, 1, seed) - 0.5) * 0.016, jy = (ihash(salt, 2, seed) - 0.5) * 0.016;
            treal rad = 0.05 + ihash(salt, 3, seed) * 0.014;
            treal dx = (X - (off + kk * OS_BSP + jx)) / (rad * 1.12), dy = (Y - (cy + jy)) / rad;
            treal d2 = dx * dx + dy * dy;
            if (d2 < 1) {
                treal dome = sqrt(1 - d2) * (0.7 + ihash(salt, 4, seed) * 0.5);
                if (ihash(salt, 5, seed) < 0.6) dome -= 0.25 * exp(-dx * dx * 40) * (1 - d2);
                if (dome > best) { best = dome; tone = ihash(salt, 6, seed); }
            }
        }
    }
    out->tone = tone;
    out->hole = 0;
    return best;
}
static treal os_skull(int seed, treal X, treal Y, BoneOut *out) {
    int k = jsround((X - OS_SSP / 2) / OS_SSP);
    treal cx = OS_SSP / 2 + k * OS_SSP, cy = OS_SK + OS_SKH / 2 + 0.01;
    int salt = 900 + wrapi(k, 7);
    treal tilt = (ihash(salt, 1, seed) - 0.5) * 0.3;
    treal lx = X - cx, ly = Y - cy;
    treal x = lx * cos(tilt) + ly * sin(tilt), y = -lx * sin(tilt) + ly * cos(tilt);
    treal dx = x / 0.118, dy = y / 0.142, d2 = dx * dx + dy * dy;
    treal hgt, ex, ey, eye, ny;
    out->tone = ihash(salt, 2, seed);
    out->hole = 0;
    if (d2 >= 1) {
        treal gx = X - (cx + (X > cx ? OS_SSP / 2 : -OS_SSP / 2));
        treal gy = Y - (OS_SK + OS_SKH / 2);
        int gyi = jsround(gy / 0.1);
        treal ddx = gx / 0.03, ddy = (gy - gyi * 0.1) / 0.032;
        treal g2 = ddx * ddx + ddy * ddy;
        if (abs(gyi) <= 1 && g2 < 1) return sqrt(1 - g2) * 0.6;
        return 0;
    }
    hgt = sqrt(1 - d2);
    ex = (fabs(x) - 0.046) / 0.032; ey = (y + 0.004) / 0.029;
    eye = ex * ex + ey * ey;
    if (eye < 1) { out->hole = 1 - eye * 0.4; return hgt - (1 - eye) * 0.9; }
    ny = (y - 0.05) / 0.03;
    if (ny > -1 && ny < 1 && fabs(x) < 0.012 * (1 - ny * 0.6)) { out->hole = 0.8; return hgt - 0.6; }
    if (y > 0.088 && y < 0.112 && fabs(x) < 0.05) {
        treal tooth = fabs(fmod(fmod(x / 0.0125, 1) + 1, 1) - 0.5);
        if (tooth > 0.38 || fabs(y - 0.1) < 0.002) { out->hole = 0.6; return hgt - 0.3; }
    }
    hgt += 0.12 * exp(-((y + 0.035) * (y + 0.035)) / 0.0004) * sstep(0.08, 0.02, fabs(x));
    return hgt;
}
static void os_wall(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    treal X = u * 2.3, Y = v * 1.75;
    treal grain = grit(u, v, 64, seed + 17);
    treal G = fat(&c->wgrime, u, v);
    treal h, r, g, b, gr;
    static BoneOut O;   /* the browser shares one of these across texels */
    if (Y < 0.16 || Y > 1.48) {
        int top = Y < 0.16, n = top ? 5 : 4;
        treal bh = top ? 0.16 : 0.27, by = top ? Y : Y - 1.48;
        treal t = u * n + (top ? 0 : 0.5), fx = t - floor(t);
        treal e = tmin2(tmin2(tmin2(fx, 1 - fx) / n * 2.3, by), bh - by);
        treal tone = ihash(wrapi((int)floor(t), n), top ? 1 : 2, seed);
        treal sh;
        h = sstep(0.012, 0.05, e) * 0.5 + grain * 0.12;
        sh = (0.72 + h * 0.4) * (0.9 + grain * 0.2);
        r = mixc(108, 98, tone) * sh; g = mixc(104, 96, tone) * sh; b = mixc(94, 92, tone) * sh;
        if (e < 0.012) { r = 40; g = 37; b = 33; }
    } else {
        treal hb = (Y >= OS_SK && Y < OS_SK + OS_SKH) ? os_skull(seed, X, Y, &O)
                 : os_bone_end(seed, X, Y, Y < OS_SK ? 0.16 : 1.0, Y < OS_SK ? 0 : 400, &O);
        if (hb <= 0) {
            r = 24 + grain * 8; g = 21 + grain * 7; b = 18 + grain * 6;
        } else {
            treal bt = (0.58 + tmin2(1, hb) * 0.42) * (0.92 + grain * 0.16);
            r = mixc(176, 146, O.tone) * bt; g = mixc(164, 130, O.tone) * bt; b = mixc(134, 100, O.tone) * bt;
            if (O.hole > 0) {
                treal dk = O.hole;
                r = mixc(r, 20, dk); g = mixc(g, 17, dk); b = mixc(b, 15, dk);
            }
        }
    }
    gr = sstep(0.45, 0.75, G) * 0.35;
    s->r = r * (1 - gr); s->g = g * (1 - gr); s->b = b * (1 - gr * 0.9); s->e = 0;
}
static void os_low(SetCtx *c, treal u, treal v, Px *t) {
    treal n, lump, line, d, grime;
    if (v < 0.7) return;
    n = fat(&c->dust, u, 0.5); lump = fat(&c->lumps, u, v);
    line = 0.95 - n * 0.16 - lump * 0.05;
    d = sstep(line - 0.015, line + 0.03, v);
    grime = sstep(line - 0.18, line, v) * (1 - d) * 0.35;
    t->r *= 1 - grime; t->g *= 1 - grime; t->b *= 1 - grime;
    if (d > 0) {
        treal k = 0.86 + lump * 0.22;
        t->r = mixc(t->r, 140 * k, d); t->g = mixc(t->g, 134 * k, d); t->b = mixc(t->b, 118 * k, d);
    }
}

/* ---------- the Emberdeep ---------- */
static void em_floor(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    Slab S; treal e, GR = 0.024, tone, tone2, B, grain, bevel, tilt, h, ves, vR, vOn, cr, heat, core;
    treal shade, r, g, b, O, glow = 0;
    int grout;
    slab_at(u, v, seed, 0.08, &c->wU, &c->wV, &S);
    e = S.e;
    tone = ihash(S.id, 3, seed); tone2 = ihash(S.id, 9, seed);
    B = fat(&c->big, u, v);
    grain = grit(u, v, 96, seed + 12);
    bevel = sstep(GR, GR + 0.04, e);
    tilt = S.cu * (tone - 0.5) * 0.34 + S.cv * (tone2 - 0.5) * 0.34;
    h = bevel * 0.45 + B * 0.45 + grain * 0.12 + tilt;
    ves = worley(u * 34, v * 34, 34, seed + 13);
    vR = 0.04 + ihash((int)floor(u * 34), (int)floor(v * 34), seed + 14) * 0.13;
    vOn = (ves < vR && fat(&c->obs, v, u) > 0.45) ? 1 - ves / vR : 0;
    h -= vOn * 0.3;
    cr = pridge(u * 5, v * 5, 5, 3, seed + 23);
    heat = sstep(0.92, 0.97, cr);
    core = sstep(0.962, 0.99, cr);
    h -= heat * 0.2 + core * 0.35;
    grout = e < GR;
    shade = (0.72 + h * 0.4) * (0.88 + grain * 0.24);
    r = mixc(100, 84, tone) * shade; g = mixc(74, 68, tone) * shade; b = mixc(64, 62, tone) * shade;
    if (vOn > 0) { treal vd = 1 - vOn * 0.6; r *= vd; g *= vd; b *= vd; }
    O = sstep(0.66, 0.69, fat(&c->obs, u, v));
    if (O > 0 && !grout) {
        treal sheen = 0.85 + grain * 0.3;
        r = mixc(r, 26 * sheen, O); g = mixc(g, 23 * sheen, O); b = mixc(b, 28 * sheen, O);
    }
    if (heat > 0) {
        r = mixc(r, 54, heat * 0.55); g = mixc(g, 30, heat * 0.6); b = mixc(b, 24, heat * 0.6);
        glow = core;
    }
    if (grout) {
        r = 30 + grain * 8; g = 22 + grain * 6; b = 20 + grain * 5;
        glow = tmax2(glow, sstep(0.52, 0.7, fat(&c->lava, u, v)) * 0.75);
    }
    if (glow > 0) { r = mixc(r, 60, glow); g = mixc(g, 24, glow); b = mixc(b, 12, glow); }
    if (grain > 0.82 && ihash((int)(u * 512), (int)(v * 512), seed + 77) > 0.985) glow = tmax2(glow, 0.55);
    s->r = r; s->g = g; s->b = b; s->e = glow;
}
static void em_wall(SetCtx *c, treal u, treal v, Px *s) {
    int seed = c->seed;
    Course C; treal tone, B, grain, frac, pil, h, shade, r, g, b, glow = 0;
    course_at(u, v, 4, seed, 0.05, &c->warp, &C);
    tone = ihash(C.id, 3, seed);
    B = fat(&c->wbig, u, v);
    grain = grit(u, v, 48, seed + 17);
    frac = pridge(u * 6, v * 6, 6, 3, seed + 19);
    pil = sstep(0.02, 0.12, C.e);
    h = pil * 0.5 + B * 0.5 + grain * 0.12 - (frac > 0.85 ? (frac - 0.85) * 3 : 0);
    shade = (0.68 + h * 0.45) * (0.88 + grain * 0.24);
    r = mixc(76, 66, tone) * shade; g = mixc(60, 57, tone) * shade; b = mixc(55, 55, tone) * shade;
    if (tone > 0.93) { r *= 0.72; g *= 0.7; b *= 0.76; }
    if (C.e < 0.022) {
        r = 28 + grain * 8; g = 20 + grain * 6; b = 18 + grain * 5;
        glow = sstep(0.55, 0.72, fat(&c->lava, u, v)) * 0.7;
    }
    if (glow > 0) { r = mixc(r, 60, glow); g = mixc(g, 22, glow); b = mixc(b, 12, glow); }
    s->r = r; s->g = g; s->b = b; s->e = glow;
}
static void em_low(SetCtx *c, treal u, treal v, Px *t) {
    treal up = sstep(0.5, 1.0, v), n, lump, line, a, soot;
    if (up <= 0) return;
    n = fat(&c->ash, u, 0.5); lump = fat(&c->lumps, u, v);
    line = 0.94 - n * 0.14 - lump * 0.04;
    a = sstep(line - 0.015, line + 0.03, v);
    soot = up * 0.32;
    t->r *= 1 - soot; t->g *= 1 - soot * 1.1; t->b *= 1 - soot * 1.1;
    if (a > 0) {
        treal k = 0.82 + lump * 0.3;
        t->r = mixc(t->r, 98 * k, a); t->g = mixc(t->g, 92 * k, a); t->b = mixc(t->b, 88 * k, a);
    }
    if (t->e > 0) t->e = tmin2(1, t->e * (1 + up * 0.6)) * (1 - a * 0.85);
}

typedef void (*SampleFn)(SetCtx *c, treal u, treal v, Px *s);
static const int kSetSeed[N_FLOORSETS] = { 1201, 2203, 3307 };

static int set_init(SetCtx *c, int depth) {
    int s = kSetSeed[depth], ok = 1;
    memset(c, 0, sizeof *c);
    c->seed = s;
    if (depth == 0) {
        ok &= field_make(&c->wU, 64, ff_8_2, s + 201);
        ok &= field_make(&c->wV, 64, ff_8_2, s + 202);
        ok &= field_make(&c->big, 128, ff_6_4, s + 11);
        ok &= field_make(&c->moss, 128, ff_5_4, s + 51);
        ok &= field_make(&c->damp, 64, ff_3_3, s + 77);
        ok &= field_make(&c->warp, 64, ff_5_2, s + 301);
        ok &= field_make(&c->wbig, 128, ff_9_4, s + 307);
        ok &= field_make(&c->wmoss, 64, ff_4_3, s + 311);
        ok &= field_make(&c->streak, 128, ff_streak, s + 313);
    } else if (depth == 1) {
        ok &= field_make(&c->wU, 64, ff_7_2, s + 201);
        ok &= field_make(&c->wV, 64, ff_7_2, s + 202);
        ok &= field_make(&c->big, 128, ff_5_4, s + 11);
        ok &= field_make(&c->dust, 64, ff_4_3, s + 41);
        ok &= field_make(&c->lumps, 128, ff_16_3, s + 47);
        ok &= field_make(&c->wgrime, 64, ff_6_3, s + 43);
    } else {
        ok &= field_make(&c->wU, 64, ff_9_2, s + 201);
        ok &= field_make(&c->wV, 64, ff_9_2, s + 202);
        ok &= field_make(&c->big, 128, ff_6_4, s + 11);
        ok &= field_make(&c->obs, 64, ff_4_3, s + 31);
        ok &= field_make(&c->lava, 64, ff_3_3, s + 37);
        ok &= field_make(&c->warp, 64, ff_6_2, s + 301);
        ok &= field_make(&c->wbig, 128, ff_8_4, s + 307);
        ok &= field_make(&c->ash, 64, ff_5_3, s + 313);
        ok &= field_make(&c->lumps, 128, ff_16_3, s + 317);
    }
    return ok;
}
static void set_free(SetCtx *c) {
    field_free(&c->wU); field_free(&c->wV); field_free(&c->big); field_free(&c->moss);
    field_free(&c->damp); field_free(&c->warp); field_free(&c->wbig); field_free(&c->wmoss);
    field_free(&c->streak); field_free(&c->dust); field_free(&c->lumps); field_free(&c->wgrime);
    field_free(&c->obs); field_free(&c->lava); field_free(&c->ash);
}

static void put_px(const Px *p, unsigned char *col, unsigned char *glow, int *glowed) {
    col[0] = to_u8(p->r); col[1] = to_u8(p->g); col[2] = to_u8(p->b); col[3] = 255;
    if (glow) {
        if (p->e > 0.004) { glow_rgb(cl01(p->e), glow); *glowed = 1; }
        else glow[0] = glow[1] = glow[2] = 0;
        glow[3] = 255;
    }
}

int tex_floorset_gen(int depth, unsigned char *col[FSET_MAPS], unsigned char *glow[FSET_MAPS]) {
    static const SampleFn kFloor[N_FLOORSETS] = { uc_floor, os_floor, em_floor };
    static const SampleFn kWall[N_FLOORSETS]  = { uc_wall,  os_wall,  em_wall  };
    static const SampleFn kLow[N_FLOORSETS]   = { uc_low,   os_low,   em_low   };
    SetCtx c;
    int x, y, mask = 0, g;
    if (depth < 0) depth = 0;
    if (depth >= N_FLOORSETS) depth = N_FLOORSETS - 1;
    if (!set_init(&c, depth)) { set_free(&c); return -1; }

    g = 0;
    for (y = 0; y < TEX_FLOOR; y++)
        for (x = 0; x < TEX_FLOOR; x++) {
            Px p; int i = (y * TEX_FLOOR + x) * 4;
            kFloor[depth](&c, (treal)x / TEX_FLOOR, (treal)y / TEX_FLOOR, &p);
            put_px(&p, &col[FSET_FLOOR][i], glow && glow[FSET_FLOOR] ? &glow[FSET_FLOOR][i] : NULL, &g);
        }
    if (g) mask |= 1 << FSET_FLOOR;

    {
        int gw = 0, gl = 0;
        for (y = 0; y < TEX_WORLD; y++)
            for (x = 0; x < TEX_WORLD; x++) {
                Px p, t; int i = (y * TEX_WORLD + x) * 4;
                treal u = (treal)x / TEX_WORLD, v = (treal)y / TEX_WORLD;
                kWall[depth](&c, u, v, &p);
                t = p;
                kLow[depth](&c, u, v, &t);
                put_px(&p, &col[FSET_WALL][i], glow && glow[FSET_WALL] ? &glow[FSET_WALL][i] : NULL, &gw);
                put_px(&t, &col[FSET_LOW][i], glow && glow[FSET_LOW] ? &glow[FSET_LOW][i] : NULL, &gl);
            }
        if (gw) mask |= 1 << FSET_WALL;
        if (gl) mask |= 1 << FSET_LOW;
    }
    set_free(&c);
    lattice_clear();
    return mask;
}

/* ---------------- upload ---------------- */
#ifndef TEX_HOST_HARNESS
#include <psp2/kernel/threadmgr.h>
Textures gTex;

static void start_worker(void);

static GLuint upload(const unsigned char *px, int S) {
    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, S, S, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    glGenerateMipmap(GL_TEXTURE_2D);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    return id;
}

int tex_build(void) {
    unsigned char *px = (unsigned char *)malloc((size_t)TEX_WORLD * TEX_WORLD * 4);
    unsigned char white[4];
    int i;
    if (!px) return 0;

    for (i = 0; i < SURF_COUNT; i++) {
        tex_gen(i, px);
        gTex.surf[i] = upload(px, tex_size_of(i));
    }
    free(px);

    gTex.setDepth = -1;
    start_worker();

    /* a 1x1 white texture lets untextured passes keep the same pipeline */
    white[0] = white[1] = white[2] = white[3] = 255;
    glGenTextures(1, &gTex.white);
    glBindTexture(GL_TEXTURE_2D, gTex.white);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    return 1;
}

/* The floor sets are generated on a worker thread, started once the shared
   surfaces above are done (the two must never run at once: they share the
   noise lattice cache). Floor I is usually ready before the class screen is
   left; the deeper floors are ready long before anyone reaches them. The
   game thread only uploads, which is quick. */
typedef struct {
    volatile int ready;              /* set last, after the pixels and mask */
    int mask;                        /* tex_floorset_gen's result */
    unsigned char *col[FSET_MAPS], *glow[FSET_MAPS];
    GLuint tex[FSET_MAPS], glowTex[FSET_MAPS];
    int uploaded;
} SetSlot;
static SetSlot sSlot[N_FLOORSETS];
static SceUID sWorker = -1;

static void slot_free_pixels(SetSlot *sl) {
    int m;
    for (m = 0; m < FSET_MAPS; m++) {
        free(sl->col[m]); free(sl->glow[m]);
        sl->col[m] = sl->glow[m] = NULL;
    }
}
static int set_worker(SceSize args, void *argp) {
    int d, m;
    (void)args; (void)argp;
    for (d = 0; d < N_FLOORSETS; d++) {
        SetSlot *sl = &sSlot[d];
        int ok = 1;
        for (m = 0; m < FSET_MAPS; m++) {
            size_t S = m == FSET_FLOOR ? TEX_FLOOR : TEX_WORLD;
            sl->col[m] = (unsigned char *)malloc(S * S * 4);
            sl->glow[m] = (unsigned char *)malloc(S * S * 4);
            if (!sl->col[m] || !sl->glow[m]) ok = 0;
        }
        sl->mask = ok ? tex_floorset_gen(d, sl->col, sl->glow) : -1;
        if (sl->mask < 0) slot_free_pixels(sl);
        __sync_synchronize();
        sl->ready = 1;
    }
    return 0;
}
static void start_worker(void) {
    sWorker = sceKernelCreateThread("emberdeep_stone", set_worker, 0x10000120, 0x10000, 0, 0, NULL);
    if (sWorker >= 0) sceKernelStartThread(sWorker, 0, NULL);
    else set_worker(0, NULL);        /* no thread: build them all now instead */
}

int tex_floorset_load(int depth) {
    SetSlot *sl;
    int m;
    if (depth < 0) depth = 0;
    if (depth >= N_FLOORSETS) depth = N_FLOORSETS - 1;
    sl = &sSlot[depth];
    while (!sl->ready) sceKernelDelayThread(2000);
    __sync_synchronize();
    if (!sl->uploaded && sl->mask >= 0) {
        for (m = 0; m < FSET_MAPS; m++) {
            int S = m == FSET_FLOOR ? TEX_FLOOR : TEX_WORLD;
            sl->tex[m] = upload(sl->col[m], S);
            if (sl->mask & (1 << m)) sl->glowTex[m] = upload(sl->glow[m], S);
        }
        slot_free_pixels(sl);
        sl->uploaded = 1;
    }
    for (m = 0; m < FSET_MAPS; m++) {
        gTex.set[m] = sl->uploaded ? sl->tex[m] : 0;
        gTex.setGlow[m] = sl->uploaded ? sl->glowTex[m] : 0;
    }
    gTex.setDepth = sl->uploaded ? depth : -1;
    return sl->uploaded;
}

void tex_free(void) {
    int d, m;
    if (sWorker >= 0) {
        sceKernelWaitThreadEnd(sWorker, NULL, NULL);
        sceKernelDeleteThread(sWorker);
        sWorker = -1;
    }
    for (d = 0; d < N_FLOORSETS; d++) {
        SetSlot *sl = &sSlot[d];
        for (m = 0; m < FSET_MAPS; m++) {
            if (sl->tex[m]) glDeleteTextures(1, &sl->tex[m]);
            if (sl->glowTex[m]) glDeleteTextures(1, &sl->glowTex[m]);
        }
        slot_free_pixels(sl);
        memset(sl, 0, sizeof *sl);
    }
    glDeleteTextures(SURF_COUNT, gTex.surf);
    glDeleteTextures(1, &gTex.white);
    memset(&gTex, 0, sizeof gTex);
}
#endif

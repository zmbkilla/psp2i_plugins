/* MIT License, Copyright (c) 2026 zmbkilla. */
/* Collision for a map model: simplifies its triangles, cuts floors at walls and writes the game's collision tree, with a cache on disk. */
#include "collision.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__wasm__)
#  include <sys/stat.h>
#elif defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <direct.h>
#else
#  include <pthread.h>
#  include <sys/stat.h>
#endif

#define NLV 3
#define NL_POS 0
#define CEIL_DOT (-0.5f)
#define IMG_BASE 0x0A000000u
typedef col_list newlist;

static char g_cache_dir[700];
static uint8_t *g_img;
static uint32_t g_img_base, g_img_size;

#define LOG_LINES 96
static char g_log[LOG_LINES][320];
static int g_nlog;
#if defined(__wasm__)
#define LOG_LOCK()
#define LOG_UNLOCK()
#elif defined(_WIN32)
static SRWLOCK g_log_lock = SRWLOCK_INIT;
#define LOG_LOCK()   AcquireSRWLockExclusive(&g_log_lock)
#define LOG_UNLOCK() ReleaseSRWLockExclusive(&g_log_lock)
#else
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
#define LOG_LOCK()   pthread_mutex_lock(&g_log_lock)
#define LOG_UNLOCK() pthread_mutex_unlock(&g_log_lock)
#endif

/* Adds a line to the log. */
static void clog(const char *fmt, ...) {
    char line[320];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    LOG_LOCK();
    if (g_nlog < LOG_LINES) memcpy(g_log[g_nlog++], line, n + 1);
    LOG_UNLOCK();
}

/* The current time in milliseconds. */
static double now_ms(void) {
    struct timespec t;
    timespec_get(&t, TIME_UTC);
    return (double)t.tv_sec * 1000.0 + (double)t.tv_nsec / 1e6;
}

/* Creates a folder. */
static void make_dir(const char *path) {
#if defined(_WIN32) && !defined(__wasm__)
    _mkdir(path);
#else
    mkdir(path, 0755);
#endif
}

/* Allocates the collision image. */
static uint32_t pool_alloc(uint32_t n) {
    free(g_img);
    g_img = (uint8_t *)calloc(n ? n : 1, 1);
    if (!g_img) { g_img_size = 0; return 0; }
    g_img_size = n;
    g_img_base = IMG_BASE;
    return IMG_BASE;
}

/* A pointer into the collision image for a game address. */
static void *psp_mem_ptr(uint32_t a, uint32_t n) {
    if (!g_img || a < g_img_base || (uint64_t)(a - g_img_base) + n > g_img_size) return NULL;
    return g_img + (a - g_img_base);
}
static void psp_write32(uint32_t a, uint32_t v) { void *p = psp_mem_ptr(a, 4); if (p) memcpy(p, &v, 4); }
static void psp_write16(uint32_t a, uint16_t v) { void *p = psp_mem_ptr(a, 2); if (p) memcpy(p, &v, 2); }
static void psp_write_f32(uint32_t a, float v) { void *p = psp_mem_ptr(a, 4); if (p) memcpy(p, &v, 4); }

typedef struct { uint64_t key; int id; } col_cell;
typedef struct { int is_node, index; } col_ref;

static float *g_cv; static int g_ncv;
static int *g_cf; static int g_ncf;
static uint8_t *g_cn; static int g_ncn, g_capcn;
static uint16_t *g_cl; static int g_ncl, g_capcl;
static uint16_t *g_cr; static int g_ncr, g_capcr;
static int g_col_over;
static float g_col_minq;
static int g_col_maxdepth = 7;
static int g_col_big, g_col_ceil;

/* Grows an array to hold at least need items. */
static void *col_grow(void *p, int *cap, int need, size_t sz) {
    if (p && need <= *cap) return p;
    int c = *cap ? *cap : 256;
    while (c < need) c *= 2;
    void *q = realloc(p, (size_t)c * sz);
    if (!q) return NULL;
    *cap = c;
    return q;
}

/* Builds one level of the collision tree over a set of faces. */
static col_ref col_build(const int *faces, int n, float a0, float b0, float a1, float b1, int depth, int force_node) {
    col_ref r = { 0, 0 };
    if (!force_node && (n <= 32 || depth >= g_col_maxdepth || (a1 - a0) < g_col_minq || (b1 - b0) < g_col_minq)) {
        if (g_ncl >= 65535 || g_ncr + n > 65535) { g_col_over = 1; return r; }
        g_cl = (uint16_t *)col_grow(g_cl, &g_capcl, (g_ncl + 1) * 2, 2);
        g_cr = (uint16_t *)col_grow(g_cr, &g_capcr, g_ncr + n, 2);
        if (!g_cl || !g_cr) { g_col_over = 1; return r; }
        g_cl[g_ncl * 2] = (uint16_t)n;
        g_cl[g_ncl * 2 + 1] = (uint16_t)g_ncr;
        for (int i = 0; i < n; i++) g_cr[g_ncr++] = (uint16_t)faces[i];
        r.is_node = 0; r.index = g_ncl++;
        return r;
    }
    if (g_ncn >= 65535) { g_col_over = 1; return r; }
    const int me = g_ncn++;
    g_cn = (uint8_t *)col_grow(g_cn, &g_capcn, g_ncn * 28, 1);
    if (!g_cn) { g_col_over = 1; return r; }
    memset(g_cn + me * 28, 0, 28);
    const float am = (a0 + a1) * 0.5f, bm = (b0 + b1) * 0.5f;
    int *sub = (int *)malloc(sizeof(int) * (size_t)(n ? n : 1));
    for (int s = 0; s < 4 && !g_col_over; s++) {
        const float qa0 = (s & 1) ? am : a0, qa1 = (s & 1) ? a1 : am;
        const float qb0 = (s & 2) ? bm : b0, qb1 = (s & 2) ? b1 : bm;
        int m = 0;
        for (int i = 0; sub && i < n; i++) {
            const int *f = g_cf + 3 * faces[i];
            float fa0 = 1e30f, fa1 = -1e30f, fb0 = 1e30f, fb1 = -1e30f;
            for (int k = 0; k < 3; k++) {
                const float za = g_cv[3 * f[k] + 2], xb = g_cv[3 * f[k]];
                if (za < fa0) fa0 = za; if (za > fa1) fa1 = za;
                if (xb < fb0) fb0 = xb; if (xb > fb1) fb1 = xb;
            }
            if (fa1 >= qa0 && fa0 <= qa1 && fb1 >= qb0 && fb0 <= qb1) sub[m++] = faces[i];
        }
        const col_ref c = col_build(sub, m, qa0, qb0, qa1, qb1, m >= n ? 99 : depth + 1, 0);
        uint8_t *nd = g_cn + me * 28;
        nd[s] = (uint8_t)c.is_node;
        nd[4 + 2 * s] = (uint8_t)c.index; nd[5 + 2 * s] = (uint8_t)(c.index >> 8);
    }
    free(sub);
    if (g_col_over) return r;
    uint8_t *nd = g_cn + me * 28;
    const float box[4] = { a0, b0, a1, b1 };
    memcpy(nd + 12, box, 16);
    r.is_node = 1; r.index = me;
    return r;
}

/* Frees the collision tree. */
static void col_free(void) {
    free(g_cv); free(g_cf); free(g_cn); free(g_cl); free(g_cr);
    g_cv = NULL; g_cf = NULL; g_cn = NULL; g_cl = NULL; g_cr = NULL;
    g_ncv = g_ncf = g_ncn = g_ncl = g_ncr = 0; g_capcn = g_capcl = g_capcr = 0;
}

typedef struct { float cost; int a, b; uint16_t sa, sb; } col_edge;
typedef struct { int *f; int n, cap; } col_vf;
static struct {
    float *p; double *q; uint8_t *alive; uint16_t *ver; col_vf *vf; int nv;
    int *f; uint8_t *dead; int nf, live;
    col_edge *h; size_t nh, caph;
    float span_x, span_z;
} g_cs;

/* Frees the simplifier state. */
static void cs_free(void) {
    for (int v = 0; g_cs.vf && v < g_cs.nv; v++) free(g_cs.vf[v].f);
    free(g_cs.p); free(g_cs.q); free(g_cs.alive); free(g_cs.ver); free(g_cs.vf);
    free(g_cs.f); free(g_cs.dead); free(g_cs.h);
    memset(&g_cs, 0, sizeof g_cs);
}

/* Adds a plane to a vertex's error. */
static void cs_plane(int v, double a, double b, double c, double d, double w) {
    double *q = g_cs.q + 10 * (size_t)v;
    q[0] += w * a * a; q[1] += w * a * b; q[2] += w * a * c; q[3] += w * a * d;
    q[4] += w * b * b; q[5] += w * b * c; q[6] += w * b * d;
    q[7] += w * c * c; q[8] += w * c * d; q[9] += w * d * d;
}

/* A point's error against a vertex's planes. */
static double cs_err(const double *q, const float *p) {
    const double x = p[0], y = p[1], z = p[2];
    return q[0] * x * x + 2 * q[1] * x * y + 2 * q[2] * x * z + 2 * q[3] * x
         + q[4] * y * y + 2 * q[5] * y * z + 2 * q[6] * y + q[7] * z * z + 2 * q[8] * z + q[9];
}

/* The cost and best position for merging two vertices. */
static double cs_cost(int a, int b, float *at) {
    double q[10];
    for (int k = 0; k < 10; k++) q[k] = g_cs.q[10 * (size_t)a + k] + g_cs.q[10 * (size_t)b + k];
    const float *pa = g_cs.p + 3 * (size_t)a, *pb = g_cs.p + 3 * (size_t)b;
    const float mid[3] = { (pa[0] + pb[0]) * 0.5f, (pa[1] + pb[1]) * 0.5f, (pa[2] + pb[2]) * 0.5f };
    const float *cand[3] = { pa, pb, mid };
    double best = 1e300;
    for (int k = 0; k < 3; k++) {
        const double e = cs_err(q, cand[k]);
        if (e < best) { best = e; memcpy(at, cand[k], sizeof(float) * 3); }
    }
    return best < 0 ? 0 : best;
}

/* Adds an edge to the merge queue. */
static void cs_push(int a, int b) {
    if (g_cs.nh == g_cs.caph) {
        const size_t c = g_cs.caph ? g_cs.caph * 2 : (size_t)1 << 16;
        col_edge *h = (col_edge *)realloc(g_cs.h, c * sizeof *h);
        if (!h) return;
        g_cs.h = h; g_cs.caph = c;
    }
    float at[3];
    const col_edge e = { (float)cs_cost(a, b, at), a, b, g_cs.ver[a], g_cs.ver[b] };
    size_t i = g_cs.nh++;
    while (i > 0) {
        const size_t up = (i - 1) / 2;
        if (g_cs.h[up].cost <= e.cost) break;
        g_cs.h[i] = g_cs.h[up]; i = up;
    }
    g_cs.h[i] = e;
}

/* Takes the cheapest edge from the merge queue. */
static int cs_pop(col_edge *out) {
    if (!g_cs.nh) return 0;
    *out = g_cs.h[0];
    const col_edge last = g_cs.h[--g_cs.nh];
    size_t i = 0;
    for (;;) {
        size_t c = 2 * i + 1;
        if (c >= g_cs.nh) break;
        if (c + 1 < g_cs.nh && g_cs.h[c + 1].cost < g_cs.h[c].cost) c++;
        if (g_cs.h[c].cost >= last.cost) break;
        g_cs.h[i] = g_cs.h[c]; i = c;
    }
    if (g_cs.nh) g_cs.h[i] = last;
    return 1;
}

/* Adds a face to a vertex's face list. */
static void cs_vf_add(int v, int f) {
    col_vf *l = &g_cs.vf[v];
    if (l->n == l->cap) {
        const int c = l->cap ? l->cap * 2 : 8;
        int *n = (int *)realloc(l->f, sizeof(int) * (size_t)c);
        if (!n) return;
        l->f = n; l->cap = c;
    }
    l->f[l->n++] = f;
}

/* Queues all edges of a vertex. */
static void cs_push_edges(int a) {
    const col_vf *l = &g_cs.vf[a];
    for (int i = 0; i < l->n; i++) {
        if (g_cs.dead[l->f[i]]) continue;
        const int *t = g_cs.f + 3 * (size_t)l->f[i];
        for (int k = 0; k < 3; k++) if (t[k] != a) cs_push(a, t[k]);
    }
}

/* A triangle's normal. */
static void cs_normal(const float *const *v, double *n) {
    const double u[3] = { v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2] };
    const double w[3] = { v[2][0] - v[0][0], v[2][1] - v[0][1], v[2][2] - v[0][2] };
    n[0] = u[1] * w[2] - u[2] * w[1]; n[1] = u[2] * w[0] - u[0] * w[2]; n[2] = u[0] * w[1] - u[1] * w[0];
}

/* Whether merging two vertices keeps the surrounding faces valid. */
static int cs_ok(int a, int b, const float *at) {
    for (int s = 0; s < 2; s++) {
        const int v = s ? b : a;
        const col_vf *l = &g_cs.vf[v];
        for (int i = 0; i < l->n; i++) {
            const int f = l->f[i];
            if (g_cs.dead[f]) continue;
            const int *t = g_cs.f + 3 * (size_t)f;
            if ((t[0] == a || t[1] == a || t[2] == a) && (t[0] == b || t[1] == b || t[2] == b)) continue;
            const float *o[3], *nw[3];
            for (int k = 0; k < 3; k++) { o[k] = g_cs.p + 3 * (size_t)t[k]; nw[k] = t[k] == v ? at : o[k]; }
            double n0[3], n1[3];
            cs_normal(o, n0); cs_normal(nw, n1);
            const double l0 = sqrt(n0[0] * n0[0] + n0[1] * n0[1] + n0[2] * n0[2]);
            const double l1 = sqrt(n1[0] * n1[0] + n1[1] * n1[1] + n1[2] * n1[2]);
            if (l1 < l0 * 1e-4) return 0;
            if (n0[0] * n1[0] + n0[1] * n1[1] + n0[2] * n1[2] < 0.2 * l0 * l1) return 0;
            float ox0 = 1e30f, ox1 = -1e30f, oz0 = 1e30f, oz1 = -1e30f, nx0 = 1e30f, nx1 = -1e30f, nz0 = 1e30f, nz1 = -1e30f;
            for (int k = 0; k < 3; k++) {
                if (o[k][0] < ox0) ox0 = o[k][0]; if (o[k][0] > ox1) ox1 = o[k][0];
                if (o[k][2] < oz0) oz0 = o[k][2]; if (o[k][2] > oz1) oz1 = o[k][2];
                if (nw[k][0] < nx0) nx0 = nw[k][0]; if (nw[k][0] > nx1) nx1 = nw[k][0];
                if (nw[k][2] < nz0) nz0 = nw[k][2]; if (nw[k][2] > nz1) nz1 = nw[k][2];
            }
            if ((nx1 - nx0 > g_cs.span_x && nx1 - nx0 > ox1 - ox0) || (nz1 - nz0 > g_cs.span_z && nz1 - nz0 > oz1 - oz0)) return 0;
        }
    }
    return 1;
}

/* Merges vertex b into vertex a. */
static void cs_collapse(int a, int b, const float *at) {
    col_vf *lb = &g_cs.vf[b];
    for (int i = 0; i < lb->n; i++) {
        const int f = lb->f[i];
        if (g_cs.dead[f]) continue;
        int *t = g_cs.f + 3 * (size_t)f;
        if (t[0] == a || t[1] == a || t[2] == a) { g_cs.dead[f] = 1; g_cs.live--; continue; }
        for (int k = 0; k < 3; k++) if (t[k] == b) t[k] = a;
        cs_vf_add(a, f);
    }
    free(lb->f); lb->f = NULL; lb->n = lb->cap = 0;
    col_vf *la = &g_cs.vf[a];
    int m = 0;
    for (int i = 0; i < la->n; i++) if (!g_cs.dead[la->f[i]]) la->f[m++] = la->f[i];
    la->n = m;
    memcpy(g_cs.p + 3 * (size_t)a, at, sizeof(float) * 3);
    for (int k = 0; k < 10; k++) g_cs.q[10 * (size_t)a + k] += g_cs.q[10 * (size_t)b + k];
    g_cs.alive[b] = 0; g_cs.ver[a]++; g_cs.ver[b]++;
    cs_push_edges(a);
}

/* Merges vertices until target faces are left. */
static void cs_decimate(int target) {
    col_edge e;
    while (g_cs.live > target && cs_pop(&e)) {
        if (!g_cs.alive[e.a] || !g_cs.alive[e.b] || g_cs.ver[e.a] != e.sa || g_cs.ver[e.b] != e.sb) continue;
        float at[3];
        cs_cost(e.a, e.b, at);
        if (cs_ok(e.a, e.b, at)) cs_collapse(e.a, e.b, at);
    }
}

/* Copies the remaining faces and vertices into the build arrays. */
static int cs_compact(void) {
    int *map = (int *)malloc(sizeof(int) * (size_t)(g_cs.nv ? g_cs.nv : 1));
    g_cv = (float *)malloc(sizeof(float) * 3 * (size_t)(g_cs.nv ? g_cs.nv : 1));
    g_cf = (int *)malloc(sizeof(int) * 3 * (size_t)(g_cs.live ? g_cs.live : 1));
    if (!map || !g_cv || !g_cf) { free(map); return 0; }
    for (int v = 0; v < g_cs.nv; v++) map[v] = -1;
    for (int f = 0; f < g_cs.nf; f++) {
        if (g_cs.dead[f]) continue;
        for (int k = 0; k < 3; k++) {
            const int v = g_cs.f[3 * (size_t)f + k];
            if (map[v] < 0) { map[v] = g_ncv; memcpy(g_cv + 3 * g_ncv, g_cs.p + 3 * (size_t)v, sizeof(float) * 3); g_ncv++; }
            g_cf[3 * g_ncf + k] = map[v];
        }
        g_ncf++;
    }
    free(map);
    return 1;
}

typedef struct { uint64_t key; int f; } cs_side;
/* Orders face sides by key. */
static int cs_side_cmp(const void *x, const void *y) {
    const uint64_t a = ((const cs_side *)x)->key, b = ((const cs_side *)y)->key;
    return a < b ? -1 : a > b;
}

#define COL_CACHE_MAGIC 0x38434350u
/* A hash of the map's solid triangles, for the cache. */
static unsigned col_key(const newlist *lists, int nlists) {
    unsigned h = 2166136261u;
    for (int i = 0; i < nlists; i++) {
        if (lists[i].see_through) continue;
        for (int t = 0; t < lists[i].nt * 3; t++) {
            const uint8_t *b = (const uint8_t *)(lists[i].v + NLV * lists[i].tri[t] + NL_POS);
            for (int q = 0; q < 12; q++) h = (h ^ b[q]) * 16777619u;
        }
    }
    return h;
}

/* The cache file's path. */
static void col_cache_path(char *path, size_t n, const char *name) {
    snprintf(path, n, "%s/revised_collision_%s.bin", g_cache_dir, name);
}

/* Loads the collision from the cache when its key matches. */
static int col_cache_load(unsigned key, const char *name) {
    if (!g_cache_dir[0]) return 0;
    char path[800];
    col_cache_path(path, sizeof path, name);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint32_t hd[4];
    uint8_t *d = NULL;
    int ok = 0;
    if (fread(hd, 4, 4, f) == 4 && hd[0] == COL_CACHE_MAGIC && hd[1] == key && hd[3] >= 64 && hd[3] < (64u << 20) &&
        (d = (uint8_t *)malloc(hd[3])) && fread(d, 1, hd[3], f) == hd[3]) {
        free(g_img);
        g_img = d; d = NULL;
        g_img_base = hd[2]; g_img_size = hd[3];
        ok = 1;
    }
    free(d);
    fclose(f);
    return ok;
}

/* Saves the collision to the cache. */
static void col_cache_save(unsigned key, const char *name, uint32_t base, uint32_t size) {
    if (!g_cache_dir[0] || !g_img) return;
    char path[800];
    make_dir(g_cache_dir);
    col_cache_path(path, sizeof path, name);
    FILE *f = fopen(path, "wb");
    if (!f) return;
    const uint32_t hd[4] = { COL_CACHE_MAGIC, key, base, size };
    fwrite(hd, 4, 4, f);
    fwrite(g_img, 1, size, f);
    fclose(f);
}

#define CUT_STEP   4.0f
#define CUT_BODY   17.0f
#define CUT_BAND   2.0f
#define CUT_MIN    1.0f
#define CUT_CLEAR  36.0f
#define CUT_FACES  600000
typedef struct { float v[9], y0, y1, lo0, hi0, lo2, hi2; } cut_wall;
static uint64_t *g_em_k;
static int *g_em_v;
static size_t g_em_cap, g_em_n;
static int g_cs_capv;

/* Adds a vertex. */
static int cs_add_vertex(float x, float y, float z) {
    if (g_cs.nv >= g_cs_capv) {
        const int c = g_cs_capv ? g_cs_capv * 2 : 1024;
        float *q = (float *)realloc(g_cs.p, sizeof(float) * 3 * (size_t)c);
        if (!q) return -1;
        g_cs.p = q; g_cs_capv = c;
    }
    float *d = g_cs.p + 3 * (size_t)g_cs.nv;
    d[0] = x; d[1] = y; d[2] = z;
    return g_cs.nv++;
}

/* An edge's midpoint vertex, made once per edge. */
static int cs_midpoint(int a, int b) {
    const uint64_t key = a < b ? (uint64_t)(uint32_t)a << 32 | (uint32_t)b : (uint64_t)(uint32_t)b << 32 | (uint32_t)a;
    if ((g_em_n + 1) * 2 > g_em_cap) {
        const size_t c = g_em_cap ? g_em_cap * 2 : 4096;
        uint64_t *k = (uint64_t *)malloc(sizeof *k * c);
        int *v = (int *)malloc(sizeof *v * c);
        if (!k || !v) { free(k); free(v); return -1; }
        for (size_t i = 0; i < c; i++) k[i] = ~0ull;
        for (size_t i = 0; i < g_em_cap; i++) {
            if (g_em_k[i] == ~0ull) continue;
            size_t h = (size_t)((g_em_k[i] * 0x9E3779B97F4A7C15ull) >> 20) & (c - 1);
            while (k[h] != ~0ull) h = (h + 1) & (c - 1);
            k[h] = g_em_k[i]; v[h] = g_em_v[i];
        }
        free(g_em_k); free(g_em_v);
        g_em_k = k; g_em_v = v; g_em_cap = c;
    }
    size_t h = (size_t)((key * 0x9E3779B97F4A7C15ull) >> 20) & (g_em_cap - 1);
    while (g_em_k[h] != ~0ull && g_em_k[h] != key) h = (h + 1) & (g_em_cap - 1);
    if (g_em_k[h] == key) return g_em_v[h];
    const float *A = g_cs.p + 3 * (size_t)a, *B = g_cs.p + 3 * (size_t)b;
    const int m = cs_add_vertex((A[0] + B[0]) * 0.5f, (A[1] + B[1]) * 0.5f, (A[2] + B[2]) * 0.5f);
    if (m < 0) return -1;
    g_em_k[h] = key; g_em_v[h] = m; g_em_n++;
    return m;
}

/* Squared distance from a point to a segment on the ground plane. */
static float seg_dist2(float px, float pz, float ax, float az, float bx, float bz) {
    const float dx = bx - ax, dz = bz - az, L = dx * dx + dz * dz;
    float t = L > 0 ? ((px - ax) * dx + (pz - az) * dz) / L : 0;
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    const float ex = px - ax - t * dx, ez = pz - az - t * dz;
    return ex * ex + ez * ez;
}

/* Clips a polygon at a height. */
static int cut_clip1(const float (*s)[3], int n, float (*d)[3], float y, float dir) {
    int m = 0;
    for (int i = 0; i < n; i++) {
        const float *a = s[i], *b = s[(i + 1) % n];
        const float da = (a[1] - y) * dir, db = (b[1] - y) * dir;
        if (da >= 0) { memcpy(d[m++], a, sizeof(float) * 3); }
        if ((da >= 0) != (db >= 0)) {
            const float u = da / (da - db);
            d[m][0] = a[0] + (b[0] - a[0]) * u; d[m][1] = y; d[m][2] = a[2] + (b[2] - a[2]) * u; m++;
        }
    }
    return m;
}

/* Whether a player standing at a point would overlap a wall. */
static int cut_hit(const cut_wall *w, float x, float y, float z) {
    const float ya = y + CUT_STEP, yb = y + CUT_BODY;
    if (w->y1 < ya || w->y0 > yb) return 0;
    if (x < w->lo0 - CUT_BAND || x > w->hi0 + CUT_BAND || z < w->lo2 - CUT_BAND || z > w->hi2 + CUT_BAND) return 0;
    float s[3][3], a[8][3], b[8][3];
    for (int k = 0; k < 3; k++) { s[k][0] = w->v[3 * k]; s[k][1] = w->v[3 * k + 1]; s[k][2] = w->v[3 * k + 2]; }
    int n = cut_clip1((const float (*)[3])s, 3, a, ya, 1.0f);
    n = n ? cut_clip1((const float (*)[3])a, n, b, yb, -1.0f) : 0;
    if (!n) return 0;
    float area = 0;
    for (int i = 0; i < n; i++) { const float *p0 = b[i], *p1 = b[(i + 1) % n]; area += p0[0] * p1[2] - p1[0] * p0[2]; }
    if (fabsf(area) > 1e-3f) {
        int pos = 0, neg = 0;
        for (int i = 0; i < n; i++) {
            const float *p0 = b[i], *p1 = b[(i + 1) % n];
            const float c = (p1[0] - p0[0]) * (z - p0[2]) - (p1[2] - p0[2]) * (x - p0[0]);
            pos += c > 0; neg += c < 0;
        }
        if (!pos || !neg) return 1;
    }
    float d = 1e30f;
    for (int i = 0; i < n; i++) { const float *p0 = b[i], *p1 = b[(i + 1) % n]; d = fminf(d, seg_dist2(x, z, p0[0], p0[2], p1[0], p1[2])); }
    return d < CUT_BAND * CUT_BAND;
}

/* Splits floors where walls stand on them and drops the parts a player cannot stand in. */
static int cs_cut_floors(const float *mn, const float *mx, int *nwalls_out, float cut_min, int max_faces) {
    const int nv0 = g_cs.nv;
    int nw = 0, dropped = 0;
    cut_wall *W = (cut_wall *)malloc(sizeof *W * (size_t)(g_cs.nf ? g_cs.nf : 1));
    if (!W) return 0;
    for (int f = 0; f < g_cs.nf; f++) {
        const int *tr = g_cs.f + 3 * (size_t)f;
        const float *v[3] = { g_cs.p + 3 * (size_t)tr[0], g_cs.p + 3 * (size_t)tr[1], g_cs.p + 3 * (size_t)tr[2] };
        double n[3];
        cs_normal(v, n);
        const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (!(l > 0) || n[1] / l > 0.7) continue;
        const float y0 = fminf(v[0][1], fminf(v[1][1], v[2][1])), y1 = fmaxf(v[0][1], fmaxf(v[1][1], v[2][1]));
        cut_wall *w = &W[nw++];
        w->y0 = y0; w->y1 = y1;
        w->lo0 = w->lo2 = 1e30f; w->hi0 = w->hi2 = -1e30f;
        for (int k = 0; k < 3; k++) {
            w->v[3 * k] = v[k][0]; w->v[3 * k + 1] = v[k][1]; w->v[3 * k + 2] = v[k][2];
            w->lo0 = fminf(w->lo0, v[k][0]); w->hi0 = fmaxf(w->hi0, v[k][0]);
            w->lo2 = fminf(w->lo2, v[k][2]); w->hi2 = fmaxf(w->hi2, v[k][2]);
        }
    }
    *nwalls_out = nw;
    if (!nw) { free(W); return 0; }
    const float ex = mx[0] - mn[0] + 2 * CUT_BAND, ez = mx[2] - mn[2] + 2 * CUT_BAND;
    const float gc = fmaxf(4.0f, fmaxf(ex, ez) / 1024.0f);
    const float ox = mn[0] - CUT_BAND, oz = mn[2] - CUT_BAND;
    const int gx = (int)(ex / gc) + 1, gz = (int)(ez / gc) + 1;
    int *cnt = (int *)calloc((size_t)gx * gz + 1, sizeof(int)), *cells = NULL, *stamp = (int *)calloc((size_t)nw, sizeof(int));
    long total = 0;
    for (int pass = 0; cnt && stamp && pass < 2; pass++) {
        for (int i = 0; i < nw; i++) {
            const int x0 = (int)((W[i].lo0 - CUT_BAND - ox) / gc), x1 = (int)((W[i].hi0 + CUT_BAND - ox) / gc);
            const int z0 = (int)((W[i].lo2 - CUT_BAND - oz) / gc), z1 = (int)((W[i].hi2 + CUT_BAND - oz) / gc);
            for (int z = z0 < 0 ? 0 : z0; z <= z1 && z < gz; z++)
                for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < gx; x++) {
                    if (!pass) { cnt[(size_t)z * gx + x]++; total++; }
                    else cells[--cnt[(size_t)z * gx + x]] = i;
                }
        }
        if (!pass) {
            cells = (int *)malloc(sizeof(int) * (size_t)(total ? total : 1));
            if (!cells) break;
            for (size_t c = 1; c < (size_t)gx * gz; c++) cnt[c] += cnt[c - 1];
            cnt[(size_t)gx * gz] = (int)total;
        }
    }
    if (!cells) { free(W); free(cnt); free(stamp); free(cells); return 0; }
    g_cs_capv = (int)(g_cs.nv > 0 ? g_cs.nv : 0);
    {
        float *q = (float *)realloc(g_cs.p, sizeof(float) * 3 * (size_t)(g_cs.nv + 1024));
        if (q) { g_cs.p = q; g_cs_capv = g_cs.nv + 1024; }
    }
    int capo = g_cs.nf + 1024, no = 0, capst = 1024, nst = 0, cand_n = 0, cand_cap = 256, gen = 0;
    int *out = (int *)malloc(sizeof(int) * 3 * (size_t)capo);
    int *st = (int *)malloc(sizeof(int) * 3 * (size_t)capst);
    int *cand = (int *)malloc(sizeof(int) * (size_t)cand_cap);
    int fail = !out || !st || !cand;
    for (int f = 0; !fail && f < g_cs.nf; f++) {
        const int *tr = g_cs.f + 3 * (size_t)f;
        {
            const float *v[3] = { g_cs.p + 3 * (size_t)tr[0], g_cs.p + 3 * (size_t)tr[1], g_cs.p + 3 * (size_t)tr[2] };
            double n[3];
            cs_normal(v, n);
            const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(l > 0 && n[1] / l > 0.7)) {
                if (no == capo) { capo *= 2; int *q = (int *)realloc(out, sizeof(int) * 3 * (size_t)capo); if (!q) { fail = 1; break; } out = q; }
                memcpy(out + 3 * (size_t)no++, tr, sizeof(int) * 3);
                continue;
            }
        }
        nst = 0;
        memcpy(st, tr, sizeof(int) * 3); nst = 1;
        while (nst && !fail) {
            nst--;
            const int a = st[3 * nst], b = st[3 * nst + 1], c = st[3 * nst + 2];
            const float *A = g_cs.p + 3 * (size_t)a, *B = g_cs.p + 3 * (size_t)b, *C = g_cs.p + 3 * (size_t)c;
            const float lo0 = fminf(A[0], fminf(B[0], C[0])), hi0 = fmaxf(A[0], fmaxf(B[0], C[0]));
            const float lo2 = fminf(A[2], fminf(B[2], C[2])), hi2 = fmaxf(A[2], fmaxf(B[2], C[2]));
            const float lo1 = fminf(A[1], fminf(B[1], C[1])), hi1 = fmaxf(A[1], fmaxf(B[1], C[1]));
            gen++; cand_n = 0;
            const int x0 = (int)((lo0 - ox) / gc), x1 = (int)((hi0 - ox) / gc), z0 = (int)((lo2 - oz) / gc), z1 = (int)((hi2 - oz) / gc);
            for (int z = z0 < 0 ? 0 : z0; z <= z1 && z < gz; z++)
                for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < gx; x++) {
                    const size_t cc = (size_t)z * gx + x;
                    for (int r = cnt[cc]; r < cnt[cc + 1]; r++) {
                        const int i = cells[r];
                        if (stamp[i] == gen) continue;
                        stamp[i] = gen;
                        const cut_wall *w = &W[i];
                        if (w->y1 < lo1 + CUT_STEP || w->y0 > hi1 + CUT_BODY) continue;
                        if (hi0 < w->lo0 - CUT_BAND || lo0 > w->hi0 + CUT_BAND || hi2 < w->lo2 - CUT_BAND || lo2 > w->hi2 + CUT_BAND) continue;
                        if (cand_n == cand_cap) { cand_cap *= 2; int *q = (int *)realloc(cand, sizeof(int) * (size_t)cand_cap); if (!q) { fail = 1; break; } cand = q; }
                        cand[cand_n++] = i;
                    }
                }
            if (fail) break;
            const float e0 = (A[0] - B[0]) * (A[0] - B[0]) + (A[2] - B[2]) * (A[2] - B[2]);
            const float e1 = (B[0] - C[0]) * (B[0] - C[0]) + (B[2] - C[2]) * (B[2] - C[2]);
            const float e2 = (C[0] - A[0]) * (C[0] - A[0]) + (C[2] - A[2]) * (C[2] - A[2]);
            const float emax = fmaxf(e0, fmaxf(e1, e2));
            int keep = 1, clear = 0;
            if (cand_n && emax <= 100.0f) {
                float S[7][3];
                for (int c = 0; c < 3; c++) {
                    S[0][c] = A[c]; S[1][c] = B[c]; S[2][c] = C[c];
                    S[3][c] = (A[c] + B[c]) * 0.5f; S[4][c] = (B[c] + C[c]) * 0.5f; S[5][c] = (C[c] + A[c]) * 0.5f;
                    S[6][c] = (A[c] + B[c] + C[c]) / 3;
                }
                int hits = 0;
                for (int q = 0; q < 7; q++)
                    for (int k = 0; k < cand_n; k++) if (cut_hit(&W[cand[k]], S[q][0], S[q][1], S[q][2])) { hits++; break; }
                if (hits == 7) { dropped++; continue; }
                clear = hits == 0 && emax <= CUT_CLEAR;
            }
            if (cand_n && !clear) {
                if (emax > cut_min * cut_min) {
                    const int ab = cs_midpoint(a, b), bc = cs_midpoint(b, c), ca = cs_midpoint(c, a);
                    if (ab < 0 || bc < 0 || ca < 0) { fail = 1; break; }
                    if (nst + 4 > capst) { capst *= 2; int *q = (int *)realloc(st, sizeof(int) * 3 * (size_t)capst); if (!q) { fail = 1; break; } st = q; }
                    const int sub[12] = { a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca };
                    memcpy(st + 3 * (size_t)nst, sub, sizeof sub); nst += 4;
                    continue;
                }
                const float *P[3] = { g_cs.p + 3 * (size_t)a, g_cs.p + 3 * (size_t)b, g_cs.p + 3 * (size_t)c };
                const float cx = (P[0][0] + P[1][0] + P[2][0]) / 3, cy = (P[0][1] + P[1][1] + P[2][1]) / 3, cz = (P[0][2] + P[1][2] + P[2][2]) / 3;
                for (int k = 0; k < cand_n && keep; k++) if (cut_hit(&W[cand[k]], cx, cy, cz)) keep = 0;
            }
            if (!keep) { dropped++; continue; }
            if (no == capo) { capo *= 2; int *q = (int *)realloc(out, sizeof(int) * 3 * (size_t)capo); if (!q) { fail = 1; break; } out = q; }
            out[3 * (size_t)no] = a; out[3 * (size_t)no + 1] = b; out[3 * (size_t)no + 2] = c; no++;
            if (no > max_faces) { fail = 2; break; }
        }
    }
    if (!fail) { free(g_cs.f); g_cs.f = out; g_cs.nf = no; out = NULL; }
    else { dropped = fail == 2 ? -1 : 0; g_cs.nv = nv0; }
    free(out); free(st); free(cand); free(W); free(cnt); free(cells); free(stamp);
    free(g_em_k); free(g_em_v); g_em_k = NULL; g_em_v = NULL; g_em_cap = g_em_n = 0;
    return dropped;
}

typedef struct { float ox, oz, gc; int gx, gz; int *cnt, *cells; } fl_grid;
static void fl_grid_free(fl_grid *g) { free(g->cnt); free(g->cells); }
/* Builds a grid of floor faces. */
static int fl_grid_build(fl_grid *g, const float *mn, const float *mx) {
    memset(g, 0, sizeof *g);
    const float ex = mx[0] - mn[0] + 2, ez = mx[2] - mn[2] + 2;
    g->gc = fmaxf(2.0f, fmaxf(ex, ez) / 1024.0f);
    g->ox = mn[0] - 1; g->oz = mn[2] - 1;
    g->gx = (int)(ex / g->gc) + 1; g->gz = (int)(ez / g->gc) + 1;
    g->cnt = (int *)calloc((size_t)g->gx * g->gz + 1, sizeof(int));
    long total = 0;
    for (int pass = 0; g->cnt && pass < 2; pass++) {
        for (int f = 0; f < g_cs.nf; f++) {
            const int *tr = g_cs.f + 3 * (size_t)f;
            const float *v[3] = { g_cs.p + 3 * (size_t)tr[0], g_cs.p + 3 * (size_t)tr[1], g_cs.p + 3 * (size_t)tr[2] };
            double n[3];
            cs_normal(v, n);
            const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(l > 0 && n[1] / l > 0.7)) continue;
            const float lo0 = fminf(v[0][0], fminf(v[1][0], v[2][0])), hi0 = fmaxf(v[0][0], fmaxf(v[1][0], v[2][0]));
            const float lo2 = fminf(v[0][2], fminf(v[1][2], v[2][2])), hi2 = fmaxf(v[0][2], fmaxf(v[1][2], v[2][2]));
            const int x0 = (int)((lo0 - g->ox) / g->gc), x1 = (int)((hi0 - g->ox) / g->gc), z0 = (int)((lo2 - g->oz) / g->gc), z1 = (int)((hi2 - g->oz) / g->gc);
            for (int z = z0 < 0 ? 0 : z0; z <= z1 && z < g->gz; z++)
                for (int x = x0 < 0 ? 0 : x0; x <= x1 && x < g->gx; x++) {
                    if (!pass) { g->cnt[(size_t)z * g->gx + x]++; total++; }
                    else g->cells[--g->cnt[(size_t)z * g->gx + x]] = f;
                }
        }
        if (!pass) {
            g->cells = (int *)malloc(sizeof(int) * (size_t)(total ? total : 1));
            if (!g->cells) break;
            for (size_t c = 1; c < (size_t)g->gx * g->gz; c++) g->cnt[c] += g->cnt[c - 1];
            g->cnt[(size_t)g->gx * g->gz] = (int)total;
        }
    }
    if (!g->cnt || !g->cells) { fl_grid_free(g); return 0; }
    return 1;
}
/* Whether there is a floor at a point and height. */
static int fl_grid_at(const fl_grid *g, float x, float z, float y, float tol) {
    const int cx = (int)((x - g->ox) / g->gc), cz = (int)((z - g->oz) / g->gc);
    if (cx < 0 || cz < 0 || cx >= g->gx || cz >= g->gz) return 0;
    const size_t c = (size_t)cz * g->gx + cx;
    for (int r = g->cnt[c]; r < g->cnt[c + 1]; r++) {
        const int *tr = g_cs.f + 3 * (size_t)g->cells[r];
        const float *A = g_cs.p + 3 * (size_t)tr[0], *B = g_cs.p + 3 * (size_t)tr[1], *C = g_cs.p + 3 * (size_t)tr[2];
        const float d1 = (x - B[0]) * (A[2] - B[2]) - (A[0] - B[0]) * (z - B[2]);
        const float d2 = (x - C[0]) * (B[2] - C[2]) - (B[0] - C[0]) * (z - C[2]);
        const float d3 = (x - A[0]) * (C[2] - A[2]) - (C[0] - A[0]) * (z - A[2]);
        if ((d1 < 0 || d2 < 0 || d3 < 0) && (d1 > 0 || d2 > 0 || d3 > 0)) continue;
        const float ux = B[0] - A[0], uy = B[1] - A[1], uz = B[2] - A[2], wx = C[0] - A[0], wy = C[1] - A[1], wz = C[2] - A[2];
        const float nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
        if (fabsf(ny) < 1e-9f) continue;
        const float hy = A[1] - (nx * (x - A[0]) + nz * (z - A[2])) / ny;
        if (fabsf(hy - y) <= tol) return 1;
    }
    return 0;
}

/* Orders 64-bit keys. */
static int col_u64_cmp(const void *x, const void *y) {
    const uint64_t a = *(const uint64_t *)x, b = *(const uint64_t *)y;
    return a < b ? -1 : a > b;
}

/* Builds the map's collision image, or loads it from the cache. */
static int build_collision(const newlist *lists, int nlists, const char *name) {
    long nt = 0, nsee = 0;
    for (int i = 0; i < nlists; i++) if (lists[i].see_through) nsee += lists[i].nt; else nt += lists[i].nt;
    if (nt <= 0) return 0;
    const unsigned ckey = col_key(lists, nlists);
    {
        const double t0 = now_ms();
        if (col_cache_load(ckey, name)) {
            clog("%s: collision from the cache (key %08X, %.1f ms, %u bytes)", name, ckey, now_ms() - t0, g_img_size);
            return 1;
        }
    }
    float mn[3] = { 1e30f, 1e30f, 1e30f }, mx[3] = { -1e30f, -1e30f, -1e30f };
    for (int i = 0; i < nlists; i++)
        for (int t = 0; t < (lists[i].see_through ? 0 : lists[i].nt * 3); t++) {
            const float *p = lists[i].v + NLV * lists[i].tri[t] + NL_POS;
            for (int k = 0; k < 3; k++) { if (p[k] < mn[k]) mn[k] = p[k]; if (p[k] > mx[k]) mx[k] = p[k]; }
        }
    const float diag = sqrtf((mx[0] - mn[0]) * (mx[0] - mn[0]) + (mx[1] - mn[1]) * (mx[1] - mn[1]) + (mx[2] - mn[2]) * (mx[2] - mn[2]));
    uint32_t cap = 1024;
    while (cap < (uint32_t)(nt * 3 * 2)) cap <<= 1;
    col_cell *tab = (col_cell *)malloc(sizeof *tab * cap);
    memset(&g_cs, 0, sizeof g_cs);
    g_cs.p = (float *)malloc(sizeof(float) * 3 * (size_t)nt * 3);
    g_cs.f = (int *)malloc(sizeof(int) * 3 * (size_t)nt);
    if (!tab || !g_cs.p || !g_cs.f) { free(tab); cs_free(); return 0; }
    const float cell = diag * 1e-6f;
    memset(tab, 0xFF, sizeof *tab * cap);
    g_col_big = 0;
    g_col_ceil = 0;
    for (int i = 0; i < nlists; i++)
        for (int t = 0; t < (lists[i].see_through ? 0 : lists[i].nt); t++) {
            int id[3];
            for (int k = 0; k < 3; k++) {
                const float *p = lists[i].v + NLV * lists[i].tri[3 * t + k] + NL_POS;
                const int64_t qx = (int64_t)floorf((p[0] - mn[0]) / cell), qy = (int64_t)floorf((p[1] - mn[1]) / cell), qz = (int64_t)floorf((p[2] - mn[2]) / cell);
                const uint64_t key = (uint64_t)qx * 73856093ull ^ (uint64_t)qy * 19349663ull ^ (uint64_t)qz * 83492791ull ^ ((uint64_t)qx << 42) ^ ((uint64_t)qz << 21) ^ (uint64_t)qy;
                uint32_t h = (uint32_t)((key * 0x9E3779B97F4A7C15ull) >> 40) & (cap - 1);
                while (tab[h].id >= 0 && tab[h].key != key) h = (h + 1) & (cap - 1);
                if (tab[h].id < 0) {
                    tab[h].key = key; tab[h].id = g_cs.nv;
                    memcpy(g_cs.p + 3 * (size_t)g_cs.nv, p, sizeof(float) * 3);
                    g_cs.nv++;
                }
                id[k] = tab[h].id;
            }
            if (id[0] == id[1] || id[1] == id[2] || id[0] == id[2]) continue;
            {

                float lo[3], hi[3];
                for (int k = 0; k < 3; k++) { lo[k] = 1e30f; hi[k] = -1e30f; }
                for (int q = 0; q < 3; q++) for (int k = 0; k < 3; k++) {
                    const float c = g_cs.p[3 * (size_t)id[q] + k];
                    if (c < lo[k]) lo[k] = c;
                    if (c > hi[k]) hi[k] = c;
                }
                const float *A = g_cs.p + 3 * (size_t)id[0], *B = g_cs.p + 3 * (size_t)id[1], *C = g_cs.p + 3 * (size_t)id[2];
                const float u[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, w[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
                const float nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0];
                const float l = sqrtf(nx * nx + ny * ny + nz * nz);
                const int floor = l > 0 && ny / l > 0.7f;
                if (l > 0 && ny / l < CEIL_DOT) { g_col_ceil++; continue; }
                if (!floor && (hi[0] - lo[0] > (mx[0] - mn[0]) * 0.25f || hi[2] - lo[2] > (mx[2] - mn[2]) * 0.25f)) { g_col_big++; continue; }
            }
            memcpy(g_cs.f + 3 * (size_t)g_cs.nf, id, sizeof id);
            g_cs.nf++;
        }
    free(tab);

    int noroom = 0;
    {
        const float ex = mx[0] - mn[0], ez = mx[2] - mn[2];
        const float gc = fmaxf(8.0f, fmaxf(ex, ez) / 1024.0f);
        const int gx = (int)(ex / gc) + 1, gz = (int)(ez / gc) + 1;
        int *cnt = (int *)calloc((size_t)gx * gz + 1, sizeof(int));
        uint8_t *drop = (uint8_t *)calloc((size_t)g_cs.nf + 1, 1);
        int *cells = NULL;
        long total = 0;
        for (int pass = 0; cnt && drop && pass < 2; pass++) {
            for (int f = 0; f < g_cs.nf; f++) {
                const int *tr = g_cs.f + 3 * (size_t)f;
                float lo0 = 1e30f, hi0 = -1e30f, lo2 = 1e30f, hi2 = -1e30f;
                for (int k = 0; k < 3; k++) {
                    const float *q = g_cs.p + 3 * (size_t)tr[k];
                    lo0 = fminf(lo0, q[0]); hi0 = fmaxf(hi0, q[0]); lo2 = fminf(lo2, q[2]); hi2 = fmaxf(hi2, q[2]);
                }
                const int x0 = (int)((lo0 - mn[0]) / gc), x1 = (int)((hi0 - mn[0]) / gc), z0 = (int)((lo2 - mn[2]) / gc), z1 = (int)((hi2 - mn[2]) / gc);
                for (int z = z0; z <= z1 && z < gz; z++)
                    for (int x = x0; x <= x1 && x < gx; x++) {
                        if (!pass) { cnt[(size_t)z * gx + x]++; total++; }
                        else cells[--cnt[(size_t)z * gx + x]] = f;
                    }
            }
            if (!pass) {
                cells = (int *)malloc(sizeof(int) * (size_t)(total ? total : 1));
                if (!cells) break;
                for (size_t c = 1; c < (size_t)gx * gz; c++) cnt[c] += cnt[c - 1];
                cnt[(size_t)gx * gz] = (int)total;
            }
        }
        for (int f = 0; cells && f < g_cs.nf; f++) {
            const int *tr = g_cs.f + 3 * (size_t)f;
            const float *v[3] = { g_cs.p + 3 * (size_t)tr[0], g_cs.p + 3 * (size_t)tr[1], g_cs.p + 3 * (size_t)tr[2] };
            double n[3];
            cs_normal(v, n);
            const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(l > 0 && n[1] / l > 0.7)) continue;
            const float cx = (v[0][0] + v[1][0] + v[2][0]) / 3, cy = (v[0][1] + v[1][1] + v[2][1]) / 3, cz = (v[0][2] + v[1][2] + v[2][2]) / 3;
            const int x = (int)((cx - mn[0]) / gc), z = (int)((cz - mn[2]) / gc);
            if (x < 0 || x >= gx || z < 0 || z >= gz) continue;
            const size_t c = (size_t)z * gx + x;
            for (int r = cnt[c]; r < cnt[c + 1]; r++) {
                const int g = cells[r];
                if (g == f) continue;
                const int *tg = g_cs.f + 3 * (size_t)g;
                const float *w[3] = { g_cs.p + 3 * (size_t)tg[0], g_cs.p + 3 * (size_t)tg[1], g_cs.p + 3 * (size_t)tg[2] };
                double m[3];
                cs_normal(w, m);
                const double ml = sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
                if (!(ml > 0 && fabs(m[1]) / ml > 0.3)) continue;
                const double d1 = (cx - w[1][0]) * (w[0][2] - w[1][2]) - (w[0][0] - w[1][0]) * (cz - w[1][2]);
                const double d2 = (cx - w[2][0]) * (w[1][2] - w[2][2]) - (w[1][0] - w[2][0]) * (cz - w[2][2]);
                const double d3 = (cx - w[0][0]) * (w[2][2] - w[0][2]) - (w[2][0] - w[0][0]) * (cz - w[0][2]);
                if ((d1 < 0 || d2 < 0 || d3 < 0) && (d1 > 0 || d2 > 0 || d3 > 0)) continue;
                const double h = w[0][1] - (m[0] * (cx - w[0][0]) + m[2] * (cz - w[0][2])) / m[1] - cy;
                if (h > 0.5 && h < 14.0) { drop[f] = 1; break; }
            }
        }
        int m = 0;
        for (int f = 0; cells && f < g_cs.nf; f++) {
            if (drop[f]) { noroom++; continue; }
            if (m != f) memcpy(g_cs.f + 3 * (size_t)m, g_cs.f + 3 * (size_t)f, sizeof(int) * 3);
            m++;
        }
        if (cells) g_cs.nf = m;
        free(cnt); free(drop); free(cells);
    }
    clog("%s: collision: %d floors without headroom left out\n", name, noroom);

    int ramps = 0;
    {
        float *push = (float *)calloc((size_t)g_cs.nv * 3 + 3, sizeof(float));
        int *npush = (int *)calloc((size_t)g_cs.nv + 1, sizeof(int));
        float *rs = NULL;
        int nrs = 0, caprs = 0;
        fl_grid fg;
        const int have_fg = fl_grid_build(&fg, mn, mx);
        for (int f = 0; have_fg && push && npush && f < g_cs.nf; f++) {
            const int *tr = g_cs.f + 3 * (size_t)f;
            const float *v[3] = { g_cs.p + 3 * (size_t)tr[0], g_cs.p + 3 * (size_t)tr[1], g_cs.p + 3 * (size_t)tr[2] };
            double n[3];
            cs_normal(v, n);
            const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]), hl = sqrt(n[0] * n[0] + n[2] * n[2]);
            if (l <= 0 || hl < 0.7 * l) continue;
            const float y0 = fminf(v[0][1], fminf(v[1][1], v[2][1])), y1 = fmaxf(v[0][1], fmaxf(v[1][1], v[2][1]));
            const float h = y1 - y0;
            if (h >= 8.0f || h < 0.05f) continue;
            float tm[2] = { 0, 0 }, bm[2] = { 0, 0 };
            int nt = 0, nb = 0, mid = 0;
            for (int k = 0; k < 3; k++) {
                if (v[k][1] <= y0 + h * 0.25f) { bm[0] += v[k][0]; bm[1] += v[k][2]; nb++; }
                else if (v[k][1] >= y1 - h * 0.25f) { tm[0] += v[k][0]; tm[1] += v[k][2]; nt++; }
                else mid = 1;
            }
            if (mid || !nt || !nb) continue;
            tm[0] /= nt; tm[1] /= nt; bm[0] /= nb; bm[1] /= nb;
            const float nx = (float)(n[0] / hl), nz = (float)(n[2] / hl);
            float side = 0;
            for (int s = 1; s >= -1 && !side; s -= 2)
                if (fl_grid_at(&fg, tm[0] - s * nx * 0.4f, tm[1] - s * nz * 0.4f, y1, 0.35f) &&
                    fl_grid_at(&fg, bm[0] + s * nx * 0.4f, bm[1] + s * nz * 0.4f, y0, 0.35f)) side = (float)s;
            if (!side) continue;
            const float dx = side * nx, dz = side * nz;
            if (h >= 4.0f) {
                if (nrs == caprs) { caprs = caprs ? caprs * 2 : 1024; float *q = (float *)realloc(rs, sizeof(float) * 7 * (size_t)caprs); if (!q) continue; rs = q; }
                float *r = rs + 7 * (size_t)nrs++;
                r[0] = (float)f; r[1] = (v[0][0] + v[1][0] + v[2][0]) / 3; r[2] = (v[0][2] + v[1][2] + v[2][2]) / 3;
                r[3] = y0; r[4] = y1; r[5] = dx; r[6] = dz;
                continue;
            }
            for (int k = 0; k < 3; k++) {
                if (v[k][1] > y0 + h * 0.25f) continue;
                push[3 * (size_t)tr[k] + 0] += dx * 1.5f * h;
                push[3 * (size_t)tr[k] + 2] += dz * 1.5f * h;
                npush[tr[k]]++;
            }
            ramps++;
        }
        if (have_fg) fl_grid_free(&fg);
        for (int i = 0; push && npush && i < nrs; i++) {
            const float *r = rs + 7 * (size_t)i, h = r[4] - r[3];
            int flight = 0;
            for (int j = 0; j < nrs && !flight; j++) {
                const float *o = rs + 7 * (size_t)j;
                if (j == i || r[5] * o[5] + r[6] * o[6] < 0.9f) continue;
                const int up = fabsf(o[3] - r[4]) < 0.5f * h, down = fabsf(o[4] - r[3]) < 0.5f * h;
                if (!up && !down) continue;
                const float dx = o[1] - r[1], dz = o[2] - r[2];
                const float along = -(dx * r[5] + dz * r[6]), across = fabsf(dx * r[6] - dz * r[5]);
                if (across < 3.0f * h && (up ? along > 0.2f * h && along < 3.0f * h : along < -0.2f * h && along > -3.0f * h)) flight = 1;
            }
            if (!flight) continue;
            const int *tr = g_cs.f + 3 * (size_t)(int)r[0];
            for (int k = 0; k < 3; k++) {
                if (g_cs.p[3 * (size_t)tr[k] + 1] > r[3] + h * 0.25f) continue;
                push[3 * (size_t)tr[k] + 0] += r[5] * 1.5f * h;
                push[3 * (size_t)tr[k] + 2] += r[6] * 1.5f * h;
                npush[tr[k]]++;
            }
            ramps++;
        }
        free(rs);
        for (int v = 0; push && npush && v < g_cs.nv; v++)
            if (npush[v]) { g_cs.p[3 * (size_t)v] += push[3 * (size_t)v] / npush[v]; g_cs.p[3 * (size_t)v + 2] += push[3 * (size_t)v + 2] / npush[v]; }
        free(push); free(npush);
    }
    clog("%s: collision: %d low risers made ramps\n", name, ramps);
    {
        int nwalls = 0;
        const int nf0 = g_cs.nf;
        float cut_min = CUT_MIN;
        int cut = cs_cut_floors(mn, mx, &nwalls, cut_min, CUT_FACES);
        while (cut < 0 && cut_min < 64.0f) {
            clog("%s: collision: floor cut to %.0f units makes over %d faces; again with %.0f\n",
                    name, cut_min, CUT_FACES, cut_min * 2);
            cut_min *= 2;
            cut = cs_cut_floors(mn, mx, &nwalls, cut_min, CUT_FACES);
        }
        if (cut < 0) clog("%s: collision: floor not cut (too many faces at any size)\n", name);
        else clog("%s: collision: floor cut by %d faces standing on it (pieces down to %.0f): %d faces -> %d (%d floor pieces dropped), %d vertices\n",
                     name, nwalls, cut_min, nf0, g_cs.nf, cut, g_cs.nv);
    }
    g_cs.q = (double *)calloc((size_t)g_cs.nv * 10, sizeof(double));
    g_cs.alive = (uint8_t *)malloc((size_t)g_cs.nv + 1);
    g_cs.ver = (uint16_t *)calloc((size_t)g_cs.nv + 1, sizeof(uint16_t));
    g_cs.vf = (col_vf *)calloc((size_t)g_cs.nv + 1, sizeof(col_vf));
    g_cs.dead = (uint8_t *)calloc((size_t)g_cs.nf + 1, 1);
    cs_side *sides = (cs_side *)malloc(sizeof(cs_side) * 3 * (size_t)(g_cs.nf ? g_cs.nf : 1));
    if (!g_cs.q || !g_cs.alive || !g_cs.ver || !g_cs.vf || !g_cs.dead || !sides) { free(sides); cs_free(); return 0; }
    memset(g_cs.alive, 1, (size_t)g_cs.nv + 1);
    g_cs.live = g_cs.nf;
    g_cs.span_x = (mx[0] - mn[0]) / 16.0f;
    g_cs.span_z = (mx[2] - mn[2]) / 16.0f;
    for (int f = 0; f < g_cs.nf; f++) {
        const int *t = g_cs.f + 3 * (size_t)f;
        const float *v[3] = { g_cs.p + 3 * (size_t)t[0], g_cs.p + 3 * (size_t)t[1], g_cs.p + 3 * (size_t)t[2] };
        double n[3];
        cs_normal(v, n);
        const double l = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        for (int k = 0; k < 3; k++) {
            if (l > 0) cs_plane(t[k], n[0] / l, n[1] / l, n[2] / l, -(n[0] * v[0][0] + n[1] * v[0][1] + n[2] * v[0][2]) / l, l * 0.5);
            cs_vf_add(t[k], f);
            const int a = t[k], b = t[(k + 1) % 3];
            sides[3 * (size_t)f + k].key = a < b ? (uint64_t)a << 32 | (uint32_t)b : (uint64_t)b << 32 | (uint32_t)a;
            sides[3 * (size_t)f + k].f = f;
        }
    }
    qsort(sides, 3 * (size_t)g_cs.nf, sizeof *sides, cs_side_cmp);
    int open = 0;
    for (size_t i = 0; i < 3 * (size_t)g_cs.nf; ) {
        size_t j = i + 1;
        while (j < 3 * (size_t)g_cs.nf && sides[j].key == sides[i].key) j++;
        if (j - i == 1) {
            const int a = (int)(sides[i].key >> 32), b = (int)(uint32_t)sides[i].key;
            const int *t = g_cs.f + 3 * (size_t)sides[i].f;
            const float *v[3] = { g_cs.p + 3 * (size_t)t[0], g_cs.p + 3 * (size_t)t[1], g_cs.p + 3 * (size_t)t[2] };
            double n[3];
            cs_normal(v, n);
            const float *pa = g_cs.p + 3 * (size_t)a, *pb = g_cs.p + 3 * (size_t)b;
            const double e[3] = { pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2] };
            double s[3] = { e[1] * n[2] - e[2] * n[1], e[2] * n[0] - e[0] * n[2], e[0] * n[1] - e[1] * n[0] };
            const double sl = sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
            if (sl > 0) {
                for (int k = 0; k < 3; k++) s[k] /= sl;
                const double d = -(s[0] * pa[0] + s[1] * pa[1] + s[2] * pa[2]), w = 10.0 * (e[0] * e[0] + e[1] * e[1] + e[2] * e[2]);
                cs_plane(a, s[0], s[1], s[2], d, w);
                cs_plane(b, s[0], s[1], s[2], d, w);
            }
            open++;
        }
        i = j;
    }
    free(sides);
    for (int f = 0; f < g_cs.nf; f++)
        for (int k = 0; k < 3; k++) cs_push(g_cs.f[3 * (size_t)f + k], g_cs.f[3 * (size_t)f + (k + 1) % 3]);
    clog("%s: collision source: %ld triangles -> %d faces, %d vertices welded, %d open edges, %d background faces out, %ld see-through triangles left out\n",
            name, nt, g_cs.nf, g_cs.nv, open, g_col_big, nsee);
    int ok = 0, target = 28000;
    for (int round = 0; round < 24 && !ok; round++) {
        col_free();
        const int before = g_cs.live;
        cs_decimate(target);
        if (!cs_compact()) break;

        int low = 0, m = 0;
        for (int f = 0; f < g_ncf; f++) {
            const int *t = g_cf + 3 * f;
            const float *A = g_cv + 3 * t[0], *B = g_cv + 3 * t[1], *C = g_cv + 3 * t[2];
            const float u[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, w[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
            const float nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0];
            const float l = sqrtf(nx * nx + ny * ny + nz * nz);
            const float y0 = fminf(A[1], fminf(B[1], C[1])), y1 = fmaxf(A[1], fmaxf(B[1], C[1]));
            if (!(l > 0 && ny / l > 0.7f) && y1 - y0 < 4.0f) { low++; continue; }
            if (m != f) memcpy(g_cf + 3 * m, t, sizeof(int) * 3);
            m++;
        }
        g_ncf = m;
        clog("%s: collision round %d: %d faces, %d vertices (target %d), %d walls lower than 4 left out\n", name, round, g_ncf, g_ncv, target, low);
        if (g_ncv > 65000 || g_ncf > 65000) {
            if (g_cs.live >= before && round) break;
            target = (int)(g_ncf * 0.85f);
            continue;
        }
        g_col_over = 0;
        int *all = (int *)malloc(sizeof(int) * (size_t)(g_ncf ? g_ncf : 1));
        if (!all) break;
        for (int i = 0; i < g_ncf; i++) all[i] = i;
        float a0 = 1e30f, a1 = -1e30f, b0 = 1e30f, b1 = -1e30f;
        for (int v = 0; v < g_ncv; v++) {
            const float za = g_cv[3 * v + 2], xb = g_cv[3 * v];
            if (za < a0) a0 = za; if (za > a1) a1 = za;
            if (xb < b0) b0 = xb; if (xb > b1) b1 = xb;
        }
        g_col_minq = ((a1 - a0) > (b1 - b0) ? (a1 - a0) : (b1 - b0)) / 128.0f;
        for (g_col_maxdepth = 7; g_col_maxdepth >= 4; g_col_maxdepth--) {
            free(g_cn); free(g_cl); free(g_cr); g_cn = NULL; g_cl = NULL; g_cr = NULL;
            g_ncn = g_ncl = g_ncr = 0; g_capcn = g_capcl = g_capcr = 0; g_col_over = 0;
            col_build(all, g_ncf, a0, b0, a1, b1, 0, 1);
            clog("%s: collision tree depth %d: %d nodes, %d leaves, %d refs%s\n", name, g_col_maxdepth, g_ncn, g_ncl, g_ncr, g_col_over ? " -- over a 16-bit limit" : "");
            if (!g_col_over) break;
        }
        free(all);
        if (g_col_over && g_cs.live >= before && round) break;
        target = (int)(g_ncf * 0.85f);
        if (g_col_over) continue;
        ok = 1;
        const uint32_t o_nodes = 0x10, o_leaves = o_nodes + (uint32_t)g_ncn * 28u, o_refs = o_leaves + (uint32_t)g_ncl * 4u;
        const uint32_t o_qhdr = (o_refs + (uint32_t)g_ncr * 2u + 3u) & ~3u, o_qua = o_qhdr + 32u, o_verts = o_qua + 8u;
        const uint32_t o_faces = o_verts + (uint32_t)g_ncv * 12u, o_pre = o_faces + (uint32_t)g_ncf * 16u, o_obj = o_pre + 8u;
        const uint32_t total = o_obj + 4u * 12u;
        const uint32_t base = pool_alloc(total);
        if (!base) { ok = 0; break; }
        psp_write32(base + 0, 0x0052554Eu);
        psp_write32(base + 4, total - 16u);
        psp_write32(base + 8, o_obj);
        psp_write32(base + 12, 0);
        for (int i = 0; i < g_ncn; i++) memcpy(psp_mem_ptr(base + o_nodes + (uint32_t)i * 28u, 28), g_cn + i * 28, 28);
        for (int i = 0; i < g_ncl * 2; i++) psp_write16(base + o_leaves + (uint32_t)i * 2u, g_cl[i]);
        for (int i = 0; i < g_ncr; i++) psp_write16(base + o_refs + (uint32_t)i * 2u, g_cr[i]);
        psp_write32(base + o_qhdr + 0, (uint32_t)g_ncn);
        psp_write32(base + o_qhdr + 4, (uint32_t)g_ncl);
        psp_write32(base + o_qhdr + 8, base + o_nodes);
        psp_write32(base + o_qhdr + 12, base + o_leaves);
        psp_write32(base + o_qhdr + 16, (uint32_t)g_ncr);
        psp_write32(base + o_qhdr + 20, base + o_refs);
        psp_write_f32(base + o_qhdr + 24, a1 - a0);
        psp_write_f32(base + o_qhdr + 28, b1 - b0);
        psp_write32(base + o_qua + 0, 0x00617571u);
        psp_write32(base + o_qua + 4, base + o_qhdr);
        for (int v = 0; v < g_ncv; v++) for (int k = 0; k < 3; k++) psp_write_f32(base + o_verts + (uint32_t)v * 12u + (uint32_t)k * 4u, g_cv[3 * v + k]);
        int floors = 0;
        for (int f = 0; f < g_ncf; f++) {
            const int *t = g_cf + 3 * f;
            const float *A = g_cv + 3 * t[0], *B = g_cv + 3 * t[1], *C = g_cv + 3 * t[2];
            const float u[3] = { B[0] - A[0], B[1] - A[1], B[2] - A[2] }, w[3] = { C[0] - A[0], C[1] - A[1], C[2] - A[2] };
            const float nx = u[1] * w[2] - u[2] * w[1], ny = u[2] * w[0] - u[0] * w[2], nz = u[0] * w[1] - u[1] * w[0];
            const float l = sqrtf(nx * nx + ny * ny + nz * nz);
            const int floor = l > 0 && ny / l > 0.7f;
            floors += floor;
            const uint32_t fo = base + o_faces + (uint32_t)f * 16u;
            psp_write16(fo + 0, (uint16_t)t[0]); psp_write16(fo + 2, (uint16_t)t[1]); psp_write16(fo + 4, (uint16_t)t[2]); psp_write16(fo + 6, 0);
            psp_write32(fo + 8, floor ? 0xFFFFu : 0xFFFCu);
            psp_write32(fo + 12, 0xFFFFFFFFu);
        }
        psp_write32(base + o_pre + 0, 0);
        psp_write32(base + o_pre + 4, base + o_qua);
        float vmn[3] = { 1e30f, 1e30f, 1e30f }, vmx[3] = { -1e30f, -1e30f, -1e30f };
        for (int v = 0; v < g_ncv; v++) for (int k = 0; k < 3; k++) { const float c = g_cv[3 * v + k]; if (c < vmn[k]) vmn[k] = c; if (c > vmx[k]) vmx[k] = c; }
        psp_write32(base + o_obj + 0, (uint32_t)g_ncv);
        psp_write32(base + o_obj + 4, base + o_verts);
        psp_write32(base + o_obj + 8, (uint32_t)g_ncf);
        psp_write32(base + o_obj + 12, base + o_faces);
        for (int k = 0; k < 3; k++) { psp_write_f32(base + o_obj + 16 + (uint32_t)k * 4u, vmn[k]); psp_write_f32(base + o_obj + 28 + (uint32_t)k * 4u, vmx[k]); }
        psp_write32(base + o_obj + 40, 1);
        psp_write32(base + o_obj + 44, base + o_pre);
        col_cache_save(ckey, name, base, total);
        clog("%s: collision built: %ld triangles -> %d faces (%d floors), %d vertices (from %d welded faces), %d nodes, %d leaves, %d face refs (depth %d), %d background faces left out, %d ceiling faces left out, %u bytes\n",
                name, nt, g_ncf, floors, g_ncv, g_cs.nf, g_ncn, g_ncl, g_ncr, g_col_maxdepth, g_col_big, g_col_ceil, total);
        col_free();
        cs_free();
        return 1;
    }
    clog("%s: collision NOT built (did not fit the format's 16-bit limits)\n", name);
    col_free();
    cs_free();
    return 0;
}

/* Builds a map's collision. */
int col_make(const col_list *lists, int nlists, const char *name, const char *cache_dir) {
    snprintf(g_cache_dir, sizeof g_cache_dir, "%s", cache_dir ? cache_dir : "");
    return build_collision(lists, nlists, name);
}

/* Copies the collision into game memory and returns its object. */
uint32_t col_place(const psp2i_api *api) {
    if (!g_img || g_img_size < 64) return 0;
    uint8_t *d = g_img;
    const uint32_t ob = g_img_base, size = g_img_size;
#define CC_AT(o) (*(uint32_t *)(d + (o)))
#define CC_OK(o) ((o) + 4u <= size)
    const uint32_t o_obj = CC_AT(8);
    int ok = CC_OK(o_obj + 44);
    const uint32_t o_pre = ok ? CC_AT(o_obj + 44) - ob : 0;
    ok = ok && CC_OK(o_pre + 4);
    const uint32_t o_qua = ok ? CC_AT(o_pre + 4) - ob : 0;
    ok = ok && CC_OK(o_qua + 4);
    const uint32_t o_qh = ok ? CC_AT(o_qua + 4) - ob : 0;
    ok = ok && CC_OK(o_qh + 20);
    if (!ok) return 0;
    const uint32_t base = api->extra_alloc(size);
    if (!base) return 0;
    const uint32_t dl = base - ob;
    CC_AT(o_obj + 4) += dl; CC_AT(o_obj + 12) += dl; CC_AT(o_obj + 44) += dl;
    CC_AT(o_pre + 4) += dl; CC_AT(o_qua + 4) += dl;
    CC_AT(o_qh + 8) += dl; CC_AT(o_qh + 12) += dl; CC_AT(o_qh + 20) += dl;
#undef CC_AT
#undef CC_OK
    g_img_base = base;
    void *p = api->mem_ptr ? api->mem_ptr(base, size) : NULL;
    if (p) memcpy(p, d, size);
    else if (api->write_bytes(base, d, size) != 0) return 0;
    return base + o_obj;
}

/* The collision image's size. */
uint32_t col_size(void) { return g_img_size; }

/* Packs the build result, logs and image for the plugin. */
uint8_t *col_export(int state, uint32_t *len) {
    const uint32_t img = g_img ? g_img_size : 0u;
    const uint32_t nlog = (uint32_t)g_nlog;
    const uint32_t n = 16u + nlog * 320u + img;
    uint8_t *b = (uint8_t *)malloc(n);
    if (!b) return NULL;
    const uint32_t hd[4] = { (uint32_t)state, g_img_base, img, nlog };
    memcpy(b, hd, 16);
    memcpy(b + 16, g_log, (size_t)nlog * 320u);
    if (img) memcpy(b + 16 + nlog * 320u, g_img, img);
    *len = n;
    return b;
}

/* Unpacks a build result from col_export. */
int col_import(const uint8_t *b, uint32_t n) {
    uint32_t hd[4];
    if (n < 16) return -1;
    memcpy(hd, b, 16);
    if (hd[3] > LOG_LINES || (uint64_t)16 + (uint64_t)hd[3] * 320u + hd[2] != n) return -1;
    for (uint32_t i = 0; i < hd[3]; i++) {
        char line[320];
        memcpy(line, b + 16 + i * 320u, 320);
        line[319] = 0;
        clog("%s", line);
    }
    free(g_img);
    g_img = NULL;
    g_img_size = 0;
    if (hd[2]) {
        g_img = (uint8_t *)malloc(hd[2]);
        if (!g_img) return -1;
        memcpy(g_img, b + 16 + hd[3] * 320u, hd[2]);
        g_img_size = hd[2];
        g_img_base = hd[1];
    }
    return (int)hd[0];
}

/* Writes the collected log lines to the plugin log. */
void col_logs(const psp2i_api *api) {
    char lines[LOG_LINES][320];
    LOG_LOCK();
    const int n = g_nlog;
    memcpy(lines, g_log, sizeof lines[0] * (size_t)n);
    g_nlog = 0;
    LOG_UNLOCK();
    for (int i = 0; i < n; i++) api->log("%s", lines[i]);
}

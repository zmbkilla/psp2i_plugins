/* MIT License, Copyright (c) 2026 zmbkilla. */
/* Builds a map's collision from its .glb file in the background. */
#include "mapcol.h"
#include "collision.h"
#include "glbread.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__wasm__)
#elif defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <pthread.h>
#endif

static char g_path[700], g_cache[700], g_name[96];
static volatile long g_state;
#if defined(__wasm__)
static const psp2i_api *g_api;
static int g_job;
typedef struct { char path[700], cache[700], name[96]; } job_in;
#elif defined(_WIN32)
static HANDLE g_thread;
#else
static pthread_t g_thread;
static int g_have_thread;
#endif

/* Multiplies two 4x4 matrices. */
static void mat_mul(const float *a, const float *b, float *o) {
    float r[16];
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[k * 4 + rr] * b[c * 4 + k];
            r[c * 4 + rr] = s;
        }
    memcpy(o, r, sizeof r);
}

/* A node's local matrix. */
static void node_matrix(const js *nd, float *m) {
    const js *mt = js_get(nd, "matrix");
    if (mt && mt->n == 16) { for (int k = 0; k < 16; k++) m[k] = (float)js_num(js_at(mt, k), 0); return; }
    const js *t = js_get(nd, "translation"), *r = js_get(nd, "rotation"), *s = js_get(nd, "scale");
    const double x = js_num(js_at(r, 0), 0), y = js_num(js_at(r, 1), 0), z = js_num(js_at(r, 2), 0), w = r ? js_num(js_at(r, 3), 1) : 1;
    const double sx = s ? js_num(js_at(s, 0), 1) : 1, sy = s ? js_num(js_at(s, 1), 1) : 1, sz = s ? js_num(js_at(s, 2), 1) : 1;
    const double R[9] = { 1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                          2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                          2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y) };
    for (int c = 0; c < 3; c++) {
        const double sc = c == 0 ? sx : c == 1 ? sy : sz;
        for (int rr = 0; rr < 3; rr++) m[c * 4 + rr] = (float)(R[c * 3 + rr] * sc);
        m[c * 4 + 3] = 0;
    }
    m[12] = (float)js_num(js_at(t, 0), 0); m[13] = (float)js_num(js_at(t, 1), 0); m[14] = (float)js_num(js_at(t, 2), 0); m[15] = 1;
}

/* Collects the map's triangles in world space. */
static int gather(const glb *g, col_list **out) {
    const js *gn = js_get(g->root, "nodes"), *meshes = js_get(g->root, "meshes"), *mats = js_get(g->root, "materials");
    const int ngn = gn ? gn->n : 0;
    int *parent = (int *)malloc(sizeof(int) * (size_t)(ngn + 1));
    if (!parent) return 0;
    for (int i = 0; i < ngn; i++) parent[i] = -1;
    for (int i = 0; i < ngn; i++) {
        const js *ch = js_get(js_at(gn, i), "children");
        for (int c = 0; ch && c < ch->n; c++) { const int k = js_int(js_at(ch, c), -1); if (k >= 0 && k < ngn) parent[k] = i; }
    }
    col_list *lists = NULL;
    int n = 0;
    for (int ni = 0; ni < ngn; ni++) {
        const js *nd = js_at(gn, ni);
        const js *mesh = js_at(meshes, js_int(js_get(nd, "mesh"), -1));
        if (!mesh) continue;
        float M[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
        for (int p = ni, guard = 0; p >= 0 && guard <= ngn; p = parent[p], guard++) {
            float l[16];
            node_matrix(js_at(gn, p), l);
            mat_mul(l, M, M);
        }
        const js *prims = js_get(mesh, "primitives");
        for (int pi = 0; prims && pi < prims->n; pi++) {
            const js *pr = js_at(prims, pi), *at = js_get(pr, "attributes");
            if (js_int(js_get(pr, "mode"), 4) != 4) continue;
            int np = 0, c = 0, ni2 = 0, cc = 0;
            float *pos = glb_floats(g, js_int(js_get(at, "POSITION"), -1), &np, &c);
            if (!pos || c != 3) { free(pos); continue; }
            uint32_t *idx = js_get(pr, "indices") ? glb_uints(g, js_int(js_get(pr, "indices"), -1), &ni2, &cc) : NULL;
            if (!idx) {
                ni2 = np;
                idx = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(np ? np : 1));
                if (idx) for (int i = 0; i < np; i++) idx[i] = (uint32_t)i;
            }
            float *v = (float *)malloc(sizeof(float) * 3 * (size_t)(np ? np : 1));
            uint32_t *tri = (uint32_t *)malloc(sizeof(uint32_t) * (size_t)(ni2 ? ni2 : 1));
            col_list *nl = (col_list *)realloc(lists, sizeof *lists * (size_t)(n + 1));
            if (!idx || !v || !tri || !nl) { free(pos); free(idx); free(v); free(tri); if (nl) lists = nl; continue; }
            lists = nl;
            for (int i = 0; i < np; i++) {
                const float *P = pos + 3 * i;
                for (int k = 0; k < 3; k++) v[3 * i + k] = M[k] * P[0] + M[4 + k] * P[1] + M[8 + k] * P[2] + M[12 + k];
            }
            int nt = 0;
            for (int t = 0; t + 2 < ni2; t += 3) {
                if (idx[t] >= (uint32_t)np || idx[t + 1] >= (uint32_t)np || idx[t + 2] >= (uint32_t)np) continue;
                tri[3 * nt] = idx[t]; tri[3 * nt + 1] = idx[t + 1]; tri[3 * nt + 2] = idx[t + 2];
                nt++;
            }
            const int gmi = js_int(js_get(pr, "material"), -1);
            const char *am = gmi >= 0 ? js_str(js_get(js_at(mats, gmi), "alphaMode")) : NULL;
            lists[n].v = v; lists[n].tri = tri; lists[n].nt = nt;
            lists[n].see_through = am && !strcmp(am, "BLEND");
            n++;
            free(pos); free(idx);
        }
    }
    free(parent);
    *out = lists;
    return n;
}

/* Loads the map and builds its collision. */
static void run(void) {
    glb g;
    memset(&g, 0, sizeof g);
    if (glb_load(g_path, &g) != 0) { g_state = -1; return; }
    col_list *lists = NULL;
    const int n = gather(&g, &lists);
    glb_free(&g);
    const int ok = n > 0 && col_make(lists, n, g_name, g_cache);
    for (int i = 0; i < n; i++) { free(lists[i].v); free(lists[i].tri); }
    free(lists);
    g_state = ok ? 1 : -1;
}

#if defined(__wasm__)
/* The background job: builds the collision and returns it. */
static void job_main(const psp2i_api *a, const void *in, uint32_t n) {
    if (n != sizeof(job_in)) return;
    const job_in *j = (const job_in *)in;
    memcpy(g_path, j->path, sizeof g_path);
    memcpy(g_cache, j->cache, sizeof g_cache);
    memcpy(g_name, j->name, sizeof g_name);
    g_path[sizeof g_path - 1] = g_cache[sizeof g_cache - 1] = g_name[sizeof g_name - 1] = 0;
    run();
    uint32_t len = 0;
    uint8_t *b = col_export((int)g_state, &len);
    if (b) a->job_output(b, len);
    free(b);
}

/* Starts the background build. */
int mapcol_start(const psp2i_api *api, const char *glb_path, const char *name, const char *cache_dir) {
    if (g_state != 0 || g_path[0]) return 0;
    g_api = api;
    job_in in;
    memset(&in, 0, sizeof in);
    snprintf(in.path, sizeof in.path, "%s", glb_path);
    snprintf(in.name, sizeof in.name, "%s", name);
    snprintf(in.cache, sizeof in.cache, "%s", cache_dir);
    memcpy(g_path, in.path, sizeof g_path);
    g_job = api->job_start(job_main, &in, sizeof in);
    if (g_job <= 0) { g_job = 0; g_path[0] = 0; return -1; }
    return 0;
}

/* The build state: 0 running, 1 done, -1 failed. */
int mapcol_state(void) {
    if (!g_job) return (int)g_state;
    const int st = g_api->job_state(g_job);
    if (st == 0) return 0;
    const int32_t n = g_api->job_result(g_job, NULL, 0);
    uint8_t *b = n > 0 ? (uint8_t *)malloc((size_t)n) : NULL;
    const int32_t got = b ? g_api->job_result(g_job, b, (uint32_t)n) : 0;
    g_job = 0;
    g_state = (st == 1 && got > 0) ? col_import(b, (uint32_t)got) : -1;
    free(b);
    return (int)g_state;
}

/* Waits for the build to finish. */
int mapcol_wait(void) {
    while (g_job && mapcol_state() == 0) {}
    return (int)g_state;
}
#else
#ifdef _WIN32
/* The build thread. */
static DWORD WINAPI thread_main(LPVOID p) { (void)p; run(); return 0; }
#else
/* The build thread. */
static void *thread_main(void *p) { (void)p; run(); return NULL; }
#endif

int mapcol_start(const psp2i_api *api, const char *glb_path, const char *name, const char *cache_dir) {
    (void)api;
    if (g_state != 0 || g_path[0]) return 0;
    snprintf(g_path, sizeof g_path, "%s", glb_path);
    snprintf(g_name, sizeof g_name, "%s", name);
    snprintf(g_cache, sizeof g_cache, "%s", cache_dir);
#ifdef _WIN32
    g_thread = CreateThread(NULL, 0, thread_main, NULL, 0, NULL);
    if (!g_thread) { g_path[0] = 0; return -1; }
#else
    if (pthread_create(&g_thread, NULL, thread_main, NULL) != 0) { g_path[0] = 0; return -1; }
    g_have_thread = 1;
#endif
    return 0;
}

int mapcol_state(void) { return (int)g_state; }

int mapcol_wait(void) {
#ifdef _WIN32
    if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
#else
    if (g_have_thread) { pthread_join(g_thread, NULL); g_have_thread = 0; }
#endif
    return (int)g_state;
}
#endif

/* Whether a build was started. */
int mapcol_started(void) { return g_path[0] != 0; }

/* MIT License, Copyright (c) 2026 zmbkilla. */
/* Enemy HP: shows the HP of the enemy last hit. */
#include "psp2i_plugin.h"
#include <stdio.h>

#define FN_STAT_DAMAGE 0x088672C4u
#define FN_STAT_SET    0x088672F0u
#define STAT_HP_CUR    36u
#define STAT_HP_MAX    40u
#define MAX_TARGETS    4
#define SHOW_VBLANKS   (60u * 8u)
#define MAX_CALLERS    64

typedef struct { uint32_t block, cur, max; uint64_t at; } target;

static const psp2i_api *api;
static target g_t[MAX_TARGETS];
static uint32_t g_callers[MAX_CALLERS];
static int g_ncallers;
static unsigned g_hits;

/* Logs the first hits from each caller. */
static void note_caller(uint32_t ra, uint32_t block, uint32_t before, uint32_t after, uint32_t max) {
    int known = 0;
    for (int i = 0; i < g_ncallers; i++) if (g_callers[i] == ra) known = 1;
    if (!known && g_ncallers < MAX_CALLERS) g_callers[g_ncallers++] = ra;
    if (g_hits <= 30) api->log("hit %u from 0x%08X: block 0x%08X HP %u -> %u of %u", g_hits, ra, block, before, after, max);
}

/* Remembers the enemy that was hit. */
static void track(uint32_t block, uint32_t cur, uint32_t max) {
    const uint64_t now = api->vblank_count();
    int slot = -1;
    for (int i = 0; i < MAX_TARGETS && slot < 0; i++) if (g_t[i].block == block) slot = i;
    for (int i = 0; i < MAX_TARGETS && slot < 0; i++) if (!g_t[i].block) slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < MAX_TARGETS; i++) if (g_t[i].at < g_t[slot].at) slot = i;
    }
    g_t[slot].block = block;
    g_t[slot].cur = cur;
    g_t[slot].max = max;
    g_t[slot].at = now;
}

/* Tracks an enemy after its HP drops. */
static void after_change(psp2i_call *call) {
    const uint32_t block = api->arg(0), idx = api->arg(1), ra = api->reg(31);
    const uint32_t before = idx == 0 ? api->read32(block + STAT_HP_CUR) : 0;
    call->original(call);
    if (idx != 0) return;
    const uint32_t cur = api->read32(block + STAT_HP_CUR), max = api->read32(block + STAT_HP_MAX);
    if (cur >= before || !max) return;
    g_hits++;
    note_caller(ra, block, before, cur, max);
    track(block, cur, max);
}

static void on_damage(psp2i_call *call, void *user) { (void)user; after_change(call); }
static void on_set(psp2i_call *call, void *user) { (void)user; after_change(call); }

/* Draws the tracked enemy's HP. */
static void on_frame(void *user) {
    (void)user;
    const uint64_t now = api->vblank_count();
    for (int i = 0; i < MAX_TARGETS; i++) {
        target *t = &g_t[i];
        if (t->block && now - t->at > SHOW_VBLANKS) t->block = 0;
        if (!t->block) { api->overlay_text(i, "", 0); continue; }
        uint32_t cur = api->read32(t->block + STAT_HP_CUR), max = api->read32(t->block + STAT_HP_MAX);
        if (max == t->max && cur <= max) t->cur = cur;
        cur = t->cur;
        max = t->max;
        char s[64];
        snprintf(s, sizeof s, "HP %u / %u", cur, max);
        const uint32_t rgb = cur * 2 > max ? 0x40E040u : cur * 4 > max ? 0xE0E040u : 0xE04040u;
        api->overlay_text(i, s, rgb);
    }
}

/* Clears the display when the plugin is switched off. */
static void on_enable(int on, void *user) {
    (void)user;
    if (on) return;
    for (int i = 0; i < MAX_TARGETS; i++) { g_t[i].block = 0; api->overlay_text(i, "", 0); }
}

/* Clears the display on exit. */
static void on_exit(void *user) {
    (void)user;
    api->log("%u hits seen from %d callers", g_hits, g_ncallers);
}

/* Hooks the HP functions. */
PSP2I_PLUGIN_EXPORT int psp2i_plugin_init(const psp2i_api *a, psp2i_plugin_info *info) {
    if (a->version < 1 || !PSP2I_API_HAS(a, overlay_text) || !PSP2I_API_HAS(a, vblank_count)) return 1;
    api = a;
    info->name = "enemy hp";
    info->version = "1.1";
    if (api->hook_function(FN_STAT_DAMAGE, on_damage, 0) != 0 || api->hook_function(FN_STAT_SET, on_set, 0) != 0) {
        api->log("the HP functions have no hook point in this build; not loaded");
        return 1;
    }
    api->on_frame(on_frame, 0);
    api->on_exit(on_exit, 0);
    if (PSP2I_API_HAS(a, on_enable)) api->on_enable(on_enable, 0);
    api->log("shows the HP of the last %d targets hit, for %u s after each hit", MAX_TARGETS, SHOW_VBLANKS / 60u);
    return 0;
}

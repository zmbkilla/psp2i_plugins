/* MIT License, Copyright (c) 2026 zmbkilla. */
/* Dev playground: Multi Mode can go straight into the online lobby as a lone host, with its own map and collision; the lobby terminal sends the player to Clad 6 (Feldspar). */
#include "psp2i_plugin.h"
#include "collision.h"
#include "mapcol.h"
#include "pieces.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const psp2i_api *api;

#define PACK_DIR "Data/revised"
#define MAP_NAME "sn_xxx_psp_lobby"
#define BIG_PIECES 1024

static int g_lobby;
static int g_to_city;
static uint32_t g_client;
static uint32_t g_target;
static int g_spawn_due;
static uint32_t g_player;
static int g_teleport_due;
static uint32_t g_ctrl;
static int g_asking, g_answer;
static uint32_t g_adhoc;
static int g_menu_due, g_menu_skip_ask;

static float g_spawn_dx = 0.0f, g_spawn_dz = -100.0f;
static uint32_t g_field;
static int g_trace, g_skip_builder;

/* Reads the plugin settings. */
static void read_settings(void) {
    char v[64];
    if (api->setting("spawn", v, sizeof v) > 0) sscanf(v, "%f,%f", &g_spawn_dx, &g_spawn_dz);
    if (api->setting("field", v, sizeof v) > 0) g_field = (uint32_t)strtoul(v, NULL, 0);
    if (api->setting("trace", v, sizeof v) > 0) g_trace = atoi(v);
    if (api->setting("skip_builder", v, sizeof v) > 0) g_skip_builder = atoi(v);
}

/* Reads a float from game memory. */
static float rf(uint32_t a) { const uint32_t w = api->read32(a); float f; memcpy(&f, &w, 4); return f; }
/* Writes a float to game memory. */
static void wf(uint32_t a, float f) { uint32_t w; memcpy(&w, &f, 4); api->write32(a, w); }
/* The current vblank count. */
static unsigned long long vb(void) { return (unsigned long long)api->vblank_count(); }

/* Starts building the lobby map's collision in the background. */
static void start_collision(void) {
    if (mapcol_started()) return;
    char glb[700], cache[700];
    snprintf(glb, sizeof glb, "%s/%s/map/%s.glb", api->game_dir, PACK_DIR, MAP_NAME);
    snprintf(cache, sizeof cache, "%s/revised_cache", api->plugin_dir);
    if (mapcol_start(api, glb, MAP_NAME, cache) == 0) api->log("collision for %s: built in the background from %s", MAP_NAME, glb);
    else api->log("collision for %s: could not start its thread", MAP_NAME);
}

/* Turns the online lobby mode on or off. */
static void set_lobby(int on) {
    g_lobby = on;
    g_to_city = 0;
    g_client = 0;
    g_target = 0;
    api->content_pack(PACK_DIR, on);
    if (on) start_collision();
    api->host_option("adhoc.auto_host", on);
    if (!on) { g_player = 0; g_spawn_due = 0; }
}

#define FN_ADHOC_UPDATE   0x08B2BC88u
#define FN_NETCONF_START  0x08B8A880u
#define ADHOC_CTRL_VT     0x08E44710u

/* Stores the answer to the Multi Mode question. */
static void on_answer(int answer, void *user) {
    (void)user;
    g_answer = answer ? answer : -1;
}

/* Asks Traditional or Revised when the ad hoc menu opens; Revised hosts alone and goes to the online lobby. */
static void hook_adhoc_update(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t c = api->arg(0);
    if (c && api->read32(c) == ADHOC_CTRL_VT) g_adhoc = c;

    if (c && api->read32(c + 32) == 1 && api->read32(c + 36) == 0) g_ctrl = g_menu_skip_ask ? c : 0;
    if (c && g_menu_skip_ask && api->read32(c + 32) == 1 && api->read32(c + 36) >= 1) g_menu_skip_ask = 0;
    if (c && c != g_ctrl && api->read32(c + 32) == 1 && api->read32(c + 36) == 1) {
        if (!g_asking) {
            g_answer = 0;
            if (api->ask("MULTI MODE", "TRADITIONAL", "AD HOC AS IT IS NOW",
                         "REVISED", "STRAIGHT INTO THE ONLINE LOBBY (TEST)", on_answer, NULL) == 0) {
                g_asking = 1;
                api->log("Multi Mode picked: asking Traditional / Revised");
            }
        }
        if (!g_answer) { api->ret(0); return; }
        const int a = g_answer;
        g_answer = 0;
        g_asking = 0;
        g_ctrl = c;
        set_lobby(a == 2);
        if (a == 2) {
            api->write32(c + 84, 0);
            api->write8(c + 52, 1);
            api->call_guest(FN_NETCONF_START, 0, 0, 0);
            api->write32(c + 36, 4);
            api->log("REVISED chosen: hosting alone, straight to the online lobby");
        } else {
            api->log(a == 1 ? "TRADITIONAL chosen (ad hoc as usual)"
                            : "question closed: TRADITIONAL (the game's menu; Cross there goes back)");
        }
    }
    call->original(call);
}

#define CITY_ZONE         2000u
#define CITY_FIELD        2010000u
#define LOBBY_ZONE        2101u
#define FIELD_MGR_VT      0x08E1BC98u
#define FN_AREA_CHANGE    0x0893DEA0u
#define RAM_BASE          0x08000000u

/* Finds the field manager in game memory. */
static uint32_t find_field_mgr(void) {
    const uint32_t vt = FIELD_MGR_VT;
    return api->mem_find(RAM_BASE + 0x00FB0000u, RAM_BASE + 0x02000000u - 7000u, &vt, NULL, 4, 4);
}

/* Logs the field manager's area change values. */
static void log_field_mgr(const char *what, uint32_t f) {
    api->log("%s: field manager 0x%08X: +536 %u +540 %d +544 %d +548 %d; +6300 %d +6312 %u +6316 %d +6318 %d +6320 %d; "
             "+6324 %u +6328 %u +6340 %u +6342 %u +6344 %u; +6794 %u +6852 %u", what,
             f, api->read32(f + 536), (int)api->read32(f + 540), (int)api->read32(f + 544), (int)api->read32(f + 548),
             (int)api->read32(f + 6300), api->read32(f + 6312), (int16_t)api->read16(f + 6316), (int16_t)api->read16(f + 6318),
             (int16_t)api->read16(f + 6320), api->read32(f + 6324), api->read32(f + 6328), api->read16(f + 6340),
             api->read16(f + 6342), api->read16(f + 6344), api->read16(f + 6794), api->read8(f + 6852));
}

/* Sends the player from the lobby to Clad 6. */
static void teleport(void) {
    g_teleport_due = 0;
    const uint32_t f = find_field_mgr();
    if (!f) { api->log("teleport: no field manager found (class table 0x%08X)", FIELD_MGR_VT); return; }
    log_field_mgr("teleport", f);

    if (api->read32(f + 536) != 0xFFFFFFFFu && api->read32(f + 540) != LOBBY_ZONE) {
        api->log("teleport: a move is already pending (+536 %u): not sent", api->read32(f + 536));
        return;
    }
    g_to_city = 1;
    api->write32(f + 536, CITY_FIELD);
    api->write32(f + 540, CITY_ZONE);
    api->log("teleport: +536 %u +540 %u (+544 %d +548 %d), area change asked (0x%08X)",
             CITY_FIELD, CITY_ZONE, (int)api->read32(f + 544), (int)api->read32(f + 548), FN_AREA_CHANGE);
    api->call_guest(FN_AREA_CHANGE, f, 0, 0);
    api->log("teleport: after the call +536 %u +540 %d +6794 %u +6852 %u",
             api->read32(f + 536), (int)api->read32(f + 540), api->read16(f + 6794), api->read8(f + 6852));
}

#define FN_CHANGE_MODE    0x08B29C98u
/* Opens the ad hoc Host / Join menu again. */
static void menu_run(void) {
    g_menu_due = 0;
    const uint32_t c = g_adhoc;
    if (!c || api->read32(c) != ADHOC_CTRL_VT) { api->log("ad hoc menu: no ad hoc controller known (0x%08X)", c); return; }
    api->log("ad hoc menu: controller 0x%08X mode %u sub %u -> mode 1", c, api->read32(c + 32), api->read32(c + 36));
    g_menu_skip_ask = 1;
    api->call_guest(FN_CHANGE_MODE, c, 1, 0);
    api->log("ad hoc menu: now mode %u sub %u", api->read32(c + 32), api->read32(c + 36));
}

#define FN_FRAME          0x08B85AB0u
/* Runs a pending teleport or menu on the game thread. */
static void hook_frame(psp2i_call *call, void *user) {
    (void)user;
    if (g_teleport_due && g_lobby) teleport();
    if (g_menu_due && g_lobby) menu_run();
    call->original(call);
}

#define FN_SEND_ZONE      0x08D0AC30u
/* Sends the player into the online lobby instead of the city. */
static void hook_send_zone(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t c = api->arg(0);
    if (c) {
        const uint32_t field = api->read32(c + 188), zone = api->read32(c + 196);
        if (g_lobby) g_client = c;
        if (g_lobby && api->read32(c + 184)) g_target = api->read32(c + 184);
        api->log("vb %llu session client 0x%08X: +184 %08X +188 %u +192 %08X +196 %u +200 %08X +204 %08X +208 %u +212 %08X +216 %u",
                 vb(), c, api->read32(c + 184), api->read32(c + 188), api->read32(c + 192), api->read32(c + 196),
                 api->read32(c + 200), api->read32(c + 204), api->read32(c + 208), api->read32(c + 212), api->read32(c + 216));
        const int swap = g_lobby && zone == CITY_ZONE && !g_to_city;
        if (swap) {
            g_spawn_due = 1;
            g_player = 0;
            api->write32(c + 196, LOBBY_ZONE);
            api->write32(c + 216, LOBBY_ZONE);
        }
        api->log("vb %llu session sends zone %u field %u%s (now zone %u field %u; state %u key %08X)",
                 vb(), zone, field, swap ? " -> online lobby" : "",
                 api->read32(c + 196), api->read32(c + 188), api->read32(c + 128), api->read32(c + 156));
    }
    call->original(call);
}

#define FN_PLACE_OBJECT   0x08A3E77Cu
/* Moves the first player placement in the lobby and tracks the player object. */
static void hook_place_object(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t o = api->arg(0), pos = api->arg(1);
    if (g_spawn_due && o && pos && (api->read32(o + 28) & 0x400u)) {
        g_spawn_due = 0;
        g_player = o;
        const float x = rf(pos), y = rf(pos + 4), z = rf(pos + 8);
        api->log("player 0x%08X spawns at %.1f %.1f %.1f -> moved by %.1f, %.1f", o, x, y, z, g_spawn_dx, g_spawn_dz);
        wf(pos, x + g_spawn_dx);
        wf(pos + 8, z + g_spawn_dz);
    } else if (g_lobby && g_to_city && o && pos && (api->read32(o + 28) & 0x400u) && o != g_player) {

        api->log("player object now 0x%08X (was 0x%08X), placed at %.1f %.1f %.1f", o, g_player, rf(pos), rf(pos + 4), rf(pos + 8));
        g_player = o;
    }
    call->original(call);
}

#define FN_SERVER_KICK    0x08D0A63Cu
/* Logs the session server kicking a player. */
static void hook_kick(psp2i_call *call, void *user) {
    (void)user;
    api->log("session server KICKS client 0x%08X, reason %u (from 0x%08X)", api->arg(0), api->arg(1), api->reg(31));
    call->original(call);
}

#define FN_MOVE_REQUEST   0x08D0BA3Cu
#define FN_MOVE_DONE_MSG  0x08D0BDB0u
/* Logs a player's area move state. */
static void log_move(const char *what, uint32_t c) {
    api->log("vb %llu %s: client 0x%08X state %u key %08X %08X block %u field %u zone %u", vb(), what, c,
             api->read32(c + 128), api->read32(c + 156), api->read32(c + 160), api->read32(c + 184),
             api->read32(c + 188), api->read32(c + 196));
}
/* Logs a move request from the player. */
static void hook_move_request(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t c = api->arg(0), q = api->arg(1);
    if (c && q) api->log("vb %llu move REQUEST from the player: key %08X %08X", vb(), api->read32(q + 12), api->read32(q + 16));
    call->original(call);
    if (c) log_move("after the request", c);
}
/* Logs the end of a move; with field=N set, skips it so the player is not kicked. */
static void hook_move_done_msg(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t c = api->arg(0);
    if (c) log_move("block side's type-18 message", c);

    if (c && g_lobby && g_field && (api->read32(c + 156) >> 16)) {
        api->log("field=N: type-18 message skipped (no kick)");
        return;
    }
    call->original(call);
}

#define FN_MSG_APPLY      0x08A67960u
#define FN_MSG_SEND       0x08A66D80u
/* Logs the first messages of each kind the game receives. */
static void hook_msg_apply(psp2i_call *call, void *user) {
    (void)user;
    static uint8_t seen[256][256];
    const uint32_t m = api->arg(0);
    if (m) {
        const uint8_t cl = api->read8(m + 4), sub = api->read8(m + 5);
        if (seen[cl][sub] < 20) {
            seen[cl][sub]++;
            api->log("flow: vb %llu message %02X:%02X size %u (%u of 20 shown; from 0x%08X)",
                     vb(), cl, sub, api->read32(m), seen[cl][sub], api->reg(31));
        }
    }
    call->original(call);
}
/* Logs the first messages of each kind the game sends. */
static void hook_msg_send(psp2i_call *call, void *user) {
    (void)user;
    static uint8_t seen[256][256];
    const uint32_t m = api->arg(0), ra = api->reg(31), sp = api->reg(29);
    if (m) {
        const uint8_t cl = api->read8(m + 4), sub = api->read8(m + 5);
        if (seen[cl][sub] < 20) {
            seen[cl][sub]++;
            api->log("flow: vb %llu SENDS %02X:%02X size %u (%u of 20 shown; from 0x%08X, its caller 0x%08X)",
                     vb(), cl, sub, api->read32(m), seen[cl][sub], ra, ra == 0x08A66E8Cu ? api->read32(sp) : 0u);
        }
        if (cl == 0x08 || (cl == 0x0C && sub == 0x0E)) {
            char hex[3 * 48 + 1];
            const uint32_t n = api->read32(m) < 76u ? api->read32(m) : 76u;
            int k = 0;
            for (uint32_t i = 28; i < n && k < (int)sizeof hex - 3; i++) k += snprintf(hex + k, sizeof hex - (size_t)k, "%02X ", api->read8(m + i));
            hex[k] = 0;
            api->log("flow:   %02X:%02X body from +28: %s", cl, sub, hex);
            const uint32_t s1 = api->reg(17);
            if (s1 >= RAM_BASE && s1 < RAM_BASE + 0x02000000u && api->read32(s1) == FIELD_MGR_VT) log_field_mgr("flow", s1);
        }
    }
    call->original(call);
}

#define FN_SET_LOAD       0x08D253FCu
#define FN_FILE_LOAD      0x08D56918u
/* Logs the session server's object set loads. */
static void hook_set_load(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t field = api->arg(1), loader = api->arg(0), from = api->reg(31);
    call->original(call);
    if (g_lobby) api->log("vb %llu object set loaded: loader 0x%08X field %u -> 0x%08X (from 0x%08X)",
                          vb(), loader, field, api->reg(2), from);
}
/* Reads a string from game memory. */
static void read_str(uint32_t a, char *out, size_t cap) {
    size_t n = 0;
    if (a) for (; n < cap - 1; n++) { const char ch = (char)api->read8(a + (uint32_t)n); if (!ch) break; out[n] = ch; }
    out[n] = 0;
}
/* Logs set files loaded in the lobby. */
static void hook_file_load(psp2i_call *call, void *user) {
    (void)user;
    char name[48];
    const uint32_t from = api->reg(31);
    read_str(api->arg(1), name, sizeof name);
    call->original(call);
    if (!g_lobby || strncmp(name, "set", 3) || !strstr(name, ".rel")) return;
    api->log("vb %llu file %s loaded -> 0x%08X (from 0x%08X)", vb(), name, api->reg(2), from);
}

#define FN_PACKAGE_OPEN   0x08D563C8u
/* Loads the online lobby's map package instead of the city's. */
static void hook_package_open(psp2i_call *call, void *user) {
    (void)user;
    static const char CITY[] = "ServerData/Quest/QuestData/city/XB/zone", LOBBY[] = "robbie_on_0_1";
    const uint32_t p = api->arg(1);
    if (g_lobby && !g_to_city && p) {
        char path[128];
        read_str(p, path, sizeof path);
        if (!strncmp(path, CITY, sizeof CITY - 1)) {
            char lobby[160];
            snprintf(lobby, sizeof lobby, "ServerData/Quest/QuestData/%s/XB/zone%s", LOBBY, path + sizeof CITY - 1);
            const size_t m = strlen(lobby);
            if (m < 128) {
                api->write_bytes(p, lobby, (uint32_t)m + 1);
                api->log("the player's map package %s -> %s", path, lobby);
            }
        }
    }
    call->original(call);
}

#define FN_MAP_LOAD       0x08D251D0u
#define FN_FIELD_NAME     0x08D25004u
/* With field=N set, loads that field's map data instead of the city's. */
static void hook_map_load(psp2i_call *call, void *user) {
    (void)user;
    const int swap = g_lobby && g_field && api->arg(1) == CITY_FIELD;
    api->log("session server loads map data for %u%s", api->arg(1), swap ? " -> the online lobby's instead" : "");
    if (swap) api->set_reg(5, g_field);
    call->original(call);
}
/* Gives the online lobby map names missing from the ad hoc map list. */
static void hook_field_name(psp2i_call *call, void *user) {
    (void)user;
    static uint32_t names;
    const uint32_t field = api->arg(1);
    call->original(call);
    if (!g_lobby || api->reg(2) || field < 4050000u || field > 4050009u) return;
    if (!names) {
        names = api->guest_alloc(160);
        if (!names) return;
        for (uint32_t i = 0; i < 10; i++) {
            char s[16] = { 0 };
            snprintf(s, sizeof s, "robbie_on_0_%u", i);
            api->write_bytes(names + i * 16, s, 16);
        }
    }
    api->set_reg(2, names + (field - 4050000u) * 16);
    api->log("map %u is not in the ad hoc map list: answered robbie_on_0_%u", field, field - 4050000u);
}

#define FN_PARTY_MODE     0x08B29C98u
#define FN_MODESEL_STATE  0x08B260F0u
#define FN_SCENE_CHANGE   0x08A886B0u
/* Logs party mode changes and ends the lobby mode when Multi Mode is left. */
static void hook_party_mode(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t c = api->arg(0), mode = api->arg(1);
    api->log("flow: vb %llu party mode %u -> %u (ctrl 0x%08X, from 0x%08X)", vb(), c ? api->read32(c + 32) : 0u, mode, c, api->reg(31));
    if (g_lobby && c && api->read32(c) != ADHOC_CTRL_VT && (mode == 5 || mode == 6)) {
        set_lobby(0);
        api->log("left Multi Mode: Revised off");
    }
    call->original(call);
}
/* Logs Mode Select screen changes. */
static void hook_modesel_state(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t u = api->arg(0);
    const uint32_t old = u ? api->read32(u + 56) : 0u;
    if (u && old != api->arg(1)) api->log("flow: vb %llu mode select screen %u -> %u (from 0x%08X)", vb(), old, api->arg(1), api->reg(31));
    call->original(call);
}
/* Logs scene changes. */
static void hook_scene_change(psp2i_call *call, void *user) {
    (void)user;
    api->log("flow: vb %llu scene change -> %u arg %u (from 0x%08X)", vb(), api->arg(0), api->arg(1), api->reg(31));
    call->original(call);
}

#define FN_MAP_BUILDER    0x08A83060u
#define FN_HEAP_ALLOC     0x08D5D46Cu
static int g_bld_on;
static struct { uint32_t at, size; int hits; } g_bld_buf[16];
static int g_bld_nbuf, g_bld_over;

/* Logs map builder writes past the end of its buffers (trace=1). */
static void bld_write(uint32_t addr, uint32_t width, uint32_t value, void *user) {
    (void)user;
    for (int i = 0; i < g_bld_nbuf; i++) {
        const uint32_t end = g_bld_buf[i].at + g_bld_buf[i].size;
        if (addr < end || addr >= end + 0x10000u || g_bld_buf[i].hits >= 3) continue;
        g_bld_buf[i].hits++;
        g_bld_over++;
        api->log("flow: map builder writes %u bytes 0x%08X at 0x%08X, %u bytes past buffer %d (0x%08X, %u bytes)",
                 width, value, addr, addr - end, i, g_bld_buf[i].at, g_bld_buf[i].size);
    }
}
/* Records the map builder's buffers (trace=1). */
static void hook_heap_alloc(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t size = api->arg(0), ra = api->reg(31);
    call->original(call);
    if (g_bld_on && g_bld_nbuf < 16) {
        g_bld_buf[g_bld_nbuf].at = api->reg(2);
        g_bld_buf[g_bld_nbuf].size = size;
        g_bld_buf[g_bld_nbuf].hits = 0;
        api->log("flow: map builder buffer %d: %u bytes at 0x%08X (from 0x%08X)", g_bld_nbuf, size, api->reg(2), ra);
        g_bld_nbuf++;
    }
}
static int g_big;
static uint32_t g_col_obj;
static int g_col_due;
static int g_col_holding;
static unsigned long long g_col_hold_vb;

#define FN_MODEL_SETUP    0x08D59624u
#define FN_FIELD_READY    0x08A027E0u
#define FN_COLLISION_NEW  0x08ACE4FCu
#define FN_PIECES         0x08A827A0u

/* Marks the pack map's collision for the next collision build. */
static void hook_model_setup(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t res = api->arg(0);
    call->original(call);
    if (!g_lobby || !res) return;
    const uint32_t obj = api->read32(res + 0x10);
    if (obj && api->content_owns(obj)) {
        g_col_due = 1;
        api->log("vb %llu pack map model 0x%08X set up: its collision goes in at the next collision build", vb(), obj);
    }
}

/* Answers "not ready" for the field setup while the lobby map's collision is still building, so the loading screen keeps running. */
static void hook_field_ready(psp2i_call *call, void *user) {
    (void)user;
    if (g_col_due) {
        start_collision();
        const uint32_t f = api->arg(0);
        if (mapcol_started() && mapcol_state() == 0 && f && (api->read32(f + 112) & 6u) == 2u) {
            if (!g_col_holding) {
                g_col_holding = 1;
                g_col_hold_vb = vb();
                api->log("vb %llu collision for %s still building: the loading screen stays until it is ready", vb(), MAP_NAME);
            }
            api->ret(0);
            return;
        }
        if (g_col_holding) {
            g_col_holding = 0;
            api->log("vb %llu collision ready after %llu vblanks of loading screen", vb(), vb() - g_col_hold_vb);
        }
    }
    call->original(call);
}

/* Puts the lobby map's own collision in place of the package's. */
static void hook_collision_new(psp2i_call *call, void *user) {
    (void)user;
    if (g_col_due) {
        g_col_due = 0;
        start_collision();
        int st = mapcol_state();
        if (st == 0) {
            api->log("vb %llu collision for %s still building: the loading thread waits, the game runs on", vb(), MAP_NAME);
            const unsigned long long w0 = vb();
            while (mapcol_started() && (st = mapcol_state()) == 0 && api->wait_us(16000) == 0) {}
            if (st == 0) {
                api->log("collision: this thread cannot wait; the game is held until the build is done");
                st = mapcol_wait();
            }
            api->log("vb %llu collision ready after %llu vblanks", vb(), vb() - w0);
        }
        st = mapcol_wait();
        col_logs(api);
        if (st == 1) {
            g_col_obj = col_place(api);
            if (g_col_obj) {
                api->log("vb %llu collision: %s's own (object 0x%08X, %u bytes) instead of the package's (0x%08X)",
                         vb(), MAP_NAME, g_col_obj, col_size(), api->arg(1));
                api->set_reg(5, g_col_obj);
            } else api->log("collision: no room for %s's (%u bytes)", MAP_NAME, col_size());
        } else api->log("collision for %s failed: the package's stays", MAP_NAME);
    }
    call->original(call);
}

/* Splits the pack map into larger strip pieces. */
static void hook_pieces(psp2i_call *call, void *user) {
    (void)user;
    if (!g_big) { call->original(call); return; }
    api->ret(pieces_count(api, BIG_PIECES));
}

/* Runs the map builder for the pack map, or skips it (skip_builder=1) or traces it (trace=1). */
static void hook_map_builder(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t model = api->arg(0), out = api->arg(1);
    g_big = g_lobby && api->content_owns(model);
    if (g_big) api->log("vb %llu map builder: pack map 0x%08X, strip pieces up to %d vertices", vb(), model, BIG_PIECES);
    if (g_lobby && g_skip_builder && api->content_owns(model)) {
        api->log("flow: vb %llu map builder SKIPPED for the pack map 0x%08X (%u lists); out 0x%08X cleared",
                 vb(), model, api->read32(model + 0x18), out);
        for (uint32_t k = 0; out && k < 80; k += 4) api->write32(out + k, 0);
        api->ret(0);
        g_big = 0;
        return;
    }
    if (!g_trace) {
        call->original(call);
        const uint32_t r0 = api->read32(out + 28), r1 = api->read32(out + 32);
        if (r0 && r1 > r0)
            api->log("flow: vb %llu map builder: model 0x%08X (%u lists): %u records reserved",
                     vb(), model, api->read32(model + 0x18), (r1 - r0 - 1000u) / 20u);
        g_big = 0;
        return;
    }
    api->log("flow: vb %llu map builder: model 0x%08X (%u lists, %u subs), out 0x%08X",
             vb(), model, api->read32(model + 0x18), api->read32(model + 0x38), out);
    g_bld_nbuf = 0; g_bld_over = 0; g_bld_on = 1;
    const int traced = api->trace_writes(bld_write, NULL) == 0;
    call->original(call);
    if (traced) api->trace_writes(NULL, NULL);
    g_bld_on = 0;
    g_big = 0;
    api->log("flow: map builder done: %d buffers, %d writes past their ends; out +28 0x%08X +32 0x%08X +36 0x%08X",
             g_bld_nbuf, g_bld_over, api->read32(out + 28), api->read32(out + 32), api->read32(out + 36));
}

#define FN_OPEN_COUNTER   0x089576BCu
/* The lobby terminal sends the player to Clad 6. */
static void hook_open_counter(psp2i_call *call, void *user) {
    (void)user;
    if (g_lobby && !g_to_city) {
        api->log("vb %llu lobby terminal used: going to Clad 6 (Feldspar)", vb());
        g_teleport_due = 1;
        return;
    }
    call->original(call);
}

/* Writes collision logs and the player position. */
static void on_frame(void *user) {
    (void)user;
    col_logs(api);
    const unsigned long long v = vb();
    if (g_lobby && g_player && v % 120 == 0)
        api->log("vb %llu player at %.1f %.1f %.1f", v, rf(g_player + 304), rf(g_player + 308), rf(g_player + 312));
}

/* Resets the plugin when it is switched off. */
static void on_enable(int on, void *user) {
    (void)user;
    if (on) { api->log("on: Multi Mode asks Traditional / Revised"); start_collision(); return; }

    g_lobby = 0; g_to_city = 0; g_client = 0; g_target = 0;
    g_spawn_due = 0; g_player = 0; g_teleport_due = 0;
    g_ctrl = 0; g_asking = 0; g_answer = 0; g_menu_due = 0; g_menu_skip_ask = 0;
    g_col_holding = 0;
    api->log("off: Revised ended, Multi Mode is ad hoc as usual");
}

/* Reads the settings and hooks the game functions. */
PSP2I_PLUGIN_EXPORT int psp2i_plugin_init(const psp2i_api *a, psp2i_plugin_info *info) {
    info->name = "dev playground";
    info->version = "1.5";
    if (a->version < 1 || !PSP2I_API_HAS(a, wait_us)) return 1;
    api = a;
    read_settings();
    static const struct { uint32_t addr; psp2i_hook_fn fn; } HOOKS[] = {
        { FN_ADHOC_UPDATE, hook_adhoc_update }, { FN_SEND_ZONE, hook_send_zone }, { FN_SERVER_KICK, hook_kick },
        { FN_MOVE_REQUEST, hook_move_request }, { FN_MOVE_DONE_MSG, hook_move_done_msg },
        { FN_FIELD_NAME, hook_field_name }, { FN_MAP_LOAD, hook_map_load }, { FN_SET_LOAD, hook_set_load },
        { FN_MSG_APPLY, hook_msg_apply }, { FN_MSG_SEND, hook_msg_send }, { FN_MAP_BUILDER, hook_map_builder },
        { FN_FILE_LOAD, hook_file_load }, { FN_PACKAGE_OPEN, hook_package_open }, { FN_PLACE_OBJECT, hook_place_object },
        { FN_PARTY_MODE, hook_party_mode }, { FN_MODESEL_STATE, hook_modesel_state },
        { FN_SCENE_CHANGE, hook_scene_change }, { FN_FRAME, hook_frame },
        { FN_MODEL_SETUP, hook_model_setup }, { FN_COLLISION_NEW, hook_collision_new }, { FN_PIECES, hook_pieces },
        { FN_OPEN_COUNTER, hook_open_counter }, { FN_FIELD_READY, hook_field_ready },
    };
    for (size_t i = 0; i < sizeof HOOKS / sizeof HOOKS[0]; i++)
        if (a->hook_function(HOOKS[i].addr, HOOKS[i].fn, NULL) != 0) {
            a->log("0x%08X could not be hooked: not loaded", HOOKS[i].addr);
            return 1;
        }
    if (g_trace && a->hook_function(FN_HEAP_ALLOC, hook_heap_alloc, NULL) != 0) a->log("heap allocator not hooked: trace=1 has no buffers");
    a->on_frame(on_frame, NULL);
    a->on_enable(on_enable, NULL);
    a->log("Multi Mode asks Traditional / Revised (spawn %.0f,%.0f; lobby terminals go to Clad 6%s%s%s)",
           g_spawn_dx, g_spawn_dz, g_field ? "; field swap" : "",
           g_trace ? "; builder trace" : "", g_skip_builder ? "; builder skipped for pack maps" : "");
    start_collision();
    return 0;
}

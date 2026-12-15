/* Example plugin: changes nothing; shows each part of the plugin interface and logs what it sees.
 * MIT License, Copyright (c) 2026 zmbkilla. */
#include "psp2i_plugin.h"

static const psp2i_api *api;
static unsigned frames;

/* Logs sceNetInetInit and runs it unchanged. */
static void on_inet_init(psp2i_call *call, void *user) {
    (void)user;
    api->log("sceNetInetInit called (from 0x%08X)", api->reg(31));
    call->original(call);
    api->log("sceNetInetInit answered 0x%08X", api->reg(2));
}

/* Logs the frame rate the game sets and runs it unchanged. */
static void on_set_frame_rate(psp2i_call *call, void *user) {
    (void)user;
    api->log("the game sets its frame rate to %u", api->arg(0));
    call->original(call);
}

/* Logs once after 600 frames. */
static void on_frame(void *user) {
    (void)user;
    if (++frames == 600) api->log("10 s of frames");
}

/* Logs the frame count on exit. */
static void on_exit(void *user) {
    (void)user;
    api->log("closing after %u frames", frames);
}

/* Registers the override, the hook and the callbacks. */
PSP2I_PLUGIN_EXPORT int psp2i_plugin_init(const psp2i_api *a, psp2i_plugin_info *info) {
    if (a->version < 1) return 1;
    api = a;
    info->name = "example";
    info->version = "1.0";
    api->log("loaded into build %s (plugins folder %s)", api->build_name, api->plugin_dir);
    api->override_firmware(0x17943399u, on_inet_init, 0);
    api->hook_function(0x08B81890u, on_set_frame_rate, 0);
    api->on_frame(on_frame, 0);
    api->on_exit(on_exit, 0);
    return 0;
}

/* example_plugin.c -- a plugin that changes nothing: it shows each part of
 * psp2i_plugin.h and passes every call on unchanged. Copy example_plugin.dll
 * into the game's "plugins" folder to try it; its lines in the console log
 * start with "plugin example:".
 *
 * MIT License, Copyright (c) 2026 zmbkilla. */
#include "psp2i_plugin.h"

static const psp2i_api *api;
static unsigned frames;

/* Firmware override: sceNetInetInit (NID 0x17943399). Logs the call, then
 * runs what was there before (the port's answer). */
static void on_inet_init(psp2i_call *call, void *user) {
    (void)user;
    api->log("sceNetInetInit called (from 0x%08X)", api->reg(31));
    call->original(call);
    api->log("sceNetInetInit answered 0x%08X", api->reg(2));
}

/* Function hook: setFrameRate (0x08B81890, one of the hook points in the
 * port's hooks.txt). Logs the frame rate the game asks for, then runs it. */
static void on_set_frame_rate(psp2i_call *call, void *user) {
    (void)user;
    api->log("the game sets its frame rate to %u", api->arg(0));
    call->original(call);
}

static void on_frame(void *user) {
    (void)user;
    if (++frames == 600) api->log("10 s of frames");
}

static void on_exit(void *user) {
    (void)user;
    api->log("closing after %u frames", frames);
}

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

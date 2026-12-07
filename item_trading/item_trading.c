/* item_trading.c -- trade any item but an equipped one at the trade counter.
 *
 * The trade counter asks 0x088759D4 (entry a0) whether an item may be
 * traded: 1 yes, 0 no. The game refuses items with the no-trade flag, some
 * category-1 items and the entry +35 rule. While this plugin is on, the
 * answer is yes for every item except an equipped one (0x08ACE034(entry)
 * == 2); switched off (menu PLUGINS), the game's own rules apply.
 *
 * MIT License, Copyright (c) 2026 zmbkilla. */
#include "psp2i_plugin.h"

#define TRADE_CHECK   0x088759D4u   /* may this item be traded (entry a0) */
#define ENTRY_STATE   0x08ACE034u   /* the entry's state: 2 = equipped */

static const psp2i_api *api;
static unsigned allowed, equipped;

static void on_trade_check(psp2i_call *call, void *user) {
    (void)user;
    (void)call;                             /* the game's check is not run */
    const uint32_t entry = api->arg(0);
    if (api->call_guest(ENTRY_STATE, entry, 0, 0) == 2) {
        equipped++;
        api->ret(0);
    } else {
        allowed++;
        api->ret(1);
    }
}

static void on_exit(void *user) {
    (void)user;
    if (allowed || equipped) api->log("items offered: %u tradeable, %u equipped (refused)", allowed, equipped);
}

PSP2I_PLUGIN_EXPORT int psp2i_plugin_init(const psp2i_api *a, psp2i_plugin_info *info) {
    if (a->version < 1) return 1;
    api = a;
    info->name = "item trading";
    info->version = "1.0";
    if (api->hook_function(TRADE_CHECK, on_trade_check, 0) != 0) {
        api->log("the trade counter's item check has no hook point in this build; not loaded");
        return 1;
    }
    api->on_exit(on_exit, 0);
    api->log("any item but an equipped one may be traded");
    return 0;
}

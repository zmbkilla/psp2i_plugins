/* save_encryption -- a PSP2i plugin: saves written and read in the PSP's
 * encrypted format, so they load on a real PSP / PS Vita and in PPSSPP, and
 * their saves load here.
 *
 * Copyright (C) 2026 zmbkilla
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the Free
 * Software Foundation, either version 3 of the License, or (at your option)
 * any later version. It is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
 * Public License for more details (LICENSE.txt next to this plugin).
 *
 * Where the parts come from (see README.txt, "Sources"):
 *   - savecrypt.c / savecrypt.h: the save cipher and hashes, ported from
 *     PPSSPP (GPL-2.0-or-later) with libkirk's key constants
 *     (GPL-3.0-or-later) -- the reason this plugin is GPL-3.0-or-later.
 *   - aes128.c / aes128.h: AES-128 written from FIPS-197 (MIT, zmbkilla).
 *   - psp2i_plugin.h: the PSP2i plugin interface (MIT, zmbkilla).
 *   - The SceUtilitySavedataParam field offsets used below follow pspsdk's
 *     psputility_savedata.h (BSD; layout only, no code taken).
 *   - The PARAM.SFO layout the game writes (SAVEDATA_FILE_LIST entries,
 *     SAVEDATA_PARAMS, its first byte naming the mode) follows psprecomp's
 *     src/hle/utility.c (MIT, zmbkilla).
 *
 * How it works, with nothing but the plugin interface: it overrides the
 * savedata utility's InitStart and ShutdownStart. The game's own savedata
 * code still does the saving and loading, with files stored plain:
 *   - a save (modes 1, 3): once the utility is shut down, the plain data file
 *     is encrypted in place with the game's key and PARAM.SFO gets its hashes;
 *   - a load (modes 0, 2) and the size query before it (GETSIZE, 22): an
 *     encrypted save is decrypted in place before the
 *     load (PARAM.SFO marked plain), and the encrypted files are put back
 *     once the utility is shut down.
 * The memory stick is the game's (api->save_dir). With a game too old to say,
 * as a native Windows plugin: <game folder>/GameData/ms, or what --root /
 * --ms on the game's command line name, as that game decides.
 */
#include "psp2i_plugin.h"
#include "savecrypt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <shellapi.h>                               /* CommandLineToArgvW */
#else
#  include <sys/stat.h>
#endif
#include <stdarg.h>
#if !defined(_WIN32) && !defined(__wasm__)
#  include <pthread.h>
#endif

#define NID_SAVEDATA_INIT_START     0x50C4CD57u   /* sceUtilitySavedataInitStart(param) */
#define NID_SAVEDATA_GET_STATUS     0x8874DBE0u
#define NID_SAVEDATA_SHUTDOWN_START 0x9790B33Cu   /* sceUtilitySavedataShutdownStart() */

/* SceUtilitySavedataParam (pspsdk psputility_savedata.h layout) */
#define P_MODE     0x030
#define P_GAMENAME 0x03C   /* char[13] */
#define P_SAVENAME 0x04C   /* char[20]; "<>" = no particular save */
#define P_FILENAME 0x064   /* char[13] */
#define P_KEY      0x5DC   /* char[16] (firmware 2.00 and later) */

static const psp2i_api *api;
static char g_ms[1024];            /* the memory stick's folder */

/* What ShutdownStart finishes: 1 encrypt the save just written, 2 put the
 * encrypted files of the save just loaded back. */
static struct {
    int kind;
    char dir[1200], data[1300], sfo[1300];
    uint8_t key[16];
    int has_key;
    uint8_t *enc_data, *enc_sfo;
    uint32_t enc_data_len, enc_sfo_len;
} g_p;

static char g_msg[8][1600];
static int g_nmsg;

static void say(const char *fmt, ...) {
    if (g_nmsg >= 8) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_msg[g_nmsg++], sizeof g_msg[0], fmt, ap);
    va_end(ap);
}

#if defined(_WIN32)
static volatile LONG g_busy;
static HANDLE g_thread;
static int busy(void) { return InterlockedCompareExchange(&g_busy, 0, 0) != 0; }
static DWORD WINAPI job_main(LPVOID fn) {
    ((void (*)(void))fn)();
    InterlockedExchange(&g_busy, 0);
    return 0;
}
static void start(void (*fn)(void)) {
    if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
    InterlockedExchange(&g_busy, 1);
    g_thread = CreateThread(NULL, 0, job_main, (LPVOID)fn, 0, NULL);
    if (!g_thread) { fn(); InterlockedExchange(&g_busy, 0); }
}
static void wait_idle(void) {
    if (g_thread) { WaitForSingleObject(g_thread, INFINITE); CloseHandle(g_thread); g_thread = NULL; }
}
#elif !defined(__wasm__)
static int g_busy;
static pthread_t g_thread;
static int g_have_thread;
static int busy(void) { return __atomic_load_n(&g_busy, __ATOMIC_ACQUIRE) != 0; }
static void *job_main(void *fn) {
    ((void (*)(void))fn)();
    __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE);
    return NULL;
}
static void wait_idle(void) {
    if (g_have_thread) { pthread_join(g_thread, NULL); g_have_thread = 0; }
}
static void start(void (*fn)(void)) {
    wait_idle();
    __atomic_store_n(&g_busy, 1, __ATOMIC_RELEASE);
    if (pthread_create(&g_thread, NULL, job_main, (void *)fn) == 0) g_have_thread = 1;
    else { fn(); __atomic_store_n(&g_busy, 0, __ATOMIC_RELEASE); }
}
#else
static int busy(void) { return 0; }
static void start(void (*fn)(void)) { fn(); }
static void wait_idle(void) {}
#endif

static void flush(void) {
    if (busy()) return;
    for (int i = 0; i < g_nmsg; i++) api->log("%s", g_msg[i]);
    g_nmsg = 0;
}

/* ---- files ---------------------------------------------------------------------- */

static uint8_t *read_file(const char *path, uint32_t *len, uint32_t pad) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0) { fclose(f); return NULL; }
    uint8_t *b = (uint8_t *)calloc(1, (size_t)n + pad + 16);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) *len = (uint32_t)n;
    return b;
}

static int write_file(const char *path, const uint8_t *b, uint32_t len) {
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    const int ok = fwrite(b, 1, len, f) == len;
    return fclose(f) == 0 && ok ? 0 : -1;
}

static int dir_exists(const char *path) {
#ifdef _WIN32
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

/* ---- PARAM.SFO ---------------------------------------------------------------- */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }

/* The offset in the file of key's value and its size; 0 if absent. */
static uint32_t sfo_find(const uint8_t *sfo, uint32_t n, const char *key, uint32_t *size) {
    if (n < 20 || memcmp(sfo, "\0PSF", 4)) return 0;
    const uint32_t keys = rd32(sfo + 8), data = rd32(sfo + 12), count = rd32(sfo + 16);
    for (uint32_t i = 0; i < count && 20 + 16 * (i + 1) <= n; i++) {
        const uint8_t *e = sfo + 20 + 16 * i;
        const uint32_t ko = keys + rd16(e), vo = data + rd32(e + 12);
        if (ko >= n || vo >= n) continue;
        if (strncmp((const char *)sfo + ko, key, n - ko)) continue;
        *size = rd32(e + 8);                      /* the value's room (max length) */
        if (vo + *size > n) return 0;
        return vo;
    }
    return 0;
}

/* SAVEDATA_PARAMS' first byte -> the save's mode (0 = stored plain). */
static int mode_of(uint8_t flags) { return flags == 0 ? 0 : flags == 0x21 ? 3 : flags == 0x41 ? 5 : 1; }

/* The SAVEDATA_FILE_LIST entry of `file` (name[13], hash[16], pad[3]). */
static uint8_t *file_entry(uint8_t *sfo, uint32_t n, const char *file) {
    uint32_t sz = 0;
    const uint32_t o = sfo_find(sfo, n, "SAVEDATA_FILE_LIST", &sz);
    if (!o) return NULL;
    for (uint32_t e = 0; e + 32 <= sz; e += 32)
        if (!strncmp((const char *)sfo + o + e, file, 13)) return sfo + o + e;
    return NULL;
}

/* ---- where the save is ------------------------------------------------------- */

static void guest_str(uint32_t addr, char *out, size_t cap) {
    size_t i = 0;
    for (; i + 1 < cap; i++) { out[i] = (char)api->read8(addr + (uint32_t)i); if (!out[i]) break; }
    out[i] = 0;
}

/* The game's memory stick folder: --ms DIR, else <root>/ms with --root DIR or
 * <game folder>/GameData (as the game decides). */
static void find_ms(void) {
    if (PSP2I_API_HAS(api, save_dir) && api->save_dir && api->save_dir[0]) {
        snprintf(g_ms, sizeof g_ms, "%s", api->save_dir);
        return;
    }
    char root[1024];
    snprintf(root, sizeof root, "%s/GameData", api->game_dir);
    g_ms[0] = 0;
#ifdef _WIN32
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i + 1 < argc; i++) {
        char v[1024];
        if (!WideCharToMultiByte(CP_ACP, 0, argv[i + 1], -1, v, sizeof v, NULL, NULL)) continue;
        if (!lstrcmpW(argv[i], L"--ms")) snprintf(g_ms, sizeof g_ms, "%s", v);
        else if (!lstrcmpW(argv[i], L"--root")) snprintf(root, sizeof root, "%s", v);
    }
    if (argv) LocalFree(argv);
#endif
    if (!g_ms[0]) snprintf(g_ms, sizeof g_ms, "%s/ms", root);
    if (!dir_exists(g_ms)) api->log("memory stick folder %s not found (yet); saves there are handled once it exists", g_ms);
}

/* The save's folder, data file and PARAM.SFO paths, and its key, from the
 * game's SceUtilitySavedataParam. */
static void save_paths(uint32_t p) {
    char game[16], save[24], file[16];
    guest_str(p + P_GAMENAME, game, sizeof game);
    guest_str(p + P_SAVENAME, save, sizeof save);
    guest_str(p + P_FILENAME, file, sizeof file);
    if (!strcmp(save, "<>")) save[0] = 0;
    snprintf(g_p.dir, sizeof g_p.dir, "%s/PSP/SAVEDATA/%s%s", g_ms, game, save);
    snprintf(g_p.data, sizeof g_p.data, "%s/%s", g_p.dir, file);
    snprintf(g_p.sfo, sizeof g_p.sfo, "%s/PARAM.SFO", g_p.dir);
    g_p.has_key = 0;
    for (int i = 0; i < 16; i++) { g_p.key[i] = api->read8(p + P_KEY + (uint32_t)i); g_p.has_key |= g_p.key[i]; }
    g_p.has_key = g_p.has_key != 0;
}

static void drop_backup(void) {
    free(g_p.enc_data); free(g_p.enc_sfo);
    g_p.enc_data = g_p.enc_sfo = NULL;
}

/* ---- loading: an encrypted save, plain for the game's load ------------------ */

static void decrypt_for_load(void) {
    uint32_t slen = 0, dlen = 0, psz = 0;
    uint8_t *sfo = read_file(g_p.sfo, &slen, 0);
    if (!sfo) return;                                         /* no save there */
    const uint32_t po = sfo_find(sfo, slen, "SAVEDATA_PARAMS", &psz);
    const int mode = po && psz >= 128 ? mode_of(sfo[po]) : 0;
    const char *file = strrchr(g_p.data, '/') + 1;
    uint8_t *ent = file_entry(sfo, slen, file);
    uint8_t *data = mode ? read_file(g_p.data, &dlen, 0) : NULL;
    if (!mode || !data || !ent) { free(sfo); free(data); return; }   /* plain: the game reads it as it is */
    uint8_t *plain = NULL;
    uint32_t plen = 0;
    if (savecrypt_decrypt(mode, data, dlen, g_p.key, ent + 13, &plain, &plen) != 0) {
        say("%s: encrypted (mode %d) but it does not decrypt with this game's key; left as it is", g_p.data, mode);
        free(sfo); free(data);
        return;
    }
    /* the encrypted files kept, the plain ones in their place for the load */
    g_p.enc_data = data; g_p.enc_data_len = dlen;
    g_p.enc_sfo = (uint8_t *)malloc(slen);
    if (!g_p.enc_sfo) { free(plain); free(sfo); drop_backup(); return; }
    memcpy(g_p.enc_sfo, sfo, slen); g_p.enc_sfo_len = slen;
    memset(sfo + po, 0, 128);                                 /* SAVEDATA_PARAMS zero: stored plain */
    memset(ent + 13, 0, 16);
    if (write_file(g_p.data, plain, plen) != 0 || write_file(g_p.sfo, sfo, slen) != 0) {
        say("%s: could not write the plain copy for the load", g_p.dir);
        write_file(g_p.data, g_p.enc_data, g_p.enc_data_len);
        write_file(g_p.sfo, g_p.enc_sfo, g_p.enc_sfo_len);
        drop_backup();
    } else {
        g_p.kind = 2;
        say("load: %s decrypted (mode %d) for the game; put back encrypted after the load", g_p.dir, mode);
    }
    free(plain); free(sfo);
}

static void restore_after_load(void) {
    if (g_p.enc_data && g_p.enc_sfo &&
        write_file(g_p.data, g_p.enc_data, g_p.enc_data_len) == 0 && write_file(g_p.sfo, g_p.enc_sfo, g_p.enc_sfo_len) == 0)
        say("load: %s encrypted again", g_p.dir);
    else
        say("load: %s could not be put back encrypted; it stays plain (the game reads it as it is)", g_p.dir);
    drop_backup();
}

/* ---- saving: the plain save just written, encrypted -------------------------- */

static void encrypt_after_save(void) {
    uint32_t slen = 0, dlen = 0, psz = 0;
    uint8_t *sfo = read_file(g_p.sfo, &slen, 16);            /* room to pad it to 16 bytes for the hash */
    uint8_t *data = sfo ? read_file(g_p.data, &dlen, 0) : NULL;
    const uint32_t po = sfo ? sfo_find(sfo, slen, "SAVEDATA_PARAMS", &psz) : 0;
    const char *file = strrchr(g_p.data, '/') + 1;
    uint8_t *ent = sfo ? file_entry(sfo, slen, file) : NULL;
    if (!sfo || !data || !po || psz < 128 || !ent) {
        say("save: %s has no data file or PARAM.SFO entries to encrypt; left plain", g_p.dir);
        free(sfo); free(data);
        return;
    }
    if (sfo[po]) { free(sfo); free(data); return; }          /* already encrypted (not written plain by the game) */
    const int mode = g_p.has_key ? 5 : 1;                     /* PSP2i's own saves: mode 5 with the game's key */
    uint8_t *enc = NULL, hash[16];
    uint32_t elen = 0;
    if (savecrypt_encrypt(mode, data, dlen, g_p.key, &enc, &elen, hash) != 0) {
        say("save: %s could not be encrypted (mode %d); left plain", g_p.dir, mode);
        free(sfo); free(data);
        return;
    }
    memcpy(ent + 13, hash, 16);
    /* (read_file left the buffer zero-padded past the file, as the hash needs) */
    if (savecrypt_sfo_hash(sfo, slen, po, mode) != 0 ||
        write_file(g_p.data, enc, elen) != 0 || write_file(g_p.sfo, sfo, slen) != 0)
        say("save: %s could not be written encrypted; it may be plain", g_p.dir);
    else
        say("save: %s encrypted (mode %d)", g_p.dir, mode);
    free(enc); free(sfo); free(data);
}

/* ---- the savedata utility --------------------------------------------------- */

static struct {
    int on, stage, mode;
    uint32_t p;
    psp2i_call call;
} g_wait;

static int is_load(int mode) { return mode == 0 || mode == 2 || mode == 22; }
static int is_save(int mode) { return mode == 1 || mode == 3; }

static int advance(void) {
    while (!busy()) {
        flush();
        if (g_wait.stage == 0) {
            g_wait.stage = 1;
            if (g_p.kind == 2) { g_p.kind = 0; start(restore_after_load); }
        } else if (g_wait.stage == 1) {
            g_wait.stage = 2;
            g_p.kind = 0;
            save_paths(g_wait.p);
            if (is_load(g_wait.mode)) start(decrypt_for_load);
        } else {
            g_wait.on = 0;
            api->set_reg(4, g_wait.p);
            g_wait.call.original(&g_wait.call);
            if (is_save(g_wait.mode)) g_p.kind = 1;
            flush();
            return 1;
        }
    }
    return 0;
}

static void on_init_start(psp2i_call *call, void *user) {
    (void)user;
    const uint32_t p = api->arg(0);
    const int mode = p ? (int)api->read32(p + P_MODE) : -1;
    if (g_wait.on) { api->ret(0x80110002u); return; }
    if (!is_load(mode) && !is_save(mode)) { call->original(call); return; }
    g_wait.on = 1;
    g_wait.stage = 0;
    g_wait.mode = mode;
    g_wait.p = p;
    g_wait.call = *call;
    if (!advance()) api->ret(0);
}

static void on_get_status(psp2i_call *call, void *user) {
    (void)user;
    if (g_wait.on && !advance()) { api->ret(1); return; }
    flush();
    call->original(call);
}

static void on_shutdown_start(psp2i_call *call, void *user) {
    (void)user;
    call->original(call);
    const int kind = g_p.kind;
    g_p.kind = 0;
    if (kind == 1) start(encrypt_after_save);
    else if (kind == 2) start(restore_after_load);
    flush();
}

static void on_frame(void *user) {
    (void)user;
    flush();
}

static void on_exit(void *user) {
    (void)user;
    wait_idle();
    if (g_p.kind == 2) { g_p.kind = 0; restore_after_load(); }
    flush();
}

PSP2I_PLUGIN_EXPORT int psp2i_plugin_init(const psp2i_api *a, psp2i_plugin_info *info) {
    if (a->version < 1) return 1;
    api = a;
    info->name = "save encryption";
    info->version = "1.1";
    find_ms();
    if (api->override_firmware(NID_SAVEDATA_INIT_START, on_init_start, NULL) != 0 ||
        api->override_firmware(NID_SAVEDATA_GET_STATUS, on_get_status, NULL) != 0 ||
        api->override_firmware(NID_SAVEDATA_SHUTDOWN_START, on_shutdown_start, NULL) != 0) {
        api->log("could not take over the savedata utility; not loaded");
        return 1;
    }
    api->on_frame(on_frame, NULL);
    api->on_exit(on_exit, NULL);
    api->log("saves are encrypted as on a PSP (memory stick %s); the work runs beside the game", g_ms);
    return 0;
}

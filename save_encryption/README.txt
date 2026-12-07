save_encryption -- PSP2i plugin: saves in the PSP's encrypted format
=====================================================================

The recompiled game stores its saves plain. With this plugin in the game's
"plugins" folder they are written encrypted as on a real PSP / PS Vita, so
they load there, and encrypted saves from there load here.

  - Saving: the game writes its save as usual; when the save is done the
    plugin encrypts the data file in place (mode 5 with the game's own key,
    as PSP2i's saves are on hardware) and writes the hashes into PARAM.SFO.
  - Loading: an encrypted save is decrypted in place for the game's load
    and put back encrypted right after it.

Install: copy save_encryption.wasm (one file for every platform: Windows,
macOS, Android) into the "plugins" folder next to the game. It is picked up
while the game runs; menu PLUGINS switches it on or off. Lines in the console log start with
"plugin save encryption:". Keep a copy of your saves before trying it.

Limits: the hashes that need a console's own key (KIRK commands 5 / 8) are
written with a fixed 0x01 fill.

Licence
-------
GNU General Public License, version 3 or later (LICENSE.txt). Every copy of
save_encryption.wasm must come with LICENSE.txt, licenses\ and its complete source (the
source\ folder of this output, or this project's folder). The game itself
(psp2i.exe, MIT) does not contain this code: the plugin is a separate file,
loaded only when it is in the plugins folder. Offer it as a separate download.

Sources
-------
  - src/savecrypt.c, src/savecrypt.h -- the save cipher (sceChnnlsv) and the
    PARAM.SFO hashes: ported from PPSSPP (https://github.com/hrydgard/ppsspp,
    Core/HLE/sceChnnlsv.cpp and the save routines of
    Core/Dialog/SavedataParam.cpp), GPL-2.0-or-later; the KIRK key constants
    from libkirk (ext/libkirk/kirk_engine.c in PPSSPP; Draan et al.),
    GPL-3.0-or-later. Combined: GPL-3.0-or-later.
  - src/plugin.c -- this plugin (GPL-3.0-or-later, zmbkilla). The
    SceUtilitySavedataParam field offsets follow pspsdk's
    psputility_savedata.h (https://github.com/pspdev/pspsdk, BSD; layout only,
    no code taken). The PARAM.SFO entries the game writes follow psprecomp's
    src/hle/utility.c (MIT, zmbkilla).
  - src/aes128.c, src/aes128.h -- AES-128 written from the standard (FIPS-197),
    MIT, zmbkilla; checked against FIPS-197's example and Windows' AES.
  - src/psp2i_plugin.h -- the PSP2i plugin interface (MIT, zmbkilla; its
    licence is in the file).
  - LICENSE.txt -- the GNU GPL version 3 text (Free Software Foundation),
    taken verbatim from the GCC manual bundled with the pspdev toolchain.

Build
-----
build.bat (wasi-sdk: clang for WebAssembly; WASI_SDK = its folder) ->
output\ with save_encryption.wasm, this README, LICENSE.txt, source\ and
licenses\. A .wasm built with wasi-sdk also contains its C library
(wasi-libc: Apache-2.0 WITH LLVM-exception / Apache-2.0 / MIT, with musl
(MIT), cloudlibc (BSD-2-Clause) and dlmalloc (CC0) parts); their licence
texts are in licenses\ and go with every copy of the .wasm.

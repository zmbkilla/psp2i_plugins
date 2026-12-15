# PSP2i plugins

Plugins for the PSP2i recompilation ([PSP2I_Recomp](https://github.com/zmbkilla/PSP2I_Recomp)).
A plugin is one `.wasm` file for every platform (Windows, macOS, Android), dropped into the
game's `plugins` folder. The game picks it up while running; it can be switched on and off in
the in-game menu under PLUGINS. Plugins with settings show them under PLUGIN SETTINGS.

| Plugin | What it does | Licence |
|---|---|---|
| `example` | Changes nothing; shows each part of the plugin interface | MIT |
| `item_trading` | Trade any item except an equipped one at the trade counter | MIT |
| `save_encryption` | Reads and writes the game's encrypted saves | GPL-3.0-or-later |
| `enemy_hp` | Shows the HP of the enemy you hit | MIT |
| `dev_playground` | Test bed: the lobby terminal sends you to Feldspar (Clad 6) | MIT |

**Each plugin has its own licence** (the `LICENSE.txt` in its folder). `save_encryption` is
GPL-3.0-or-later: a build of it must be shared together with its `LICENSE.txt` and its source
(see its `README.txt`).

Every `.wasm` also contains the C library of the WebAssembly toolchain (wasi-libc). Its licence
texts are in `licenses/wasi-libc` and go with every `.wasm` (each `build.bat` copies them to
`output\licenses`).

## Building

Each plugin has a `build.bat` that builds its `.wasm` into `output\` with
[wasi-sdk](https://github.com/WebAssembly/wasi-sdk) (set `WASI_SDK` to its folder).
`example`, `item_trading`, `enemy_hp` and `dev_playground` also need `psp2i_plugin.h` from the main
repository (set `PSP2I_HEADER_DIR` to its folder); `dev_playground` also builds `glbread.c` from
the same folder. `save_encryption` carries its own copy of the header in `src`.

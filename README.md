# SotES Mod Loader

A stability-first, game-agnostic native **mod loader + mod API** for *Fortune
Summoners: Secret of the Elemental Stone*. Ships as a drop-in **`version.dll`** (the
game exe is never modified) that hosts a **LuaJIT** modding runtime and native DLL mods
under one hardened base — a **managed, chained hook registry** so multiple mods can hook
the same function without clobbering each other, a **main-thread executor** so engine
calls are safe by construction, and a **shared ImGui UI**. A **launcher** installs mods
package-manager style from git-repo sources.

> **North star: a bad mod can't crash the game, and two mods can't clobber each other.**
> Everything is subordinate to that. See [`docs/DESIGN.md`](docs/DESIGN.md).

**Website:** [francesco149.github.io/sotes-mod-loader](https://francesco149.github.io/sotes-mod-loader/) — install, every mod's features, the Steam Deck, FAQ.

## Features

**For players** (the mods live in [sotes-mods](https://github.com/Francesco149/sotes-mods), each with its own feature list there):

- **Widescreen** drawn by the game itself: 16:10, 16:9, 21:9 or the screen's own shape. More of the world at the sides,
  the HUD at the edges (or anywhere back to the 4:3 frame), menus, boxes and the title centred, fades and cutscene bars
  across the whole width.
- **High refresh rate**: smooth movement at 120–240 Hz, with the game's speed and animation timing unchanged.
- **Window**: borderless or windowed, any window size that fits, pixel-perfect / sharp / smooth scaling, VSync.
- **Navigator**: the next area, an arrow, a minimap, hints and solutions on request, an area map that fills in as you explore, a world map.
- **Wardrobe**: new colours for Arche, Sana and Stella, by region or as a whole outfit.
- **Steam Deck / Linux**: the music and the controls fixed under Proton, 16:10, full speed, a Game Mode screen.
- **Faster magic circles** on every system: the loader draws them itself instead of through slow GDI calls.
- **Voices**: with the additional battle voices on, the game's own bug that mutes monster sounds is fixed.
- **Safe starts**: a loading screen, a start without mods (hold Shift, or L1 on a pad), and fixes offered after two
  failed starts. A game build the loader doesn't know starts without mods instead of breaking.
- **The launcher** installs, updates and repairs everything in one go. It checks every download against its pinned hash.
- **Trainer**: god mode, gold, items, warps, spawning.
- *Experimental:* **Test Room**, a demo room for modders with new characters and a monster.
- *Experimental:* **Recettear crossover**, a shop to run behind Arche's family shop, 42 new items, and the Hall of Trials, a
  dungeon that is a new maze on every visit.

**For modders** ([`docs/MOD-FORMAT.md`](docs/MOD-FORMAT.md)):

- Lua mods (LuaJIT) with per-mod isolation, and native DLL mods over a small C ABI, including an early-boot phase.
- A chained hook registry (observers and typed hooks), so several mods can hook the same function.
- Game bindings: party and stats, items and gold, story flags, maps and warps, actors, dialogue, saves, sound, camera.
- New content: rooms, characters, monsters, items, sprites, portraits, sounds, and event scripts that run the game's own
  messages, choices, shops, inns, storage and books.
- Native UI: pages inside the game's own Options, plus ImGui panels (`F10`).
- A graphics layer for drawing on the frame, keyboard and pad input, settings with a schema the launcher renders.
- One API over three editions (2012 English, Special Edition English and Japanese): symbols are verified per build.

## Status — P0–P5 done (rolling checkpoint: [`docs/HANDOFF.md`](docs/HANDOFF.md))

**Graphics layer (API 1.14):** widescreen drawn by the game itself (16:10 / 16:9 / 21:9 / the screen's shape: the
world wider, HUD at the edges, menus / boxes / title centred, fades and cutscene bars full width), high refresh
(each frame drawn between the last two game ticks: smooth at 120–240 Hz, game speed and animation timing unchanged),
windowed / borderless, window size, pixel-perfect / sharp / smooth scaling, VSync — `mod.gfx`, and pages inside the
game's own Options (`mod.ui.native`); the player-facing pages are the `display` and `wardrobe` mods in
[sotes-mods](https://github.com/Francesco149/sotes-mods).  Special Edition (EN / JP).

Proxy `version.dll` + LuaJIT host (P0) · guarded `mod.mem` + togglable `mod.game.*`
bindings (P1) · main-thread executor (WndProc bootstrap → safepoint hook → `mod.main`/
`on_frame`, P2) · the chained hook registry — **Tier-1 observers + Tier-2 typed** hooks
(P3) · the **native-mod C ABI** `OssModInit(const OssApi*)` (P4) · the **ImGui UI host** —
a loader-owned companion window with `mod.ui` panels/windows, fed by a **lock-free snapshot
pipeline** so it never stalls the game (P5). Validated **in-game** on the real unpacked EN-SE
(executor + Tier-2 hook rode the live `kb_poll`; the companion window came up on the armed
safepoint) and host-side (`make -C core tests`, plus a UI smoke). The in-game overlay is
deferred to a later internal renderer-hook backend on the same snapshot. **Next: P6 voice mod.**

Roadmap (P6 voice mod → P7 trainer → P8 launcher): [`docs/DESIGN.md`](docs/DESIGN.md).
**A fresh session orients from [`docs/HANDOFF.md`](docs/HANDOFF.md).**

## Layout

```
core/        the loader host — proxy version.dll + LuaJIT runtime + (P1+) mem/hooks/exec/UI
  loader.c       DllMain, proxy attach, mods\ scan (native + Lua)
  lua_host.c     LuaJIT bring-up, the mod.* table, per-mod isolation
  version.def    the 17 version.dll exports (forwarded to the system DLL by verfwd.c)
  Makefile       cross-builds LuaJIT (static, JIT off) then version.dll
  test/          on-target smoke tests (lj_smoke.c)
launcher/    the package-manager launcher (ImGui) — later phase (P8)
profiles/    per-game facts, auto-selected by exe (profiles/sotes_en.lua)
examples/    reference mods (hello, hook_typed — Lua; native_hello — native C)
docs/        HANDOFF.md · DESIGN.md · MOD-FORMAT.md · REGISTRY.md · TESTING.md
```

## Build

Everything runs inside the repo's own `nix develop` (self-contained: 32-bit mingw +
ImGui + LuaJIT source + a 32-bit host gcc for LuaJIT's buildvm).

```
nix develop --command make -C core        # -> build/version.dll
```

## Install

**Players:** the [latest release](https://github.com/Francesco149/sotes-mod-loader/releases/latest) —
Windows: `sotes-mod-loader.zip` (= `sotes-mod-loader-<version>.zip`; unzip anywhere, run `sotes-launcher.exe` → *Install* → *Play*: the loader, the mods and good
settings in one go; an older or broken install gets *Update and repair*); Steam Deck / Linux: `FortuneSummonersModLauncher` (double-click in Desktop Mode → *Install Fortune
Summoners Mods*).  Step by step: the [website](https://francesco149.github.io/sotes-mod-loader/).
Release build: `tools/release.py` (both downloads; `--smoke --game DIR --registry URL --install ID --proxy --launch`
runs the launcher's install path headless for a release check).

**By hand**, beside the game exe (`…\steamapps\common\sotes\`):

```
version.dll             <- build/version.dll (this loader)
mods\<name>\init.lua     <- one or more Lua mods
mods\<name>.dll          <- and/or native mods
```

Launch normally. `oss_modloader.log` (beside the exe) records each mod loaded.  **Config** (optional):
`oss_loader.cfg` beside `version.dll` (see [`oss_loader.cfg.example`](oss_loader.cfg.example)).

## Steam Deck / Linux

The Linux launcher (`tools/release_linux.sh` → `build/dist/FortuneSummonersModLauncher`, the loader embedded) sets up
both Steam editions under Proton with no launch options, fixes the music and the window focus (Proton can't play the
game's WMA music), adds a **Fortune Summoners Mods** Game Mode screen to Steam.  Results, recommended settings,
power numbers: [`docs/STEAMDECK.md`](docs/STEAMDECK.md).

## Writing a mod

See [`docs/MOD-FORMAT.md`](docs/MOD-FORMAT.md). The smallest mod is
[`examples/hello/init.lua`](examples/hello/init.lua):

```lua
mod.log("hello from", mod.name)
```

## Related

- **`../sotes-mods`** — the author's mods (EN-SE trainer + JP voice patch) + the default
  registry the launcher ships with.
- **`../OpenSummoners`** — the parity port this loader grew out of, and the **canonical RE
  home for `sotes.exe`** (the loader targets the SAME unpacked EN-SE binary). Its Ghidra
  decompile (`docs/decompiled/`), findings (`docs/findings/`, `docs/findings/engine-quirks.md`),
  Frida parity harness, and the trainer's `tools/sotes_trainer/SE_CODE_MAP.md` are the go-to
  reference for engine VAs/structs.
  - **Cross-reference it before reversing** anything about the game — a VA/struct/offset is
    often already reversed there (e.g. safepoint `0x437c70`, `kb_poll 0x5e2a10`, base-stat
    table `FUN_00426fd0`).
  - **Record NEW game RE findings THERE**, not only here: the port is the consolidated home for
    game knowledge (`SE_CODE_MAP.md` for offsets/behaviour, `engine-quirks.md` for retail
    ground-truth quirks). Loader-side docs cover the *loader*; genuinely-new *engine* facts go
    to OpenSummoners so both projects benefit. Its `CLAUDE.md` points back here.
  - The current shipping voice patch also lives there (`tools/ennse_voice`) until the
    mod-loader-based one is proven.

# launcher/ — the package-manager launcher (later phase, P8)

A **single-binary desktop app** that manages mods package-manager style, edits mod + loader
config, and launches the game with the loader present. **Built after the injected core proves
out** (P0–P5 ✅) — this folder is design-only for now.

- **Full scope + design → [`DESIGN.md`](DESIGN.md)** (feature scope, architecture, the tech
  decision, build plan). Tech **decided: Rust + egui**; the `sml-core` plumbing crate (registry /
  verify / mod-config / cfg) is built + tested on Linux — the GUI + install/proxy/launch are next.
- Contract → [`../docs/REGISTRY.md`](../docs/REGISTRY.md); mod format/config/versioning it consumes →
  [`../docs/MOD-FORMAT.md`](../docs/MOD-FORMAT.md).

What it will do (contract: [`../docs/REGISTRY.md`](../docs/REGISTRY.md)):

1. **Add git-repo mod sources** — paste a repo URL; the launcher fetches its
   `registry.json`. Adding a repo = explicitly trusting that one repo.
2. **Browse / search** — every mod across all sources, searchable by name/keywords, each
   versioned with release notes.
3. **Install / update** — download the version's files, verify each against its pinned
   `sha256`, place into the game's `mods\`; show release notes before an update.
4. **Config** — a generic settings editor per installed mod, rendered from its `mod.toml [config]`
   schema, written to `oss_mods.cfg` (+ the loader's own `oss_loader.cfg`).
5. **Launch** — write/refresh `version.dll` + `realver.dll`, then start the game.

Ships with **one default source**: `../../sotes-mods` (the author's mods).

## Linux / Steam Deck

One file, `FortuneSummonersModLauncher` (the loader `version.dll` embedded at build time). Ported from the
Recettear loader's launcher (`core/src/steam.rs`, `core/src/bgm.rs`, `gui/src/{platform,gamemode,pad}.rs`).

- **Build:** `tools/release_linux.sh` (or `SKIP_CORE=1 …` to reuse `build/version.dll`) →
  `build/dist/FortuneSummonersModLauncher`. Under the hood:
  `SML_EMBED_DLL=$PWD/build/version.dll nix develop .#launcher --command cargo zigbuild --manifest-path
  launcher/Cargo.toml -p sml-gui --release --target x86_64-unknown-linux-gnu.2.28` (glibc ≥ 2.28; winit X11 +
  Wayland, both dlopen'd). The Windows build is unchanged (`… --target x86_64-pc-windows-gnu`).
- **Setup** (`--setup` in a terminal, or a double-click on the downloaded copy → the setup screen), for every
  installed Steam app of the game — Special Edition (1381770, `sotes/`, `sotes_en.exe` + `sotes.exe`) and the 2012
  edition (203510, `Fortune Summoners/`, `sotes.exe`):
  loader `version.dll` + `realver.dll` (the prefix's `syswow64/version.dll`; before the first start the Proton
  build's `files/lib/wine/i386-windows/version.dll`) → Proton override in `compatdata/<appid>/pfx/user.reg`
  (`"version"="native,builtin"` per exe, plus `[…\\<exe>\\Direct3D]` `"renderer"="no3d"` = Wine's software
  DirectDraw, lighter since the loader presents through DXVK — Settings → DirectDraw renderer switches it; backup
  `user.reg.oss-backup` once; only with the game closed) → the music
  fix's `oss_bgm/<fnv1a64>.ogg` (the WMA tracks carved out of the game's DLLs, encoded by the system `ffmpeg`, in
  parallel) → `oss_loader.cfg` handheld defaults if missing (`platform::DEFAULT_LOADER_CFG`) → every registry mod
  except `autoload` (never a downgrade) → self-install to `~/.local/share/sotes-mod-loader/`, a menu
  entry, and the "Fortune Summoners Mods" Steam shortcut (`--gamemode`, our own artwork from
  `gui/assets/make_art.py`; backup `shortcuts.vdf.oss-backup` once). `--registry URL|PATH` overrides the sources.
  Nothing is ever written under the game's `user/` (Steam Cloud).
  The 2012 edition gets only `dashboard` + `trainer` (`platform::CLASSIC_MODS`; the rest need the SE), its default
  cfg without `aspect` / `fps`, and a note to set Steam's controller layout to Gamepad (Steam's default sends WASD).
  Rewrites of `oss_loader.cfg` keep its comments, layout and unknown keys (`KvFile::merge_into`).
- **Game Mode** (`--gamemode`, or any gamescope session): Play English / Play Japanese (the SE: Steam asks which) /
  Play the 2012 edition — each `steam steam://rungameid/<appid>`, then the launcher closes; Play stock (parks
  `version.dll` as `version.dll.oss-off` in every game folder; the next modded play restores it); Mods on / off
  (`oss.enabled.<id> = false` in `oss_mods.cfg`); Settings (`oss_loader.cfg`: display takeover, scaling
  sharp / pixel / smooth, aspect, fps, vsync, bgmfix; Rebuild music); Update (mods, loader, this launcher: `core/src/download.rs`, progress + Cancel). Settings and mod switches are
  written to every installed edition. Pad: evdev (`/dev/input/event*`), Steam's mirrored virtual pad de-duplicated.
  Log: `~/.local/share/sotes-mod-loader/launcher.log`.

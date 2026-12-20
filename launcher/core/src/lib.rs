//! sml-core — the SotES mod-loader launcher's engine (plumbing; GUI-free).
//!
//! Modules mirror `launcher/DESIGN.md` "Architecture (modules)". Everything here is pure
//! logic — unit-tested and runnable on Linux — so the eframe GUI (`sml-gui`) can stay a
//! thin layer on top, and the Windows cross-toolchain is only needed for that GUI.
//!
//! | module | DESIGN module | does |
//! |---|---|---|
//! | [`registry`] | registry | parse / validate / merge a source's `registry.json` (the pkg-mgr contract) |
//! | [`verify`]   | install  | sha256 integrity — every download checked against the trusted registry |
//! | [`modconfig`]| config   | parse a mod's `mod.toml [config]` SCHEMA (the generic settings editor) |
//! | [`cfg`]      | gamedir  | the loader's flat `oss_mods.cfg` / `oss_loader.cfg`, byte-compatible |
//! | [`gamedir`]  | gamedir  | locate/validate the install + the `version.dll`↔`realver.dll` proxy swap |
//! | [`install`]  | install  | resolve a version's files → download + sha256-verify → place; installed manifest |
//! | [`steam`]    | platform | Steam libraries / apps, Proton's DLL override + prefix, shortcuts.vdf (Linux / Deck) |
//! | [`bgm`]      | platform | the music fix's data: the game's WMA tracks → `oss_bgm/*.ogg` (ffmpeg) |
//!
//! Still to land (next commits): launching the game detached, and the GUI views that drive all
//! of the above (Installed list with per-mod config, install/update/remove, the proxy + Launch).

pub mod bgm;
pub mod cfg;
pub mod download;
pub mod gamedir;
pub mod install;
pub mod launcher_cfg;
pub mod modconfig;
pub mod registry;
pub mod steam;
pub mod verify;

// core/loader_internal.h — shared decls across the loader host TUs.
//
// The loader host is the proxy version.dll: it forwards the real version.dll,
// scans mods\, loads native mods (*.dll) + Lua mods (<name>/init.lua), and hosts
// the LuaJIT runtime that backs the mod.* API.  Everything game-specific lives in
// profiles\<exe>.lua (loaded later); the core carries NO engine addresses so a
// game update never breaks it.
#ifndef OSS_LOADER_INTERNAL_H
#define OSS_LOADER_INTERNAL_H

#include <windows.h>

#define OSS_ML_NAME    "SotES Mod Loader"
#define OSS_ML_VERSION "0.2.3"           // loader host version (mod.loader_version)

// The mod API version — the loader<->mod contract, versioned MAJOR.MINOR independently of the host
// version above.  MAJOR bumps on a BREAKING change (a mod built for a different major refuses to
// load); MINOR bumps on an ADDITIVE change (older mods still load, newer mods needing the new minor
// refuse on an older loader).  A mod declares what it needs in mod.toml `[loader] api = "MAJ.MIN"`
// (absent = assume "1.0").  Native mods have their own OSS_ABI_VERSION (struct-growth) in oss_mod_api.h.
#define OSS_API_VERSION "1.21"   // 1.21: custom rooms / exits / resources up to what the game holds (add_room, set_exit, mod.res; 32 / 64 / 256 before); 1.20: gfx.monitor().max_scale, gfx.info().cfg_set is true for every key (the loader applies the saved display rows itself); 1.19: gfx.info().conv_* (sprite_fastconv counters); 1.18: mod.gfx.text cache (+ cache=false), mod.mem.stats(), gfx.info().text_cached / text_rendered; 1.17: mod.input.gamepad() / XPAD (XInput), mod.gfx.info().cfg_set, sound.bgmfix(); 1.16: mod.gfx.fill / image / text (mod drawing on the presented frame); 1.15: mod.ui.native 8-row pages + status().ready, gfx.blit through retail's draw entry (palette rebuild); 1.14: mod.gfx (widescreen, display mode / scale / filter / vsync), mod.ui.native (pages in the game's Options); 1.13: items.take (retail item_take), maps.set (re-serve a defined map); 1.12: items.define (item table relocation) / def / icon / drop + actors.define drops / coins; 1.1: mod.game.camera / map / flags / items; 1.2: sandbox ops (warp / rooms / give / set); 1.3: dialogue.skip; 1.4: actors; 1.5: voice.status; 1.6: ui.combo_search; 1.7: mod.res + map.add_room / set_exit; 1.8: mod.game.script / sound + actors handle / ptr / set_handle; 1.9: mod.game.sprites + paged s:say / narrate; 1.10: sprite banks past the retail tables (relocation), actors.define; 1.11: first-time setup (setup.lua, mod.setup / data_dir), mod.fs / steam / image, mod.game.maps, portraits + 24-bit banks, sound.music
#define OSS_API_MAJOR   1
#define OSS_API_MINOR   21   // keep in step with OSS_API_VERSION (the gate compares these)

#ifdef __cplusplus
extern "C" {          // the UI host (ui.cpp) is C++; give the shared C decls C linkage
#endif

// crash-resilient flush-to-file log (append + close each line), shared by every TU.
void ml_log(const char *fmt, ...);

// L1 / Shift held during the loading screen (loader.c): no mods this run.  Main thread, before the mods' init.
int loader_safe_boot_late(void);

// oss_mods.cfg `oss.enabled.<id> = false`: the launcher's / the setup screen's off switch.
int mod_switched_off(const char *name);

// the game dir (= our own dir; we sit beside the exe as version.dll), trailing '\'.
extern char g_gamedir[MAX_PATH];

#ifdef __cplusplus
}
#endif

#endif

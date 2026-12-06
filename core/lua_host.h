// core/lua_host.h — the LuaJIT runtime that backs the mod.* API.
//
// P0 surface: bring up one LuaJIT state (JIT compiled OUT — interpreter + FFI
// only, the most stable mode inside an injected DLL), and run each Lua mod's
// init.lua inside an isolation boundary (its own environment + a protected call,
// so a mod error is caught + logged, never propagated — loader invariant #7).
// Later phases hang mod.mem / mod.hook / mod.main / mod.ui off the same `mod`
// table (see docs/DESIGN.md).
#ifndef OSS_LUA_HOST_H
#define OSS_LUA_HOST_H

#ifdef __cplusplus
extern "C" {          // ui.cpp (the C++ UI host) locks the shared state through lh_lock/unlock
#endif

// Create the shared Lua state and install the base `mod` table.  Returns 0 on
// success, non-zero on failure (loader logs + skips Lua mods).
int  lh_init(void);

// Run one Lua mod: load <init_lua_path> into a fresh sandbox env carrying a
// per-mod `mod` table (mod.name, mod.dir, mod.log, ...), then pcall it.  Any
// load/run error is caught + logged; the mod is flagged, the loader continues.
void lh_run_mod(const char *name, const char *dir, const char *init_lua_path);

// Run a mod's first-time setup.lua in the mod's env (setup.c; loader thread).  1 = finished without error.
int  lh_run_setup(const char *name, const char *dir, const char *setup_path, char *err, unsigned nerr);
int  lh_steam_app_found(int appid, const char *dir, const char *marker, char *why, unsigned nwhy);   // [setup] needs_steam_app: 1 / 0 / -1 unknown

struct lua_State;
// Push a fresh sandbox env (globals fall through to _G) whose `mod` is a per-mod table for `name`.
// Used by lh_run_mod and the dev server's persistent env.
void lh_push_env(struct lua_State *L, const char *name, const char *dir);
// The dev server's helper chunk (dev.repr, ...), run once in its env.
const char *lh_dev_lua(void);

// The shared Lua state (NULL before lh_init).  A test/introspection seam — the loader
// itself always reaches Lua through the typed helpers above.
struct lua_State *lh_state(void);

// Tear down the Lua state (on process detach / clean unload).
void lh_shutdown(void);

int  lh_mods_ok(void);       // Lua mods loaded without error (the title badge)
#ifdef __cplusplus
}
#endif

#endif

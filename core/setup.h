// core/setup.h — first-time setup for mods (api 1.11): consent, progress, the boot gate.
//
// A Lua mod that ships `setup.lua` beside its init.lua has a ONE-TIME setup step (typically: read assets
// from another game the user owns and convert them into the mod's data folder).  Before it ever runs the
// loader shows a security warning naming the mod and what it says it will do; only on "Yes" does setup.lua
// run (on the loader thread, behind a progress window), and only when it succeeds does the mod's init.lua
// load.  The result is recorded in <game>\mod_data\<mod>\setup.state, so the step runs once per
// `[setup] version`.
//
// The screens are drawn in the game's own window (core/bootui.h); while a setup is pending the game's main thread is
// held right after it creates that window, so every mod is initialized before the first frame.
#ifndef OSS_SETUP_H
#define OSS_SETUP_H

#ifdef __cplusplus
extern "C" {
#endif

struct lua_State;

// DllMain (file reads only): some mods\<name>\setup.lua has not completed for its current [setup] version.
int  setup_any_pending(void);
int  setup_running(void);       // a setup.lua is executing (loader thread)

// Loader thread, per Lua mod, before its init is deferred.  Returns 1 = load the mod (no setup step, or it
// is done / just completed), 0 = skip the mod this session (declined, failed).
int  setup_mod(const char *name, const char *dir);

// <game>\mod_data\<name>\ (trailing '\'); not created here.
void setup_data_dir(const char *name, char *out, unsigned n);
// 1 when <name>'s recorded setup state matches its mod.toml [setup] version (or it has no setup.lua).
int  setup_is_done(const char *name, const char *dir);

// mod.setup = { progress(frac[, text]), log(text), version, done, running }  (pushed onto the Lua stack)
void setup_push_lua(struct lua_State *L, const char *name, const char *dir);

#ifdef __cplusplus
}
#endif
#endif

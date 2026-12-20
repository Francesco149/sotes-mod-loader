// core/setup.c — first-time setup for mods: the source-game check, consent, progress (the screens: core/bootui.c).
// See setup.h for the model.  Runs on the LOADER thread, except setup_any_pending (DllMain: file reads).
#include "loader_internal.h"
#include "setup.h"
#include "config.h"
#include "lua_host.h"
#include "bootui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "lua.h"
#include "lauxlib.h"

// ── a tiny mod.toml reader: [section] key = value (quoted or bare; arrays returned raw) ──────────────────
static void trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
}
static int toml_get(const char *path, const char *section, const char *key, char *out, size_t n) {
    FILE *f = fopen(path, "r");
    out[0] = 0;
    if (!f) return 0;
    char line[2048], want[80];
    _snprintf(want, sizeof want, "[%s]", section);
    int in = 0, found = 0;
    while (fgets(line, sizeof line, f)) {
        trim(line);
        if (line[0] == '#' || !line[0]) continue;
        if (line[0] == '[') { in = strcmp(line, want) == 0; continue; }
        if (!in) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char k[80]; _snprintf(k, sizeof k, "%s", line); trim(k);
        if (strcmp(k, key) != 0) continue;
        char *v = eq + 1;
        trim(v);
        if (*v == '"') {                       // "…" with \" and \n escapes
            size_t o = 0;
            for (v++; *v && *v != '"' && o + 1 < n; v++) {
                if (*v == '\\' && v[1]) { v++; out[o++] = *v == 'n' ? '\n' : *v; }
                else out[o++] = *v;
            }
            out[o] = 0;
        } else {
            char *h = strchr(v, '#');
            if (h) *h = 0;
            trim(v);
            _snprintf(out, n, "%s", v);
        }
        found = 1;
        break;
    }
    fclose(f);
    return found;
}

// ── state: <game>\mod_data\<name>\setup.state = "version=<v>" ────────────────────────────────────────────
void setup_data_dir(const char *name, char *out, unsigned n) { _snprintf(out, n, "%smod_data\\%s\\", g_gamedir, name); }
static void setup_version(const char *dir, char *out, size_t n) {
    char tp[MAX_PATH];
    _snprintf(tp, MAX_PATH, "%s\\mod.toml", dir);
    if (!toml_get(tp, "setup", "version", out, n) || !out[0]) _snprintf(out, n, "1");
}
static int has_setup(const char *dir) {
    char p[MAX_PATH];
    _snprintf(p, MAX_PATH, "%s\\setup.lua", dir);
    return GetFileAttributesA(p) != INVALID_FILE_ATTRIBUTES;
}
static int state_matches(const char *name, const char *version) {
    char p[MAX_PATH], line[128] = "";
    setup_data_dir(name, p, MAX_PATH);
    strncat(p, "setup.state", MAX_PATH - strlen(p) - 1);
    FILE *f = fopen(p, "r");
    if (!f) return 0;
    if (!fgets(line, sizeof line, f)) line[0] = 0;
    fclose(f);
    trim(line);
    return strncmp(line, "version=", 8) == 0 && strcmp(line + 8, version) == 0;
}
int setup_is_done(const char *name, const char *dir) {
    if (!has_setup(dir)) return 1;
    char v[64];
    setup_version(dir, v, sizeof v);
    return state_matches(name, v);
}
static int state_write(const char *name, const char *version) {
    char d[MAX_PATH], p[MAX_PATH];
    _snprintf(d, MAX_PATH, "%smod_data", g_gamedir);
    CreateDirectoryA(d, NULL);
    setup_data_dir(name, d, MAX_PATH);
    CreateDirectoryA(d, NULL);
    _snprintf(p, MAX_PATH, "%ssetup.state", d);
    FILE *f = fopen(p, "w");
    if (!f) return 0;
    fprintf(f, "version=%s\n", version);
    fclose(f);
    return 1;
}

int setup_any_pending(void) {
    char pat[MAX_PATH];
    _snprintf(pat, MAX_PATH, "%smods\\*", g_gamedir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int pending = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || mod_switched_off(fd.cFileName)) continue;
        char dir[MAX_PATH];
        _snprintf(dir, MAX_PATH, "%smods\\%s", g_gamedir, fd.cFileName);
        if (!setup_is_done(fd.cFileName, dir)) { pending = 1; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return pending;
}

// ── mod.setup (Lua) ──────────────────────────────────────────────────────────────────────────────────────
static int g_running;   // a setup.lua is executing (loader thread)
int setup_running(void) { return g_running; }
static int l_progress(lua_State *L) {
    double f = lua_isnumber(L, 1) ? lua_tonumber(L, 1) : -1;
    const char *t = lua_isstring(L, 2) ? lua_tostring(L, 2) : NULL;
    bootui_progress(f, t);
    return 0;
}
void setup_push_lua(lua_State *L, const char *name, const char *dir) {
    char v[64];
    setup_version(dir, v, sizeof v);
    lua_newtable(L);
    lua_pushcfunction(L, l_progress);              lua_setfield(L, -2, "progress");
    lua_pushstring(L, v);                          lua_setfield(L, -2, "version");
    lua_pushboolean(L, setup_is_done(name, dir));  lua_setfield(L, -2, "done");
    lua_pushboolean(L, g_running);                 lua_setfield(L, -2, "running");
    lua_pushboolean(L, has_setup(dir));            lua_setfield(L, -2, "needed");
}

// ── the per-mod step ─────────────────────────────────────────────────────────────────────────────────────
static int trusted(const char *name) {                     // oss_loader.cfg setup_trust = a,b | *  (automation)
    const char *t = config_get_str("setup_trust", NULL);
    if (!t) return 0;
    size_t n = strlen(name);
    for (const char *p = t; *p; ) {
        while (*p == ',' || *p == ' ') p++;
        const char *e = p;
        while (*e && *e != ',' && *e != ' ') e++;
        if ((size_t)(e - p) == 1 && *p == '*') return 1;
        if ((size_t)(e - p) == n && strncmp(p, name, n) == 0) return 1;
        p = e;
    }
    return 0;
}

int setup_mod(const char *name, const char *dir) {
    if (!has_setup(dir)) return 1;
    char ver[64], tp[MAX_PATH], sp[MAX_PATH];
    setup_version(dir, ver, sizeof ver);
    if (state_matches(name, ver)) return 1;
    _snprintf(tp, MAX_PATH, "%s\\mod.toml", dir);
    _snprintf(sp, MAX_PATH, "%s\\setup.lua", dir);

    char title[128], mver[64], authors[256], summary[900];
    if (!toml_get(tp, "mod", "name", title, sizeof title) || !title[0]) _snprintf(title, sizeof title, "%s", name);
    toml_get(tp, "mod", "version", mver, sizeof mver);
    toml_get(tp, "mod", "authors", authors, sizeof authors);
    {   // ["a", "b"] → a, b
        char *w = authors;
        for (char *r = authors; *r; r++) if (*r != '[' && *r != ']' && *r != '"') *w++ = *r;
        *w = 0;
    }
    if (!toml_get(tp, "setup", "summary", summary, sizeof summary) || !summary[0])
        _snprintf(summary, sizeof summary, "(the mod does not say)");

    {   // [setup] needs_steam_app = APPID (+ needs_dir / needs_marker): the data source is another Steam game.  Without it
        // the mod stays off quietly (no consent dialog, no error box each start); checked again every start, so the
        // dialog appears once the game is installed.  needs_config = a key of the mod's config that names the folder
        // instead (set = ask as usual).  The check is the loader's own finder: no mod code runs.
        char app[32] = "", ndir[128] = "", mark[128] = "", ncfg[64] = "";
        if (toml_get(tp, "setup", "needs_steam_app", app, sizeof app) && atoi(app) > 0) {
            toml_get(tp, "setup", "needs_dir", ndir, sizeof ndir);
            toml_get(tp, "setup", "needs_marker", mark, sizeof mark);
            const char *ov = NULL;
            if (toml_get(tp, "setup", "needs_config", ncfg, sizeof ncfg) && ncfg[0]) {
                char key[160]; _snprintf(key, sizeof key, "%s.%s", name, ncfg);
                ov = config_mod_get(key);
            }
            if (!(ov && *ov)) {
                char why[200];
                int f = lh_steam_app_found(atoi(app), ndir, mark, why, sizeof why);
                if (f == 0) {
                    ml_log("[setup] %s: needs Steam app %s (%s) — not found (%s): the mod stays off, no dialog", name,
                           app, ndir[0] ? ndir : "?", why);
                    return 0;
                }
                if (f < 0) ml_log("[setup] %s: could not check for Steam app %s (%s) — asking as usual", name, app, why);
            }
        }
    }

    int silent = trusted(name);
    if (!silent) {
        BootAsk q = { title, name, mver, authors, dir, summary };
        ml_log("[setup] %s: asking for consent (setup version %s)", name, ver);
        int r = bootui_ask(&q);
        if (r == BOOT_NEVER) {                             // the launcher's own switch (oss_mods.cfg): its mod list turns it back on
            char key[160]; _snprintf(key, sizeof key, "oss.enabled.%s", name); key[sizeof key - 1] = 0;
            config_mod_set(key, "false");
            config_mod_flush(1);
            ml_log("[setup] %s: turned off by the player (oss.enabled.%s = false) — not asked again", name, name);
            return 0;
        }
        if (r != BOOT_RUN) { ml_log("[setup] %s: declined — the mod is skipped this session", name); return 0; }
        ml_log("[setup] %s: consent given", name);
    } else {
        ml_log("[setup] %s: pre-approved by oss_loader.cfg setup_trust (no dialog)", name);
    }

    char pt[200], err[700] = "";
    _snprintf(pt, sizeof pt, "Setting up \xe2\x80\x9c%s\xe2\x80\x9d", title); pt[sizeof pt - 1] = 0;
    bootui_progress_open(pt);
    g_running = 1;
    DWORD t0 = GetTickCount();
    int ok = lh_run_setup(name, dir, sp, err, sizeof err);
    g_running = 0;
    bootui_progress_close();
    if (!ok) {
        ml_log("[setup] %s: FAILED after %lu ms: %s", name, GetTickCount() - t0, err);
        if (!silent) {
            char headl[300], text[1400];
            _snprintf(headl, sizeof headl, "The setup of \xe2\x80\x9c%s\xe2\x80\x9d did not finish", title); headl[sizeof headl - 1] = 0;
            _snprintf(text, sizeof text,
                "%s\n\nThe game starts without this mod. The setup is offered again next time.\n"
                "(Details: oss_modloader.log beside the game.)", err);
            text[sizeof text - 1] = 0;
            bootui_note("MOD SETUP FAILED", headl, text);
        }
        return 0;
    }
    if (!state_write(name, ver)) ml_log("[setup] %s: could not record the setup state (it will run again next time)", name);
    ml_log("[setup] %s: done in %lu ms (setup version %s)", name, GetTickCount() - t0, ver);
    return 1;
}

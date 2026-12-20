// core/loader.c — SotES Mod Loader host (proxy version.dll).  [P0]
//
// The game exe imports version.dll, so Windows loads THIS in its place.  We forward
// all 17 version.dll exports to realver.dll (a renamed copy of the user's own
// SysWOW64\version.dll, via version.def) so the exe's imports resolve, then load
// everything under mods\:
//   - native mods   mods\<name>.dll        -> LoadLibraryEx (its own DllMain runs)
//   - Lua mods      mods\<name>\init.lua   -> the LuaJIT host (lua_host.c)
//
// The host is GENERIC — no engine addresses (those live in profiles\<exe>.lua and in
// individual mods), so a game update never breaks the loader.  It loads only when a
// mods\ folder sits beside the host exe, so dropping the shim next to some unrelated
// app that also imports version.dll does nothing.
//
//   nix develop --command make -C core        # -> ../build/version.dll
//
// Install (beside the exe): version.dll (this) + realver.dll (copy of the system
// version.dll) + mods\...  Log: oss_modloader.log beside the exe.

#include "loader_internal.h"
#include "lua_host.h"
#include "sotes_bindings.h"
#include "executor.h"
#include "profile.h"
#include "config.h"
#include "voice.h"
#include "bgmfix.h"
#include "gdifast.h"
#include "gfx.h"
#include "mem.h"
#include "native_bridge.h"
#include "ui.h"
#include "prof.h"
#include "syms.h"
#include "devserver.h"
#include "setup.h"
#include "bootui.h"
#include "bootguard.h"
#include "ddraw_present.h"

#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>

char        g_gamedir[MAX_PATH];   // our dir (= game dir), trailing '\'
#include "crashlog.h"
static char g_logpath[MAX_PATH];
static int  g_is_sotes;            // host exe matches the SotES profile (register its bindings)

// ml_log is called from several threads (loader, executor, UI, the voice early-boot waiter).  It
// re-opens the file per line, so two concurrent opens would collide and Windows drops one (a lost
// line).  Serialize the whole append behind a critical section, initialized in DllMain before the
// first log.  (g_log_cs_init guards the pre-init window — there is none today, but it's cheap.)
static CRITICAL_SECTION g_log_cs;
static int              g_log_cs_init;

// tiny case-insensitive substring (avoid linking shlwapi for StrStrIA)
static const char *istr(const char *hay, const char *needle) {
    if (!hay || !needle) return NULL;
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && tolower((unsigned char)*h) == tolower((unsigned char)*n)) { h++; n++; }
        if (!*n) return hay;
    }
    return NULL;
}

void ml_log(const char *fmt, ...) {
    if (g_log_cs_init) EnterCriticalSection(&g_log_cs);
    FILE *f = fopen(g_logpath, "a");
    if (f) {
        va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
        fputc('\n', f); fclose(f);
    }
    if (g_log_cs_init) LeaveCriticalSection(&g_log_cs);
}

// Load one native mod DLL from mods\.  It must be a mod written against our C ABI — export
// OssModInit (engine-thread init at the safepoint) and/or OssModEarlyInit (loader-thread patch in
// the early-boot phase, before the game boots).  A plain DLL that is neither (the old trainer, the
// standalone voice patch) does all its work in its own DllMain and would install conflicting hooks
// the instant we LoadLibrary it, so we PROBE the exports first WITHOUT running any of its code
// (DONT_RESOLVE_DLL_REFERENCES maps the image + lets GetProcAddress read exports, but does NOT call
// DllMain) and skip the DLL entirely if neither export is present.  Real load uses
// LOAD_WITH_ALTERED_SEARCH_PATH so a mod may ship co-located deps in its own folder.  Called from the
// early-boot pass (scan_native_mods_early), so OssModEarlyInit runs before the game's own boot code.
// The launcher's per-mod off switch: oss_mods.cfg `oss.enabled.<id> = false` (absent = on).  <id> = the mod's folder
// name, or a native DLL's file name without .dll.
int mod_switched_off(const char *name) {
    char id[MAX_PATH], key[MAX_PATH + 16];
    lstrcpynA(id, name, MAX_PATH);
    size_t n = strlen(id);
    if (n > 4 && !_stricmp(id + n - 4, ".dll")) id[n - 4] = 0;
    _snprintf(key, sizeof key, "oss.enabled.%s", id);
    const char *v = config_mod_get(key);
    return v && (!_stricmp(v, "false") || !strcmp(v, "0") || !_stricmp(v, "off") || !_stricmp(v, "no"));
}

static int load_native(const char *filename) {
    char full[MAX_PATH];
    if (mod_switched_off(filename)) { ml_log("[loader] mods\\%s switched off (oss.enabled) — skipped", filename); return 0; }
    _snprintf(full, MAX_PATH, "%smods\\%s", g_gamedir, filename);

    // Probe: does this DLL export either loader entry?  Map it without running a byte of its code.
    HMODULE probe = LoadLibraryExA(full, NULL, DONT_RESOLVE_DLL_REFERENCES);
    if (!probe) { ml_log("[loader] native FAILED mods\\%s (err %lu)", filename, GetLastError()); return 0; }
    int has_early = GetProcAddress(probe, OSS_MOD_EARLY_INIT_NAME) != NULL;
    int has_init  = GetProcAddress(probe, OSS_MOD_INIT_NAME)       != NULL;
    FreeLibrary(probe);
    if (!has_early && !has_init) {
        ml_log("[loader] SKIP mods\\%s — no %s / %s export (not a mod-API DLL; move it aside or port it)",
               filename, OSS_MOD_INIT_NAME, OSS_MOD_EARLY_INIT_NAME);
        return 0;
    }

    // Real load: runs DllMain once.
    HMODULE m = LoadLibraryExA(full, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!m) { ml_log("[loader] native FAILED mods\\%s (err %lu)", filename, GetLastError()); return 0; }

    // OssModEarlyInit: run NOW, on the loader thread, in the early-boot phase (before the game boots)
    // — for patches that must beat the game's own boot code.  It gets the smaller early vtable.
    if (has_early) {
        FARPROC pe = GetProcAddress(m, OSS_MOD_EARLY_INIT_NAME);
        OssModEarlyInitFn early = NULL;
        if (pe) memcpy(&early, &pe, sizeof early);   // FARPROC -> typed fn ptr, no -Wcast-function-type
        if (early) {
            int rc = early(oss_early_api());
            ml_log("[loader] native mods\\%s OssModEarlyInit -> %d (early-boot phase)", filename, rc);
        }
    }
    // OssModInit: defer to the first safepoint so it runs on the engine thread (like a Lua mod init).
    if (has_init) {
        FARPROC pf = GetProcAddress(m, OSS_MOD_INIT_NAME);
        OssModInitFn init = NULL;
        if (pf) memcpy(&init, &pf, sizeof init);
        if (init) { exec_defer_native(filename, init); ml_log("[loader] native mods\\%s -> %p (OssModInit deferred to safepoint)", filename, (void *)m); }
    }
    return 1;
}

// Early-boot native pass: scan mods\*.dll and load each (running OssModEarlyInit now, deferring
// OssModInit to the safepoint), then start the shared decrypt/boot waiter.  Runs BEFORE lh_init —
// native mods don't need the Lua host, and an early patch must land before the game's boot code.
// Returns the count of native mods loaded (for the summary log).
static int scan_native_mods_early(void) {
    char pat[MAX_PATH];
    _snprintf(pat, MAX_PATH, "%smods\\*.dll", g_gamedir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    int nn = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;   // a dir named *.dll — skip
            nn += load_native(fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    // Every early mod has now registered its when_text_ready callbacks — start the ONE shared poll
    // thread (keeps registration [loader thread] and polling [waiter thread] disjoint; see the bridge).
    oss_early_waiter_start();
    return nn;
}

// A directory mod is a Lua mod iff it contains init.lua.  We DEFER its init to the
// executor so it runs on the engine (main) thread, never here on the loader thread.
static int load_lua_dir(const char *dirname) {
    char init[MAX_PATH], moddir[MAX_PATH];
    _snprintf(moddir, MAX_PATH, "%smods\\%s", g_gamedir, dirname);
    _snprintf(init,   MAX_PATH, "%s\\init.lua", moddir);
    if (GetFileAttributesA(init) == INVALID_FILE_ATTRIBUTES) return 0;  // not a Lua mod
    if (mod_switched_off(dirname)) { ml_log("[loader] mods\\%s switched off (oss.enabled) — skipped", dirname); return 0; }
    // First-time setup (setup.lua): consent dialog → the step → recorded.  Declined / failed = no mod this session.
    if (!setup_mod(dirname, moddir)) { ml_log("[loader] mods\\%s skipped (first-time setup not completed)", dirname); return 0; }
    exec_defer_mod(dirname, moddir, init);
    return 1;
}

// ── safe boot: hold L1 (any XInput pad: the Deck's controls under Proton) or Shift while the game starts = a one-time
// run with no mods (the loader's built-ins stay: under Proton the music / focus fix is what makes the game usable).
// The rescue when a mod breaks the game; the launcher's Play stock is the one for the loader itself.  Checked twice:
// once on the loader thread before native mods load, and right before the mods' init at the first frame — anywhere in
// the loading screen counts.  Under Proton Steam Input reports the held button only after ~1.1 s (Deck, measured): the
// second check waits until safeboot_ms (1500) after the attach, which the game's own loading has mostly used up.
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } sb_xpad_t;
typedef struct { DWORD packet; sb_xpad_t pad; } sb_xstate_t;
typedef DWORD (WINAPI *PFN_SbXGetState)(DWORD, sb_xstate_t *);
static int g_safe;
static DWORD g_t0;
static PFN_SbXGetState sb_xinput(void) {
    static PFN_SbXGetState get; static int tried;
    static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (unsigned d = 0; !tried && d < sizeof dlls / sizeof *dlls && !get; d++) {
        HMODULE x = LoadLibraryA(dlls[d]);
        if (x) get = (PFN_SbXGetState)(void *)GetProcAddress(x, "XInputGetState");
    }
    tried = 1;
    return get;
}
static int safe_boot_held(DWORD until_ms) {                        // poll until `until_ms` after the attach (at least once)
    PFN_SbXGetState get = sb_xinput();
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    int wine = nt && GetProcAddress(nt, "wine_get_version") != NULL;
    for (;;) {
        MSG m;                                                     // wine learns of key presses when the window's thread looks at its queue
        if (wine) PeekMessageA(&m, NULL, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE);
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) { ml_log("[loader] safe boot: Shift held"); return 1; }
        for (DWORD i = 0; get && i < 4; i++) {
            sb_xstate_t st;
            if (get(i, &st) == 0 && (st.pad.buttons & 0x0100)) {    // XINPUT_GAMEPAD_LEFT_SHOULDER
                ml_log("[loader] safe boot: L1 held on pad %lu (+%lu ms)", (unsigned long)i, (unsigned long)(GetTickCount() - g_t0));
                return 1;
            }
        }
        if (!get || !wine || GetTickCount() - g_t0 >= until_ms) return 0;
        Sleep(20);
    }
}
// The first frame, main thread: the mods' init is next (executor.c run_deferred).  1 = not this run.
int loader_safe_boot_late(void) {
    if (g_safe) return 1;
    if (config_get_bool("safeboot", 1) && safe_boot_held((DWORD)config_get_int("safeboot_ms", 1500))) g_safe = 1;
    if (g_safe) ml_log("[loader] safe boot — no mods this run (the loader's built-ins stay: music fix, display)");
    return g_safe;
}

// Scan mods\ once: native *.dll files + directories that hold an init.lua.  Runs on
// a worker thread (never DllMain — LoadLibrary there risks loader-lock deadlock),
// spawned from attach so it starts once the loader lock frees: late enough to be
// safe, early enough for hooks.
// Threads of a start (DllMain has read the config, hooked the launcher dialog and the window creation):
//   main       the game; held by the boot screens right after it creates its window (core/bootui.h)
//   bootstrap  waits for that window, verifies the symbols, arms the frame hook
//   loader     this one: early patches, safe boot / recovery question, mods scan + their first-time setups
static HANDLE g_boot_done;
static int    g_unknown;         // the game, but a build this loader has no tables for (Steam updated it): no mods, the game's own picture
// Read by the launcher (gamedir.rs loader_version): it never puts an older loader over a newer one.  Keep the form.
static const char VERSION_MARK[] __attribute__((used)) = "oss_loader_version=" OSS_ML_VERSION ";";
static int    g_boot_ok;
static DWORD WINAPI bootstrap_thread(void *unused) {
    (void)unused;
    g_boot_ok = exec_bootstrap();
    SetEvent(g_boot_done);
    return 0;
}

static DWORD WINAPI loader_thread(void *unused) {
    (void)unused;
    mem_init();               // host base / PE ImageBase / ASLR delta — the early phase needs mem_reloc

    // Early-boot phase: BEFORE the game's own boot code runs, some patches must land (the built-in
    // Japanese voice restore seeds the bank + fixes the monster-SFX registrar before the sound-def
    // registrar runs — normal mod init at the first-frame safepoint is far too late).  Kept minimal
    // (config + mem are up; nothing else yet) so a waiter it spawns beats the registrar, matching the
    // standalone patch's timing.  A no-op unless `voice=1` (see voice.c).
    voice_early_init();
    gdifast_early_init();  // Wine / Proton: the magic circles' wide-pen Arc as a ring fill (core/gdifast.c)
    bgmfix_early_init();   // Wine / Proton: the BGM's WMA → the setup's Ogg, no stray video window (core/bgmfix.c)
    gfx_early_init();   // widescreen: the back buffer is created wide (gfx.c) — must beat the game's DirectDraw setup

    // The general early-boot ABI for mods: native mods that export OssModEarlyInit run HERE (loader
    // thread, before the game boots) with the smaller early vtable (oss_early_api) — same phase as
    // the built-in voice restore.  This also loads the native mods and defers each OssModInit to the
    // safepoint (the Lua-directory scan stays below, after the Lua host is up).
    // Safe boot (after the early patches: the voice fix races the game's registrar by ~40 ms): no mods this run.
    g_boot_done = CreateEventA(NULL, TRUE, FALSE, NULL);
    {
        HANDLE t = CreateThread(NULL, 0, bootstrap_thread, NULL, 0, NULL);
        if (t) CloseHandle(t); else { g_boot_ok = 0; SetEvent(g_boot_done); }
    }
    g_safe = config_get_bool("safeboot", 1) && safe_boot_held(0);
    if (g_unknown) {
        ml_log("[loader] this build of the game is unknown to loader " OSS_ML_VERSION " — the game starts without mods");
        g_safe = 1;
        bootui_note("NO MODS THIS TIME", "The mod loader doesn't know this version of the game",
                    "Steam has probably updated the game. It starts without mods for now: update the mod loader to get them back.\n\n"
                    "Steam Deck / Linux: Fortune Summoners Mods, then Update.\n"
                    "Windows: the new download at francesco149.github.io/sotes-mod-loader");
    }
    if (!g_safe && bootguard_tripped()) {                          // the last starts never got to the title
        ml_log("[boot] asking how to start");
        int r = bootui_recover(bootguard_fails(), bootguard_last_stage());
        ml_log("[boot] the player chose: %s", r == BOOT_NOMODS ? "without mods" : r == BOOT_RESET ? "reset the loader's settings" : "try again");
        if (r == BOOT_NOMODS) g_safe = 1;
        else if (r == BOOT_RESET) { config_reset_display(); gfx_boot_config(); ddp_boot_config(); bootui_reshape(); }
    }
    bootui_status("Checking mods\xe2\x80\xa6");
    if (g_safe) ml_log("[loader] safe boot — no mods this run (the loader's built-ins stay: music fix, display)");
    int nn = g_safe ? (oss_early_waiter_start(), 0) : scan_native_mods_early();

    prof_enable(config_get_bool("profile", 0));  // opt-in per-frame profiler (dev; profile=1)

    // Register the profile's native game bindings BEFORE the Lua game table finalizes,
    // so mod.game.<id> resolves them (game-agnostic core; SotES knowledge stays in its TU).
    if (g_is_sotes) { sotes_bindings_register(); ml_log("[loader] SotES profile — game bindings registered"); }
    // Keep the game ticking while its window is unfocused (the game idles its input poll when it
    // loses foreground).  DEFAULT-ON built-in: the companion UI window steals foreground when you
    // click it, which would otherwise freeze the game loop + the UI snapshot.  keepactive=0 opts out.
    // (The auto-load-a-save feature is now the `autoload` MOD — mod.game.save.load — not a core flag.)
    if (config_get_bool("keepactive", 1)) exec_keepactive();

    if (lh_init() != 0) ml_log("[loader] Lua host down — Lua mods skipped, native still load");

    // Lua mods: directories under mods\ that hold an init.lua (native *.dll already loaded in the
    // early-boot pass above).  Deferred to the engine thread; the Lua host is up now.
    char pat[MAX_PATH];
    _snprintf(pat, MAX_PATH, "%smods\\*", g_gamedir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    int nl = 0;
    if (g_safe) {
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
        h = INVALID_HANDLE_VALUE;
    }
    if (h == INVALID_HANDLE_VALUE) {
        // No mods\ folder at all (renamed/missing) — still arm the executor + UI below.  The
        // built-in QoL (focus-keep, launcher dismiss, the overlay/UI) is independent of any mods.
        ml_log("[loader] no mods\\ folder — built-ins only (executor + UI still start)");
    } else {
        do {
            const char *nm = fd.cFileName;
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;   // native *.dll handled early
            if (strcmp(nm, ".") == 0 || strcmp(nm, "..") == 0) continue;
            nl += load_lua_dir(nm);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    bootui_ready();      // every first-time setup is settled: the first frame may run the mods' init

    // Arm the main-thread executor: Lua mods init on the ENGINE thread at the first
    // safepoint.  If there's no game window / no profile, fall back to running them here
    // on the loader thread (degraded, but non-game hosts + the test stub still work).
    WaitForSingleObject(g_boot_done, INFINITE);
    if (g_boot_ok) {
        ml_log("[loader] executor armed — %d Lua mod(s) will init on the main thread", nl);
        // The ImGui UI (mod panels): in the game window when the loader presents it, else a companion window — ui.cpp
        // decides from what the presenter does.  Opt-out with ui=0; ui_key is the VK toggle (0 = F10); ui_hz the refresh.
        if (config_get_bool("ui", 1)) {
            ui_start(config_get_int("ui_key", 0), config_get_int("ui_hz", 0));
        } else ml_log("[loader] UI disabled (ui=0)");
    } else if (g_is_sotes) {
        // no frame hook: nothing here works on this build, and mods half-run on this thread only break the game.  The boot
        // screens ended in bootui.c (on_window); a start without mods isn't a failed one.
        ml_log("[loader] executor not armed — no mods this run");
        bootguard_clean();
    } else {
        ml_log("[loader] executor not armed — running %d Lua mod(s) on the loader thread (fallback)", nl);
        exec_run_deferred_inline();
    }

    devserver_start();   // opt-in (devserver=PORT / OSS_DEVSERVER): agents + tests drive the game
    ml_log("[loader] done: %d native + %d Lua mod(s) from %smods\\", nn, nl, g_gamedir);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(h);
        g_t0 = GetTickCount();
        InitializeCriticalSection(&g_log_cs); g_log_cs_init = 1;   // before the first ml_log
        // our own path (we sit beside the exe as version.dll) -> the game dir.
        GetModuleFileNameA(h, g_gamedir, MAX_PATH); g_gamedir[MAX_PATH - 1] = 0;
        char *bs = strrchr(g_gamedir, '\\');
        if (bs) bs[1] = 0; else g_gamedir[0] = 0;
        _snprintf(g_logpath, MAX_PATH, "%soss_modloader.log", g_gamedir);
        crashlog_init(g_logpath);   // catch crashes from here on (a bad mod, a mis-RE'd offset, our hooks)

        char host[MAX_PATH] = ""; GetModuleFileNameA(NULL, host, MAX_PATH);
        char *hslash = strrchr(host, '\\'); const char *hbase = hslash ? hslash + 1 : host;
        // A SotES build = a known edition header (works packed or unpacked, any exe name) or the name.
        g_is_sotes = sym_guess_edition() >= 0 || istr(hbase, "sotes") != NULL;
        ml_log("[loader] %s %s — attach host=%s dir=%s sotes=%d edition(header)=%s", OSS_ML_NAME, OSS_ML_VERSION, host, g_gamedir,
               g_is_sotes, sym_guess_edition() >= 0 ? SYM_EDITIONS[sym_guess_edition()].tag : "unknown");

        // Come up if there's anything for us to do beside the exe: a mods\ folder, a recognized
        // game profile (built-in QoL — focus-keep, launcher dismiss, the overlay/UI — runs even
        // with zero mods), or an oss_loader.cfg.  A bare version.dll dropped next to some unrelated
        // app that also imports version.dll matches none of these and stays inert.
        char modsdir[MAX_PATH], cfgpath[MAX_PATH];
        _snprintf(modsdir, MAX_PATH, "%smods", g_gamedir);
        _snprintf(cfgpath, MAX_PATH, "%soss_loader.cfg", g_gamedir);
        DWORD ma = GetFileAttributesA(modsdir);
        int have_mods = (ma != INVALID_FILE_ATTRIBUTES) && (ma & FILE_ATTRIBUTE_DIRECTORY);
        int have_cfg  = GetFileAttributesA(cfgpath) != INVALID_FILE_ATTRIBUTES;
        if (have_mods || g_is_sotes || have_cfg) {
            config_load(g_gamedir);               // oss_loader.cfg + oss_mods.cfg
            profile_select(g_is_sotes);
            if (g_is_sotes) {
                gfx_boot_config();                // the display settings, once, for the boot screens and the presenter
                ddp_boot_config();
                ddp_boot_dpi();
                bootguard_init();
                exec_early_launcher();            // skip_launcher: the game's launcher dialog answered before it is shown
            }
            g_unknown = g_is_sotes && sym_guess_edition() < 0;
            bootui_attach(GetCurrentThreadId(), g_unknown || (have_mods && setup_any_pending()) || (g_is_sotes && bootguard_tripped()));
            CreateThread(NULL, 0, loader_thread, NULL, 0, NULL);
        } else {
            ml_log("[loader] not a known game, no mods\\, no cfg — nothing to do");
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        // reserved != NULL => process is terminating (skip cleanup — loader-lock unsafe);
        // reserved == NULL => explicit FreeLibrary unload (clean up).
        if (reserved == NULL) lh_shutdown();
    }
    return TRUE;
}

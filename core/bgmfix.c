// core/bgmfix.c — the game's music under Wine / Proton (Steam Deck).  See bgmfix.h.
//
// Retail plays BGM through DirectShow: the track's WMA resource (sotesw.dll, 46 tracks; SE sotesp.dll +2) is written
// to %TEMP%\lizXXXX.wma (port sound_dev.c 0x5bc150) and a CLSID_FilterGraph RenderFile()s it (0x5bab10), then
// IMediaControl Run / IMediaSeeking loops it (0x5bb9b0).  Proton has no WMA decoder (its gst-libav can't load:
// libavcodec.so.58 is not in the Steam runtime) and its media converter answers an unknown ASF file with a placeholder
// VIDEO stream (the SMPTE test pattern; shadercache/<appid>/placeholder-video-used).  So: (1) no music at all, and (2)
// quartz's video renderer opens a top-level 320x240 "ActiveMovie Window" on every track; gamescope focuses it, the
// game window never gets focus or input (the Deck's "launch, then bring the game to front by hand").
//
// Fix, under Wine only (bgmfix=auto; on / off force it):
//   - RenderFile of a .wma: FNV-1a-64 of the file's bytes → <gamedir>oss_bgm\<16 hex>.ogg (Vorbis, made once from the
//     user's own sotesw.dll / sotesp.dll by the launcher's setup with the system ffmpeg).  Present → the graph renders
//     the Ogg instead (Proton's GStreamer has ogg + vorbis; seeking / duration work as for the WMA).  Absent or failing
//     → the original file (as retail).
//   - After every RenderFile: IVideoWindow put_AutoShow(OAFALSE) + put_Visible(OAFALSE) — a placeholder video stream
//     never maps a window (audio-only graphs have no IVideoWindow's renderer: E_NOINTERFACE / no-op).
// Hooked: CoCreateInstance (combase / ole32) → the first CLSID_FilterGraph's IGraphBuilder::RenderFile (vtable slot 13,
// shared by every graph in quartz).
#include "bgmfix.h"
#include "config.h"
#include "loader_internal.h"
#include "MinHook.h"

#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

static const GUID CLSID_FilterGraph_ = { 0xe436ebb3, 0x524f, 0x11ce, { 0x9f, 0x53, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70 } };
static const GUID IID_IVideoWindow_  = { 0x56a868b4, 0x0ad4, 0x11ce, { 0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70 } };

typedef HRESULT (WINAPI *cci_t)(REFCLSID, LPUNKNOWN, DWORD, REFIID, LPVOID *);
typedef HRESULT (WINAPI *renderfile_t)(void *self, LPCWSTR file, LPCWSTR playlist);

static cci_t        o_cci;
static renderfile_t o_renderfile;
static void        *g_renderfile_target;
static volatile LONG g_hooked_rf;
static int          g_wine;
static bgmfix_info  g_i;

int bgmfix_under_wine(void) {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    return nt && GetProcAddress(nt, "wine_get_version") != NULL;
}

const bgmfix_info *bgmfix_status(void) { return &g_i; }

uint64_t bgmfix_hash_file(const wchar_t *path, int *ok) {
    *ok = 0;
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    uint64_t x = 0xcbf29ce484222325ull;
    static unsigned char buf[65536];   // the graph's RenderFile runs on the game's one music thread at a time
    DWORD n;
    while (ReadFile(h, buf, sizeof buf, &n, NULL) && n) {
        for (DWORD i = 0; i < n; i++) { x ^= buf[i]; x *= 0x100000001b3ull; }
        *ok = 1;
    }
    CloseHandle(h);
    return x;
}

static void hide_video(void *graph) {
    IUnknown *u = (IUnknown *)graph, *vw = NULL;
    if (SUCCEEDED(u->lpVtbl->QueryInterface(u, &IID_IVideoWindow_, (void **)&vw)) && vw) {
        // IVideoWindow vtable (control.h order): IUnknown 0-2, IDispatch 3-6, put_Caption 7, get_Caption 8, put_WindowStyle 9, get_WindowStyle 10,
        // put_WindowStyleEx 11, get_WindowStyleEx 12, put_AutoShow 13, get_AutoShow 14, put_WindowState 15,
        // get_WindowState 16, put_BackgroundPalette 17, get_BackgroundPalette 18, put_Visible 19, get_Visible 20.
        void **vt = *(void ***)vw;
        HRESULT (WINAPI *put_AutoShow)(void *, long) = (HRESULT (WINAPI *)(void *, long))vt[13];
        HRESULT (WINAPI *put_Visible)(void *, long)  = (HRESULT (WINAPI *)(void *, long))vt[19];
        HRESULT a = put_AutoShow(vw, 0), b = put_Visible(vw, 0);
        if (SUCCEEDED(a) || SUCCEEDED(b)) InterlockedIncrement(&g_i.windows_hidden);
        vw->lpVtbl->Release(vw);
    }
}

static HRESULT WINAPI h_renderfile(void *self, LPCWSTR file, LPCWSTR playlist) {
    HRESULT r = E_FAIL;
    int done = 0;
    size_t n = file ? wcslen(file) : 0;
    if (g_i.redirect && n > 4 && !_wcsicmp(file + n - 4, L".wma")) {
        int ok; uint64_t hsh = bgmfix_hash_file(file, &ok);
        if (ok) {
            wchar_t ogg[MAX_PATH];
            _snwprintf(ogg, MAX_PATH, L"%hsoss_bgm\\%08x%08x.ogg", g_gamedir, (unsigned)(hsh >> 32), (unsigned)hsh);
            ogg[MAX_PATH - 1] = 0;
            _snprintf(g_i.last_key, sizeof g_i.last_key, "%08x%08x", (unsigned)(hsh >> 32), (unsigned)hsh);
            if (GetFileAttributesW(ogg) != INVALID_FILE_ATTRIBUTES) {
                r = o_renderfile(self, ogg, playlist);
                if (SUCCEEDED(r)) { done = 1; InterlockedIncrement(&g_i.redirected); }
                else ml_log("[bgmfix] RenderFile(%s.ogg) failed 0x%08lx — playing the WMA", g_i.last_key, (unsigned long)r);
            } else {
                InterlockedIncrement(&g_i.missing);
                if (g_i.missing <= 3) ml_log("[bgmfix] no oss_bgm\\%s.ogg (run the launcher's setup) — playing the WMA", g_i.last_key);
            }
        }
    }
    if (!done) { r = o_renderfile(self, file, playlist); InterlockedIncrement(&g_i.passthrough); }
    if (g_i.hide) hide_video(self);
    _snprintf(g_i.last_file, sizeof g_i.last_file, "%ls", file ? file : L"");
    return r;
}

static HRESULT WINAPI h_cci(REFCLSID clsid, LPUNKNOWN outer, DWORD ctx, REFIID iid, LPVOID *out) {
    HRESULT r = o_cci(clsid, outer, ctx, iid, out);
    if (SUCCEEDED(r) && out && *out && !g_hooked_rf && IsEqualGUID(clsid, &CLSID_FilterGraph_)
        && InterlockedCompareExchange(&g_hooked_rf, 1, 0) == 0) {
        // Every interface of the graph that the game asks for first is IGraphBuilder (0x5bab10); get it explicitly.
        static const GUID IID_IGraphBuilder_ = { 0x56a868a9, 0x0ad4, 0x11ce, { 0xb0, 0x3a, 0x00, 0x20, 0xaf, 0x0b, 0xa7, 0x70 } };
        IUnknown *u = (IUnknown *)*out, *gb = NULL;
        if (SUCCEEDED(u->lpVtbl->QueryInterface(u, &IID_IGraphBuilder_, (void **)&gb)) && gb) {
            g_renderfile_target = (*(void ***)gb)[13];
            MH_STATUS s = MH_CreateHook(g_renderfile_target, (void *)h_renderfile, (void **)&o_renderfile);
            if (s == MH_OK) s = MH_EnableHook(g_renderfile_target);
            ml_log("[bgmfix] FilterGraph RenderFile hooked (%d) — redirect=%d hide=%d", s, g_i.redirect, g_i.hide);
            g_i.active = s == MH_OK;
            gb->lpVtbl->Release(gb);
        }
    }
    return r;
}

void bgmfix_early_init(void) {
    g_wine = bgmfix_under_wine();
    const char *m = config_get_str("bgmfix", "auto");
    int on = !_stricmp(m, "on") || !strcmp(m, "1") ? 1 : !_stricmp(m, "off") || !strcmp(m, "0") ? 0 : g_wine;
    if (!on) { ml_log("[bgmfix] off (bgmfix=%s, wine=%d)", m, g_wine); return; }
    g_i.redirect = config_get_bool("bgmfix_ogg", 1);
    g_i.hide = config_get_bool("bgmfix_hide_video", 1);
    MH_STATUS s = MH_Initialize();
    if (s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) { ml_log("[bgmfix] MH_Initialize failed (%d)", s); return; }
    HMODULE ole = LoadLibraryA("ole32.dll");
    void *t = ole ? (void *)GetProcAddress(ole, "CoCreateInstance") : NULL;   // forwards to combase under wine
    if (!t || MH_CreateHook(t, (void *)h_cci, (void **)&o_cci) != MH_OK || MH_EnableHook(t) != MH_OK) {
        ml_log("[bgmfix] CoCreateInstance hook failed");
        return;
    }
    char dir[MAX_PATH]; _snprintf(dir, MAX_PATH, "%soss_bgm", g_gamedir);
    DWORD a = GetFileAttributesA(dir);
    g_i.have_dir = a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    ml_log("[bgmfix] on (bgmfix=%s, wine=%d): oss_bgm\\ %s", m, g_wine, g_i.have_dir ? "present" : "MISSING (no music under Proton until the launcher's setup makes it)");
}

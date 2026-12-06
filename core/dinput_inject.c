// core/dinput_inject.c — scripted keyboard input through DirectInput itself.  See dinput_inject.h.
//
// SotES (every edition) reads the keyboard two ways per update (rhost rh_dinput.c, retail ZDI):
//   GetDeviceState(256)  — held LEVELS (movement, attack holds)
//   GetDeviceData(16-byte DIDEVICEOBJECTDATA) — buffered EDGES (menus, text advance)
// We find dinput's own implementation of those two methods through a probe keyboard device we
// create ourselves (same DLL, same class → same vtable entries as the game's device), MinHook the
// functions, and on the KEYBOARD device (the one polled with cb == 256) merge our scripted levels
// into the state and append synthesized edge records.  No game VAs: works on any build.  When the
// device is unacquired (no focus — always the case under a headless X server) the real call fails;
// while a script is active we answer DI_OK with the scripted input alone, so tests run unfocused.
#define DIRECTINPUT_VERSION 0x0700
#include "dinput_inject.h"
#include "executor.h"
#include "loader_internal.h"
#include "gfx.h"

#include <windows.h>
#include <dinput.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#include "MinHook.h"
#include "lua.h"
#include "lauxlib.h"

typedef HRESULT (WINAPI *gds_fn)(void *self, DWORD cb, void *buf);
typedef HRESULT (WINAPI *gdd_fn)(void *self, DWORD cbobj, void *rg, DWORD *inout, DWORD flags);
static gds_fn g_gds_orig;
static gdd_fn g_gdd_orig;
static void *g_kbd;                       // the game's keyboard device (seen with cb == 256)

// ── the script: a FIFO of segments (a key set held for n frames), plus persistent holds ──
#define MAXSEG 4096
typedef struct { uint8_t keys[8]; uint8_t nkeys; uint32_t frames; } seg_t;
static seg_t g_seg[MAXSEG];
static int g_sh, g_sn;                    // head, count
static uint8_t g_hold[256];               // persistent holds (input.hold / release)
static uint8_t g_auto[256];               // loader-owned holds (di_auto: e.g. the dialogue skip) — not cleared by input.clear
static uint8_t g_padk[256];               // padkeys: pad buttons held → keys (oss_loader.cfg padkeys=BACK:H,LS:M)
static uint8_t g_level[256], g_prev[256]; // this frame's scripted level, last frame's
static int g_active;                      // a script or hold is (or was this frame) driving input
static uint32_t g_seq;
typedef struct { DWORD ofs, data, ts, seq; } dod7;
static dod7 g_q[256];
static int g_qh, g_qn;
static long g_n_gds, g_n_gdd, g_n_inj;

static void enqueue(DWORD ofs, DWORD data) {
    if (g_qn == 256) { g_qh = (g_qh + 1) & 255; g_qn--; }
    dod7 *e = &g_q[(g_qh + g_qn) & 255];
    e->ofs = ofs; e->data = data; e->ts = gfx_game_clock(); e->seq = ++g_seq;   // ts: the GAME's clock (it drops events > 100 ms old by it)
    g_qn++;
}

// ── XInput pad: mod.input.gamepad() + padkeys ─────────────────────────────────────────────────────────────────────
// Retail reads pads through DirectInput (SE: an Xbox-style default layout; no right stick beyond spells 1-4, nothing on
// View / L3).  XInput sees Steam Input's virtual pad (the Deck's controls under Proton) and Xbox pads on Windows.
// Polled lazily once per frame, only when used (a mod calls gamepad() or padkeys is set).  An empty slot is slow to
// query natively: with no pad the slots are rescanned every 2 s.  (From ../recettear-mod-loader core/input.c.)
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } xpad_t;
typedef struct { DWORD packet; xpad_t pad; } xstate_t;
typedef DWORD (WINAPI *PFN_XGetState)(DWORD, xstate_t *);
static PFN_XGetState g_xget;
static int      g_xtried, g_xslot = -1, g_xok;
static uint32_t g_xframe = ~0u;
static DWORD    g_xscan;
static xpad_t   g_xpad;
static WORD     g_xprev, g_xpressed;
static struct { WORD mask; uint8_t dik; } g_pk[16];
static int g_npk;

static void xinput_poll(void) {
    uint32_t f = exec_frame();
    if (g_xframe == f) return;
    g_xframe = f;
    if (!g_xtried) {
        g_xtried = 1;
        static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        for (unsigned d = 0; d < sizeof dlls / sizeof *dlls && !g_xget; d++) {
            HMODULE x = LoadLibraryA(dlls[d]);
            if (x) g_xget = (PFN_XGetState)(void *)GetProcAddress(x, "XInputGetState");
            if (g_xget) ml_log("[input] gamepad: XInput via %s", dlls[d]);
        }
        if (!g_xget) ml_log("[input] gamepad: no XInput DLL");
    }
    g_xok = 0;
    if (!g_xget) return;
    xstate_t st;
    if (g_xslot >= 0 && g_xget((DWORD)g_xslot, &st) == 0) g_xok = 1;
    else {
        if (g_xslot >= 0) { ml_log("[input] gamepad: pad %d gone", g_xslot); g_xslot = -1; g_xscan = GetTickCount(); }
        else if (g_xscan && GetTickCount() - g_xscan < 2000) return;
        g_xscan = GetTickCount();
        for (int i = 0; i < 4 && !g_xok; i++)
            if (g_xget((DWORD)i, &st) == 0) { g_xslot = i; g_xok = 1; ml_log("[input] gamepad: pad %d", i); }
        if (!g_xok) return;
    }
    g_xpad = st.pad;
    g_xpressed = (WORD)(st.pad.buttons & ~g_xprev);
    g_xprev = st.pad.buttons;
}

static const struct { const char *n; int v; } XPAD[] = {
    { "UP", 0x1 }, { "DOWN", 0x2 }, { "LEFT", 0x4 }, { "RIGHT", 0x8 }, { "START", 0x10 }, { "BACK", 0x20 },
    { "LS", 0x40 }, { "RS", 0x80 }, { "LB", 0x100 }, { "RB", 0x200 }, { "A", 0x1000 }, { "B", 0x2000 },
    { "X", 0x4000 }, { "Y", 0x8000 } };
// letters / digits / F1..F12 / a few names → DIK
static int dik_of(const char *k) {
    static const char row1[] = "QWERTYUIOP", row2[] = "ASDFGHJKL", row3[] = "ZXCVBNM";
    if (!k[1]) {
        char c = (char)(k[0] & ~0x20);
        const char *p;
        if ((p = strchr(row1, c)) && c) return 0x10 + (int)(p - row1);
        if ((p = strchr(row2, c)) && c) return 0x1E + (int)(p - row2);
        if ((p = strchr(row3, c)) && c) return 0x2C + (int)(p - row3);
        if (k[0] >= '1' && k[0] <= '9') return 0x02 + k[0] - '1';
        if (k[0] == '0') return 0x0B;
    }
    if ((k[0] == 'F' || k[0] == 'f') && k[1] >= '1' && k[1] <= '9') {
        int n = atoi(k + 1);
        if (n >= 1 && n <= 10) return 0x3B + n - 1;
        if (n == 11) return 0x57;
        if (n == 12) return 0x58;
    }
    if (!_stricmp(k, "TAB")) return 0x0F;
    if (!_stricmp(k, "ENTER") || !_stricmp(k, "RETURN")) return 0x1C;
    if (!_stricmp(k, "SPACE")) return 0x39;
    if (!_stricmp(k, "ESC") || !_stricmp(k, "ESCAPE")) return 0x01;
    return 0;
}
// "BACK:H,LS:M" — a pad button held = that key held (through the same DirectInput layer as mod.input)
void di_set_padkeys(const char *spec) {
    g_npk = 0;
    if (!spec || !*spec) return;
    char buf[256]; lstrcpynA(buf, spec, sizeof buf);
    for (char *tok = strtok(buf, ", ;"); tok && g_npk < 16; tok = strtok(NULL, ", ;")) {
        char *c = strchr(tok, ':'); if (!c) c = strchr(tok, '=');
        if (!c) continue;
        *c = 0;
        int mask = 0, dik = dik_of(c + 1);
        for (unsigned i = 0; i < sizeof XPAD / sizeof XPAD[0]; i++) if (!_stricmp(tok, XPAD[i].n)) mask = XPAD[i].v;
        if (mask && dik) { g_pk[g_npk].mask = (WORD)mask; g_pk[g_npk].dik = (uint8_t)dik; g_npk++; }
        else ml_log("[input] padkeys: '%s:%s' not understood (buttons UP DOWN LEFT RIGHT START BACK LS RS LB RB A B X Y; keys A-Z 0-9 F1-F12 TAB ENTER SPACE ESC)", tok, c + 1);
    }
    ml_log("[input] padkeys: %d binding(s) from '%s'", g_npk, spec);
}

// ENGINE THREAD, once per frame (the frame hook): advance the script, latch levels, queue edges.
void di_frame(void) {
    memcpy(g_prev, g_level, 256);
    int any = 0;
    if (g_npk) {
        xinput_poll();
        memset(g_padk, 0, sizeof g_padk);
        if (g_xok) for (int i = 0; i < g_npk; i++) if (g_xpad.buttons & g_pk[i].mask) g_padk[g_pk[i].dik] = 0x80;
    }
    for (int i = 0; i < 256; i++) { g_level[i] = g_hold[i] | g_auto[i] | g_padk[i]; any |= g_level[i]; }
    if (g_sn) {
        seg_t *s = &g_seg[g_sh];
        for (int i = 0; i < s->nkeys; i++) g_level[s->keys[i]] = 0x80;
        any = 1;
        if (--s->frames == 0) { g_sh = (g_sh + 1) % MAXSEG; g_sn--; }
    }
    for (int k = 0; k < 256; k++)
        if ((g_level[k] ^ g_prev[k]) & 0x80) enqueue((DWORD)k, g_level[k] & 0x80);
    // stay "active" one extra frame after the script ends so the final releases are delivered
    static int tail;
    if (any) { g_active = 1; tail = 2; }
    else if (tail) { tail--; g_active = tail > 0 || g_qn > 0; }
    else g_active = g_qn > 0;
}

// Re-acquire: the game's keyboard is DISCL_FOREGROUND and it Acquires only on its activation messages.  If the window
// came to the front without one it handles (Steam relaunch, the launcher closing, the takeover restyling the window),
// every read fails NOTACQUIRED until the user Alt-Tabs.  So: a failed read while one of OUR windows is foreground =>
// Acquire it ourselves (throttled) and read again.
static DWORD g_reacq_t;
static int   g_n_reacq;
static HRESULT reacquire_read(void *self, DWORD cb, void *buf, HRESULT hr) {
    if (hr != DIERR_NOTACQUIRED && hr != DIERR_INPUTLOST) return hr;
    HWND fg = GetForegroundWindow(); DWORD pid = 0;
    if (!fg || (GetWindowThreadProcessId(fg, &pid), pid != GetCurrentProcessId())) return hr;   // not ours: correct to fail
    DWORD now = GetTickCount();
    if (now - g_reacq_t < 200) return hr;
    g_reacq_t = now;
    IDirectInputDevice7A *dev = (IDirectInputDevice7A *)self;
    if (FAILED(dev->lpVtbl->Acquire(dev))) return hr;
    if (g_n_reacq++ < 5) ml_log("[input] keyboard was not acquired while the game is in front — re-acquired (%d)", g_n_reacq);
    return g_gds_orig(self, cb, buf);
}

static volatile LONG g_capture;   // the UI owns the keyboard (a focused text field)
void di_set_capture(int on) { InterlockedExchange(&g_capture, on ? 1 : 0); }

static HRESULT WINAPI gds_hook(void *self, DWORD cb, void *buf) {
    HRESULT hr = g_gds_orig(self, cb, buf);
    if (cb != 256 || !buf) return hr;
    if (FAILED(hr)) hr = reacquire_read(self, cb, buf, hr);
    g_kbd = self;
    g_n_gds++;
    if (g_capture) { memset(buf, 0, 256); hr = DI_OK; }  // UI typing: no real key levels reach the game
    if (!g_active) return hr;
    if (FAILED(hr)) memset(buf, 0, 256);                 // unacquired: scripted input alone
    uint8_t *st = (uint8_t *)buf;
    for (int i = 0; i < 256; i++) st[i] |= g_level[i];
    g_n_inj++;
    return DI_OK;
}

static HRESULT WINAPI gdd_hook(void *self, DWORD cbobj, void *rg, DWORD *inout, DWORD flags) {
    if (self != g_kbd || !inout || cbobj < 16) return g_gdd_orig(self, cbobj, rg, inout, flags);
    DWORD cap = *inout;
    HRESULT hr = g_gdd_orig(self, cbobj, rg, inout, flags);
    g_n_gdd++;
    if (g_capture && SUCCEEDED(hr)) {                    // UI typing: drop the real buffered events
        if (!(flags & DIGDD_PEEK) && rg && *inout == cap && cap) {   // drain the rest so none surface later
            DWORD n; do { n = cap; if (FAILED(g_gdd_orig(self, cbobj, rg, &n, flags))) break; } while (n == cap);
        }
        *inout = 0;
    }
    if (!g_active && !g_qn) return hr;
    DWORD have = SUCCEEDED(hr) ? *inout : 0;
    int peek = (flags & DIGDD_PEEK) != 0;
    int qh = g_qh, qn = g_qn;
    while (qn && (!rg || have < cap)) {                  // rg == NULL: a "how many" flush query
        if (rg) {
            uint8_t *dst = (uint8_t *)rg + (size_t)have * cbobj;
            memset(dst, 0, cbobj);
            memcpy(dst, &g_q[qh], sizeof(dod7));
        }
        have++; qh = (qh + 1) & 255; qn--;
        if (!rg && cap != INFINITE && have >= cap) break;
    }
    if (!peek) { g_qh = qh; g_qn = qn; }
    *inout = have;
    return DI_OK;
}

int di_install(void) {
    HMODULE m = LoadLibraryA("dinput.dll");
    typedef HRESULT (WINAPI *create_fn)(HINSTANCE, DWORD, REFIID, void **, IUnknown *);
    create_fn create = m ? (create_fn)(void *)GetProcAddress(m, "DirectInputCreateEx") : NULL;
    if (!create) { ml_log("[input] dinput.dll / DirectInputCreateEx unavailable — injection off"); return 0; }
    IDirectInput7A *di = NULL;
    IDirectInputDevice7A *dev = NULL;
    if (FAILED(create(GetModuleHandleA(NULL), 0x700, &IID_IDirectInput7A, (void **)&di, NULL)) || !di) {
        ml_log("[input] DirectInputCreateEx failed — injection off"); return 0;
    }
    if (FAILED(di->lpVtbl->CreateDeviceEx(di, &GUID_SysKeyboard, &IID_IDirectInputDevice7A, (void **)&dev, NULL)) || !dev) {
        di->lpVtbl->Release(di); ml_log("[input] probe keyboard CreateDeviceEx failed — injection off"); return 0;
    }
    void *gds = (void *)dev->lpVtbl->GetDeviceState, *gdd = (void *)dev->lpVtbl->GetDeviceData;
    dev->lpVtbl->Release(dev);
    di->lpVtbl->Release(di);
    MH_STATUS s1 = MH_CreateHook(gds, (LPVOID)gds_hook, (LPVOID *)&g_gds_orig);
    MH_STATUS s2 = MH_CreateHook(gdd, (LPVOID)gdd_hook, (LPVOID *)&g_gdd_orig);
    if (s1 != MH_OK || s2 != MH_OK || MH_EnableHook(gds) != MH_OK || MH_EnableHook(gdd) != MH_OK) {
        ml_log("[input] hooking dinput GetDeviceState/Data failed (%d/%d) — injection off", s1, s2); return 0;
    }
    ml_log("[input] keyboard injection armed (dinput GetDeviceState %p / GetDeviceData %p)", gds, gdd);
    return 1;
}

void di_auto(uint8_t dik, int on) { g_auto[dik] = on ? 0x80 : 0; }

// ── Lua: mod.input ───────────────────────────────────────────────────────────
// input.push({dik...}, frames)   append a segment (an empty list = hold nothing)
// input.hold(dik) / input.release(dik) / input.clear()
// input.pending() -> frames of script left;  input.stats() -> { gds=, gdd=, injected=, kbd= }
static int l_push(lua_State *L) {
    luaL_checktype(L, 1, LUA_TTABLE);
    uint32_t n = (uint32_t)luaL_optnumber(L, 2, 1);
    if (!n) return 0;
    if (g_sn == MAXSEG) return luaL_error(L, "input script full (%d segments)", MAXSEG);
    seg_t *s = &g_seg[(g_sh + g_sn) % MAXSEG];
    memset(s, 0, sizeof *s);
    int len = (int)lua_objlen(L, 1);
    for (int i = 1; i <= len && s->nkeys < 8; i++) {
        lua_rawgeti(L, 1, i);
        s->keys[s->nkeys++] = (uint8_t)lua_tointeger(L, -1);
        lua_pop(L, 1);
    }
    s->frames = n;
    g_sn++;
    return 0;
}
static int l_hold(lua_State *L)    { g_hold[(uint8_t)luaL_checkinteger(L, 1)] = 0x80; return 0; }
static int l_release(lua_State *L) { g_hold[(uint8_t)luaL_checkinteger(L, 1)] = 0; return 0; }
static int l_clear(lua_State *L)   { (void)L; g_sn = 0; memset(g_hold, 0, 256); return 0; }
static int l_pending(lua_State *L) {
    uint32_t f = 0;
    for (int i = 0; i < g_sn; i++) f += g_seg[(g_sh + i) % MAXSEG].frames;
    lua_pushnumber(L, f);
    return 1;
}
static int l_stats(lua_State *L) {
    lua_newtable(L);
    lua_pushnumber(L, g_n_gds); lua_setfield(L, -2, "gds");
    lua_pushnumber(L, g_n_gdd); lua_setfield(L, -2, "gdd");
    lua_pushnumber(L, g_n_inj); lua_setfield(L, -2, "injected");
    lua_pushboolean(L, g_kbd != NULL); lua_setfield(L, -2, "kbd");
    lua_pushboolean(L, g_capture != 0); lua_setfield(L, -2, "captured");
    lua_pushnumber(L, g_n_reacq); lua_setfield(L, -2, "reacquired");   // a UI text field owns the keyboard
    return 1;
}
static void stick(lua_State *L, int x, int y, int dz, const char *nx, const char *ny) {
    double fx = x / 32767.0, fy = y / 32767.0, m = sqrt(fx * fx + fy * fy), d = dz / 32767.0;
    if (m <= d) fx = fy = 0;
    else { double k = (m > 1 ? 1 : m) - d; k /= (1 - d) * m; fx *= k; fy *= k; }
    lua_pushnumber(L, fx); lua_setfield(L, -2, nx);
    lua_pushnumber(L, fy); lua_setfield(L, -2, ny);
}
static double trig(int v) { return v <= 30 ? 0 : (v - 30) / 225.0; }
// mod.input.gamepad() -> nil (no XInput pad) | {lx, ly, rx, ry (-1..1, up = +), lt, rt (0..1), buttons, pressed (went
// down this frame; bits = mod.input.XPAD), slot}
static int l_gamepad(lua_State *L) {
    xinput_poll();
    if (!g_xok) { lua_pushnil(L); return 1; }
    lua_createtable(L, 0, 9);
    stick(L, g_xpad.lx, g_xpad.ly, 7849, "lx", "ly");
    stick(L, g_xpad.rx, g_xpad.ry, 8689, "rx", "ry");
    lua_pushnumber(L, trig(g_xpad.lt)); lua_setfield(L, -2, "lt");
    lua_pushnumber(L, trig(g_xpad.rt)); lua_setfield(L, -2, "rt");
    lua_pushinteger(L, g_xpad.buttons); lua_setfield(L, -2, "buttons");
    lua_pushinteger(L, g_xpressed); lua_setfield(L, -2, "pressed");
    lua_pushinteger(L, g_xslot); lua_setfield(L, -2, "slot");
    return 1;
}
void di_push_lua(lua_State *L) {
    lua_newtable(L);
    lua_pushcfunction(L, l_gamepad); lua_setfield(L, -2, "gamepad");
    lua_newtable(L);
    for (unsigned i = 0; i < sizeof XPAD / sizeof XPAD[0]; i++) { lua_pushinteger(L, XPAD[i].v); lua_setfield(L, -2, XPAD[i].n); }
    lua_setfield(L, -2, "XPAD");
    lua_pushcfunction(L, l_push);    lua_setfield(L, -2, "push");
    lua_pushcfunction(L, l_hold);    lua_setfield(L, -2, "hold");
    lua_pushcfunction(L, l_release); lua_setfield(L, -2, "release");
    lua_pushcfunction(L, l_clear);   lua_setfield(L, -2, "clear");
    lua_pushcfunction(L, l_pending); lua_setfield(L, -2, "pending");
    lua_pushcfunction(L, l_stats);   lua_setfield(L, -2, "stats");
}

// core/bootui.c — the loading screen, the first-time mod setup screens and the recovery screen, drawn in the game's own
// window.  See bootui.h for the model.  Ported from the Recettear loader.  Look: the launcher's Game Mode screen
// (launcher/gui/src/gamemode.rs): dark indigo, gold accents, big rows, a gold frame on the focused row; laid out for
// 1280×800 and scaled.
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include "MinHook.h"

#include "bootui.h"
#include "bootguard.h"
#include "loader_internal.h"
#include "config.h"
#include "profile.h"
#include "executor.h"
#include "syms.h"
#include "ddraw_present.h"

#define C_BG    RGB(20, 18, 40)
#define C_ROW   RGB(38, 35, 66)
#define C_ROWA  RGB(74, 62, 104)
#define C_WARNB RGB(62, 36, 38)
#define C_GOLD  RGB(243, 214, 140)
#define C_TEXT  RGB(232, 230, 240)
#define C_DIM   RGB(160, 156, 180)
#define C_WARN  RGB(230, 160, 70)
#define C_TRACK RGB(50, 46, 84)
#define WM_BOOT_RESHAPE (WM_APP + 0x5b02)

enum { SCR_LOAD, SCR_ASK, SCR_PROG, SCR_NOTE, SCR_RECOVER };
#define MAXBTN 4
#define MAXFONT 48

typedef struct { RECT r; int id; } Btn;

// Shared by the game's main thread (window procedure, pump, the first frame's status lines), the loader thread
// (questions, progress) and the ticker: everything below `cs` is touched under it.
static struct {
    DWORD   t0, main_tid;
    uintptr_t exe_lo, exe_hi;
    int     attached, questions;
    HANDLE  ev_window, ev_ready, ev_answer;
    HWND    hwnd;
    WNDPROC orig;
    CRITICAL_SECTION cs;
    volatile LONG on;               // a screen is up (until the first frame)
    volatile LONG hold;             // the main thread pumps for us: no message reaches the game's procedure
    int     lock_shape;             // refuse the game's own restyle / resize of the window
    int     splash;                 // bootscreen=1
    int     screen;
    // canvas
    HDC     mdc;
    HBITMAP dib;
    HGDIOBJ old;
    int     w, h;
    double  s;                      // layout scale (1 = 1280×800)
    struct { int px, bold; HFONT f; } font[MAXFONT];
    int     nfont;
    const char *face;
    // loading
    char    status[200];
    int     anim;
    // questions
    BootAsk ask;
    const char *note_head;          // the small line above the title
    char    note_title[300], note_body[1400];
    int     rec_fails;
    char    rec_stage[200];
    char    prog_title[200], prog_text[260];
    double  prog_frac;
    DWORD   prog_last;
    Btn     btn[MAXBTN];
    int     nbtn, focus, down, result, modal;
    DWORD   modal_t0;
} B;
#define LOCK   EnterCriticalSection(&B.cs)
#define UNLOCK LeaveCriticalSection(&B.cs)

// ── clock / log ──────────────────────────────────────────────────────────────────────────────────────────
void bootui_mark(const char *fmt, ...) {
    char b[300];
    va_list ap; va_start(ap, fmt); _vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    b[sizeof b - 1] = 0;
    ml_log("[boot] +%lu ms: %s", (unsigned long)(GetTickCount() - B.t0), b);
}
int bootui_active(void) { return B.on != 0; }

// ── canvas ───────────────────────────────────────────────────────────────────────────────────────────────
static void fonts_drop(void) {
    for (int i = 0; i < B.nfont; i++) DeleteObject(B.font[i].f);
    B.nfont = 0;
}
static void canvas_free(void) {
    fonts_drop();
    if (B.mdc) { SelectObject(B.mdc, B.old); DeleteDC(B.mdc); B.mdc = NULL; }
    if (B.dib) { DeleteObject(B.dib); B.dib = NULL; }
    B.w = B.h = 0;
}
static int canvas(int w, int h) {
    if (w <= 0 || h <= 0) return 0;
    if (B.mdc && B.w == w && B.h == h) return 1;
    canvas_free();
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader;
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HDC sdc = GetDC(NULL);
    B.mdc = CreateCompatibleDC(sdc);
    B.dib = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, sdc);
    if (!B.mdc || !B.dib || !bits) { canvas_free(); return 0; }
    B.old = SelectObject(B.mdc, B.dib);
    B.w = w; B.h = h;
    double sx = w / 1280.0, sy = h / 800.0;
    B.s = sx < sy ? sx : sy;
    if (B.s < 0.4) B.s = 0.4;
    SetBkMode(B.mdc, TRANSPARENT);
    return 1;
}
static int S(double v) { return (int)(v * B.s + 0.5); }

// The face: a clean UI face the system has (Wine / Proton: its Tahoma, else whatever stands in for Arial).
static int face_exists(const char *face) {
    HFONT f = CreateFontA(-20, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    if (!f) return 0;
    char got[LF_FACESIZE] = "";
    HGDIOBJ o = SelectObject(B.mdc, f);
    GetTextFaceA(B.mdc, sizeof got, got);
    SelectObject(B.mdc, o);
    DeleteObject(f);
    return _stricmp(got, face) == 0;
}
static HFONT font(double px, int bold) {
    int p = S(px);
    if (p < 9) p = 9;
    for (int i = 0; i < B.nfont; i++) if (B.font[i].px == p && B.font[i].bold == bold) return B.font[i].f;
    if (!B.face) {
        static const char *try[] = { "Segoe UI", "Tahoma", "Verdana", "Arial" };
        for (unsigned i = 0; i < sizeof try / sizeof *try && !B.face; i++) if (face_exists(try[i])) B.face = try[i];
        if (!B.face) B.face = "Arial";
        ml_log("[boot] screen face: %s", B.face);
    }
    HFONT f = CreateFontA(-p, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS,
                          ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, B.face);
    if (B.nfont < MAXFONT) { B.font[B.nfont].px = p; B.font[B.nfont].bold = bold; B.font[B.nfont].f = f; B.nfont++; }
    return f;
}

static WCHAR *widen(const char *s) {                       // UTF-8 → UTF-16 (caller frees)
    int n = MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, NULL, 0);
    WCHAR *w = (WCHAR *)malloc(sizeof(WCHAR) * (size_t)(n > 0 ? n : 1));
    if (!w) return NULL;
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, w, n); else w[0] = 0;
    return w;
}
// Draw (or, draw = 0, only measure) text in the box [x, x+w) from y down; returns its height.
static int text(int draw, int x, int y, int w, const char *s, double px, int bold, COLORREF c, UINT flags) {
    WCHAR *ws = widen(s);
    if (!ws) return 0;
    HGDIOBJ o = SelectObject(B.mdc, font(px, bold));
    RECT r = { x, y, x + w, y + 4000 };
    RECT m = r;
    DrawTextW(B.mdc, ws, -1, &m, flags | DT_NOPREFIX | DT_CALCRECT);
    int hgt = m.bottom - m.top;
    if (draw) {
        SetTextColor(B.mdc, c);
        r.bottom = y + hgt;
        DrawTextW(B.mdc, ws, -1, &r, flags | DT_NOPREFIX);
    }
    SelectObject(B.mdc, o);
    free(ws);
    return hgt;
}
static void fill(const RECT *r, COLORREF c) {
    HBRUSH b = CreateSolidBrush(c);
    FillRect(B.mdc, r, b);
    DeleteObject(b);
}
static void round_rect(const RECT *r, int rad, COLORREF fillc, COLORREF edge, int edge_w) {
    HBRUSH b = CreateSolidBrush(fillc);
    HPEN p = edge_w > 0 ? CreatePen(PS_INSIDEFRAME, edge_w, edge) : CreatePen(PS_SOLID, 1, fillc);
    HGDIOBJ ob = SelectObject(B.mdc, b), op = SelectObject(B.mdc, p);
    RoundRect(B.mdc, r->left, r->top, r->right, r->bottom, rad * 2, rad * 2);
    SelectObject(B.mdc, ob); SelectObject(B.mdc, op);
    DeleteObject(b); DeleteObject(p);
}

// ── screens ──────────────────────────────────────────────────────────────────────────────────────────────
static void draw_footer(void) {
    int m = S(28), fh = S(22);
    char v[120];
    _snprintf(v, sizeof v, "%s %s", OSS_ML_NAME, OSS_ML_VERSION); v[sizeof v - 1] = 0;
    text(1, m, B.h - m - fh, B.w / 2 - m, v, 16, 0, C_DIM, DT_LEFT | DT_SINGLELINE);
}
static void draw_load(void) {
    int cy = B.h * 42 / 100;
    text(1, 0, cy - S(60), B.w, OSS_ML_NAME, 46, 1, C_GOLD, DT_CENTER | DT_SINGLELINE);
    text(1, S(40), cy + S(8), B.w - S(80), B.status[0] ? B.status : "Starting\xe2\x80\xa6", 22, 0, C_TEXT,
         DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    int n = 5, d = S(12), gap = S(26), x0 = (B.w - ((n - 1) * gap + d)) / 2, y = cy + S(62);
    for (int i = 0; i < n; i++) {
        RECT r = { x0 + i * gap, y, x0 + i * gap + d, y + d };
        round_rect(&r, d / 2, i == B.anim % n ? C_GOLD : C_ROWA, 0, 0);
    }
    draw_footer();
    text(1, B.w / 2, B.h - S(28) - S(22), B.w / 2 - S(28), "Hold L1 or Shift while the game starts to play without mods",
         16, 0, C_DIM, DT_RIGHT | DT_SINGLELINE | DT_END_ELLIPSIS);
}

// one big row button; returns its height
static int row_btn(int draw, int idx, int id, int x, int y, int w, const char *label, const char *sub, int accent) {
    int h = S(64);
    if (draw) {
        RECT r = { x, y, x + w, y + h };
        if (idx < MAXBTN) { B.btn[idx].r = r; B.btn[idx].id = id; if (B.nbtn < idx + 1) B.nbtn = idx + 1; }
        int foc = B.focus == idx;
        if (foc) {
            RECT o = { r.left - S(4), r.top - S(4), r.right + S(4), r.bottom + S(4) };
            round_rect(&o, S(13), C_GOLD, 0, 0);
        }
        round_rect(&r, S(10), accent ? C_ROWA : C_ROW, 0, 0);
        HGDIOBJ o = SelectObject(B.mdc, font(26, 0));
        WCHAR *wl = widen(label);
        SIZE sz = { 0, 0 };
        if (wl) GetTextExtentPoint32W(B.mdc, wl, lstrlenW(wl), &sz);
        SelectObject(B.mdc, o);
        free(wl);
        text(1, x + S(22), y + (h - S(34)) / 2, w - S(44), label, 26, 0, accent ? C_GOLD : C_TEXT, DT_LEFT | DT_SINGLELINE);
        if (sub) text(1, x + S(22) + sz.cx + S(18), y + (h - S(24)) / 2, w - S(62) - sz.cx, sub, 18, 0, C_DIM,
                      DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    return h;
}
// a card: optional heading + wrapped body
static int card(int draw, int x, int y, int w, const char *head, COLORREF headc, int head_bold, const char *body, double px,
                COLORREF bg) {
    int pad = S(18);
    int hh = head ? text(0, x + pad, y, w - 2 * pad, head, 17, head_bold, 0, DT_LEFT | DT_SINGLELINE) + S(6) : 0;
    int bh = text(0, x + pad, y, w - 2 * pad, body, px, 0, 0, DT_LEFT | DT_WORDBREAK);
    int h = pad + hh + bh + pad;
    if (draw) {
        RECT r = { x, y, x + w, y + h };
        round_rect(&r, S(10), bg, 0, 0);
        if (head) text(1, x + pad, y + pad, w - 2 * pad, head, 17, head_bold, headc, DT_LEFT | DT_SINGLELINE);
        text(1, x + pad, y + pad + hh, w - 2 * pad, body, px, 0, C_TEXT, DT_LEFT | DT_WORDBREAK);
    }
    return h;
}
static const char *HINT = "D-pad / arrow keys: move      A / Enter: choose      B / Esc: not now      Mouse or touch: click";

// The consent screen.  f scales the body text (shrunk until the column fits the window).
static int ask_layout(int draw, int y0, double f) {
    const BootAsk *q = &B.ask;
    int W = S(1000);
    if (W > B.w - S(80)) W = B.w - S(80);
    int x = (B.w - W) / 2, y = y0;
    char line[700];
    y += text(draw, x, y, W, "FIRST-TIME MOD SETUP", 17, 1, C_GOLD, DT_LEFT | DT_SINGLELINE) + S(6);
    _snprintf(line, sizeof line, "\xe2\x80\x9c%s\xe2\x80\x9d needs a one-time setup before it can be used", q->title);
    line[sizeof line - 1] = 0;
    y += text(draw, x, y, W, line, 32 * (f < 0.8 ? 0.8 : f), 1, C_TEXT, DT_LEFT | DT_WORDBREAK) + S(6);
    _snprintf(line, sizeof line, "%s%s%s%s%s      %s", q->id, q->version[0] ? " " : "", q->version, q->authors[0] ? "  by " : "",
              q->authors, q->folder);
    line[sizeof line - 1] = 0;
    y += text(draw, x, y, W, line, 16, 0, C_DIM, DT_LEFT | DT_SINGLELINE | DT_PATH_ELLIPSIS) + S(16);
    y += card(draw, x, y, W, "What the mod says its setup does", C_DIM, 0, q->summary, 20 * f, C_ROW) + S(12);
    y += card(draw, x, y, W, "Security warning", C_WARN, 1,
              "Mods are programs. This setup, and the mod itself, run with the same access to your files and your computer "
              "as the game. The mod loader cannot check what a mod really does. Continue only if you trust this mod and the "
              "place you got it from.", 18 * f, C_WARNB) + S(20);
    y += row_btn(draw, 0, BOOT_RUN, x, y, W, "Run the setup", "then start the game with this mod", 1) + S(12);
    y += row_btn(draw, 1, BOOT_LATER, x, y, W, "Not now", "start without this mod; you are asked again next time", 0) + S(12);
    y += row_btn(draw, 2, BOOT_NEVER, x, y, W, "Turn this mod off", "don't ask again; the launcher's mod list turns it back on", 0) + S(16);
    y += text(draw, x, y, W, HINT, 15, 0, C_DIM, DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    return y - y0;
}
static void draw_ask(void) {
    double f = 1.0;
    int hgt = ask_layout(0, 0, f);
    for (int i = 0; i < 8 && hgt > B.h - S(48); i++) { f *= 0.9; hgt = ask_layout(0, 0, f); }
    int y0 = (B.h - hgt) / 2;
    if (y0 < S(16)) y0 = S(16);
    B.nbtn = 0;
    ask_layout(1, y0, f);
}
static int note_layout(int draw, int y0) {
    int W = S(900);
    if (W > B.w - S(80)) W = B.w - S(80);
    int x = (B.w - W) / 2, y = y0;
    y += text(draw, x, y, W, B.note_head, 17, 1, C_WARN, DT_LEFT | DT_SINGLELINE) + S(6);
    y += text(draw, x, y, W, B.note_title, 30, 1, C_TEXT, DT_LEFT | DT_WORDBREAK) + S(16);
    y += card(draw, x, y, W, NULL, 0, 0, B.note_body, 19, C_ROW) + S(20);
    y += row_btn(draw, 0, 0, x, y, W, "OK", "start the game", 1) + S(16);
    y += text(draw, x, y, W, "A / Enter / click: continue", 15, 0, C_DIM, DT_CENTER | DT_SINGLELINE);
    return y - y0;
}
static void draw_note(void) {
    int hgt = note_layout(0, 0), y0 = (B.h - hgt) / 2;
    if (y0 < S(16)) y0 = S(16);
    B.nbtn = 0;
    note_layout(1, y0);
}
static void draw_prog(void) {
    int W = S(900);
    if (W > B.w - S(80)) W = B.w - S(80);
    int x = (B.w - W) / 2, y = B.h * 34 / 100;
    y += text(1, x, y, W, "FIRST-TIME MOD SETUP", 17, 1, C_GOLD, DT_LEFT | DT_SINGLELINE) + S(6);
    y += text(1, x, y, W, B.prog_title, 30, 1, C_TEXT, DT_LEFT | DT_WORDBREAK) + S(4);
    y += text(1, x, y, W, "One time only. The game starts when this is done.", 18, 0, C_DIM, DT_LEFT | DT_SINGLELINE) + S(20);
    RECT bar = { x, y, x + W, y + S(26) };
    round_rect(&bar, S(13), C_TRACK, 0, 0);
    double fr = B.prog_frac < 0 ? 0 : B.prog_frac > 1 ? 1 : B.prog_frac;
    int fw = (int)((W - S(6)) * fr);
    if (fw >= S(20)) {
        RECT fl = { x + S(3), y + S(3), x + S(3) + fw, y + S(23) };
        round_rect(&fl, S(10), C_GOLD, 0, 0);
    }
    y += S(26) + S(14);
    char pct[16];
    _snprintf(pct, sizeof pct, "%d%%", (int)(fr * 100 + 0.5));
    text(1, x, y, W, pct, 18, 0, C_TEXT, DT_RIGHT | DT_SINGLELINE);
    text(1, x, y, W - S(70), B.prog_text, 18, 0, C_DIM, DT_LEFT | DT_SINGLELINE | DT_PATH_ELLIPSIS);
    draw_footer();
}
static int recover_layout(int draw, int y0) {
    int W = S(1000);
    if (W > B.w - S(80)) W = B.w - S(80);
    int x = (B.w - W) / 2, y = y0;
    char line[500];
    y += text(draw, x, y, W, "THE GAME DIDN'T FINISH STARTING", 17, 1, C_WARN, DT_LEFT | DT_SINGLELINE) + S(6);
    _snprintf(line, sizeof line, "The last %d starts stopped before the title screen", B.rec_fails); line[sizeof line - 1] = 0;
    y += text(draw, x, y, W, line, 32, 1, C_TEXT, DT_LEFT | DT_WORDBREAK) + S(14);
    _snprintf(line, sizeof line, "%s%s%sYour saves are not touched by any of these.", B.rec_stage[0] ? "It stopped at: " : "", B.rec_stage,
              B.rec_stage[0] ? "\n" : "");
    line[sizeof line - 1] = 0;
    y += card(draw, x, y, W, NULL, 0, 0, line, 20, C_ROW) + S(20);
    y += row_btn(draw, 0, BOOT_NOMODS, x, y, W, "Start without mods", "just this time", 1) + S(12);
    y += row_btn(draw, 1, BOOT_RESET, x, y, W, "Reset the loader's settings", "display and loader settings back to the recommended ones; mods stay", 0) + S(12);
    y += row_btn(draw, 2, BOOT_RETRY, x, y, W, "Try again", "start as it is", 0) + S(16);
    y += text(draw, x, y, W, "D-pad / arrow keys: move      A / Enter: choose      Mouse or touch: click", 15, 0, C_DIM,
              DT_CENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    return y - y0;
}
static void draw_recover(void) {
    int hgt = recover_layout(0, 0), y0 = (B.h - hgt) / 2;
    if (y0 < S(16)) y0 = S(16);
    B.nbtn = 0;
    recover_layout(1, y0);
}
static void render(void) {
    if (!B.mdc) return;
    if (B.nfont > MAXFONT - 12) fonts_drop();
    RECT all = { 0, 0, B.w, B.h };
    fill(&all, C_BG);
    switch (B.screen) {
    case SCR_ASK:     draw_ask(); break;
    case SCR_NOTE:    draw_note(); break;
    case SCR_PROG:    draw_prog(); break;
    case SCR_RECOVER: draw_recover(); break;
    default:          draw_load(); break;
    }
    GdiFlush();
}
// Draw the current screen and put it in the window (any thread: GetDC + BitBlt send no messages).
static void show(void) {
    LOCK;
    RECT c;
    if (B.on && B.hwnd && (B.splash || B.screen != SCR_LOAD) && GetClientRect(B.hwnd, &c) && canvas(c.right - c.left, c.bottom - c.top)) {
        render();
        HDC dc = GetDC(B.hwnd);
        if (dc) { BitBlt(dc, 0, 0, B.w, B.h, B.mdc, 0, 0, SRCCOPY); ReleaseDC(B.hwnd, dc); }
    }
    UNLOCK;
}

// ── the window ───────────────────────────────────────────────────────────────────────────────────────────
static int hit(int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < B.nbtn; i++) if (PtInRect(&B.btn[i].r, p)) return i;
    return -1;
}
static void set_focus(int f) {
    LOCK;
    if (f < 0) f = 0;
    if (f >= B.nbtn) f = B.nbtn - 1;
    int ch = B.nbtn > 0 && f != B.focus;
    if (ch) B.focus = f;
    UNLOCK;
    if (ch) show();
}
// A press meant for what was on screen before (Steam's "Play English?", a double click) must not answer a question the
// player hasn't seen yet: nothing counts in its first half second.
#define GRACE_MS 500
static void answer(int r) { LOCK; if (B.modal && B.result < 0 && GetTickCount() - B.modal_t0 >= GRACE_MS) { B.result = r; SetEvent(B.ev_answer); } UNLOCK; }
static void choose(int idx) { LOCK; int ok = idx >= 0 && idx < B.nbtn, id = ok ? B.btn[idx].id : 0; UNLOCK; if (ok) answer(id); }

static LRESULT CALLBACK boot_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (!B.on) return CallWindowProcA(B.orig, h, m, w, l);
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_PAINT:
        if (!B.splash && B.screen == SCR_LOAD) break;
        ValidateRect(h, NULL);
        show();
        return 0;
    case WM_STYLECHANGING:
        if (B.lock_shape) ((STYLESTRUCT *)l)->styleNew = ((STYLESTRUCT *)l)->styleOld;
        return 0;
    case WM_WINDOWPOSCHANGING:
        if (B.lock_shape) { ((WINDOWPOS *)l)->flags |= SWP_NOMOVE | SWP_NOSIZE; return 0; }
        break;
    case WM_SIZE:
        show();
        break;
    case WM_BOOT_RESHAPE:
        B.lock_shape = 0;
        B.lock_shape = ddp_boot_shape(h);
        show();
        return 0;
    }
    if (!B.hold) return CallWindowProcA(B.orig, h, m, w, l);
    // the main thread pumps for us: nothing goes to the game's procedure (its state isn't set up yet)
    switch (m) {
    case WM_CLOSE:
        if (B.screen == SCR_PROG) return 0;                        // a running setup step: a half-run is just redone
        ml_log("[boot] the window was closed while starting — quit");
        bootguard_clean();
        TerminateProcess(GetCurrentProcess(), 0);                  // nothing of the game runs yet
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) { SetCursor(LoadCursorA(NULL, (LPCSTR)(B.modal ? IDC_ARROW : IDC_APPSTARTING))); return TRUE; }
        break;
    case WM_MOUSEMOVE: {
        LOCK; int i = B.modal ? hit((short)LOWORD(l), (short)HIWORD(l)) : -1; UNLOCK;
        if (i >= 0) set_focus(i);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        LOCK; int i = B.modal ? hit((short)LOWORD(l), (short)HIWORD(l)) : -1; B.down = i; UNLOCK;
        if (i >= 0) set_focus(i);
        return 0;
    }
    case WM_LBUTTONUP: {
        LOCK; int i = B.modal ? hit((short)LOWORD(l), (short)HIWORD(l)) : -1, d = B.down; B.down = -1; UNLOCK;
        if (i >= 0 && i == d) choose(i);
        return 0;
    }
    case WM_KEYDOWN: {
        int held = (l & (1 << 30)) != 0;                           // down before this screen opened / auto-repeat
        if (!B.modal) return 0;
        switch (w) {
        case VK_UP: case VK_LEFT:                 set_focus(B.focus - 1); break;
        case VK_DOWN: case VK_RIGHT: case VK_TAB: set_focus(B.focus + 1); break;
        case VK_RETURN: case VK_SPACE:            if (!held) choose(B.focus); break;
        case VK_ESCAPE: case VK_BACK:             if (!held) answer(0); break;
        case 'Y':                                 if (!held && B.screen == SCR_ASK) answer(BOOT_RUN); break;
        case 'N':                                 if (!held && B.screen == SCR_ASK) answer(0); break;
        }
        return 0;
    }
    }
    return DefWindowProcA(h, m, w, l);
}

static DWORD WINAPI ticker(void *unused) {
    (void)unused;
    while (B.on) {
        Sleep(120);
        if (B.screen != SCR_LOAD || !B.splash) continue;
        B.anim++;
        show();
    }
    return 0;
}

static void pump(void) {
    MSG msg;
    while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { PostQuitMessage((int)msg.wParam); B.hold = 0; return; }
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}
static int is_set(HANDLE h) { return WaitForSingleObject(h, 0) == WAIT_OBJECT_0; }

// The game's main thread, its window just created (hidden, 100x100).
static void on_window(HWND h) {
    B.hwnd = h;
    bootguard_starting();
    B.splash = config_get_bool("bootscreen", 1);
    int plain = config_get_bool("windowed", 1) && config_get_bool("skip_launcher", 1);   // else a DirectDraw exclusive mode may follow
    if (!B.splash && !B.questions) { exec_set_window(h); SetEvent(B.ev_window); bootui_mark("game window (no loading screen)"); return; }
    if (!plain && !B.questions) { B.splash = 0; exec_set_window(h); SetEvent(B.ev_window); bootui_mark("game window (the game's own fullscreen: no loading screen)"); return; }
    B.on = 1; B.hold = 1; B.down = -1; B.screen = SCR_LOAD;
    if (!B.status[0]) _snprintf(B.status, sizeof B.status, "Starting\xe2\x80\xa6");
    B.orig = (WNDPROC)(LONG_PTR)SetWindowLongA(h, GWL_WNDPROC, (LONG)(LONG_PTR)boot_proc);
    exec_set_window(h);                                            // the frame hook's bootstrap goes on (its own thread; it subclasses on top of us)
    // A window that doesn't answer for 5 s is replaced by Windows' washed-out "not responding" copy, and the game loads
    // without pumping messages.
    HMODULE u = GetModuleHandleA("user32.dll");
    void (WINAPI *noghost)(void) = u ? (void (WINAPI *)(void))(void *)GetProcAddress(u, "DisableProcessWindowsGhosting") : NULL;
    if (noghost) noghost();
    int shaped = sym_guess_edition() >= 0 && ddp_boot_shape(h);    // an unknown build keeps the game's own window
    if (!shaped) {                                                 // the game's own window: 640x480, centred (what it does itself next)
        RECT r = { 0, 0, 640, 480 };
        SetWindowLongA(h, GWL_STYLE, WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX);
        AdjustWindowRect(&r, (DWORD)GetWindowLongA(h, GWL_STYLE), FALSE);
        int ww = r.right - r.left, hh = r.bottom - r.top;
        SetWindowPos(h, HWND_TOP, (GetSystemMetrics(SM_CXSCREEN) - ww) / 2, (GetSystemMetrics(SM_CYSCREEN) - hh) / 2, ww, hh, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    B.lock_shape = shaped && plain;
    SetForegroundWindow(h);
    show();
    bootui_mark("%s up (window %dx%d)", B.splash ? "loading screen" : "game window", B.w, B.h);
    SetEvent(B.ev_window);
    HANDLE t = CreateThread(NULL, 0, ticker, NULL, 0, NULL);
    if (t) CloseHandle(t);
    DWORD t0 = GetTickCount();
    while (B.hold) {
        pump();
        if ((exec_boot_settled() || GetTickCount() - t0 > 20000) && (!B.questions || is_set(B.ev_ready))) break;
        MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
    }
    B.hold = 0;
    // the game's fullscreen setup takes over; or no frame hook (an unknown build): no first frame would ever end the screens
    if (!plain || exec_boot_failed()) { LOCK; B.on = 0; B.lock_shape = 0; canvas_free(); UNLOCK; ShowWindow(h, SW_HIDE); }
    bootui_mark("the game goes on (held %lu ms)", (unsigned long)(GetTickCount() - t0));
}

static HWND (WINAPI *o_cwa)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID);
static HWND WINAPI h_cwa(DWORD ex, LPCSTR cls, LPCSTR name, DWORD st, int x, int y, int w, int h, HWND par, HMENU menu, HINSTANCE inst, LPVOID p) {
    uintptr_t ret = (uintptr_t)__builtin_return_address(0);
    const oss_profile *pr = profile_current();
    int ours = !B.hwnd && pr && ret >= B.exe_lo && ret < B.exe_hi && GetCurrentThreadId() == B.main_tid && !IS_INTRESOURCE(cls);
    // retail's own 320x80 "Loading" picture (CLASS_LIZSOFT_WAIT…), up for an instant before ours: made off screen
    if (ours && !strncmp(cls, "CLASS_LIZSOFT_WA", 16) && config_get_bool("bootscreen", 1)) { x = -32000; y = -32000; }
    HWND r = o_cwa(ex, cls, name, st, x, y, w, h, par, menu, inst, p);
    if (r && ours && pr->window_class && !strcmp(cls, pr->window_class)) on_window(r);
    return r;
}

void bootui_attach(unsigned long main_tid, int questions) {
    B.t0 = GetTickCount();
    InitializeCriticalSection(&B.cs);
    B.ev_window = CreateEventA(NULL, TRUE, FALSE, NULL);
    B.ev_ready  = CreateEventA(NULL, TRUE, FALSE, NULL);
    B.ev_answer = CreateEventA(NULL, FALSE, FALSE, NULL);
    B.main_tid = main_tid; B.questions = questions;
    if (!profile_current()) return;                                // not the game: no screens (questions answer "no")
    const unsigned char *b = (const unsigned char *)GetModuleHandleA(NULL);
    const IMAGE_NT_HEADERS *nt = (const IMAGE_NT_HEADERS *)(b + ((const IMAGE_DOS_HEADER *)b)->e_lfanew);
    B.exe_lo = (uintptr_t)b; B.exe_hi = B.exe_lo + nt->OptionalHeader.SizeOfImage;
    MH_STATUS s = MH_Initialize();
    HMODULE u = GetModuleHandleA("user32.dll");
    void *t = u ? (void *)GetProcAddress(u, "CreateWindowExA") : NULL;
    if ((s != MH_OK && s != MH_ERROR_ALREADY_INITIALIZED) || !t || MH_CreateHook(t, (void *)h_cwa, (void **)&o_cwa) != MH_OK || MH_EnableHook(t) != MH_OK) {
        ml_log("[boot] CreateWindowExA hook failed — no loader screens");
        return;
    }
    B.attached = 1;
}

void bootui_status(const char *fmt, ...) {
    char b[200];
    va_list ap; va_start(ap, fmt); _vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    b[sizeof b - 1] = 0;
    LOCK; memcpy(B.status, b, sizeof b); B.anim++; UNLOCK;
    bootui_mark("%s", b);
    bootguard_stage(b);
    if (B.on && B.screen == SCR_LOAD) show();
}
void bootui_ready(void) { if (B.ev_ready) SetEvent(B.ev_ready); }
void bootui_wait(void) {
    if (!B.ev_ready || is_set(B.ev_ready)) return;
    bootui_mark("the first frame waits for the mod loader");
    DWORD t0 = GetTickCount();
    B.hold = B.on;
    while (!is_set(B.ev_ready)) {
        if (B.on) { pump(); MsgWaitForMultipleObjects(1, &B.ev_ready, FALSE, 15, QS_ALLINPUT); }
        else WaitForSingleObject(B.ev_ready, INFINITE);
        if (B.on && !B.hold) break;                                // quit
    }
    B.hold = 0;
    bootui_mark("waited %lu ms", (unsigned long)(GetTickCount() - t0));
}
void bootui_first_frame(void) {
    static int seen;
    if (seen) return;
    seen = 1;
    bootui_mark("the game's first frame");
    LOCK;
    B.on = 0; B.lock_shape = 0;
    canvas_free();
    UNLOCK;
}
void bootui_reshape(void) { if (B.on) PostMessageA(B.hwnd, WM_BOOT_RESHAPE, 0, 0); }

// ── questions (loader thread) ────────────────────────────────────────────────────────────────────────────
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } pad_t;
typedef struct { DWORD packet; pad_t pad; } padstate_t;
typedef DWORD (WINAPI *PFN_XGet)(DWORD, padstate_t *);
static PFN_XGet xinput(void) {
    static PFN_XGet get; static int tried;
    if (tried) return get;
    tried = 1;
    static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
    for (unsigned d = 0; d < sizeof dlls / sizeof *dlls && !get; d++) {
        HMODULE x = LoadLibraryA(dlls[d]);
        if (x) get = (PFN_XGet)(void *)GetProcAddress(x, "XInputGetState");
    }
    return get;
}
// Pads: D-pad / left stick move, A / Start choose, B = not now.  A button already down when the screen opens counts
// after its release; the same action from a second device within 60 ms is dropped (Steam mirrors a pad as its own).
static void pad_poll(void) {
    static WORD prev[4]; static DWORD scan[4], last_t; static int last_act; static DWORD opened;
    PFN_XGet get = xinput();
    if (!get) return;
    if (opened != B.modal_t0) { opened = B.modal_t0; for (int i = 0; i < 4; i++) { prev[i] = 0xffff; scan[i] = 0; } }
    for (DWORD i = 0; i < 4; i++) {
        if (prev[i] == 0x7777 && GetTickCount() - scan[i] < 2000) continue;   // an empty slot: rescan every 2 s
        padstate_t st;
        if (get(i, &st) != 0) { prev[i] = 0x7777; scan[i] = GetTickCount(); continue; }
        WORD b = st.pad.buttons & 0xf03f;
        if (st.pad.ly > 16000) b |= 0x0001;
        if (st.pad.ly < -16000) b |= 0x0002;
        if (st.pad.lx < -16000) b |= 0x0004;
        if (st.pad.lx > 16000) b |= 0x0008;
        WORD down = prev[i] == 0x7777 ? 0 : (WORD)(b & ~prev[i]);
        prev[i] = b;
        int act = down & 0x1010 ? 1 : down & 0x2000 ? 2 : down & 0x0005 ? 3 : down & 0x000a ? 4 : 0;
        if (!act) continue;
        DWORD now = GetTickCount();
        if (act == last_act && now - last_t < 60) continue;
        last_act = act; last_t = now;
        ml_log("[boot] pad %lu: %s", (unsigned long)i, act == 1 ? "A" : act == 2 ? "B" : act == 3 ? "up" : "down");
        if (act == 1) choose(B.focus); else if (act == 2) answer(0); else set_focus(B.focus + (act == 3 ? -1 : +1));
    }
}
static int window_up(void) {
    if (!B.attached) return 0;
    WaitForSingleObject(B.ev_window, INFINITE);                    // the launcher dialog may sit there for as long as the player likes
    return B.on;
}
static int modal(int screen, int focus) {
    LOCK;
    int screen0 = B.screen;
    B.screen = screen; B.focus = focus; B.result = -1; B.down = -1; B.nbtn = 0;
    B.modal = 1; B.modal_t0 = GetTickCount();
    ResetEvent(B.ev_answer);
    UNLOCK;
    bootguard_question(1);
    show();
    while (WaitForSingleObject(B.ev_answer, 15) != WAIT_OBJECT_0 && B.result < 0) pad_poll();
    LOCK;
    int r = B.result;
    B.modal = 0; B.nbtn = 0; B.screen = screen0;
    UNLOCK;
    bootguard_question(0);
    show();
    return r;
}
int bootui_ask(const BootAsk *q) {
    if (!window_up()) return 0;
    LOCK; B.ask = *q; UNLOCK;
    int r = modal(SCR_ASK, 1);                                     // the cursor starts on "Not now"
    return r < 0 ? BOOT_LATER : r;
}
int bootui_recover(int fails, const char *stage) {
    if (!window_up()) return BOOT_RETRY;
    LOCK;
    B.rec_fails = fails;
    _snprintf(B.rec_stage, sizeof B.rec_stage, "%s", stage); B.rec_stage[sizeof B.rec_stage - 1] = 0;
    UNLOCK;
    return modal(SCR_RECOVER, 0);
}
void bootui_note(const char *head, const char *title, const char *body) {
    if (!window_up()) return;
    LOCK;
    B.note_head = head;
    _snprintf(B.note_title, sizeof B.note_title, "%s", title); B.note_title[sizeof B.note_title - 1] = 0;
    _snprintf(B.note_body, sizeof B.note_body, "%s", body); B.note_body[sizeof B.note_body - 1] = 0;
    UNLOCK;
    modal(SCR_NOTE, 0);
}
void bootui_progress_open(const char *title) {
    if (!window_up()) return;
    LOCK;
    _snprintf(B.prog_title, sizeof B.prog_title, "%s", title); B.prog_title[sizeof B.prog_title - 1] = 0;
    B.prog_text[0] = 0; B.prog_frac = 0; B.prog_last = GetTickCount();
    B.screen = SCR_PROG;
    UNLOCK;
    show();
}
void bootui_progress(double frac, const char *t) {
    if (B.screen != SCR_PROG) return;
    LOCK;
    if (frac >= 0) B.prog_frac = frac;
    if (t) { _snprintf(B.prog_text, sizeof B.prog_text, "%s", t); B.prog_text[sizeof B.prog_text - 1] = 0; }
    int due = GetTickCount() - B.prog_last >= 33 || frac >= 1;     // repaint at most ~30 times a second
    if (due) B.prog_last = GetTickCount();
    UNLOCK;
    if (due) show();
}
void bootui_progress_close(void) {
    if (B.screen != SCR_PROG) return;
    LOCK; B.screen = SCR_LOAD; UNLOCK;
    show();
}

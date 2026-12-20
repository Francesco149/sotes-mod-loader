// core/bootui.h — the loader's own screens while the game starts: the loading screen, the first-time mod setup screens
// (consent, progress, failure; message boxes before 0.2) and the recovery screen (core/bootguard.h).  Ported from the
// Recettear loader (its bootui.c) onto this game's boot.
//
// Everything is drawn with GDI in the GAME'S OWN WINDOW: no second window (gamescope on the Steam Deck shows one window
// per game).  The game creates that window hidden, 100x100, a moment after its launcher dialog; CreateWindowExA is hooked
// to catch it there:
//   1. HOLD (the game's main thread, inside its CreateWindowExA): the window takes its final shape (windowed / borderless,
//      ddp_boot_shape), the loading screen shows, messages are pumped here — never by the game's window procedure, which
//      isn't ready yet — until the frame hook is armed and, when a first-time setup or the recovery question is
//      pending, until the loader thread is done with it.  Questions are asked by the loader thread (bootui_ask…: it
//      waits), answered by mouse / touch, keyboard or any XInput pad.
//   2. LOAD: the game goes on and loads for a while without pumping messages.  A small thread keeps the screen alive; the
//      game's own restyling / resizing of the window is refused (WM_STYLECHANGING / WM_WINDOWPOSCHANGING).
//   3. The first frame (frame hook): waits for the loader thread if it is still busy (bootui_wait), mods init with a
//      status line each, then bootui_first_frame ends it.
//
// oss_loader.cfg `bootscreen=0` = no loading screen (questions still show).  Log: "[boot] +N ms: …" (since the attach).
#ifndef OSS_BOOTUI_H
#define OSS_BOOTUI_H

#ifdef __cplusplus
extern "C" {
#endif

void bootui_attach(unsigned long main_tid, int questions);   // DllMain, config loaded: hook CreateWindowExA; questions = hold until bootui_ready
void bootui_mark(const char *fmt, ...);                      // "[boot] +N ms: …" in the log
void bootui_status(const char *fmt, ...);                    // the loading screen's line (+ a mark).  Any thread
void bootui_ready(void);                                     // loader thread: mods scanned, questions answered
void bootui_wait(void);                                      // main thread, first frame: until bootui_ready
void bootui_first_frame(void);                               // main thread: the game's picture is next — the screens end
int  bootui_active(void);

// Loader thread; modal.  Without a game window (an unknown host) they return 0 at once.
typedef struct {
    const char *title;     // the mod's display name
    const char *id;        // its folder name
    const char *version;   // "" = unknown
    const char *authors;   // "" = unknown
    const char *folder;    // where it lives
    const char *summary;   // what the mod says its setup does
} BootAsk;
enum { BOOT_LATER = 0, BOOT_RUN = 1, BOOT_NEVER = 2 };
int  bootui_ask(const BootAsk *q);                           // not now (asked again next time) / run the setup / turn the mod off
void bootui_progress_open(const char *title);                // "Setting up …"
void bootui_progress(double frac, const char *text);         // frac < 0 = keep; text NULL = keep
void bootui_progress_close(void);
void bootui_note(const char *head, const char *title, const char *body);   // one OK button; head = a literal, the small line on top
enum { BOOT_RETRY = 0, BOOT_NOMODS = 1, BOOT_RESET = 2 };
int  bootui_recover(int fails, const char *stage);           // one of the above
void bootui_reshape(void);                                   // the display settings changed (a reset): shape the window again

#ifdef __cplusplus
}
#endif
#endif

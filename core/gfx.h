// core/gfx.h — the graphics layer (api 1.14): widescreen on retail's software renderer + the display state
// behind mod.gfx.  See gfx.c for the model.
#ifndef OSS_GFX_H
#define OSS_GFX_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// loader thread, early boot (before the game creates its surfaces): arm the wide back-buffer hook etc.
void gfx_early_init(void);

// the logical view the game renders this frame: width (640 = stock) x 480.  Engine thread.
int  gfx_view_w(void);
int  gfx_view_w_planned(void);   // the width it is going to have (the boot screens: before the surfaces exist)
void gfx_boot_config(void);      // aspect / hud / fps from the cfg files (DllMain; again after a settings reset)
// the back buffer is physically wider than 640 (wide was armed at boot)
int  gfx_wide_capable(void);
void gfx_set_screen(void *zdd_ctx);   // the presented screen (mod drawing where the back buffer was not made wide)
// set the aspect: "4:3" / "16:10" / "16:9" / "21:9" / "auto" (= the output's shape, via gfx_set_output)
int  gfx_set_aspect(const char *a);
const char *gfx_aspect(void);
void gfx_set_hud(int pct);      // 0 = HUD inside the 4:3 centre, 100 = at the screen edges
int  gfx_hud(void);
// the presenter's output area (client minus dock), for aspect "auto"
void gfx_set_output(int w, int h);
// the takeover presenter is up (wide needs it: the game's own present would BitBlt the left 640 only)
void gfx_set_presenting(int on);
// engine thread, after the frame went out: blank the side strips of the back buffer (screens that never draw there)
void gfx_after_present(void);
// no room is loaded (the boot logos, the opening, the title, the save list): the presenter fills the wide view's side
// bars of the PRESENTED copy and shows the loader badge.  Engine thread.
int  gfx_title_mode(void);
// the frame dump's virtual clock: one 16 ms tick per present (gfx_vclock_tick after each present)
void gfx_vclock(int on);
void gfx_vclock_tick(void);
uint32_t gfx_game_clock(void);   // the game's GetTickCount (virtual during a capture, offset after one)

struct lua_State;
void gfx_push_lua(struct lua_State *L);   // the mod.gfx table

#ifdef __cplusplus
}
#endif
#endif

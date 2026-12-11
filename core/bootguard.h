// core/bootguard.h — notices starts that never finished, so a broken setup can be fixed from inside the game.
//
// <game>\oss_boot.state = "fails=N" + "stage=…": N goes up when the game's window appears and back to 0 once the game
// has shown a few seconds of frames (or was closed by the player).  Two in a row → the boot screens ask what to do:
// start without mods / reset the loader's settings / try again.  oss_loader.cfg `bootguard=0` turns it off.
#ifndef OSS_BOOTGUARD_H
#define OSS_BOOTGUARD_H
#ifdef __cplusplus
extern "C" {
#endif
void        bootguard_init(void);              // DllMain, after config_load: read the state
int         bootguard_tripped(void);           // the last 2+ starts didn't finish: ask
int         bootguard_fails(void);
const char *bootguard_last_stage(void);        // what the last one was doing ("" = unknown)
void        bootguard_starting(void);          // the game's window exists: this start counts until it is proven
void        bootguard_stage(const char *what); // e.g. "Loading the mod nav"
void        bootguard_question(int open);      // a question is on screen (1) / answered (0): quitting there doesn't count
void        bootguard_frame(void);             // engine thread, per frame: after BOOT_OK_FRAMES the start is good
void        bootguard_clean(void);             // the player closed the game: not a failure
#ifdef __cplusplus
}
#endif
#endif

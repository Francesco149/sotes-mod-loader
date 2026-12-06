// core/bgmfix.h — the game's music under Wine / Proton: WMA → the setup's Ogg, no stray video window.  See bgmfix.c.
#ifndef OSS_BGMFIX_H
#define OSS_BGMFIX_H
#include <stdint.h>
#include <wchar.h>

typedef struct {
    int  active;              // RenderFile hooked
    int  redirect, hide;      // bgmfix_ogg / bgmfix_hide_video
    int  have_dir;            // <gamedir>oss_bgm\ exists
    volatile long redirected, passthrough, missing, windows_hidden;
    char last_key[20];        // FNV-1a-64 of the last .wma, 16 hex
    char last_file[260];
} bgmfix_info;

void bgmfix_early_init(void);              // loader thread, before the game boots; bgmfix=auto|on|off
int  bgmfix_under_wine(void);              // ntdll exports wine_get_version
const bgmfix_info *bgmfix_status(void);
uint64_t bgmfix_hash_file(const wchar_t *path, int *ok);   // FNV-1a 64 over every byte

#endif

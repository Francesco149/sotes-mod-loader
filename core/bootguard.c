// core/bootguard.c — see bootguard.h.
#include "bootguard.h"
#include "loader_internal.h"
#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TRIP 2
#define BOOT_OK_FRAMES 300

static int g_on, g_fails, g_counted, g_good;
static char g_last[160], g_stage[160], g_path[MAX_PATH];

static void put(int fails) {
    FILE *f = fopen(g_path, "w");
    if (!f) return;
    fprintf(f, "fails=%d\nstage=%s\n", fails, !fails ? "" : fails == g_fails ? g_last : g_stage);
    fclose(f);
}
void bootguard_init(void) {
    g_on = config_get_bool("bootguard", 1);
    if (!g_on) return;
    _snprintf(g_path, sizeof g_path, "%soss_boot.state", g_gamedir); g_path[sizeof g_path - 1] = 0;
    FILE *f = fopen(g_path, "r");
    if (!f) return;
    char l[200];
    while (fgets(l, sizeof l, f)) {
        l[strcspn(l, "\r\n")] = 0;
        if (!strncmp(l, "fails=", 6)) g_fails = atoi(l + 6);
        else if (!strncmp(l, "stage=", 6)) { _snprintf(g_last, sizeof g_last, "%s", l + 6); g_last[sizeof g_last - 1] = 0; }
    }
    fclose(f);
    if (g_fails < 0) g_fails = 0;
    if (g_fails) ml_log("[boot] the last %d start(s) didn't finish%s%s", g_fails, g_last[0] ? "; it stopped at: " : "", g_last);
}
int bootguard_tripped(void) { return g_on && g_fails >= TRIP; }
int bootguard_fails(void) { return g_fails; }
const char *bootguard_last_stage(void) { return g_last; }
void bootguard_starting(void) {
    if (!g_on || g_counted) return;
    g_counted = 1;
    put(g_fails + 1);
}
void bootguard_question(int open) {                // the player is being asked something: leaving there isn't a failed start
    if (g_on && g_counted && !g_good) put(open ? g_fails : g_fails + 1);
}
void bootguard_stage(const char *what) {
    _snprintf(g_stage, sizeof g_stage, "%s", what); g_stage[sizeof g_stage - 1] = 0;
    if (g_on && g_counted && !g_good) put(g_fails + 1);
}
void bootguard_clean(void) {
    if (!g_on || !g_counted || g_good) return;
    g_good = 1;
    put(0);
}
void bootguard_frame(void) {
    static int n;
    if (g_good || ++n < BOOT_OK_FRAMES) return;
    bootguard_clean();
}

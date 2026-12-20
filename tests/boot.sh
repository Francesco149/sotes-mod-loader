#!/usr/bin/env bash
# tests/boot.sh [OUTDIR] — a player's start, end to end (wine, no oss_loader.cfg): the cases no other test covers, because
# every other run writes a test config.  Starts its own runs; needs xdotool.  Pictures go to OUTDIR (default
# /tmp/sml-boot) — LOOK at them.
#   1. fresh      nothing configured + the Display mod: the crash of 2026-12 (companion window + overlay, one ImGui
#                 context); loading screen, borderless + the screen's shape, overlay toggles
#   2. nodisplay  no mods at all: the same defaults come from the loader itself
#   3. companion  takeover off: the companion window opens; a mod turns the takeover on later: it closes, overlay up
#   4. setup      consent (declined by Esc, then accepted by the keyboard), progress, the failure note
#   5. guard      two starts that never finished → the recovery screen → reset settings
#   6. safe       Shift held during the loading screen: no mods
#   7. unknown    a game build the loader has no tables for: a note, then the game's own title, no mods, not a failed start
set -u
cd "$(dirname "$0")/.."
OUT=${1:-/tmp/sml-boot}; mkdir -p "$OUT"
S=tools/sml; HOME_=${SML_HOME:-/mnt/ephemeral/sotes-mod-loader}; W="--screen 1920x1080"
R=boot_t; D=$HOME_/runs/$R; LOG=$D/oss_modloader.log
fails=0
ok()   { echo "ok    $*"; }
bad()  { echo "FAIL  $*"; fails=$((fails + 1)); }
has()  { grep -aqF -- "$2" "$LOG" && ok "$1" || bad "$1 (log has no: $2)"; }
hasnt(){ grep -aqF -- "$2" "$LOG" && bad "$1 (log has: $2)" || ok "$1"; }
L()    { $S lua $R "$1"; }
disp() { python3 -c "import json;print(json.load(open('$D/run.json'))['display'])"; }
key()  { DISPLAY=$(disp) xdotool key --delay 60 "$1"; }
shot() { $S shot $R --x "$OUT/$1.png" >/dev/null; }
logw() { for _ in $(seq 1 ${3:-150}); do grep -aqF -- "$1" "$LOG" 2>/dev/null && return 0; sleep 0.1; done; bad "${2:-wait}: never logged: $1"; return 1; }
up()   { $S down $R >/dev/null 2>&1; rm -f "$LOG"; ($S up $R $W "$@" >"$OUT/up.txt" 2>&1 &) ; }
alive(){ $S ping $R 2>/dev/null | grep -q armed=1 && ok "$1: running" || bad "$1: not running"; grep -aq "Assertion" "$D/wine.log" && bad "$1: an assertion box"; }
frames(){ for _ in $(seq 1 200); do [ "$(L 'return mod.frame() > '"$1" 2>/dev/null)" = true ] && return 0; sleep 0.1; done; bad "no $1 frames"; }

echo "== 1 fresh"; up --mods display,dashboard --player
logw "loading screen up" fresh && sleep 0.2 && shot 1-loading
frames 400; alive fresh; shot 1-title
has "fresh: borderless by default" "display at boot: borderless"
has "fresh: overlay" "in-game overlay up"
hasnt "fresh: no companion window" "companion window up"
[ "$(L 'local i = mod.gfx.info() return i.view_w .. "x" .. i.client_w .. "x" .. i.client_h')" = '"854x1920x1080"' ] && ok "fresh: 16:9 view on the whole screen" || bad "fresh: view $(L 'local i = mod.gfx.info() return i.view_w .. "x" .. i.client_w .. "x" .. i.client_h')"
key F10; sleep 0.5; shot 1-f10; alive "fresh, panels open"
hasnt "fresh: no ImGui assertion" "ImGui assertion"
[ "$(sed -n 's/^fails=//p' "$D/oss_boot.state" | tr -d '\r')" = 0 ] && ok "fresh: start proven" || bad "fresh: oss_boot.state $(cat "$D/oss_boot.state")"

echo "== 2 nodisplay"; up --player
frames 100; alive nodisplay; has "nodisplay: borderless" "TAKEOVER (borderless): game window"
[ "$(L 'return mod.gfx.monitor().max_scale')" = 2 ] && ok "nodisplay: the largest window here is 2x" || bad "nodisplay: max_scale"
L 'return mod.gfx.apply{display="windowed"}' >/dev/null; sleep 1
[ "$(L 'local i = mod.gfx.info() return i.client_w .. "x" .. i.client_h')" = '"1708x960"' ] && ok "nodisplay: windowed = the largest that fits" || bad "nodisplay: windowed"

echo "== 3 companion"; up --mods dashboard --cfg ui=1 ddraw_takeover=0
frames 120; logw "companion window up" companion; alive companion; shot 3-companion
L 'return mod.gfx.apply{display="windowed", scale=2}' >/dev/null; sleep 1.5
alive "companion → takeover"; has "companion closed" "companion window closed"; has "overlay after it" "in-game overlay up"; shot 3-takeover

echo "== 4 setup"; up --mods setupdemo --player
logw "loading screen up" setup && key Return; sleep 0.7; hasnt "setup: a stray press doesn't answer" "declined"; shot 4-consent
[ "$(sed -n 's/^fails=//p' "$D/oss_boot.state" | tr -d '\r')" = 0 ] && ok "setup: quitting at the question isn't a failed start" || bad "setup: the question counts as a failed start"
key Escape
logw "declined" "setup declined"; frames 30; alive "setup declined"; hasnt "declined: the mod didn't run" "setupdemo runs"
up --mods setupdemo --player
logw "asking for consent" setup; sleep 0.9; key Up; sleep 0.2; key Return
logw "consent given" "setup accepted"; sleep 1; shot 4-progress
frames 30; alive "setup accepted"; has "accepted: the mod runs, setup recorded" "setupdemo runs; setup done = true"
up --mods setupfail --player
logw "asking for consent" setupfail; sleep 0.9; key Up; sleep 0.2; key Return
logw "FAILED after" setupfail; sleep 0.4; shot 4-failed; key Return
frames 30; alive "setup failed"; hasnt "failed: the mod didn't run" "must never run"

up --mods setupdemo --player
logw "asking for consent" "setup off"; sleep 0.9; key Down; sleep 0.2; shot 4-off; key Return
logw "turned off by the player" "setup off"; frames 30; alive "setup off"
grep -q "^oss.enabled.setupdemo = false" "$D/oss_mods.cfg" && ok "turned off: remembered (not asked again)" || bad "turned off: not in oss_mods.cfg"

echo "== 5 guard"; up --mods display --player --bootstate 2 --modcfg display.display=windowed
logw "asking how to start" guard; sleep 0.9; shot 5-recover; key Down; sleep 0.2; key Return
frames 60; alive guard; has "guard: reset" "the player chose: reset"; has "guard: back to the default" "TAKEOVER (borderless)"; shot 5-after

echo "== 6 safe"; up --mods display --player
logw "loading screen up" safe; DISPLAY=$(disp) xdotool keydown Shift_L; logw "safe boot — no mods" safe; DISPLAY=$(disp) xdotool keyup Shift_L
frames 30; alive safe; hasnt "safe: no mod ran" "mod ok: display"

echo "== 7 unknown"; up --mods display,dashboard --player --unknown-build --bootstate 2
logw "is unknown to loader" unknown; logw "up (window" unknown; sleep 1; shot 7-note
hasnt "unknown: no recovery question" "asking how to start"; key Return
logw "[loader] done" unknown; for _ in $(seq 100); do grep -aq "Title Menu - SetNext" "$D/fs_boot.log" 2>/dev/null && break; sleep 0.1; done
grep -aq "Title Menu - SetNext" "$D/fs_boot.log" && ok "unknown: the game reaches its title" || bad "unknown: no title"
sleep 2; shot 7-title; hasnt "unknown: no mod ran" "mod ok:"
[ "$(sed -n 's/^fails=//p' "$D/oss_boot.state" | tr -d '\r')" = 0 ] && ok "unknown: not a failed start" || bad "unknown: $(cat "$D/oss_boot.state")"
$S down $R >/dev/null 2>&1
[ $fails = 0 ] && echo "PASS  boot.sh (pictures: $OUT)" || { echo "FAIL  boot.sh: $fails"; exit 1; }

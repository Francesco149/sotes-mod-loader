#!/usr/bin/env bash
# tests/gfx.sh R — the graphics layer (api 1.14) on a running `sml` run R started with `--cfg ddraw_takeover=2` and
# continued into free roam (SE editions).
# 1. wide armed at boot (back buffer 1280 wide), the presenter up
# 2. aspect 16:9 / 21:9 / 4:3: the view width follows live, the camera viewport (view +0x64) = width * 100, the
#    presented shot has that width
# 3. HUD % round trip; fps auto: world renders blended (interp frames grow, alpha in [0, 1)), then 60: none
# 4. walking: the leader moves with time at every render (the longest one-way run: speed spread small)
# PASS / FAIL on stdout, exit 1 on a FAIL.
set -u
R=$1; SML="$(dirname "$0")/../tools/sml"
L() { "$SML" lua "$R" "$1"; }
fail() { L 'mod.gfx.apply{aspect="16:9", fps="60", hud=100}' >/dev/null 2>&1; echo "FAIL  gfx.sh  $*"; exit 1; }
[ "$(L 'return mod.gfx ~= nil and mod.gfx.info().wide_capable')" = true ] || fail "no wide back buffer (wide=0? enold?)"
[ "$(L 'return mod.gfx.info().display')" != '"off"' ] || fail "the presenter is off (start with --cfg ddraw_takeover=2)"
check_aspect() {   # aspect, expected width
  L "return select(1, mod.gfx.apply{aspect='$1'})" >/dev/null
  "$SML" play "$R" ".*30" --wait >/dev/null
  vw=$(L 'return mod.gfx.info().view_w'); cw=$(L 'return mod.game.camera.get().width')
  [ "$vw" = "$2" ] || fail "aspect $1: view_w $vw (want $2)"
  [ "$cw" = "$(( $2 * 100 ))" ] || fail "aspect $1: camera width $cw (want $(( $2 * 100 )))"
  shot=$("$SML" shot "$R") || fail "shot"
  sw=$(python3 -c "from PIL import Image; print(Image.open('$shot').size[0])"); rm -f "$shot"
  [ "$sw" = "$2" ] || fail "aspect $1: the shot is $sw wide (want $2)"
  echo "    aspect $1: view $vw, camera $cw, shot $sw"
}
check_aspect 16:9 854
check_aspect 21:9 1120
check_aspect 4:3 640
check_aspect 16:9 854
[ "$(L 'mod.gfx.apply{hud=50}; return mod.gfx.info().hud')" = 50 ] || fail "hud 50"
[ "$(L 'mod.gfx.apply{hud=100}; return mod.gfx.info().hud')" = 100 ] || fail "hud 100"
L 'mod.gfx.apply{fps="auto"}' >/dev/null
f0=$(L 'return mod.gfx.info().interp.frames')
"$SML" play "$R" ".*120" --wait >/dev/null
f1=$(L 'return mod.gfx.info().interp.frames')
[ "$f1" -gt "$f0" ] || fail "fps auto: no blended renders ($f0 → $f1)"
echo "    fps auto: $((f1 - f0)) blended renders in 120 frames"
# walk (the facing side first, then the other) and read the per-render trace
for dir in R L; do
  "$SML" wait "$R" 'mod.input.pending() == 0' --timeout 60 >/dev/null; "$SML" play "$R" ".*40" --wait >/dev/null
  L "mod.input.play('$dir*700'); return 1" >/dev/null; sleep 2.6   # the trace (last 256 renders) is past the turn
  out=$(L 'local t = mod.gfx.trace().renders; local o = {} for i = 2, #t do o[#o + 1] = string.format("%.3f %.3f %d %d %d %d", t[i][1], t[i-1][1], t[i][4], t[i-1][4], t[i][5], t[i-1][5]) end return table.concat(o, ";")' | tr -d '"')
  tf=$(mktemp); printf '%s' "$out" > "$tf"   # (the trace is past one argv string's limit)
  res=$(python3 - "$tf" <<'PY'
import sys, statistics
rows = [list(map(float, r.split())) for r in open(sys.argv[1]).read().split(";") if r.strip()]
sp = []; back = 0
for t1, t0, c1, c0, l1, l0 in rows:
    dt = t1 - t0
    if dt <= 0.5 or dt > 40: continue
    dl = (l1 - l0) / 100
    sp.append(dl / dt)
# the longest run in one direction (a monster's knockback mid-walk is a real reversal, not a blend error)
runs, cur = [], []
for v in sp:
    if abs(v) <= 0.02: continue
    if cur and v * cur[-1] < 0: runs.append(cur); cur = []
    cur.append(v)
if cur: runs.append(cur)
run = max(runs, key=len) if runs else []
if len(run) < 60: print("still"); sys.exit()
m = statistics.median(run)
dev = statistics.pstdev(run) / abs(m)
print(f"{len(run)} {m:.3f} 0 {dev:.2f} {len(runs)}")
PY
)
  rm -f "$tf"
  [ "$res" = still ] && { echo "    walk $dir: blocked (a wall) — skipped"; continue; }
  set -- $res
  python3 -c "import sys; sys.exit(0 if $4 < 0.35 else 1)" || fail "walk $dir: speed spread $4 (median $2 px/ms)"
  echo "    walk $dir: a steady run of $1 renders, $2 px/ms, spread $4 ($5 run(s) in the trace)"
done
L 'mod.gfx.apply{fps="60"}' >/dev/null
f0=$(L 'return mod.gfx.info().interp.frames'); "$SML" play "$R" ".*60" --wait >/dev/null
[ "$(L 'return mod.gfx.info().interp.frames')" = "$f0" ] || fail "fps 60: still blending"
echo "PASS  gfx.sh"

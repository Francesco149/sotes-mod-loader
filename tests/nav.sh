#!/usr/bin/env bash
# tests/nav.sh R [EDITION] — the Navigator (../sotes-mods/mods/nav 0.2): starts its own run R (saves: steam, or SAVES=DIR).
#   pages      (SE) both Options pages open; Quest Guidance off greys the rows under it at once, Save and Exit keeps it, and
#              then no arrow / hint / objective is on; Default Settings puts it back
#   key        M: area map -> world map -> closed; with one of them off, only the other
#   terrain    the derived terrain == the game's live collision grid, in the room and after a warp (tools/nav/check_terrain.lua)
#   reveal     a room never entered isn't on the area map, its door is a way not taken; after entering it, it is drawn
#   gates      no exit of the game is without a door on the maps
#   marks      no error in any corner / opacity / marker combination
# PASS / FAIL on stdout, exit 1 on a FAIL.  Looks: SHOTS=DIR writes PNGs there.
set -u
R=$1; ED=${2:-ense-en}; D0=$(cd "$(dirname "$0")/.." && pwd); SML="$D0/tools/sml"
CHECK="$D0/../sotes-mods/tools/nav/check_terrain.lua"
L() { "$SML" lua "$R" "$1"; }
P() { "$SML" play "$R" "$1" --wait >/dev/null; }
W() { "$SML" wait "$R" "$1" --timeout "${2:-300}" >/dev/null; }
shot() { [ -n "${SHOTS:-}" ] && "$SML" shot "$R" "$SHOTS/$1" --x >/dev/null; return 0; }
fail() { echo "FAIL  nav.sh  $*"; shot nav_fail.png; "$SML" down "$R" >/dev/null; exit 1; }
is() { [ "$2" = "$3" ] || fail "$1: $2, not $3"; }
"$SML" up "$R" --edition "$ED" --saves "${SAVES:-steam}" --mods nav,display --cfg ddraw_takeover=2 >/dev/null || fail "no run"
if [ "$ED" != enold ]; then
  D="D*4 .*20"; E="ent*5 .*80"        # (short presses: a held key repeats when a loaded machine stretches the frames; state is waited for)
  S() { L "local s = mod.ui.native.status() return tostring($1)" | tr -d '"'; }
  until_() { for _ in $(seq 40); do [ "$(S "$1")" = "$2" ] && return 0; sleep 0.25; done; return 1; }
  to() { for _ in $(seq 18); do
           c=$(S 's.cursor and (s.cursor.kind .. ":" .. s.cursor.id)')
           [ "$c" = "$1" ] && return 0; P "$D"; done; fail "cursor never reached $1 (at $c)"; }
  row() { echo "0:$(L "return nav.pages[$1].rows[$2].id")"; }
  page() { to "0:$(L "return nav.pages[$1].entry_id")"; P "$E"; until_ 's.open' "$2" || fail "page $2: $(S 's.open')"; until_ 's.ready' true; }
  pick() { to "$(row "$1" "$2")"; P "$E"; until_ 's.popup' true || fail "no choice list on row $2"; sleep 0.5
           for _ in $(seq 14); do [ "$(S 's.popup_cursor')" = "$3" ] && break; P "$D"; done
           P "$E"; until_ 's.popup' false || fail "the choice list stayed up"; }
  button() { to "3:$1"; P "$E"; }                             # 36 Default Settings, 37 Cancel Changes, 35 Save and Exit
  W 'return mod.frame() > 1100' || fail "no title"
  P "ent*12 .*200 L*12 .*60"                                  # the studio logo; then one title entry after the other until
  for _ in $(seq 8); do                                       # the Options list is up (never by timing)
    P "L*12 .*60 ent*12 .*300"; [ "$(S 's.cursor ~= nil')" = true ] && break; P "C*12 .*150 C*12 .*150 C*12 .*150"; done
  shot nav_list.png; page 2 nav_map; shot nav_maps.png; button 35; until_ 's.open' nil
  page 1 nav_guide; pick 1 1 2; shot nav_guide.png                                      # Quest Guidance -> Off (live)
  button 35; until_ 's.open' nil
  is "guidance off" "$(L 'local o = nav.options() return tostring(o.guidance or o.arrow or o.hint or o.minimap_objective or o.map_objective or o.map_hints) .. o.undiscovered')" '"falsehide"'
  page 1 nav_guide; button 36; sleep 1; P "$E"; button 35; until_ 's.open' nil         # Default Settings -> Yes, Save
  is "defaults" "$(L 'local o = nav.options() return tostring(o.guidance and o.arrow and o.hint and o.minimap_objective and o.map_objective and o.map_hints) .. o.undiscovered')" '"truenames"'
  echo "    pages: guidance off / default"
  P "C*12 .*80"
fi
"$SML" continue "$R" >/dev/null || fail "no scene"
L 'mod.game.dialogue.skip(true); return 1' >/dev/null
W 'return nav.state.room and not mod.game.map.event()' 60 || fail "no free roam"
key() { L 'nav.toggle_map(); return nav.map_state()'; }
is key "$(key)$(key)$(key)" '"area""world""closed"'
L 'nav.cfg.set("area_map", false) return 1' >/dev/null; is "world only" "$(key)$(key)" '"world""closed"'
L 'nav.cfg.set("area_map", true) nav.cfg.set("world_map", false) return 1' >/dev/null; is "area only" "$(key)$(key)" '"area""closed"'
L 'nav.cfg.set("world_map", true) return 1' >/dev/null
echo "    map key: ok"
terrain() { "$SML" lua "$R" -f "$CHECK" | python3 -c 'import sys, json; r = json.loads(sys.stdin.read()); print(r["room"], r.get("bad", "err"), r.get("err") or r.get("first") or "")'; }
t=$(terrain); case "$t" in *" 0 ") ;; *) fail "terrain: $t";; esac; echo "    terrain: $t"
# a room next to an explored one, never entered: a "way not taken", then drawn
to=$(L 'local R, seen = nav.R, (nav.visited()) local rooms, best = nav.rooms(), nil
        for k in pairs(seen) do local g = rooms[k] and R.geo(rooms[k])
          for _, d in ipairs(g and g.doors or {}) do local o = d.to and rooms[d.to]
            if o and o.loadable and not seen[d.to] and math.floor(d.to / 1000) == math.floor(k / 1000) and (not best or d.to < best.to) then best = { to = d.to, from = k } end end end
        return best and (best.from .. " " .. best.to) or "none"' | tr -d '"')
[ "$to" = none ] && fail "no unexplored room next to an explored one in this save"
set -- $to
go() { for _ in $(seq 12); do
         [ "$(L "local a = mod.game.map.get() return a and a.area == $1 and nav.state.room == $1")" = true ] && return 0
         L "return (mod.game.map.warp($1, 0, true))" >/dev/null; sleep 2; done; fail "warp to $1"; }
area() { L 'nav.toggle_map("area") return 1' >/dev/null
         for _ in $(seq 30); do sleep 1; x=$(L 'local S = nav.area.sheet return S and S.g == math.floor(nav.state.room / 1000) and nav.area.warm(S.vw, nav, nav.state, 2)'); [ "$x" = true ] && break; done
         [ "$x" = true ] || fail "the area map never finished"; }
go "$1"; area; shot nav_before.png
is "before" "$(L "local S = nav.area.sheet local w = false for _, d in ipairs(S.doors) do if d.to == $2 and d.new then w = true end end return tostring(S.rooms[$2]) .. tostring(w)")" '"niltrue"'
n0=$(L 'return nav.area.sheet.n'); go "$2"; area; shot nav_after.png
is "after" "$(L "return tostring(nav.area.sheet.rooms[$2]) .. ' ' .. nav.area.sheet.n")" "\"true $((n0 + 1))\""
t=$(terrain); case "$t" in *" 0 ") ;; *) fail "terrain: $t";; esac
echo "    reveal: $1 -> $2 ($n0 -> $((n0 + 1)) rooms), terrain: $t"
L 'nav.toggle_map(false) return 1' >/dev/null
# every exit of the game that can be walked has its door on the maps (the big gates too: 70440 / 70610 / 70620)
is "exits without a door" "$(L 'local t = {} for k, r in pairs(nav.rooms()) do local g = r.loadable and k < 980000 and nav.R.geo(r)
  if g then local z = {} for _, d in ipairs(g.doors) do z[d.zone] = true end
    for _, e in ipairs(r.exits) do local o = nav.rooms()[e.to] if not z[e.gate] and o and o.loadable then t[#t + 1] = k .. ":" .. e.gate end end end end
  return table.concat(t, " ")')" '""'
echo "    gates: ok"
for c in top-left bottom-left bottom-right top-right; do
  L "nav.cfg.set('minimap_pos', '$c') nav.cfg.set('minimap_opacity', 40) for _, k in ipairs{ 'show_doors', 'show_chests', 'show_people', 'show_saves' } do nav.cfg.set(k, not nav.cfg.get(k)) end return 1" >/dev/null
  sleep 1; shot "nav_$c.png"; done
is errors "$(L 'return (nav.errors or 0) .. (nav.last_error or "")')" '"0"'
echo "PASS  nav.sh $ED"; "$SML" down "$R" >/dev/null

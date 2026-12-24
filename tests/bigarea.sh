#!/usr/bin/env bash
# tests/bigarea.sh R [EDITION] — custom rooms up to what the game holds (tests/mods/bigarea): starts its own run R.
#   fill     640 rooms, each with a map of its own, asked for: the table ends at 1024 records, the rest is left out and said in
#            the log; every room that is in has the exits it was given; the game's own records are untouched
#   refuse   the 1025th room and a room's 21st exit answer nil + why
#   doors    walked through: a walk-in door and an Up door between custom rooms, and out of the last room in the table
#   res      mod.res: replace / clear / set again / list, among 640 maps
#   cost     one pass over all rooms + exits (each room load makes ~3) stays under 1 ms
#   nav      the Navigator's area map with every one of the rooms explored
# PASS / FAIL on stdout, exit 1 on a FAIL.  SAVES=DIR (enold), SHOTS=DIR writes the area map there.
set -u
R=$1; ED=${2:-ense-en}; SML="$(cd "$(dirname "$0")/.." && pwd)/tools/sml"
L() { "$SML" lua "$R" "$1"; }
P() { "$SML" play "$R" "$1" --wait >/dev/null; }
fail() { echo "FAIL  bigarea.sh  $*"; "$SML" down "$R" >/dev/null; exit 1; }
is() { [ "$2" = "$3" ] || fail "$1: $2, not $3"; }
go() { for _ in $(seq 15); do
         [ "$(L "local a = mod.game.map.get() return a and a.area == $1 and mod.game.map.warp_status() == 'idle' and #mod.game.roster.members() > 0")" = true ] && { P ".*30"; return 0; }
         L "return (mod.game.map.warp($1, $2, true))" >/dev/null; sleep 2; done; fail "warp to $1"; }
here() { for _ in $(seq 20); do [ "$(L 'return mod.game.map.get().area')" = "$1" ] && return 0; sleep 0.5; done; fail "$2: in $(L 'return mod.game.map.get().area'), not $1"; }
"$SML" up "$R" --edition "$ED" --saves "${SAVES:-steam}" --mods bigarea,nav,display --cfg ddraw_takeover=2 --modcfg bigarea.rooms=640 >/dev/null || fail "no run"
"$SML" continue "$R" >/dev/null || fail "no scene"
L 'mod.game.dialogue.skip(true); return 1' >/dev/null
"$SML" wait "$R" 'return nav.state.room and not mod.game.map.event()' --timeout 90 >/dev/null || fail "no free roam"
is asked "$(L 'return bigarea.rooms .. " " .. bigarea.maps .. " " .. #bigarea.refused')" '"640 640 0"'
is table "$(L 'return mod.game.map.get().nareas')" 1024
n=$(L 'local n, bad, W = 0, 0, bigarea.W
       for _, r in ipairs(mod.game.map.rooms()) do local i = r.key - 600000
         if i >= 1 and i <= 640 then n = n + 1
           local e, c = {}, 0 for _, x in ipairs(r.exits) do e[x.gate] = x.to - 600000; c = c + 1 end
           local w = { (i - 1) % W > 0 and i - 1 or false, i % W > 0 and i < 640 and i + 1 or false, i > W and i - W or false, i + W <= 640 and i + W or false }
           for z = 1, 4 do if (e[z] or false) ~= w[z] then bad = bad + 1 end; if w[z] then c = c - 1 end end
           if c ~= 0 or not r.loadable or r.data ~= 30000 + i then bad = bad + 1 end
         elseif not r.key or r.key < 100000 then bad = bad + 1 end end
       bigarea.have = n
       return n .. " " .. bad' | tr -d '"')
set -- $n; HAVE=$1; is "exits / maps wrong" "$2" 0
[ "$HAVE" -gt 500 ] && [ "$HAVE" -lt 640 ] || fail "$HAVE rooms in the table"
"$SML" log "$R" -n 4000 | grep -qF "table is full: $((640 - HAVE)) custom rooms (of 640; it holds 1024)" || fail "nothing in the log about the rooms left out"
echo "    fill: $HAVE custom rooms + the game's $((1024 - HAVE)), $((640 - HAVE)) left out"
is "room 1025" "$(L 'local ok, why = mod.game.map.add_room { key = 600777, like = bigarea.LIKE, map = 30001 } return tostring(ok) .. ": " .. tostring(why)')" '"nil: map.add_room: no room left (the game'"'"'s table holds 1024)"'
is "exit 21" "$(L 'local n, why = 0 for z = 5, 40 do local ok, w = mod.game.map.set_exit(600001, z, 600002, 1) if not ok then why = w break end n = n + 1 end return n .. " " .. tostring(why)')" '"18 map.set_exit: room 600001 has its 20 exits"'
L 'return tostring(mod.game.map.add_room { key = 600778, like = 123456, map = 30001 })' >/dev/null
"$SML" log "$R" -n 4000 | grep -qF "1 custom rooms left out: the room they copy doesn't exist (room 600778, like = 123456)" || fail "nothing in the log about a room without its original"
echo "    refuse: ok"
go 600001 1                                                # (walk until the room changes: the pace differs per edition and load)
for _ in $(seq 40); do [ "$(L 'return mod.game.map.get().area')" = 600001 ] || break; P "R*40"; done; P ".*60"; here 600002 "right from room 1"
go 600030 4; P "U*8 .*150"; here 600056 "up at door 4 of room 30"; P "U*8 .*150"; here 600030 "and back"
go $((600000 + HAVE)) 1; P "R*60 .*20 L*120 .*120"; here $((600000 + HAVE - 1)) "out of the last room"
echo "    doors: ok"
is res "$(L 'local r = mod.res
  local n0 = #r.list()
  local a = r.set("DATA", 59000, "one") and r.set("DATA", 59000, "two") and #r.list() - n0
  local b = r.clear("DATA", 59000) and #r.list() - n0
  local c = tostring(r.clear("DATA", 59000)) .. tostring(r.set("data", 59000, "three")) .. (#r.list() - n0)
  r.clear("DATA", 59000)
  return a .. " " .. b .. " " .. c .. " " .. tostring(n0 >= 640)')" '"1 0 falsetrue1 true"'
us=$(L 'local ffi = require("ffi") pcall(ffi.cdef, "int __stdcall QueryPerformanceCounter(int64_t *); int __stdcall QueryPerformanceFrequency(int64_t *);")
        local k, a, b, f = ffi.load("kernel32"), ffi.new("int64_t[1]"), ffi.new("int64_t[1]"), ffi.new("int64_t[1]")
        k.QueryPerformanceFrequency(f) k.QueryPerformanceCounter(a)
        for _ = 1, 200 do mod.game.map.set_exit(600001, 2, 600002, 1) end
        k.QueryPerformanceCounter(b) return math.floor(tonumber(b[0] - a[0]) / tonumber(f[0]) * 1e6 / 200)')
[ "$us" -lt 1000 ] || fail "one pass takes $us us"
echo "    res: ok; one pass over the rooms and exits: $us us"
L 'for _, k in ipairs(nav.group(600)) do if not mod.game.flags.area.get(k) then mod.game.flags.area.set(k, 1) end end nav.area.reset() nav.toggle_map("area") return 1' >/dev/null
for _ in $(seq 60); do sleep 1; x=$(L 'local S = nav.area.sheet return S and S.g == 600 and S.n or 0'); [ "$x" = "$HAVE" ] && [ "$(L 'local S = nav.area.sheet return nav.area.warm(S.vw, nav, nav.state, 2)')" = true ] && break; done
is "nav's area map" "$x" "$HAVE"; sleep 1
[ -n "${SHOTS:-}" ] && "$SML" shot "$R" "$SHOTS/bigarea_$ED.png" --x >/dev/null
is "nav errors" "$(L 'return (nav.errors or 0) .. (nav.last_error or "")')" '"0"'
echo "    nav: $HAVE rooms on the area map"
echo "PASS  bigarea.sh $ED"; "$SML" down "$R" >/dev/null

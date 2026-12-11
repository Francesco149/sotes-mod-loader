#!/usr/bin/env bash
# tests/voice_dialogue.sh R [none] — the Japanese DIALOGUE voices, on a running `sml` run R started with `--saves none`
# (SE; --player = the defaults): a new game's intro event must play clips from the voice bank (sotesx_s.dll) while its
# messages are shown.  `none`: the run was started with --no-voice — no clip, and the event runs the same.
# (tests/voice.lua checks the battle voices / monster sounds at the title.)
set -u
R=$1; WANT=${2:-voices}; SML="$(dirname "$0")/../tools/sml"
L() { "$SML" lua "$R" "$1"; }
fail() { echo "FAIL  voice_dialogue.sh  $*"; exit 1; }
for i in $(seq 60); do [ "$(L 'return mod.frame() > 60' 2>/dev/null)" = true ] && break; sleep 1; done
# the message window's clip player (thiscall voice manager; bank, clip id, volume): SE-EN 0x438510 / SE-JP 0x4384d0
L 'local r = mod.mem.read_u32
local va = ({ ["ense-en"] = 0x438510, ["ense-jp"] = 0x4384d0 })[mod.edition]
_G.vd = { n = 0, ids = {}, bank = mod.game.voice.status().bank or 0 }
_G.vd.h = mod.hook.entry(mod.mem.reloc(va), function(c)
  if _G.vd.bank ~= 0 and r(c.esp + 4) == _G.vd.bank then _G.vd.n = _G.vd.n + 1; _G.vd.ids[#_G.vd.ids + 1] = r(c.esp + 8) end
end) return _G.vd.bank' >/dev/null || fail "hook"
for i in $(seq 300); do
  [ "$(L 'return mod.game.map.event() == true')" = true ] && break
  [ "$i" = 300 ] && fail "no event after the new game"
  "$SML" play "$R" "ent*2 .*38" --wait >/dev/null
done
for i in $(seq 14); do "$SML" play "$R" ".*200 ent*10 .*60" --wait >/dev/null; [ "$(L 'return _G.vd.n >= 5')" = true ] && break; done
r=$(L 'return ("%d clips from the bank %08x: %s"):format(_G.vd.n, _G.vd.bank, table.concat(_G.vd.ids, " "))'); echo "    $r"
n=$(L 'return _G.vd.n'); L 'mod.hook.remove(_G.vd.h)' >/dev/null
if [ "$WANT" = none ]; then [ "$n" = 0 ] || fail "clips without a bank"; else [ "$n" -ge 5 ] || fail "only $n dialogue clips"; fi
echo "PASS  voice_dialogue.sh ($WANT)"

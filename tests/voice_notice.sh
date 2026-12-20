#!/usr/bin/env bash
# tests/voice_notice.sh R EDITION — the restart notice on Options → Sound Settings → Select Combat Voice (core/lua/options.lua).
# Starts its own run R with no mods and no saves (a fresh config = the original set is loaded), then restarts it on the config it saved.
#   pick Additional → the row's help says restart; Save and Exit → so does Sound Settings' in the list; back to Original → gone;
#   Additional again, saved, restarted → the voices are loaded and there is no notice.
# SHOTS=DIR writes PNGs there.
set -u
R=$1; ED=${2:-ense-en}; SML="$(dirname "$0")/../tools/sml"; CFG=$(mktemp -d)
L() { "$SML" lua "$R" "$1"; }
P() { "$SML" play "$R" "$1" --wait >/dev/null; }
shot() { [ -n "${SHOTS:-}" ] && "$SML" shot "$R" "$SHOTS/notice-$ED-$1.png" >/dev/null; return 0; }
end() { "$SML" down "$R" >/dev/null; rm -rf "$CFG"; }
fail() { echo "FAIL  voice_notice.sh [$ED] $*"; shot fail; end; exit 1; }
D="D*12 .*20"; U="U*12 .*20"; E="ent*12 .*80"
is() { local n; n=$(L 'return mod.ui.native.status().notice or "none"'); [ "$n" = "\"$1\"" ] || fail "$2: notice $n, want $1"; echo "    $2: $1"; }
options() { "$SML" wait "$R" 'return mod.frame() > 1100' --timeout 120 >/dev/null || fail "no title"
  P "ent*12 .*200 L*12 .*40 L*12 .*40 ent*12 .*300"            # studio logo, then title Options
  local i; for i in $(seq 20); do                              # by the list's own cursor, never by timing
    [ "$(L 'local c = mod.ui.native.status().cursor return c and c.id')" = 42 ] && return 0; P "$D"; done
  fail "not on Sound Settings"; }
row() { P "$E $D $D $D $D $D $D $D"; }          # open the page, down to Select Combat Voice
save() { P "$D $D $D ent*12 .*120"; }
"$SML" up "$R" --edition "$ED" --saves none >/dev/null || fail "up"
options; is none "list, fresh"
row; is none "row, nothing changed"
P "$E $U $E"; is row "Additional picked"; shot row
save; is list "saved, back in the list"; shot list
row; P "$E $D $E"; is none "back to Original"
save; is none "saved Original"
row; P "$E $U $E"; save; is list "Additional saved"
cp "${SML_HOME:-/mnt/ephemeral/sotes-mod-loader}/runs/$R/user/config.dat" "$CFG/" || fail "no config.dat"
"$SML" down "$R" >/dev/null
"$SML" up "$R" --edition "$ED" --saves "$CFG" --keep-config >/dev/null || fail "second up"
echo "    restarted, option 21 default / applied / edited: $(L 'local r = mod.mem.read_u32 local a = r(r(mod.sym.va("opt_settings"))) + 28 * 21 return r(a + 4) .. " / " .. r(a + 8) .. " / " .. r(a + 12)')"
options; is none "restarted: list"
row; is none "restarted: row"
L 'local v = mod.game.voice.status() return v.deluxe > 0 and v.deluxe_ok == v.deluxe' | grep -q true || fail "the additional voices are not loaded after the restart"
P "$E $D $E"; is row "restarted: Original picked"
end; echo "PASS  voice_notice.sh [$ED]"

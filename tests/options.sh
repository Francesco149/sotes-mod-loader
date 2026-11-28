#!/usr/bin/env bash
# tests/options.sh R — mod.ui.native (api 1.14) on a fresh `sml` run R at the title, started with
# `--mods optdemo` (tests/mods/optdemo: one page; add `wardrobe` to also check the recolour page persists).
#   entry      title Options list: our entry sits right after Graphics Settings, its help line is ours
#   page       Enter opens it as retail's options page: our rows, their values, the greyed row
#   popup      a row's pop-up lists our labels; a pick on a staged row changes nothing until Save
#   live       a pick on a live row calls set() at once; the greyed row's state follows it
#   save       Save and Exit calls set() for changed staged rows + on_save
#   cancel     reopen, change, Cancel Changes → Yes: staged rows untouched, live rows put back, on_cancel
#   default    reopen, Default Settings → Yes, Save: every row at its default
# PASS / FAIL on stdout, exit 1 on a FAIL.  Looks: SHOTS=DIR writes PNGs there.
set -u
R=$1; SML="${SML:-$(dirname "$0")/../tools/sml}"
L() { "$SML" lua "$R" "$1"; }
P() { "$SML" play "$R" "$1" --wait >/dev/null; }
W() { "$SML" wait "$R" "$1" --timeout "${2:-300}" >/dev/null; }
shot() { [ -n "${SHOTS:-}" ] && "$SML" shot "$R" "$SHOTS/$1" >/dev/null; return 0; }
fail() { echo "FAIL  options.sh  $*"; shot "options_fail.png"; exit 1; }
D="D*12 .*20"; U="U*12 .*20"; E="ent*12 .*80"
SAVE="$E"
# move the cursor down until the highlighted row is KIND:ID (rows: 0:<row id>; buttons 3:36 Default, 3:37 Cancel, 3:35 Save)
to() { for _ in $(seq 16); do
         c=$(L 'local c = mod.ui.native.status().cursor return c and (c.kind .. ":" .. c.id) or "-"')
         [ "$c" = "\"$1\"" ] && return 0; P "$D"; done; fail "cursor never reached $1 (at $c)"; }
row() { echo "0:$(L "return _G.optdemo.page.rows[$1].id")"; }
st() { L 'local t = _G.optdemo return ("%d %d %d %d %d %d"):format(t.a, t.b, t.live, t.long, t.saves, t.cancels)'; }

s=$(L 'local s = mod.ui.native and mod.ui.native.status() return s and (tostring(s.armed) .. " " .. s.pages) or "none"')
case "$s" in '"true '*) ;; *) fail "service not armed: $s";; esac
W 'return mod.frame() > 1100' || fail "no title"
P "ent*12 .*200 L*12 .*40 L*12 .*40 ent*12 .*300"            # studio logo, then title Option
to "0:$(L 'return _G.optdemo.page.entry_id')"; shot options_list.png
P "$E"; shot options_page.png
o=$(L 'return mod.ui.native.status().open or "none"')
[ "$o" = '"optdemo"' ] || fail "page not open (open = $o)"
echo "    entry + page: $o"
to "$(row 1)"; P "$E $D $D $E"; [ "$(st)" = '"1 2 1 1 0 0"' ] || fail "staged pick changed a value: $(st)"   # Staged → Gamma
to "$(row 3)"; P "$E $D $E"; [ "$(st)" = '"1 2 2 1 0 0"' ] || fail "live pick: $(st)"                    # Live → Two
to 3:35; P "$SAVE"; shot options_saved.png                                                             # Save and Exit
[ "$(st)" = '"3 2 2 1 1 0"' ] || fail "save: $(st)"
echo "    popup / live / save: $(st)"
P "$E"; to "$(row 2)"; P "$E $U $E"; to "$(row 3)"; P "$E $U $E"; shot options_cancel1.png              # Second → On, Live → One
to 3:37; shot options_cancel2.png; P "$E $E"                                                         # Cancel Changes → Yes
[ "$(st)" = '"3 2 2 1 1 1"' ] || fail "cancel: $(st)"   # live set back to Two by the service
echo "    cancel: $(st)"
P "$E"; to 3:36; P "$E $E"; to 3:35; P "$SAVE"                                                           # Default → Yes, Save
[ "$(st)" = '"3 1 1 1 2 1"' ] || fail "default: $(st)"
echo "    default: $(st)"
echo "PASS  options.sh"

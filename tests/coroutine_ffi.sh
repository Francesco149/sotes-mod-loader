#!/usr/bin/env bash
# tests/coroutine_ffi.sh R — a mod's FFI-using coroutine keeps running while a hooked menu is open (starts its own run).
# LuaJIT enters a callback on the Lua thread that last used FFI: a yielded coroutine got the whole menu on its stack.
set -u
R=$1; ED=${2:-ense-en}; S="$(dirname "$0")/../tools/sml"; L() { "$S" lua "$R" "$1"; }
"$S" up "$R" --edition "$ED" --mods corotest --saves steam >/dev/null && "$S" continue "$R" >/dev/null || { echo "FAIL  up"; exit 1; }
L '_G.nt = 0 mod.game.script.on_tick(function() _G.nt = _G.nt + 1 end)' >/dev/null; "$S" wait "$R" 'return _G.nt > 60' --timeout 60 >/dev/null
a=$(L 'return corotest.n'); "$S" play "$R" "f1 .*90" --wait >/dev/null; b=$(L 'return corotest.n'); "$S" play "$R" ".*60" --wait >/dev/null; c=$(L 'return corotest.n')
"$S" play "$R" "esc .*90" --wait >/dev/null; d=$(L 'return corotest.n'); e=$(L 'return corotest.errs .. " " .. (corotest.last or "")'); "$S" down "$R" >/dev/null
echo "    steps: roaming $a, menu $b -> $c, closed $d; errors $e"
[ "$c" -gt "$((b + 30))" ] && [ "$d" -gt "$c" ] && [ "$e" = '"0 "' ] && echo "PASS  coroutine_ffi.sh [$ED]" || { echo "FAIL  coroutine_ffi.sh [$ED]"; exit 1; }

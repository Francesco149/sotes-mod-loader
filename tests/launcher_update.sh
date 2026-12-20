#!/usr/bin/env bash
# tests/launcher_update.sh [OUTDIR] — the Game Mode launcher's Update, end to end on this PC: a made-up home with a Steam
# library, old mods, an old loader, and a slow local server.  Needs Xvfb, xdotool, ffmpeg, a built
# build/dist/FortuneSummonersModLauncher (tools/release_linux.sh).  Pictures go to OUTDIR — LOOK at them.
#   1. cancel mid-download: nothing changed
#   2. update: the window keeps drawing, mods + launcher replaced, the same process restarts as the new one, the loader
#      in the game folder is its own
#   3. a newer loader in the game folder is left alone by an older launcher's Update
set -u
cd "$(dirname "$0")/.."
ROOT=$PWD; OUT=${1:-/tmp/sml-launcher}; BIN=$ROOT/build/dist/FortuneSummonersModLauncher
H=$(mktemp -d /tmp/sml-upd.XXXXXX); mkdir -p "$OUT"; rm -f "$OUT"/*.png
DATA=$H/.local/share/sotes-mod-loader; G=$H/.local/share/Steam/steamapps/common/sotes; LOG=$DATA/launcher.log
pids=(); trap 'kill "${pids[@]}" 2>/dev/null; rm -rf "$H"' EXIT
fails=0
ok()  { echo "ok    $*"; }
bad() { echo "FAIL  $*"; fails=$((fails + 1)); }
until_() { local what=$1; shift; for _ in $(seq 400); do "$@" && return 0; sleep 0.05; done; bad "never: $what"; return 1; }
logged() { grep -qF -- "$1" "$LOG" 2>/dev/null; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

mkdir -p "$DATA" "$G/mods" "$H/srv" "$H/.config/sotes-mod-loader"
{ cat "$BIN"; echo old; } > "$DATA/FortuneSummonersModLauncher"; chmod 755 "$DATA/FortuneSummonersModLauncher"
echo '"AppState" { "appid" "1381770" "installdir" "sotes" }' > "$H/.local/share/Steam/steamapps/appmanifest_1381770.acf"
touch "$G/sotes_en.exe" "$G/sotes.exe"
printf 'MZ oss_loader.cfg an older loader' > "$G/version.dll"
cp "$BIN" "$H/srv/launcher"
python3 - "$ROOT/../sotes-mods/mods" "$H" "$G" > "$H/port" <<'EOF' &
import hashlib, http.server, json, os, shutil, sys, time
mods, home, game = sys.argv[1:4]
srv, entries, inst = home + "/srv", [], {}
class S(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def do_GET(self):
        b = open(srv + self.path, "rb").read()
        time.sleep(0.15)                                  # a round trip
        self.send_response(200); self.send_header("Content-Length", str(len(b))); self.end_headers()
        try:
            for i in range(0, len(b), 65536):             # about 4 MB/s
                self.wfile.write(b[i:i + 65536]); time.sleep(0.016)
        except OSError: self.close_connection = True      # cancelled
h = http.server.ThreadingHTTPServer(("127.0.0.1", 0), S); url = f"http://127.0.0.1:{h.server_port}"
def f(name):
    b = open(f"{srv}/{name}", "rb").read()
    return {"url": f"{url}/{name}", "sha256": hashlib.sha256(b).hexdigest(), "size": len(b)}
for m in ("nav", "trainer", "testroom"):
    files = []
    for n in sorted(os.listdir(f"{mods}/{m}")):
        if not os.path.isfile(f"{mods}/{m}/{n}"): continue
        shutil.copy(f"{mods}/{m}/{n}", f"{srv}/{m}-{n}")
        files.append({"kind": "download", "dest": f"mods/{m}/{n}", **f(f"{m}-{n}")})
    entries.append({"id": m, "name": m, "versions": [{"version": "9.0.0", "files": files}]})
    os.makedirs(f"{game}/mods/{m}"); open(f"{game}/mods/{m}/init.lua", "w").write("-- old\n")
    inst[m] = {"version": "0.0.1", "files": [f"mods/{m}/init.lua"]}
json.dump({"mods": inst, "setup_rev": 1}, open(game + "/oss_installed.json", "w"))
json.dump({"registry_version": 1, "source": {"name": "t"}, "mods": entries,
           "launcher": {"version": "9.9.9", "linux": f("launcher")}}, open(srv + "/registry.json", "w"))
json.dump({"game_path": game, "game_exe": "sotes_en.exe", "sources": [url + "/registry.json"]},
          open(home + "/.config/sotes-mod-loader/launcher.json", "w"))
print(url, flush=True)
h.serve_forever()
EOF
pids+=($!)
until_ "server" test -s "$H/port"; URL=$(cat "$H/port")
D=$(for d in $(seq 90 130); do [ -e /tmp/.X11-unix/X$d ] || { echo $d; break; }; done)
Xvfb ":$D" -screen 0 1280x800x24 -nolisten tcp >/dev/null 2>&1 & pids+=($!)
until_ "X" test -e "/tmp/.X11-unix/X$D"
export DISPLAY=:$D
start() {
    env -u WAYLAND_DISPLAY -u XDG_DATA_HOME -u XDG_CONFIG_HOME -u LOCALAPPDATA HOME="$H" LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=4 \
        SML_LAUNCHER_SOURCE="$URL/registry.json" "$DATA/FortuneSummonersModLauncher" --gamemode >"$H/out" 2>&1 & P=$!; pids+=($P)
}
win()   { W=$(xdotool search --onlyvisible --pid $P 2>/dev/null | tail -1); [ -n "$W" ]; }
nwin()  { xdotool search --onlyvisible --name "SotES Mod Loader" 2>/dev/null | wc -l; }
key()   { xdotool windowfocus --sync "$W" key --delay 70 "$@"; }
shot()  { ffmpeg -loglevel error -y -f x11grab -video_size 1280x800 -i ":$D" -frames:v 1 "$OUT/$1.png"; }
ready() { shot home; [ "$(ffmpeg -loglevel error -i "$OUT/home.png" -vf scale=1:1 -f rawvideo -pix_fmt gray - | od -An -tu1 | tr -d ' ')" -gt 5 ]; }
update() { key Down Down Down Down Down Return; }

start; until_ "window" win; until_ "a picture" ready; sleep 1.5; shot 1-home     # (the mod list arrives)
exe0=$(sha "$DATA/FortuneSummonersModLauncher")
update; sleep 1; shot 1-progress; key Escape; sleep 0.7; shot 1-cancelled
kill -0 $P 2>/dev/null && ok "cancel: running" || bad "cancel: launcher died: $(tail -3 "$H/out")"
[ "$(sha "$DATA/FortuneSummonersModLauncher")" = "$exe0" ] && grep -q -- "-- old" "$G/mods/nav/init.lua" && ! logged "update:" \
    && ok "cancel: nothing changed" || bad "cancel: something changed"

update; sleep 0.4; shot 2-a; sleep 1; shot 2-b; sleep 1; shot 2-c
until_ "updated" logged "update: ✓ Special Edition: mod loader"; until_ "window again" win; sleep 1; shot 2-done
grep -a "download:\|update:" "$LOG"
kill -0 $P 2>/dev/null && ok "update: the same process goes on" || bad "update: process gone: $(tail -3 "$H/out")"
[ "$(nwin)" = 1 ] && ok "update: one window" || bad "update: $(nwin) windows"
[ "$(sha "$DATA/FortuneSummonersModLauncher")" = "$(sha "$BIN")" ] && ok "update: launcher replaced" || bad "update: launcher not replaced"
python3 -c 'import sys; sys.exit(open(sys.argv[1],"rb").read() not in open(sys.argv[2],"rb").read())' "$G/version.dll" "$BIN" \
    && [ "$(stat -c %s "$G/version.dll")" -gt 1000000 ] && ok "update: the loader is the new launcher's" || bad "update: loader not replaced"
for m in nav trainer testroom; do cmp -s "$G/mods/$m/init.lua" "$ROOT/../sotes-mods/mods/$m/init.lua" || bad "update: $m not updated"; done
logged "✗" && bad "update: an error line"
ms=$(sed -n 's/.*longest frame \([0-9]*\) ms.*/\1/p' "$LOG" | tail -1)
[ "${ms:-9999}" -lt 250 ] && ok "update: longest frame $ms ms" || bad "update: the window froze for ${ms:-?} ms"

printf 'MZ oss_loader.cfg oss_loader_version=99.0.0;' > "$G/version.dll"; s=$(sha "$G/version.dll")
n=$(grep -c "update:" "$LOG"); key Return; sleep 0.5; update
until_ "second update" sh -c "[ \$(grep -c 'update:' '$LOG') -gt $n ]"
[ "$(sha "$G/version.dll")" = "$s" ] && ok "newer loader: kept" || bad "newer loader: replaced by an older one"
[ $fails = 0 ] && echo "PASS  launcher_update.sh (pictures: $OUT)" || { echo "FAIL  launcher_update.sh: $fails"; exit 1; }

#!/usr/bin/env python3
"""deck — drive a Steam Deck (Game Mode) over ssh, for agents: screenshots, keys, launch, refresh, TDP, power.

  tools/deck/deck shot [OUT.png]            # gamescope screenshot of what the panel shows (default /tmp/deck.png)
  tools/deck/deck key KEY[:MS] ...          # virtual keyboard taps (uinput, root): enter, z, x, up, f10, ... ; :MS = hold
  tools/deck/deck launch [APPID] [--option N]  # steam://rungameid; answers Steam's launch-option chooser (N = row)
  tools/deck/deck stop                      # kill the running game (wineserver/proton of the game, not Steam)
  tools/deck/deck refresh [HZ|reset]        # panel refresh (40..60 LCD, 45..90 OLED): gamescope refresh cycle; prints the DRM mode
  tools/deck/deck fpslimit [N|0]            # the GAMESCOPE_FPS_LIMIT root atom (no effect measured; refresh N limits)
  tools/deck/deck tdp [W|reset]             # APU power cap (amdgpu power1_cap); reset = 15 W default
  tools/deck/deck power [--secs N] [--every S] [--csv F]  # sample APU W, battery W, clocks, temps, fan, game CPU%
  tools/deck/deck awake [SECS|off|status]   # keep the Deck awake: an F24 tap every SECS (default 120) from the daemon
  tools/deck/deck input-stop                # end the input daemon (and the keep-awake)
  tools/deck/deck info                      # model, SteamOS, panel rates, AC, battery, gamescope
  tools/deck/deck lua 'return 1' | ping     # the loader's dev server (devserver=47700 in rml_loader.cfg) through ssh
  tools/deck/deck sh 'cmd'                  # run as deck (Game Mode env: XDG_RUNTIME_DIR, DISPLAY=:0)

Host: DECK_HOST (default steamdeck); needs ssh keys for deck@ and root@.  Nothing is installed on the deck: every
command is a one-shot ssh with an inline script; `key` starts tools/deck/input_daemon.py as root in /tmp (one
persistent uinput keyboard: Steam's UI swallows the first key of a NEW device; gone at reboot,
`deck input-stop` ends it).  gamescope reads uinput like a USB keyboard: the focused window gets it, Steam's UI too.  Doc: docs/STEAMDECK.md.
"""
import argparse
import csv
import json
import os
import subprocess
import sys
import time

HOST = os.environ.get("DECK_HOST", "steamdeck")
ENV = "export XDG_RUNTIME_DIR=/run/user/1000 DISPLAY=:0;"


def ssh(user, script, timeout=120, check=False, capture=True, stdin=None):
    r = subprocess.run(["ssh", "-o", "BatchMode=yes", "-o", "ConnectTimeout=10", f"{user}@{HOST}", "bash -s"],
                       input=script, text=True, capture_output=capture, timeout=timeout)
    if check and r.returncode:
        sys.exit(f"deck: {user}@{HOST} failed ({r.returncode}): {r.stderr.strip()}")
    return r


HERE = os.path.dirname(os.path.abspath(__file__))


def inject(mode, keys, pre=""):
    budget = 30 + sum(int(k.partition(':')[2] or 80) for k in keys) // 1000
    daemon = open(os.path.join(HERE, "input_daemon.py")).read()
    r = ssh("root", f"""
if ! [ -f /tmp/deck_input.pid ] || ! kill -0 "$(cat /tmp/deck_input.pid)" 2>/dev/null; then
  cat > /tmp/deck_input.py <<'DAEMONEOF'
{daemon}
DAEMONEOF
  nohup python3 /tmp/deck_input.py >/tmp/deck_input.log 2>&1 &
  for i in $(seq 50); do [ -p /tmp/deck_input.fifo ] && break; sleep 0.1; done
  sleep 2.5   # the new devices settle in libinput / gamescope / Steam
fi
{pre}
[ -z "{' '.join(keys)}" ] && exit 0
d=/tmp/deck_input.done.$$
echo "{mode} {' '.join(keys)} $d" > /tmp/deck_input.fifo
for i in $(seq {budget * 10}); do [ -f $d ] && break; sleep 0.1; done
unlink $d 2>/dev/null
""", timeout=budget + 30)
    if r.returncode:
        sys.exit(r.stderr)


def cmd_shot(a):
    out = a.out or "/tmp/deck.png"
    ssh("deck", ENV + "rm -f /tmp/deck_shot.png; gamescopectl screenshot /tmp/deck_shot.png >/dev/null 2>&1;"
        "for i in $(seq 30); do [ -s /tmp/deck_shot.png ] && break; sleep 0.2; done", check=True)
    time.sleep(0.3)
    subprocess.run(["scp", "-q", f"deck@{HOST}:/tmp/deck_shot.png", out], check=True)
    print(out)


def cmd_key(a):
    inject("key", a.keys)





def game_running(game="recettear.exe"):
    r = ssh("deck", f"pgrep -f -i 'common/.*/{game}' | head -1")
    return bool(r.stdout.strip())


def cmd_launch(a):
    if game_running(a.exe):
        sys.exit("deck: the game is already running (deck stop first)")
    for attempt in range(3):
        ssh("deck", ENV + f"timeout 20 steam -ifrunning steam://rungameid/{a.appid} >/dev/null 2>&1", check=False)  # foreground: a backgrounded call dies with the ssh session
        if a.option is None:
            break
        # Steam's launch-option chooser: row N, then "Ask me each time" (keeps the owner's chooser).  The chooser can
        # take a few seconds; a keypress before it is up is lost, so verify the process and retry from a clean state.
        time.sleep(6)
        inject("key", ["down"] * a.option + ["return:150", "wait:1500", "down", "return:150"])
        for _ in range(15):
            time.sleep(2)
            if game_running(a.exe):
                print(f"launched {a.appid} (attempt {attempt + 1})")
                return
        inject("key", ["esc", "wait:600", "esc", "wait:600", "esc"])
        time.sleep(2)
    else:
        sys.exit("deck: launch failed (no game process after 3 attempts; deck shot to look)")
    print("launched", a.appid)


def cmd_stop(a):
    r = ssh("deck", f"""
for p in $(pgrep -f 'steamapps/common/{a.game}/.*\\.exe'); do kill $p 2>/dev/null; done
sleep 2
for p in $(pgrep -f 'compatdata/{a.appid}/pfx.*wineserver|steamapps/common/{a.game}/'); do kill -9 $p 2>/dev/null; done
pgrep -f -a 'steamapps/common/{a.game}/' | grep -v pgrep || echo stopped""")
    print(r.stdout.strip())


def xprop(atom, val):
    if val is None:
        return ENV + f"xprop -root {atom}"
    if val == "reset":
        return ENV + f"xprop -root -remove {atom}; xprop -root {atom}"
    return ENV + f"xprop -root -f {atom} 32c -set {atom} {int(val)}; xprop -root {atom}"


def panel_mode():
    r = ssh("root", "grep -m1 -h 'mode:' /sys/kernel/debug/dri/0/state")
    return r.stdout.strip()


def cmd_refresh(a):
    # gamescope's own refresh-cycle command switches the panel mode (what Steam's QAM refresh slider ends up doing);
    # setting the GAMESCOPE_DYNAMIC_REFRESH root atom by hand does NOT change the mode (measured, SteamOS 3.9.5).
    # Steam may put its own per-game value back when the focus changes.
    if a.hz is not None:
        ssh("deck", ENV + f"gamescopectl debug_set_fps_limit {60 if a.hz == 'reset' else int(a.hz)} >/dev/null 2>&1", check=True)
        time.sleep(1.5)
    print(panel_mode())


def cmd_fpslimit(a):
    print(ssh("deck", xprop("GAMESCOPE_FPS_LIMIT", a.n)).stdout.strip())


def cmd_tdp(a):
    w = 15 if a.w == "reset" else a.w
    s = "h=$(grep -l amdgpu /sys/class/hwmon/hwmon*/name | head -1 | xargs dirname);"
    if w is not None:
        s += f"echo {int(float(w) * 1e6)} > $h/power1_cap;"
    s += "echo cap=$(( $(cat $h/power1_cap) / 1000000 ))W max=$(( $(cat $h/power1_cap_max) / 1000000 ))W"
    print(ssh("root", s, check=True).stdout.strip())


SAMPLER = r'''
import glob, json, os, sys, time
secs, every, game = float(sys.argv[1]), float(sys.argv[2]), sys.argv[3]
def hw(name):
    for d in glob.glob("/sys/class/hwmon/hwmon*"):
        if open(d + "/name").read().strip() == name: return d
gpu, deckhw, k10, bat = hw("amdgpu"), hw("steamdeck_hwmon"), hw("k10temp"), "/sys/class/power_supply/BAT1"
def rd(p, d=None):
    try: return open(p).read().strip()
    except OSError: return d
def num(p): v = rd(p); return float(v) if v not in (None, "") else None
def sclk():
    for l in (rd(gpu + "/device/pp_dpm_sclk") or "").splitlines():
        if "*" in l: return int(l.split()[1].rstrip("Mhz"))
def cpu_mhz():
    f = [num(p) for p in glob.glob("/sys/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_cur_freq")]
    f = [x for x in f if x]; return round(sum(f) / len(f) / 1000) if f else None
def game_ticks():
    t = 0
    for p in glob.glob("/proc/[0-9]*/cmdline"):
        try:
            if game.encode() in open(p, "rb").read():
                s = open(p[:-7] + "stat").read().rsplit(")", 1)[1].split(); t += int(s[11]) + int(s[12])
        except OSError: pass
    return t
hz = os.sysconf("SC_CLK_TCK"); t0 = time.time(); g0 = game_ticks(); last = t0
while time.time() - t0 < secs:
    time.sleep(every); now = time.time(); g1 = game_ticks()
    v, c = num(bat + "/voltage_now"), num(bat + "/current_now")
    r = {"t": round(now - t0, 1),
         "apu_w": round(num(gpu + "/power1_average") / 1e6, 2) if num(gpu + "/power1_average") else (round(num(gpu + "/power1_input") / 1e6, 2) if num(gpu + "/power1_input") else None),
         "bat_w": round(v * c / 1e12, 2) if v and c else None,
         "bat_status": rd(bat + "/status"), "bat_pct": rd(bat + "/capacity"),
         "gpu_mhz": sclk(), "cpu_mhz": cpu_mhz(), "gpu_busy": rd(gpu + "/device/gpu_busy_percent"),
         "apu_c": round(num(k10 + "/temp1_input") / 1000, 1) if k10 else None,
         "fan": rd(deckhw + "/fan1_input") if deckhw else None,
         "game_cpu": round((g1 - g0) / hz / (now - last) * 100, 1)}
    g0, last = g1, now
    print(json.dumps(r), flush=True)
'''


def cmd_power(a):
    r = ssh("deck", f"cat > /tmp/deck_sampler.py <<'EOF'\n{SAMPLER}\nEOF\npython3 /tmp/deck_sampler.py {a.secs} {a.every} '{a.game}'\n",
            timeout=a.secs + 60, check=True)
    rows = [json.loads(l) for l in r.stdout.splitlines() if l.startswith("{")]
    if a.csv:
        with open(a.csv, "w", newline="") as f:
            w = csv.DictWriter(f, fieldnames=list(rows[0]))
            w.writeheader()
            w.writerows(rows)
    if not a.quiet:
        for x in rows:
            print(json.dumps(x))
    def avg(k):
        v = [x[k] for x in rows if isinstance(x.get(k), (int, float))]
        return round(sum(v) / len(v), 2) if v else None
    def favg(k):
        v = [float(x[k]) for x in rows if x.get(k) not in (None, "")]
        return round(sum(v) / len(v), 1) if v else None
    print("AVG " + json.dumps({"n": len(rows), "apu_w": avg("apu_w"), "bat_w": avg("bat_w"), "gpu_mhz": avg("gpu_mhz"),
                               "cpu_mhz": avg("cpu_mhz"), "gpu_busy": favg("gpu_busy"), "apu_c": avg("apu_c"),
                               "fan": favg("fan"), "game_cpu": avg("game_cpu"),
                               "bat_status": rows[-1]["bat_status"] if rows else None}))


DEV = r'''
import binascii, socket, sys
port, line = int(sys.argv[1]), sys.argv[2]
if line.startswith("lua "):
    line = "lua " + binascii.hexlify(line[4:].encode()).decode()
s = socket.create_connection(("127.0.0.1", port), timeout=30); s.sendall(line.encode() + b"\n"); buf = b""
while not buf.endswith(b"\n"):
    k = s.recv(65536)
    if not k: break
    buf += k
t = buf.decode(errors="replace").rstrip("\n"); st, _, p = t.partition(" ")
print(p.replace("\\n", "\n").replace("\\\\", "\\")); sys.exit(0 if st == "ok" else 1)
'''


def dev(port, line):
    r = ssh("deck", f"cat > /tmp/deck_dev.py <<'EOF'\n{DEV}\nEOF\npython3 /tmp/deck_dev.py {port} " + "'" + line.replace("'", "'\\''") + "'")
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def cmd_lua(a):
    ok, out = dev(a.port, ("lua " + a.code) if a.code != "ping" else "ping")
    print(out)
    sys.exit(0 if ok else 1)


def cmd_awake(a):
    if a.secs == "status":
        pass
    elif a.secs == "off":
        ssh("root", "rm -f /tmp/deck_input.awake", check=True)
    else:
        inject("key", [], pre=f"echo {float(a.secs or 120)} > /tmp/deck_input.awake")
    r = ssh("root", "cat /tmp/deck_input.awake 2>/dev/null || echo off;"
            "[ -f /tmp/deck_input.pid ] && kill -0 $(cat /tmp/deck_input.pid) 2>/dev/null && echo daemon up || echo daemon down")
    print("awake every", " ".join(r.stdout.split()))
    print(ssh("deck", ENV + "xprop -root GAMESCOPE_INPUT_COUNTER").stdout.strip())


def cmd_input_stop(a):
    print(ssh("root", "rm -f /tmp/deck_input.awake; [ -f /tmp/deck_input.pid ] && kill $(cat /tmp/deck_input.pid) && unlink /tmp/deck_input.pid && unlink /tmp/deck_input.fifo && echo stopped || echo 'not running'").stdout.strip())


def cmd_info(a):
    print(ssh("deck", ENV + """
echo "model: $(cat /sys/class/dmi/id/board_name) ($(cat /sys/class/dmi/id/product_name))"
. /etc/os-release; echo "os: $PRETTY_NAME $VERSION_ID $(cat /etc/steamos-release 2>/dev/null | head -1)"; uname -r
gamescopectl 2>/dev/null | grep -E 'Model|ValidRefresh|version'
echo "AC: $(cat /sys/class/power_supply/ACAD/online)  battery: $(cat /sys/class/power_supply/BAT1/status) $(cat /sys/class/power_supply/BAT1/capacity)%"
xprop -root GAMESCOPE_DYNAMIC_REFRESH GAMESCOPE_FPS_LIMIT 2>/dev/null
""").stdout.strip())


def cmd_sh(a):
    r = ssh("deck", ENV + a.cmd, capture=False, timeout=a.timeout)
    sys.exit(r.returncode)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    s = p.add_subparsers(dest="cmd", required=True)
    x = s.add_parser("shot"); x.add_argument("out", nargs="?"); x.set_defaults(f=cmd_shot)
    x = s.add_parser("key"); x.add_argument("keys", nargs="+"); x.set_defaults(f=cmd_key)
    x = s.add_parser("launch"); x.add_argument("appid", nargs="?", default="1381770")
    x.add_argument("--option", type=int); x.add_argument("--exe", default="sotes"); x.set_defaults(f=cmd_launch)
    x = s.add_parser("stop"); x.add_argument("--game", default="sotes"); x.add_argument("--appid", default="1381770")
    x.set_defaults(f=cmd_stop)
    x = s.add_parser("refresh"); x.add_argument("hz", nargs="?"); x.set_defaults(f=cmd_refresh)
    x = s.add_parser("fpslimit"); x.add_argument("n", nargs="?"); x.set_defaults(f=cmd_fpslimit)
    x = s.add_parser("tdp"); x.add_argument("w", nargs="?"); x.set_defaults(f=cmd_tdp)
    x = s.add_parser("power"); x.add_argument("--secs", type=float, default=30); x.add_argument("--every", type=float, default=1)
    x.add_argument("--csv"); x.add_argument("--game", default="sotes"); x.add_argument("-q", "--quiet", action="store_true")
    x.set_defaults(f=cmd_power)
    x = s.add_parser("info"); x.set_defaults(f=cmd_info)
    x = s.add_parser("awake"); x.add_argument("secs", nargs="?"); x.set_defaults(f=cmd_awake)
    x = s.add_parser("input-stop"); x.set_defaults(f=cmd_input_stop)
    x = s.add_parser("lua"); x.add_argument("code"); x.add_argument("--port", type=int, default=int(os.environ.get("DECK_DEVPORT", 47700)))
    x.set_defaults(f=cmd_lua)
    x = s.add_parser("sh"); x.add_argument("cmd"); x.add_argument("--timeout", type=int, default=120); x.set_defaults(f=cmd_sh)
    a = p.parse_args()
    a.f(a)


if __name__ == "__main__":
    main()

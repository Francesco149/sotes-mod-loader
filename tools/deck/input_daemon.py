# deck-tool input daemon — runs as root ON THE DECK (tools/deck/deck copies it to /tmp and starts it on first use).
#
# One long-lived virtual keyboard (uinput, python-evdev ships with SteamOS).  Steam's UI swallows the
# first key from a NEW device (it switches its button glyphs to keyboard), so one-shot devices lose keys; a persistent
# device makes every later key count.  Gone at reboot; `deck input-stop` ends it.
#
# Protocol: one line per batch written to /tmp/deck_input.fifo:  "key TOKEN ... DONE_PATH"
#   TOKEN = name[:hold_ms] | wait:ms ;  DONE_PATH is created when the batch is through.
# No virtual gamepad: a persistent fake Xbox pad makes Steam treat it as an external controller (its "External
# Controller Translation" notice, and it can take the player-1 slot from the Deck's own controls).
#
# Keep-awake: while /tmp/deck_input.awake holds a number N, an F24 tap every N s (no game binds F24).  Every uinput
# event bumps gamescope's GAMESCOPE_INPUT_COUNTER root atom, the activity Steam's idle dim / screensaver / suspend
# timers watch (measured: one tap = +2).  `deck awake [N|off]` writes / removes the file.
import os
import threading
import time

from evdev import UInput, ecodes as e

FIFO = "/tmp/deck_input.fifo"

keys = {}
for k in dir(e):
    if k.startswith("KEY_"):
        v = getattr(e, k)
        if isinstance(v, int) and 0 < v < 0x100:
            keys.setdefault(k[4:].lower(), v)
keys.update({"esc": e.KEY_ESC, "return": e.KEY_ENTER, "ctrl": e.KEY_LEFTCTRL, "shift": e.KEY_LEFTSHIFT,
             "alt": e.KEY_LEFTALT})
kbd = UInput({e.EV_KEY: sorted(set(keys.values()))}, name="deck-tool keyboard")

if not os.path.exists(FIFO):
    os.mkfifo(FIFO, 0o600)
with open("/tmp/deck_input.pid", "w") as f:
    f.write(str(os.getpid()))


AWAKE = "/tmp/deck_input.awake"
lock = threading.Lock()


def keep_awake():
    last = 0.0
    while True:
        time.sleep(5)
        try:
            every = float(open(AWAKE).read().strip() or 120)
        except (OSError, ValueError):
            continue
        if time.time() - last >= every:
            with lock:
                tap(kbd, e.EV_KEY, e.KEY_F24, 1, 0, 30)
            last = time.time()


threading.Thread(target=keep_awake, daemon=True).start()


def tap(dev, typ, code, on, off, ms):
    dev.write(typ, code, on); dev.syn(); time.sleep(ms / 1000)
    dev.write(typ, code, off); dev.syn()


while True:
    with open(FIFO) as fifo:
        for line in fifo:
            tok = line.split()
            if len(tok) < 2:
                continue
            mode, spec, done = tok[0], tok[1:-1], tok[-1]
            for s in spec:
                if s.startswith("wait:"):
                    time.sleep(int(s[5:]) / 1000)
                    continue
                k, _, ms = s.partition(":")
                ms = int(ms or 80)
                try:
                    with lock:
                        tap(kbd, e.EV_KEY, keys[k.lower()], 1, 0, ms)
                except KeyError:
                    pass
                time.sleep(0.12)
            open(done, "w").close()

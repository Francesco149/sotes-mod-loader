# Steam Deck — workflow, knowledge, Fortune Summoners results

Single source for Deck work on this loader.  Part 1 (the engine-agnostic workflow: access, `tools/deck/deck`, traps,
power knobs, Proton facts) is `../recettear-mod-loader/docs/STEAMDECK.md` Part 1 — the same tool is copied here
(`tools/deck/`, defaults retargeted to app 1381770 / `sotes`).  Part 2 is SotES, first measured 2026-12-06 on the
owner's Deck (LCD, SteamOS 3.9.5, Proton 11.0-3 for the SE, Proton Experimental 11 for the 2012 edition).

## Part 1 additions (beyond Recettear's)
- `tools/deck/deck launch 1381770 --option N --exe sotes_en.exe`: the SE always shows Steam's chooser (row 0 Japanese
  Version = `sotes.exe`, row 1 English Version = `sotes_en.exe`); `--option` answers it and keeps "Ask me each time".
  `launch 203510 --exe sotes.exe` (no chooser).  With a default
  stored (`DefaultLaunchOption` in `localconfig.vdf`, seen 2026-12-20) there is no chooser and `--option` does nothing: check which exe runs.  `stop --game sotes` / `stop --game "Fortune Summoners" --appid 203510`.
- A window that isn't gamescope's focus can be captured with `ffmpeg -f x11grab -window_id 0x… -i :1 -frames:v 1`
  (the game's Xwayland is `:1`; `xwininfo -root -tree` lists the windows; no xwd on SteamOS).  `deck shot` = the
  focused app only.
- Unmapping a stray window by hand (diagnosis only): python ctypes `XUnmapWindow` on `:1` (libX11 is there).
- **The SE's saves are in Steam Cloud**: `common/sotes/user/*.sdt` + `user/config.dat` (appinfo autocloud).  Back them
  up before a test (`~/sotes-backup/` on the owner's Deck), load saves but never save, cancel option pages (Back on a
  page = Save).  The loader / launcher write nothing in `user/`.
- Test pad: `../recettear-mod-loader/tools/pad/xpad.py` as root on the Deck (python-evdev is installed): Steam takes
  it as an external controller and merges it into XInput pad 0 under the app's layout; quit it after the test.

## Part 2 — Fortune Summoners

### The two Steam apps
| | Special Edition | 2012 English release |
|---|---|---|
| appid / folder | 1381770 / `steamapps/common/sotes` | 203510 / `steamapps/common/Fortune Summoners` |
| exes | `sotes_en.exe` (EN), `sotes.exe` (JP); Steam's chooser every launch | `sotes.exe` |
| BGM | 62 unique WMA tracks: `sotesw.dll` 46, `sotesp.dll` 2, `sotesx_d2.dll` 13 (arranged), `sotesd_en.dll` 1 | `sotesw.dll` 46 |
| saves | `user/` (Steam Cloud) | `user/` (no cloud seen) |
| Steam Input default | Gamepad (the game's XB-style pad layout works) | **Keyboard (WASD) and Mouse** (Valve's default for the app) |

### Status
| | stock (Proton) | with the loader |
|---|---|---|
| boot | the game's mode dialog (Windowed / Fullscreen / Zoom) — xalia (Proton) makes it pad-navigable | dialog auto-dismissed (`skip_launcher`) |
| **music** | **none**: exact-zero audio (see below) | plays: `bgmfix` → Ogg made from your DLLs |
| **focus** | **the game never gets the focus**: gamescope focuses the 320×240 "ActiveMovie Window" (Proton's test pattern) — "bring the game to front by hand" | fixed (`bgmfix` hides the video window) |
| picture | 640×480 window, gamescope scales it (soft) | borderless 1280×800: **16:10 view 768×480 at exactly 5/3**, sharp-bilinear (SE); 4:3 pillarbox 1066×800 (2012) |
| speed | GetTickCount-paced room loop, independent of the refresh | 62.5 ticks/s at 60 and 40 Hz; presents 60 / 40, interpolated (`fps=auto`) |
| render rate | **uncapped**: ~460 fps at the title, 11.6 W APU | vsync'd: 60 fps, ~3.8 W at the title |
| fonts | Proton ships `cour.ttf` + `msgothic.ttc`: menus, dialogue (Courier New) and the JP edition's text with furigana render cleanly | same |
| controls (SE) | Steam Input Gamepad + the SE's own XB layout: A attack, B jump, Y magic / sword, X examine, RT switch character, LT quick-heal, Start menu, LB follow mode, RB magic use, right stick spells 1-4, RS click spellbook; View, L3, Pause, POV unbound | + nav: View = hints, L3 = world map (`mod.input.gamepad()`) |
| controls (2012) | Steam's default layout sends WASD: wrong for this game (arrows / X C Z / Enter / F1-F6), and no pad reaches DirectInput | same — pick Steam's **Gamepad** layout; the game's own pad defaults then: A heal item, B jump, X attack, Y magic, LB spellbook, View POV, L3 switch character, R3 menu (remap in Options → Gamepad Setup).  The owner's own "FS Deck" keyboard layout (workshop 3741390629) also works |

### Why there's no music, and the focus bug (both editions)
Retail writes each track's WMA resource to `%TEMP%\lizXXXX.wma` and DirectShow-`RenderFile`s it (port `sound_dev.c`
0x5bc150 / 0x5bab10).  Proton has no WMA decoder (its gst-libav links libavcodec.so.58, absent from the Steam runtime),
and its media converter answers the unknown ASF with a placeholder **video** stream (`shadercache/1381770/
placeholder-video-used`).  quartz renders it into a top-level "ActiveMovie Window" per track; gamescope focuses that
window, so keys / pad go to it, never to the game (unmapping it by hand gave the game the focus).  The loader's
`core/bgmfix.c` (on under Wine): every `RenderFile` → `IVideoWindow` AutoShow / Visible off; a `.wma` → its FNV-1a-64
→ `oss_bgm\<hex>.ogg` when present (the launcher's setup makes them once with the system ffmpeg: ~45 s, 123 MB on the
SE; `steamdeck/bgm_transcode.py` is the reference).  Proton's GStreamer has ogg / vorbis.  Measured: music RMS ~600
(was 0), no ActiveMovie window, `mod.game.sound.bgmfix()` counters.

### Power and smoothness (APU W on AC, gameplay, Archmage's Tower bedroom, 15 s averages)
| configuration | ticks/s | presents/s | APU W | game CPU |
|---|---|---|---|---|
| loader, 60 Hz, fps auto | 62.6 | 59.6 | 4.19 | 117 % |
| loader, 60 Hz, fps 60 (no interpolation) | 62.5 | 60 | 4.49 | 117 % |
| loader, 40 Hz, fps auto | 62.5 | 40.0 | 4.05 | 81 % |
| loader, 40 Hz, TDP 4 W | 62.3 | 40.0 | 3.75 | 82 % |
| loader, 60 Hz, TDP 4 W | 62.7 | 60.0 | 4.65 | 117 % |
| loader, 60 Hz, TDP 3 W | 63.0 | **49.1** | 3.22 | 166 % |
| loader + `renderer=no3d`, 60 Hz | 62.5 | 60.0 | 4.48 | **76 %** |
| loader + no3d, 60 Hz, TDP 3 W | 62.5 | 56.0 | 3.22 | 120 % |
| **loader + no3d, 40 Hz, TDP 3 W** | **62.4** | **40.0** | **3.30** | 74 % |
| stock, title (uncapped) | — | ~460 | 11.6 | 129 % |

`renderer=no3d` = Wine's software DirectDraw (prefix `AppDefaults\<exe>\Direct3D`): the game is pure DirectDraw and the
loader presents through D3D11 / DXVK, so wined3d's GPU path (a CS thread at ~31 % + a readback per frame) is wasted.
The game itself is CPU-bound software rendering (main thread ~68 %).

### Combat, title and boot smoothness (2026-12-06, round 2; perf on the Deck: `perf record -p <pid>`, root)
Owner's report: the launcher flashes before the game, the title animation runs at low fps for a few seconds, combat
drops to ~50 fps at ~10 W.  A/B on the same save + the same spawned wave (9 casters / slimes, JP SE, 15 s, AC):

| | combat fps (loader's present-pace log) | APU W |
|---|---|---|
| `gdi_fastarc=off` (= before) | 57–60 with dips to 40 (earlier fights this session: 25–39) | 9.25 |
| `gdi_fastarc=on` (final build) | 57–60 | 7.26 |

Main-thread hot spots as each step landed: Wine's region unions for wide pens (`NtGdiArcInternal` 43 % +
`dibdrv_PolyPolyline` 14 %) → Arc as a FillRgn ring (`dibdrv_PaintRgn`: a float `lp_to_dp` per rect) → Arc spans into
the DIB → Polyline spans (first build: x87 `floor` / `fldcw` per capsule, fixed with SSE2 math) → what's left: GDI
text (`ExtTextOutW` ~7 %) and the game itself.

- **Magic circles** = retail GDI on the back-buffer DC: full-ellipse `Arc` + pentagram `Polyline` per pen of a glow
  stack 15 / 11 / 7 / 1 px (OpenSummoners quirk #189).  Wine strokes a wide pen as one polygon region per segment +
  round joins, all unioned: `core/gdifast.c` (`gdi_fastarc=on`, default on every platform) draws the same stroke as spans
  straight into the DIB (ring = grown − shrunk ellipse; polyline = one capsule per segment).  Against Wine's own
  output (`core/test/arc_ring_test.c`, `core/test/gdifast_direct_test.c`): same shapes, edge pixels differ (~3 % of a
  round ring's stroke, ~6 % of a polyline's: Wine rounds its polygons); 36 wide arcs 86 ms → 1.3 ms (desktop).
  Counters: `mod.gfx.info().arc_direct / arc_slow / polyline_direct / polyline_slow` (slow = 1-px pens, left to GDI).
  **Native Windows** (on by default there too, for low-end PCs): the surface DC is a DIB there as well (the direct
  path runs: 17.7k arcs / 201k polylines in a session on the test box); a frame with three circles costs GDI 1.32 ms,
  the spans 0.84 ms (Wine: 53 ms vs 1.27 ms); polyline sampling per platform (Windows GDI fit: 1.7 % of edge px).
- **Title lag** = the `nav` mod painting its world map (fbm noise, interpreted Lua: ~6 s of the engine thread at
  768 wide) in 16-row slices from frame 120 → 24–39 fps for seconds.  Now: 3 ms slices (os.clock) and a cache in
  `mod_data\nav\worldmap-v1-<width>.rgba` (later boots load it).  Boot after: 59–60 fps throughout.
- **Launcher flash**: `skip_launcher` clicked Launch only once the dialog was on screen (a 25 ms poll).  Now
  `DialogBoxParamA(0x2711)` is hooked from the loader thread and Launch is sent inside `WM_INITDIALOG`, so the dialog
  ends before it is shown (log: `launcher dismissed before it was shown`); the poll stays as the fallback.
- Still on the table: Wine's dsound mixer thread (~22 % of a core in combat: the SFX are 22050 Hz mono, so every voice
  runs Wine's FIR resampler to the device rate; a lower shared rate would also downsample the music), GDI text
  (~7 % of the main thread), the loader's own present (`convert_to_rgba` + `ddp_on_present`, a CPU 24→32 bpp copy per
  frame: the top item on static screens), LuaJIT runs with the JIT compiled out (`LUAJIT_DISABLE_JIT`).

### World map and room entry (2026-12-06, round 3)
Owner's report (the showcase clip, MangoHud): 53 fps while the world map is up, 41 → 51 fps going through the door to
the harpies from the Weathervane Tower save (room 410210 → 410190).  Measured with the loader's own trace
(`mod.gfx.trace().renders`: present-paced render starts; a missed vblank = cumulative drift past n × 16.67 ms) + `perf`
sliced to the stall (Wine's QPC and perf share CLOCK_MONOTONIC).

| | before | after |
|---|---|---|
| world map up (10 s) | ~8 % of frames late, max 34–49 ms | 60: p99 17.2 ms; first open after boot absorbed by the present queue |
| nav map frame, engine-thread primitives | full-view `gfx.image` 2.4 ms, `gfx.text` 0.1 / 0.25 ms (outlined), measure 0.075 ms × ~45 labels | 0.88 ms, ~0.004 ms, 0.001 ms |
| guarded reads (`mem_readable`) | ~726 VirtualQuery syscalls a frame (~7 % of a fight's engine-thread samples) | 43 a frame (the rest from the region cache) |
| fight after the room is up (5 runs) | 0–1 missed vblanks | 0 missed |
| the door itself | 300–500 ms stall + ~100 ms at +0.6 s | same: the game's own loading (below) |

- **Mod text** (`mod.gfx.text`): every call was a surface GetDC + up to 9 TextOuts + a CreateFont whenever size / face
  changed (nav alternates 11 / 12 / 13 / 18).  Now each (face, size, bold, string) is rendered by GDI once into a
  private DIB, kept as a mask (outline = its 8-neighbour dilation), stamped afterwards: 0 differing pixels against the
  GDI path (3589 ink px incl. outlines, wine).  **`gfx.fill` / `gfx.image`**: the SE back buffer is **24 bpp** (b8g8r8);
  fast paths for 24 and 16 bpp with blend()'s exact arithmetic (565 checked exhaustively vs the generic path).
- **`mem_readable` / `mem_writable`** (`core/mem.c`): while the executor runs the frame's jobs / on_frame / UI snapshot
  (no game code in between), the engine thread reuses the regions VirtualQuery returned (16 slots, reset per scope and
  after `mem.patch`).  Typed hooks inside game code and other threads still ask the OS.
- **The game's own text is antialiased under Wine** (its CreateFontIndirectA fonts, default quality → Wine's grayscale
  AA): retail TextOutA's one glyph at a time (port `text-glyph-pipeline.md`), ~12 % of a fight's engine thread (floor()
  inside NtGdiExtTextOutW, GetTextExtentEx / GetTextMetrics / SelectFont per glyph).  A per-glyph mask cache was built
  and dropped: every glyph came out AA (0 of 467k eligible), and reproducing Wine's AA blend is Wine-version-specific.
  Open option (owner's call — changes the look): crisp (non-AA) game fonts, which would make that cache exact.
- **The room-entry stall is retail's synchronous sprite loading** (port `frame_load.c`): the frame cut's per-cell trim
  boxes (SE 0x5df270 = enold 0x5b6f80), the 24 / 32-bit depth converter (SE 0x5df7e0 = enold 0x5b74f0), one DirectDraw
  surface per cell (wined3d 14 %), fresh-page faults (kernel 16 %); the loader is ~6 %.  Same with the old loader
  (283 / 393 ms vs 337–507 ms, run-to-run).  The ~100 ms hitch ~0.6 s later: the loader's whole frame work peaks at
  20 ms there (nav's new-room minimap: interpreted `img:set` per pixel), the rest is the game.  Loader profile
  (`profile=1`): ~0.9 ms a frame on average (mods + UI snapshot).

### Room entry, round 4 (2026-12-06): the sheet converter
Owner: ~50 fps on room entry.  Wine perf of the harpy door (410210 → 410190, ense-en): 307 of the 455 main-thread
samples in the stall sat in **retail's 8 → 24-bit depth converter** bs_5b74f0 (SE-EN 0x5df7e0 / SE-JP 0x5dd4a0, the
same 293 bytes): every 8-bit sprite sheet of the room goes through it on a 24 / 32-bit display (the SE; the 2012
edition runs 16 bpp and never calls it), and room entry re-decodes the room's banks EVERY time (re-entries stall
~80 % as long as the first).  `core/fastconv.c` (`sprite_fastconv=on`, default; `off`; `verify` = also runs the
original on a clone of the session and compares pixels + header) does the same work as a 256-entry table loop, retail's
allocation / indexing / LocalFree / depth setter kept.  `verify`: 0 mismatches (ense-en 120 sheets / 41 Mpx, ense-jp
85 / 31 Mpx).  Counters: `mod.gfx.info().conv_*`.

Max frame gap per room entry, 4 entries each (the frame-time probe: QPC per `on_frame`):

| | 410210 | 410190 |
|---|---|---|
| wine (this PC), off → on | 80 → < 40 ms | 107 → 43–66 ms |
| **Steam Deck**, off → on | **201 → 110 ms** | **245 → 127 ms** |

What is left on the Deck (perf -g, the 410190 stall): page faults on fresh memory (kernel ~60 %): retail's resource
load (SE 0x5dfaf0 = enold bs_5b7800, at 0x5dfc3c) copying each sheet into a new LocalAlloc block, and the converter's new
24-bit block (~16 ms a door: first touch, not arithmetic); the cut 0x5e1ed0 (= enold 0x5b9910) ~6 ms.  The loader's
VirtualQuery is negligible there.  Next lever (not done): keep big LocalAlloc blocks for reuse instead of returning
them to the OS (no fresh-page faults), or cache decoded banks across entries.

### Recommended settings
- **Smoothest (default):** the launcher's defaults — borderless, sharp, 16:10, frame rate auto, vsync on, 60 Hz, no
  frame limit, TDP untouched.  The game logic stays at its 62.5 ticks/s; every vblank shows a blended frame.
- **Most pixel-exact:** 1280×800 is 5/3 of 768×480, so the 16:10 view fills the panel at ONE uniform scale with no
  borders; sharp-bilinear (integer prescale, linear only across texel edges) is the crispest possible at 5/3.  An
  integer scale is only 1× (tiny) — `Scaling: pixel` gives that.  Leave Steam's scaling filter alone (the window is
  already 1280×800: no compositor scaling).
- **Battery:** 40 Hz (QAM refresh) + TDP 3 W + the software renderer: full game speed, 40 interpolated fps, 3.3 W APU
  (vs 4.2).  TDP 3 W at 60 Hz drops frames.  Absolute battery draw: not measured (on AC the Deck has no system sensor).
- Vanilla on the Deck: not playable as is (no music, the game window never focused).  GE-Proton ships WMA decoding and
  may play the music (untested here); the focus bug follows the music path, so it may go with it.

### Install for players
`FortuneSummonersModLauncher` (Linux build; the loader DLL embedded; `tools/release_linux.sh`): Desktop Mode → run it →
*Install* (or `FortuneSummonersModLauncher --setup` in Konsole) → Return to Gaming Mode → **Fortune Summoners Mods** in
the library (Non-Steam).  Setup, per installed edition: `version.dll` + `realver.dll` (the prefix's, else Proton's
`files/lib/wine/i386-windows/version.dll`; since 0.2 only a fallback), the prefix's `DllOverrides version=native,builtin` and
`Direct3D renderer=no3d` per exe (`user.reg.oss-backup` once), `oss_bgm\` (ffmpeg), the Deck defaults in
`oss_loader.cfg` if missing, the default mods (SE: every registry mod but `autoload`; 2012: dashboard,
trainer), a copy of itself + menu entry, the Steam shortcut (`shortcuts.vdf.oss-backup`; Steam reads it at start).
Game Mode screen: Play English / Play Japanese (→ Steam's chooser) / Play the 2012 edition / Play stock / Mods / Settings
(display, scaling, aspect, frame rate, vsync, music fix, renderer, rebuild music) / Update (mods + loader + launcher).  **Safe boot:** hold
L1 during the loading screen = no mods this run (built-ins stay: without bgmfix the game is unusable under Proton).

Tested on the owner's Deck 2026-12-06: `--setup` over ssh on both editions (62 / 46 tracks found, mods from the
registry, shortcut), Steam restart → the shortcut opens the Game Mode screen full screen, Settings, Play English →
Steam's chooser → modded boot; the recettear mod's first-time consent dialog shows focused (its default button is No;
Yes = `Y` / D-pad left + A through xalia — not tried with the real pad), its setup found the Deck's Recettear and
converted; all 7 mods load (dashboard display nav recettear testroom trainer wardrobe); JP edition boots with them.

**0.2 on the Deck (2026-12-11, Game Mode, uinput pad):** loading screen at +1.0 s, first frame at +2.7 s with 7 mods;
Recettear consent by D-pad + A, its setup behind the progress screen; "Turn this mod off" remembered; L1 caught at +1.4 s
→ no mods; a 16-mage fight holds 60 fps (GDI's own strokes: 15–26 fps).  The screens' serif face is Proton's stand-in for
Segoe UI: the owner likes it, keep it.

**0.2.3 on the Deck (2026-12-20, Game Mode):** Update = 16.9 MB in 5.8 s, longest frame 17 ms, Cancel leaves everything as it was;
the launcher replaces itself and `exec`s the new one (same pid: Steam and gamescope keep it, focus stays); both editions
got its loader; Play English → title with 7 mods.  An idle Deck shows a screensaver of old game screenshots in `deck shot`
(focused app 769 = Steam): `deck key f24` ends it.

### Open / human queue
1. With your hands on the Deck: the real controls in the SE (A / B / Y / X / RT / LT / Start…), nav's View / L3, the
   recettear consent dialog with the pad, safe boot with the real L1 (tested with a uinput pad: caught at ~1.15 s).
2. The 2012 edition with Steam's Gamepad layout on the Deck (verified under wine only: DirectInput 7 enumerates an
   Xbox pad and the Gamepad pages unlock).  A recommended-buttons writer for its `config.dat` (like Recettear's
   recet.ini) needs the pad-binding option ids: not done.
3. Unplugged battery draw for the recommended configs (`tools/deck/deck power --secs 300` → `bat_w`).
4. Released 2026-12-06: loader v0.1.0 (`sotes-mod-loader-0.1.0.zip` + `FortuneSummonersModLauncher`, `tools/release.py`;
   Windows install path checked headless on the test box: registry → nav → proxy → launch), mods nav 0.1.0 and
   display 0.1.1 (`../sotes-mods` `tools/release_mod.py`); loader v0.1.1 (round 3 smoothness, api 1.18), v0.1.2 (sprite_fastconv; a mod whose source game is missing stays off quietly).
5. Listening: music loops with the Ogg (the game's own Stop / SetPositions / Run on the GStreamer graph) — not heard.

# HANDOFF — current checkpoint

Rolling "where we are / what's next" for a fresh session. Orient: this → `DESIGN.md`
(architecture + phase table) → `MOD-FORMAT.md` (the `mod.*` API) → `TESTING.md`.

> **Cross-reference `../OpenSummoners`** — the parity port + the **canonical RE home** for the
> SAME `sotes.exe`. Look there before reversing (decompile `docs/decompiled/`, findings, Frida
> harness, trainer `tools/sotes_trainer/SE_CODE_MAP.md`); and **record any NEW engine RE finding
> THERE** (`SE_CODE_MAP.md` / `engine-quirks.md`), not only in this repo — loader docs cover the
> loader, game facts belong to the port so both projects benefit. (README "Related".)

> **The Windows box's RAM was unstable** (memslammer, 2026-11-25: byte-wide error after 178 s; owner loosened the
> settings, retest running). Nothing here failed on it, but once memslammer runs clean: rerun the 2026-11-24
> `tools/win/` gate (voice 58/58 + the 40–50 ms SteamStub race timing, roster / world / sandbox / actors on EN + JP);
> re-hash `C:\sotes-modded` (game copied on the box by `deploy.ps1`) against the Steam install; Steam "verify files" on
> the real install the harness swapped `version.dll` in. wine / Linux results are unaffected.

## 0.2.4 + nav 0.2.0 (released 2026-12-24): area map, maps-only mode, mod drawing on the 2012 edition, custom-room limits

- **nav 0.2.0** (../sotes-mods, player requests): M = area map → world map → closed.  *Quest Guidance* off = maps only.  Two Options
  pages.  Works on loader 0.1.0+ (2012 edition: 0.2.4; not in that edition's default mods: L3 is "switch character" on its pad layout).
  - Explored = the game's own area states (`flags.area`, every room it loads, saved): no sidecar file, follows the loaded save.
  - Terrain of ANY room from its map data (`rooms.lua`): solid cells depend only on (tile code, shape); 0 wrong cells against the live
    grid in 25+ rooms covering every solid tile kind (`sotes-mods/tools/nav/check_terrain.lua`).  The live-grid read is gone.
  - Room positions = our own layout, solved offline (`tools/nav/gen_layout.lua` → `areas.lua`); a room another mod adds is placed
    beside its door at run time (checked with testroom).
  - Fixed on the way: chest markers on traps and examine points (70220 without id / item); opened chests stay marked; people who
    are not there; the first world map froze the game while it was painted.
  - Cost, 34-room area on a loaded desktop: 4 ms a frame, 160–220 ms to paint in ~3 ms slices.  Deck (loader 0.2.3, area 450 all explored):
    60 fps, p99 17.5 ms, no late frame with it up, painting included.  Tested there by hand (USER).
- **Loader:** `mod.gfx.fill / image / text` had no surface unless the back buffer was made wide (`d_create`), so mods drew nothing on
  the 2012 edition and on the SE with `wide=0`.  The present hook hands its screen over now (`gfx_set_screen`).
- **Big gates are doors too** (70440 / 70610 / 70620, 5 in the game, one before the last boss): nav had no door, arrow or link there.  A
  gate still shut (object state 1) gets no mark.  Areas 250 / 400 / 450 laid out again: 450 = 34 rooms, 42 links.  Route search linear + kept
  (2.6 → 0.4 ms, then 0; same costs over 400 random pairs).
- **Custom rooms up to the game's own limits (api 1.21, a modder's question):** 32 rooms / 64 exits were placeholders, `mod.res` ended at 256
  entries for all mods.  Now 1024 records (428 retail on the SE, 417 on the 2012 edition = 596 / 607 for mods), 20 exits a room, 6144
  resources; an index per pass (~20 us full) and a hash for resources, no per-entry scans.  Left-out rooms are logged.  MOD-FORMAT `map.add_room`.
- Gate: `tests/bigarea.sh` PASS ×3 editions, `tests/nav.sh` PASS ense-en + enold, warp / banks / items / world / actors PASS, `tests/gfx.sh`
  PASS (before the limits).  `tests/recettear.sh` 3/3 alone; once "talk: no event" with four games running at once.
  With the release build: `tests/boot.sh`, `tests/launcher_update.sh` PASS; native Windows 10 (the gate laptop, unpacked SE EN, an isolated
  copy through the job queue): the full table, doors, `mod.res`, nav's maps of 596 rooms and of area 450.

## 0.2.3 (released 2026-12-20): Update covers the loader, with progress

- **"Stuck at Starting the game" on the Deck after updating the mods** = the installed launcher was still 0.2.0: "Update mods" never
  touched the launcher, and every Play put ITS loader back over the 0.2.2 in the game folder; 0.2.0 doesn't know Steam build 27429345 →
  no frame hook → the loading screen never ended.  Fixed at each layer:
  - **Update** (`gamemode.rs gm_update`) = mods + launcher + loader; the release is pinned in the registry's `launcher` (REGISTRY.md).
  - **No downgrade:** DLLs carry `oss_loader_version=X;` (`loader.c VERSION_MARK`), `ProxyInstaller` keeps a newer one.  A replaced
    loader clears `oss_boot.state` (the old one's failed starts).
  - **Unknown game build** (the next Steam update): a note, then the game's own window without mods, not counted as a failed start.
- **Progress:** `launcher/core/src/download.rs`: 4 workers, sha256 checked there; the install then runs from memory.  Also behind the
  setup's Install and the full launcher's Install / Update.  `launcher.log` has `download: … longest frame N ms`.
- Tests: `tests/launcher_update.sh` (new), `tests/boot.sh` case 7 (`sml up --unknown-build`).
- **Release order:** `tools/release.py` → `gh release create` → `tools/release.py --registry` → commit + push sotes-mods.
- **Owed:** launchers before 0.2.3 can't update themselves: Deck / Linux players need this one download by hand (say so in the notes).
  Windows has no self-update (new zip, as before).
- Windows: fresh download of the released zip works (USER, 2026-12-20).

## 0.2.2 (released 2026-12-20): restart notice, coroutines + hooks

- **Restart notice** (`core/lua/options.lua`, no mod needed): the sounds are registered once at boot, so Select Combat Voice does nothing
  until the next start and the game doesn't say so.  Its help line, and Sound Settings' in the Options list, say to restart while the
  set differs from the loaded one (`voice.status().deluxe_ok`).  Trap: an option's +12 (edited) holds the DEFAULT until a page opens;
  +8 is the applied value.  The options hooks now arm at the first frame, without a mod page.  `tests/voice_notice.sh`.
- **A yielded coroutine got the next hooked engine function on its stack** (all versions with typed hooks): LuaJIT enters a callback on
  `cts->L`, the thread that last used the FFI.  `coroutine.resume` / `.wrap` now hand it back (`coroutine_ffi_init`, lua_host.c).  Seen as
  nav's overlay gone with "cannot resume running coroutine" when a menu opened while the world map was being painted.
  `tests/coroutine_ffi.sh`: 80 errors → 0.
- nav 0.1.1: the overlay hides while the world doesn't tick (menus).  nav draws nothing on the 2012 edition (0.1.0 too): fixed 2026-12-24, above.
- `tests/testroom.sh` fails at talk 1 ("no event"), on 0.2.1 as well: the TEST is stale, the Test Room works by hand (USER
  2026-12-20); fix the test before relying on it.  Scripted scenes work (`script.run` with a narrate
  + a say, EN + JP).
- `sml shot` = the game's back buffer, without what mods draw: `--cfg ddraw_takeover=1` + `sml shot --x` shows it.

## 0.2.1 (released 2026-12-20): Steam SE build 27429345, the Japanese event voices

**0.2.0 and older do nothing on this build**: new PE timestamps → `edition(header)=unknown`, executor not armed, 0 mods (the game
itself runs).  What the update changed: OpenSummoners `docs/findings/game-editions-and-voice.md` (light recompile, all VAs moved, no
struct offset; Steam's `sotesx_s.dll` = the 2009 file).  0.2.1 = the symbol / bank / item tables on the new exes, no logic change.
Build 24635888 is no longer recognised (Steam updates everyone).
- **Next build, the recipe:** unpack → IDA export under a build-id tag → `tools/rebase_build.py OLD NEW OLD_EXE NEW_EXE --manual EDITION
  --va … --report` → new rows in `symgen_manual.tsv`, LAYOUT in `banksites.py` / `itemsites.py`, the VAs in `tests/voice_dialogue.sh` and
  the wardrobe mod's `STAND` → `symgen.py`, then `charcodes.py` / `banksites.py` / `itemsites.py` → the gate.  About 40 min, 10 of them IDA.
  SE EN's host symbols (flip, g_world, …) are in `symgen_manual.tsv` now: rhost's row is still on 24635888 (`symgen` prints the conflicts).
- **Voice:** "Additional Voices" (combat) is off by default now, so `voice.lua` sees 0 deluxe rows and the registrar bug isn't reached; with
  it on the bug is still there and the fix still works (58/58 + 206/206; `voice=0` → 0/58).  Dialogue voices play by default.
- **Gate (the same DLL):** wine EN + JP: voice (4 modes, on the same addresses), voice_dialogue, options, continue, roster, world, actors,
  banks, warp, items PASS.  cutestation, the real Steam exes, EN + JP: edition, 7 mods, voice wait 62 / 53 ms, save loads, actors PASS.
  Deck EN (Game Mode): the same, wait 872 ms.  Deck JP not run.  `sandbox.lua` fails 3 `items.give` checks with the maximus Steam saves,
  also on 0.2.0 + the old build (the give of Bronze Sword is refused): the test or that save, not the build.
- **Installed:** cutestation's Steam install and the Deck run 0.2.1 (old DLL: `C:\sml-win\backup\pre-27429345\`, `version.dll.v0.2.0`).
- Released with it: wardrobe 0.3.1 (its preview's clip addresses; 0.3.0 reads the wrong ones on EN).  The never-released `ennse_voice`
  registry entry is gone: the game ships the voices.
- Backups: cold `archive/2026-12-12-sotes-se-build-24635888/`, `archive/2026-12-20-sotes-se-build-27429345/`.

## 0.2.0 (released 2026-12-11): fresh and broken installs, boot screens

A player's report (Windows 10, SE, the old voice patch there before): no mods after the install, an ImGui assertion box at
the start unless most loader settings were off, "2x" doing nothing.  Causes and fixes:
- **Assertion:** `ui_start` chose companion window / overlay from `ddraw_takeover` in the cfg; the Display mod turned the
  takeover on at its init → both, in ImGui's one global context.  Every fresh Windows install with that mod.  Now the host
  follows the presenter (`ui_companion_tick`), contexts are per thread and ImGui assertions only log (`oss_imconfig.h`).
- **No mods / settings:** the setup ran on Linux only.  Windows opens it too when due (`platform::windows_needs_setup`,
  `oss_installed.json` `setup_rev` / `offered`): loader, all released mods pre-picked, old settings → `oss_loader.cfg.bak`,
  Play.  Later: *Set up / repair*.  The exe embeds the loader (running it from inside the zip works).
- **2x → 1x:** the process wasn't DPI-aware (1080p at 125 % looked like 1536x864).  Now it is while the loader presents.
- **Defaults live in the loader** (`ddp_boot_config`, `gfx_boot_config`): no cfg = borderless, the screen's aspect and
  refresh rate, sharp (USER 2026-12-11); windowed = the largest multiple that fits.  Display 0.1.2 offers what fits the
  screen.  `sml` runs keep takeover off / 60 fps unless `--player` or `--mods display`.
- **`core/bootui.c`** (from the Recettear loader): loading screen + setup / failure / recovery screens in the game's window.
  Threads: `loader.c` above `bootstrap_thread`.  **`core/bootguard.c`:** two starts that never got to 300 frames → asks:
  without mods / reset settings / try again.
- **`core/verfwd.c`:** version.dll forwards to the system DLL at run time; `realver.dll` is only a fallback.  The launcher
  replaces the old voice patch and never chains another tool's DLL (kept as `version.dll.oss-orig`).
- **Magic circles** (`core/gdifast.c`): GDI is the lag on Windows too (TESTING.md "Magic circles").  0.1.2's fast path was on
  there, but asked GDI ~8 things per stroke (~4 us each on Windows, ~300 strokes a frame): now once per DC session — any
  surface's, the SE strokes its circles on one of their own, not the back buffer — and integer capsules
  (`core/test/capsule_int_test.c`: 0 px differ for the game's pens).  Likely the reporter's "laggy with 4+ enemies +
  Blizzard"; Blizzard itself not tried.
- **Setup prompt:** "Turn this mod off" = `oss.enabled.<id> = false`, not asked again; presses in a question's first 0.5 s
  don't count; quitting at a question isn't a failed start.  Registry `needs_game`: a mod whose other game isn't installed
  isn't picked by the setup.
- Gate: `tests/boot.sh`.  Run on the Deck (Game Mode, both prompts by pad, L1), cutestation (the real Steam exe, an old
  voice-patch install healed) and a Windows 10 laptop.  **Open:** `tests/hall.sh` fails at the bard's custom sound (0.1.2
  too); while the game runs on another PC of the account, Steam on the Deck offers to stream it.
- Setup ticks every released mod but `opt_in` ones (registry: trainer, testroom). Japanese voices: on by themselves when `sotesx_s.dll` is in the game folder (checked: battle, monsters, dialogue; TESTING.md).

## Steam Deck (2026-12-06) — read `docs/STEAMDECK.md`

Both Steam editions run modded on the owner's Deck with no launch options.  Loader: `core/bgmfix.c` (Proton can't
decode the BGM's WMA → no music + a stray "ActiveMovie Window" that gamescope focuses = the "bring the game to front"
bug; fixed: the Ogg the launcher makes from the user's DLLs + video window hidden), `mod.input.gamepad()` / `padkeys`
(api 1.17), safe boot (hold L1: no mods), `ddraw_filter` / `vsync` / `oss.enabled.<id>` keys, `mod.gfx.info().cfg_set`
(the display mod defers to oss_loader.cfg), the early wide-buffer hook waits for executable .text (SteamStub race).
Launcher: Linux build + `--setup` + Game Mode screen + Steam shortcut (`launcher/`, `tools/release_linux.sh`).
`tools/deck/` drives the Deck.  **Round 2 (smoothness):** `core/gdifast.c` (magic circles' wide-pen Arc / Polyline as
spans into the DIB: Deck A/B, same fight: dips to 40 fps / 9.25 W → 57–60 fps / 7.26 W), launcher answered inside WM_INITDIALOG (no flash), nav's
world map painted in 3 ms slices + cached (no title lag) — STEAMDECK.md "Combat, title and boot smoothness".
**Round 3 (map / room entry, api 1.18):** `mod.gfx.text` mask cache, 24 / 16-bpp `fill` / `image` fast paths, per-frame
VirtualQuery region cache for guarded reads → the world map holds 60 on the Deck; room-entry stalls = retail's sprite
loading (not the loader) — STEAMDECK.md "World map and room entry".
**Round 4 (room entry, api 1.19):** `core/fastconv.c` replaces retail's 8 → 24-bit sheet converter bs_5b74f0 (67 % of
the door stall) with a table loop, byte-identical (`sprite_fastconv=verify`: 0 mismatches / 205 sheets, EN + JP) → Deck
door stall 201 / 245 → 110 / 127 ms.  The rest = page faults on retail's fresh buffers — STEAMDECK.md "Room entry, round 4".
**No Recettear:** `[setup] needs_steam_app` (MOD-FORMAT "First-time setup") — the recettear mod stays off with no dialog
when Recettear isn't installed (tested: wine with HOME / USER hiding every Steam library; the 6 other mods load).
Open: STEAMDECK.md "human queue" (real controls by hand, 2012 edition Gamepad layout on
the Deck, battery unplugged, releases of nav / display 0.1.1 / the launcher).

## v2 REVAMP IN PROGRESS (2026-11-24) — read `docs/plans/v2-revamp.md` first

**v1 was broken on the current Steam build** (SE update 2026-08-09: `0x437c70` is no longer a function
start, so the safepoint hooked garbage and mods never initialized; v1's `present_va`, save/attract/input
patch sites, the roster `render_root` pointer and the voice patch signatures are all from the old build).
v2 so far (commits `10a1efe`, `b5b3b2b`, `6cb69d2`):

- **Edition layer** (`core/syms.{c,h}`, generated `core/gen/sotes_syms.c` by `tools/symgen.py` from
  OpenSummoners' local RE data + the user's exes): enold / ense-en / ense-jp detected from the PE header,
  confirmed by anchor code hashes; every function symbol hash-verified (mismatch → that symbol off).
  `mod.sym.{va,info,find,name_at}`, `mod.edition`.  Regenerate: `python3 tools/symgen.py`.
- **Frame hook = `flip`** (all states, all editions) — replaces the v1 safepoint + present hooks; ddraw
  capture rides it (screen-ctx layout verified on all 3).  `mod.frame()`, `mod.screen.{shot,ctx}`.
- **`mod.input`** — scripted keyboard via dinput's own GetDeviceState/GetDeviceData (no game VAs).
- **Dev server** (`devserver=PORT` / `OSS_DEVSERVER`) + **`tools/sml`** — real exe under wine, own prefix
  per run under `/mnt/ephemeral/sotes-mod-loader/`:
  ```
  tools/sml up R --edition ense-en|ense-jp|enold [--mods a,b] [--saves steam|DIR|none] [--cfg k=v]
  tools/sml lua R 'return mod.sym.info("flip")'     # engine thread, JSON
  tools/sml play R "ent*2 .*30 R*2 X*2" --wait     # rd movie syntax
  tools/sml shot R out.png                          # exact back buffer — LOOK at it
  tools/sml wait R 'EXPR' ; tools/sml log R ; tools/sml down R|--all
  ```
  Verified: all three editions boot side by side (enold 1303 / ense-en 1212 / ense-jp 1201 symbols, 0
  disabled); keys-only title → save picker → gameplay → walking on ense-en.
- **Bindings v2, first wave (2026-11-24):** `core/sotes_layout.{h,c}` = per-edition struct offsets (enold from
  OpenSummoners `src/world_layout.h`; SE via **`tools/fieldxw.py`** — aligns crosswalked enold↔SE function pairs with
  capstone and votes on the displacement each SE site uses; ense-jp == ense-en everywhere checked).  `g_world` symbol
  (symgen now reads rhost's `world_ptr`).  **`mod.game.roster` / `coordinates` / `mouse` rebuilt** on world → room
  (`+0x2784` / SE `+0x3788`) → `slots[8]` (`+0x4030`) → pslot (active `+0x9c4`/`+0x9e4`, char `+0x9f4`/`+0xa14`) →
  char (stats `+0x750`/`+0x760`, body `+0x40` → x/y `+4/+8`); controlled = `room->leader` (`+0x200c`).  No heap scan,
  no executor dependency.  Stat block: SE = enold +4 from `0xd4` on; **level fix**: HUD "Lv" = combat level (SE `0xdc`)
  + adventurer (`0xe4`); `0xe0` = combat max (stars) — v1 summed max + adventurer (wrong whenever M < N).  The port's
  enold `party.h` names those three fields differently (`level_bonus` / `star_count` / `combat_level_max`) — same
  sum; worth a rename there (not done: port session owns that repo).
  **Gate:** `tools/sml continue R` + `tools/sml test R tests/roster.lua` → PASS on enold / ense-en / ense-jp,
  numbers checked against the HUD (TESTING.md).  `sml up` copies `*.sdt` only (config.dat moves the title / picker
  cursors) and no longer races parallel `up`s for a prefix slot.
- **Bindings v2, wave 2 (2026-11-24, api 1.1):** `mod.game.camera` / `map` / `flags` (story = the fill table
  room `+0x40ac`, area = room `+0x8`) / `items` (inventory room `+0x2010` ×16 B, count `+0x4010`; gold `+0x4014`, cap
  `+0x4020`) — all room offsets equal on SE (fieldxw).  Only SE difference found: the **area table** record is 344 B
  (enold 336) with its count at `+0x56004` (enold `+0x54004`) — read from SE `area_find` 0x565a20 (layout
  `area_size` / `area_count`).  Writes refuse off the engine thread.  **Gate:** `tests/world.lua` PASS ×3; HUD-checked
  (SE gold ×630; `set_gold(4321)` → HUD ×4321).
- **save.load / attract v2 (2026-11-24):** `core/lua/title.lua` (embedded): Tier-2 typed hooks on the title driver's
  own functions, symbols in **`tools/symgen_manual.tsv`** (title_menu [+ SE's second variant title_menu_se], save_list,
  menu_runner — found by aligning `build_title_drive`'s call sequence + jump table per edition: action 28 = save list,
  12 = load).  Pending load → title menu returns 28 unseen; the list's first frame moves the cursor to the row whose
  slot matches (`*(ctrl+0x17c)` ×16 {kind 10040, slot}; cursor `*(*(ctrl+0x174)+0x14)`, same on SE via accessors
  0x5e8ef0/0x5e8f10) and confirms; Quest Selection (post-game) → Main Quest.  SE's list has 80 rows (empty slots
  too) — the game refuses an empty one → `failed`.  Attract off = title menu's 0 (idle) → 31 (loop to the title).
  `sml continue --slot N` uses it.  v1 C drive + `mod.game.input` (ring injection) deleted.  **Crosswalk caution:**
  confidence-1 SE symbols can be wrong — `tm_41c2f0` (SE = a free loop) and `item_kind` (SE = the list row-slot
  accessor) were; check the disasm before hooking a conf-1 symbol.
- **Sandbox ops (2026-11-24, api 1.2)** — `mod.game.map.rooms/room/warp/warp_status/event`, `items.give/catalog`,
  `roster.set`, `coordinates.set` (MOD-FORMAT).  **Warp = the warp item's own request** on the room loop (world
  `+0x1044`; `+0x10` req / `+0x900` {key, gate, face, kind} / u16 ui_lock `+0x28`; SE `+0x14` / `+0x944` / `+0x2c`,
  from fieldxw on warp_request 0x54ecf0 / 0x5b3850 / room_warp_tick): retail rules + dissolve, or `force` = ui_lock 1
  (room_warp_tick's own `--ui_lock == 0 → return 10`).  Learned the hard way: (1) **the area table holds rooms with
  NO map data** (999999 + the 110/120/130 series: 20 on SE, 20 on enold) — loading one = retail's fatal "The map data
  is not found." + exit, so `loadable` = retail's own lookup (SE record `+0x148` ≠ 0 → `wmap%d.sdt`; else
  `FindResourceA(map_module, record +0xc, "DATA")`, map_module enold `*0x8a6e7c` / SE `*0x92b230` / JP `*0x9263a0`,
  override = area table `+count+4`); (2) **an event script's own frame loop calls room_warp_tick and DROPS its
  result** — a warp armed during a cutscene is consumed and lost, so warp refuses while world `+0x2760` (SE `+0x3760`,
  script_begin/_end) is set.  Towns (record `+0x114` == 2 → world `+0x1030`) refuse the unforced warp, as retail.
  Items: SE has its own `room_item_add` (0x404db0 / JP 0x404e00, called by item_give) with per-category caps — called,
  never re-implemented; catalog = `item_table` (enold 736 B / SE 940 B records) + SE's `item_table_ext`.
  **Port-repo findings owed** (not written there — a port session runs in parallel; add to OpenSummoners
  `engine-quirks.md` / `SE_CODE_MAP.md` when it's free): the map-less rooms, the dropped warp return in events, the
  SE W-map path (`+0x148`), SE room_item_add / item tables / map_module VAs, SE warp-request offsets.
- **Voice v2 (2026-11-24, api 1.5)** — the 2026-08 SE builds load `sotesx_s.dll` THEMSELVES on EN too (boot loader ense-en
  0x5d7a47 → bank global 0x92b220; JP 0x926390), so v1's EN "seed" is gone; the registrar bug is still shipped on both:
  `sound_registrar` (new symbol: ense-en 0x59b3b0 / ense-jp 0x599ab0 / enold 0x57b280 = port al_57b280) skips every
  `deluxe_id == 0` row (`0f 84` at +0x17ac) once the bank is loaded and `settings+0x254` (a new deluxe-off option?) is 0.
  `core/voice.c` waits for the registrar's hash (`sym_va_early`), matches the whole bank/settings/deluxe-id block by bytes
  inside it (operands wild, both short jumps must agree) and points the je at the non-deluxe path; derives the table /
  slot array / bank from the operands.  `mod.game.voice.status()` + **`tests/voice.lua`**: shipped 0/58 no-variant rows
  registered → patched 58/58, deluxe 200/200 from the bank, both SE editions; enold off.  **Real Steam exes on Windows
  (packed, SteamStub decrypt race) PASS:** ense-en waits 40–50 ms after attach and still beats the registrar (58/58), ense-jp
  43 ms (58/58), EN voice=0 → 0/58; plus roster / world / sandbox / actors PASS on both with a Steam save (harness
  `tools/win/`, TESTING.md "Windows").  Not listened
  to (headless); same redirect v1 had USER-confirmed by ear.  The port's `tools/ennse_voice` still has the OLD build's
  VAs (fails safe → no-op) — owed there with the findings below.  `../sotes-mods` registry `ennse_voice` (unreleased)
  says "supply sotesx_s.dll": the user's copy in the SE dir is 2009-dated (likely user-supplied, not a Steam file); the new EN
  exe loads it IF present (absent ⇒ bank 0 ⇒ no deluxe branch ⇒ no bug).  So that entry = "drop the file in" + this built-in.
- **Trainer v2 = `../sotes-mods/mods/trainer`** (0.1.0, unreleased; registry id `sotes_trainer` → `trainer`): god /
  heal / gold / F7 teleport-to-cursor / warp browser (exits + every loadable room by map; force on by default) / item
  giver, panels in the loader UI, `_G.trainer` for agents (dev-server `lua`).  Verified on ense-en (`sml up --mods
  trainer`, `--cfg ui=1` + `sml shot --x` shows the companion window).  Not yet ported from the old trainer: autoskip /
  dlgskip / fastskip (dialogue), mousefly (continuous), door hijack (superseded by warp).
- **`tools/sml_mcp.py`** — the agent MCP over sml + the dev server (TESTING.md "For agents"); replaces the old
  trainer MCP for v2 (that one spoke the injected trainer's socket).
- **Dialogue skip (api 1.3, 2026-11-24)** — `mod.game.dialogue.skip(on)` / `.get()`: retail's OWN skip.  The message
  window (msg_update 0x43b980) sends its last control key 8 (reveal rest / end) every frame input axis 6 (input_mgr
  `+0x12c`) is held; the keyboard producer (enold 0x46a880, port `input_dik.c:80-81`) sets axis 6 on DIK_TAB without Alt
  (or the configurable skip bind).  So skip = hold TAB through the DirectInput layer (`di_auto`, a loader-owned hold
  layer separate from scripts / `input.hold`; `exec_set_pre_input` runs the gate each frame before the input latches),
  ONLY while `map.event()` — no VA, no code patch, every edition.  Choice lists: enold `grid_nav` has no key-8 case →
  untouched (SE unverified; the old trainer's je-NOP at 0x437740 did advance choices, a different path).  **Gate:**
  `tests/dialogue.sh R` (a `--saves none` run: new game by keys → the intro event (210110) → control: still open 600
  idle frames → skip → event ends, free roam not holding) PASS ense-en (2833 f) / ense-jp (2532 f) / enold (2793 f; its
  new-game config opens on Difficulty — the test switches to Up+Enter after 80 tries); `SKIP_ON='trainer.skip_dialogue(true)'` drives the trainer's option.  Trainer: `skip_dialogue` config +
  panel checkbox + `trainer.skip_dialogue(on)`; MCP: `skip_dialogue`.
- **Actors (api 1.4, 2026-11-24)** — `mod.game.actors.list/codes/valid/spawn/remove`.  spawn = retail's
  `summon_spawn` (enold 0x55ce70 / SE 0x57b910 / JP 0x579c40; stdcall code, anchor body, dx, dy, mode, 0, facing,
  char_init anchor, a13): its own round-robin free slot + `char_init` with origin 4.  Absolute placement = a zeroed
  fake body + mode 0 (summon_spawn adds nothing); by the leader = mode 4 on the leader's body (centre-x, bottom; dx
  mirrored when it faces left); char_init anchor 5 = centre-x / feet.  **Open question closed: sprite banks need no
  preparation** — 51110 (Org Archer) + 50360, never placed in the test room, draw and act (ense-en + enold, looked).
  **The real hazard = unknown codes**: char_init's default arm = "Unknown Object Type Character." + exit(0).  So
  **`tools/charcodes.py`** walks char_init's code dispatch statically (capstone, interval arithmetic through cmp/jcc,
  sub/dec flags, lea, byte index + dword jump tables; the default = the body pushing that string) →
  `core/gen/sotes_charcodes.c` (numbers only).  enold 122 codes == the port's hand-ported `char_init.c` case list
  exactly; SE 134 (JP == EN): drops 100164–100169 + 100187, adds 100181 + 100190–100207.  remove = `char_unload` (0x41e360, the story
  scripts' removal).  Spawned with no dramatist handle → the code's default look (50300 = a green witch, not the
  room's named one).  **Gate:** `tests/actors.lua` PASS ×3.  MCP: `actors` / `spawn` / `despawn`.
- **Names:** `actors.catalog()` from the **`stat_table`** data symbol (= the port's base-stat table DAT_0067ac58;
  SE 0x65e3a8 / JP 0x65c3a8, 0xdc rows: +0 code, +0x3a display name, +0x8a English) — 73 / 85 of the codes named.
- **Trainer spawn panel done** (`../sotes-mods` 5672b0b): catalog slider + "ahead of the leader" + per-spawn remove;
  `trainer.spawn(code, dx_px)` / `trainer.despawn(slot)`.  Party codes (50010–50013) spawn as idle non-party clones
  (no pslot) and remove cleanly (ense-jp, 120 frames).  **ImGui shows Shift-JIS as `?`** (UTF-8, no CJK font): the
  trainer uses `en` on ense-jp; the Items panel still prints JP item names raw — a `mod.text` CP932→UTF-8 helper + a
  CJK font range would fix both.
- **Hand-play copy (2026-11-24):** `C:\sotes-modded` + desktop shortcut "SotES with mods", auto-refreshed on commit (TESTING.md).
- **Custom content (api 1.7, 2026-11-25)** — the `testroom` PoC (`../sotes-mods/mods/testroom`): a new door in Arche's house
  (210140, ground floor left of the front door) → a NEW room 210142 (map DATA 4001 built from the back room's DATA 1026)
  with a custom NPC (code 50240, handle 990001) whose talk script is Lua.  Loader pieces:
  - **`mod.res`** (`core/resov.c`) — the resource overlay: the EXE's four kernel32 resource imports patched (lazily, first
    `set`); `FindResourceA` answers overlay entries (any module, or one) with a fake HRSRC, `LoadResource`/`SizeofResource`
    serve the bytes.  Maps AND sprite sheets go through it (both `FindResourceA(.., "DATA")`).  `read` = the real one.
    A mod builds bytes from the user's own data — nothing shipped.
  - **`map.add_room` / `set_exit`** (`sotes_bindings.c`) — the heap area table is rebuilt every session, so additions are
    re-applied from a Tier-1 observer on `area_find` (thiscall, ECX = the table, both editions).  `loadable` / warp now
    consult the overlay (`resov_find`).
  - **Talk scripts** = a typed pre-hook on `script_engine` claiming (room, ev +0x14 mode 2, ev +0x4 actor +0x1d8 handle)
    and calling the retail primitives over FFI (`script_begin` … `scene_msg` … `script_wait` … `script_end`); their nested
    frames re-enter Lua (on_frame / dev server) — fine with the JIT compiled out (FFI calls are plain C calls).
  - Map format facts (from the port's `tools/extract/map_data.py` + looking): cells = {co, piece, bank, frame, shape, -, -}
    (`co` = per-piece base + 10 × frame); the house walls are wide panel pieces (113015 2-col / 113035 4-col; door =
    113035 bank 2230 frame 11); plane 1 draws over plane 0 (the staircase hides a door there).  Doors = invisible 70102
    devices (A[0] zone) in front of the panel (x + 32 px).  Map NPC record: A[1] handle, A[4] facing (≠ 0 = LEFT), A[6]
    presence (9 = always).  The SE talk list is world **+0x3794** (enold +0x2790); its probe = a 40 px strip from 8 px in
    front of the leader (`body_probe_rect`), so the leader must FACE the NPC.
  - **Zone order matters:** `zone_pass` takes the FIRST live zone actor (actor-slot order = map object order) overlapping
    the leader and returns when its zone has no exit record — script zones (70105, ids 9xx) overlapping a door shadow it.
    Put an added door device FIRST in the object list (testroom: Arche's house zone 905 at x 96).
  - **Bad SE symbol fixed:** `script_end` ense-en/jp were the crosswalk's 0x4981c0 / 0x498100 (a story-flag lookup it
    calls) — calling it faulted at the end of the first talk.  Real: 0x497bd0 / 0x497b10 (enold prologue, unique;
    `symgen_manual.tsv`).  Port-repo finding owed (crosswalk TSV).
  - **Testing note:** under wine the flip rate (~200 fps) is far above the game's input poll — hold movie keys ≥ 10 flips
    (`L*30` to turn, `V*10` to talk); 1–6-flip taps silently drop.  V (ring 38) = talk; Enter advances messages.
  - **Gate:** `tests/testroom.sh R` (a `--mods testroom` run, continued) — house overlay hit, door → 210142, 2 talks run +
    end, back through the door.
- **Event scripts + sound (api 1.8, 2026-11-25)** — `mod.game.script` / `mod.game.sound` (`core/lua/script.lua`, embedded,
  hooks armed on first use) + the testroom 0.2 **Mod Hall** (`../sotes-mods` 2f32d41).  Talk handlers claim script_engine
  events by the actor's handle and run retail's primitives; full list in MOD-FORMAT.  RE facts it rests on (all SE-checked by
  disasm / the SE IDA export; **port-repo findings owed**, not written there — a port session runs in parallel):
  - **Choice list** = the runner's generic list (scene_run): +0x584 u16 count, +0x588 pick / default id, +0x58c id on cancel,
    +0x590 no-cancel, window +0x594 w / +0x598 x / +0x59c y (height 28 n + 64), 0x58-B rows from +0x5a0 {text[0x50], kind,
    id}, wait mode +0x20 = 5.  scene_yes_no just fills 2 rows; **SE yes_no takes an arg** (→ +0x590), SE shop_run a 4th
    (sell mode, retail passes 1), **SE room_party_heal (room, all, mp)** (enold 2 args).  Line break token in text = `%n`.
  - Narration box = scene_msg kind 3, no actor.  Books: title[0x28] + 2052-B pages {text[2048], u32 end}; the first page
    with end ≠ 0 terminates.  Shop stock = 0-terminated int32 ids.  Fades: ms (+0x3c), effect wait +0x20 2 / +0x24 1 /
    +0x28 1 plain, 2 fade / +0x2c ms.
  - **Retail's inn = el_41c390** (enold 0x41c390 / SE 0x417390 / JP 0x417380): (ev, price CP, 1, mode 0, speaker, offer
    printf, decline, not-enough, morning, bye) — its own "Inn - N to stay" window.  si_41a160 = the rest alone (jingle,
    fade, world tick off +0x1c — clear it after, as the inn does).
  - Furniture talk beat = scene_talk_face(ev, 0, actor, **0, 0**) (people 1, 1); a device asked to face back hangs the cast wait.
  - **touch_pass only runs on the talk / examine keys**; gimmick_pass (enold 0x59afd0 / SE 0x5c3860) runs every free-roam
    frame → run() / after() hang off it.  event_run's room arg = the room POINTER (world +0x2784 / SE +0x3788).
  - entity_set_handle (0x555f00 / SE 0x574610, thiscall) = +0x1d8 + the world handle list (+0x2790 / SE +0x3794) — a
    summon_spawn'd NPC becomes talkable.
  - **Town rooms** (record +0x114 = 2): weapons drawn with Z still swing and barrels break, but hits do no damage either way
    — spawned monsters are inert there; outside towns they're real enemies (fight, die, drop coins).  add_room{town=false}.
  - Sound pools: sys (g_sys: enold 0x8a6b60 / en 0x92af08 / jp 0x926078) + 0x364 ×465 / en 0x378 ×483 / jp 0x374 ×483, all
    in use; pool {u16 n, next, voices*, dsound*, u16 res, -, hmodule, u16 group}, WAVE via FindResourceA(mod, res,
    "WAVE") (a plain RIFF).  Custom sounds = our pool swapped into slot 0 only during sfx_play.
  - Under wine the house floor line for coordinates.set is **y 52000** (54400 = inside the floor: the leader can jump but
    not walk or swing — cost an hour).  Keys: Z draw/sheathe, X attack / examine, V talk, C jump, esc cancel.
  - symgen's rh_hooks regex skipped the table rows (`"name", 0xVA,`) — +178 symbols now.
  - **Gate:** `tests/hall.sh R` (a `--mods testroom` run, continued) — PASS on ense-en.  **Not yet run on enold / ense-jp.**
  - `sml` runs now play into a null sink (`sml_silent`; USER: the attract was audible) — PipeWire also remembers
    "  sotes" → sml_silent.
- **Custom sprites (api 1.9, 2026-11-25)** — `mod.game.sprites` (`core/lua/sprites.lua`, embedded, no hooks) + testroom 0.3
  (the Tester recoloured, **Bit** = a new NPC from the mod's own `bit.bmp` + clips + a Lua patrol, **Glitch Cubes** = a
  new monster: slime body/AI under `cube.bmp`, Lua blink-teleport + split-on-death).  RE facts (SE-checked; **port-repo
  findings owed**, not written there — a port session runs in parallel):
  - **Sheet DATA format** = bs_parse_compressed_header 0x5b7c10: base = dword +0x448; sig dword +0x438 − base = 0x2711;
    w = dword (4 + 4·(dword +0x440 − base)) − base; h = dword (0x420 + 4·(dword +0x18 − base)) − base; bpp = +0x430 − base;
    pixels at 0x458 + (dword +0x450 − base) (char sheets: 1150); palette BGRA at +0x20; bottom-up 8bpp, index 0 = key.
    The port's `tools/extract/lizsoft_sprite.py` docstring (fixed offsets, "W/H not in the file") is the weaker read.
  - **Banks**: sys +0xaac / SE +0xb08 / JP +0xb04, **925** entries (ends where the palette-descriptor array starts:
    +0x18e0 / SE +0x197c / JP +0x1988).  Descriptor u16 +0 = the **mirror frame offset** (facing left draws frame +
    it: folk 16, slime 24) — the port's "DAT_008a8440 flip table" is this array.  900..924 = retail's dynamic tint
    clones (allocator marks desc +0x10).  Unused static banks on SE: 49, 50, 51, 67 (no DATA id, no entries).
  - **slot_clone** (0x4179b0 / SE 0x411b10 / JP 0x411b00; thiscall sys, dst, src): frameless copy of src (cell w/h
    +0x20/+0x24, key +0x28, module +0x3c, DATA id u16 +0x40, group +0x42) + **aux = per-cell trim records** (slot
    +0x34, 24 B: x0, x1, y0, y1, has-opaque, has-key; count = src +0x38) — copied, so a recoloured / new sheet must
    get its own or cells empty in src stay invisible (cost a test round).
  - **Character look** = track 0 (char +0x48 u16 = the bank; live-swappable); clips stand/air0/air1 +0x15914/18/1c,
    walk +0x15980, run +0x15994 (SE/JP +0x20); body clip +0x6c, timer +0x70, frame +0x72, done +0x74.  Townsfolk
    share one clip set (enold 0x6290e0) and differ only by track; SE track ids ≠ enold's (mom 172 SE / guard 236).
  - Display name = char +0x274 (20 B; char_stats_init's copy of the stat-table name; the target window shows it).
    Live HP = *(char +0x750 / SE +0x760) +0x54 / +0x58.
  - **Message box** (enold sub_439690's box setup → win_text_add 0x40dee0): 44 bytes × 3 lines, 36 with a portrait
    (a2+132 ≠ 0), the other branch (a2+752 ≠ 0) 60 × 2; no paging.  **A %n inside a letter run joins both halves into
    one word for the wrap** (`mod%npainted` → "mod" pushed to its own line) — paging must cut pages, not insert breaks.
  - `mod.dir` had no trailing separator (MOD-FORMAT said it did) — fixed.  script.lua's `game.script = …` rawsets over
    the binding registry's toggle (sprites.lua fills the cached tables in place instead) — script/sound toggles inert.
  - **Gate:** `tests/hall.sh R` + sprites / bit / cubes steps — PASS ense-en, ense-jp, enold (first hall.sh runs on JP / enold; banks 49/50 SE-en, 53/54 JP, 43/44 enold).  `ended()` = mode −1 held across 40
    frames (it flickers −1 between messages).
  - **"Adult NPCs sink into the ground" (USER 2026-11-25) — FIXED** (testroom 0.4): a map character record's x / y is the
    top-left of its SPRITE CELL (char_init: body x-centred in the cell, feet on its bottom row), so feet = y + the sheet's
    cell height — 96 townsfolk, 128 guard (50150) / witch (50300), 80 children.  Retail's maps follow it (opening town DATA
    1022: guard y 384, townswoman y 416, same street; children at y % 32 == 16).  The hall put everyone at y 480: the two
    128-px ones started 32 px inside the floor (nothing pushes a body out), the child dropped 16 px onto it.  The earlier
    "not reproduced under wine" was a wrong read — it reproduces everywhere (bodies: bottom 60800 vs the floor's 57600).
- **Banks past the end + character types (api 1.10, 2026-11-25)** — RE facts (all three editions; **port-repo findings owed**):
  - **The bank tables** are two fixed arrays inside the static sys object, slots then descriptors back to back: **909 entries
    enold, 925 SE EN, 929 SE JP** (not 925 everywhere: `(descs − slots) / 4`; the loop counts 0x38D / 0x39D / 0x3A1 agree).
    Allocated once in build_title_drive (new 0x44 slot + new 0x14 descriptor per entry, called from WinMain only), freed at
    exit: the pointers never move.  No indexed WRITE exists — only pointer loops touch the arrays.
  - **Access census** (`tools/banksites.py`, capstone over every IDA function): 97 / 113 / 115 instructions index a table
    with a runtime register (absolute `[table + reg*4]`, or `[sys_reg + reg*4 + off]` in the same 6 sys methods per
    edition: slot_clone, the palette-swap + grade allocators, 2 text drawers, the bank free), 0 odd forms; 12 / 14 / 14
    whole-table loops (`mov reg, offset table` + count): "Unload Surface Sets" by group (slot +0x42 ≥ k) on state changes,
    shutdown, and the **display restore** (enold 0x5b14c0 / SE 0x5d9780 / JP 0x5d7420: after a lost-surface restore,
    re-decode every decoded frame of every bank — it dereferences every entry unchecked).
  - **Relocation** (`sprites.lua` extend(), on the first new_bank): two 8192-entry arrays, retail pointers mirrored, unused
    entries → one empty slot / descriptor; every site's disp32 verified then rebased (sys-relative sites: new − g_sys); the
    restore loop's base + count rebased too.  Constant-index reads and the other loops stay on the old arrays (right for
    every retail bank).  A mismatch anywhere = nothing written, fallback to the game's unused banks (`retail = true`).
    Our banks are never unloaded by the group loops (they keep their decoded frames across rooms — memory only).
  - **`s:wait(ms)` was broken**: the effect wait (+0x20 = 2) with no effect running returns after ~80 frames whatever
    +0x2c holds (s:wait(5000) = 0.52 s — why Bit's dance was "too brief").  Now = the tick pause (+0x57c, mode 6):
    **60 ticks / s real time** (pause(300) = 4.79 s at 200 flips / s under wine).
  - **Character types** (`actors.define`): typed hook on char_init (thiscall char + 14 stack args on every edition, code =
    the 6th) swaps a defined code for its base, applies look / clips / name / HP after; a second typed hook on
    gimmick_pass drives on_spawn / on_tick / on_death.  Map objects pick their loader by code range — characters are
    50001..59999 — so a new code lives there; a map record with code 50990 loads fine (Bit).  The typed-hook dispatcher
    skips nested calls of the same VA (`rec.busy`), so a spawn from inside a char_init runs unhooked: actors.spawn applies
    the type itself then.  Type callbacks run on the game tick, `mod.on_frame` on every flip (200 / s under wine): state
    shared between the two needs care (testroom's wave-clear check waits for the types' death reports).
  - **The display restore only runs from the window procedure's WM_ACTIVATEAPP case** (SE 0x5d95a0 → 0x5d9780; not per
    frame): `if (this+8 && zdd_any_lost(zdd)) { zdd_restore_all(zdd); re-decode loop }`.  So the trigger is "surfaces lost,
    THEN the app is (re)activated" — alt-tab back into exclusive fullscreen.  Instrumented: an entry observer on the
    restore-all call's target (found from the E8 before the loop; SE 0x5e1800) logs `[sprites] DISPLAY RESTORE #n …` and
    `sprites.capacity().restores` counts.  **Forced under wine (ense-en):** NOP the 6-byte `jz` at loop − 17 (the "nothing
    lost" branch), PostMessageA(game window, WM_ACTIVATEAPP, 1, 0), put the jz back → restore #1, 8192 entries walked, no
    fault, Bit / the Tester still drawn (looked).  **Windows, exclusive fullscreen (USER 2026-11-25, `tools/win/restore-test.sh on` → played → `off`):** the game ran
    and looked fine, tables relocated, observer armed — but the log holds NO restore line: on that box (Windows' DirectDraw
    emulation) no surface was reported lost, so the engine's restore never ran.  A real loss stays unobserved; the forced
    wine run is the evidence for the loop.
  - **`script.on_tick(fn)`** = the same gimmick_pass hook, for mods (60 / s free-roam ticks); testroom's patrol + arena run on it.
  - **Other fixed capacities seen** (not lifted): 32 live characters per room (the pool actors.spawn fills), 32 frames per
    clip, the 25 dynamic tint clones at the end of the retail banks.
  - **Gates:** `tests/hall.sh` (Bit from a map record with code 50990, cubes = types 51990 / 51991, banks ≥ the retail
    count, the dance 12.7 s) + **`tests/banks.sh`** (40 new banks, each drawn on the leader; a retail one; a room change) —
    PASS enold / ense-en / ense-jp.
- **First-time setup + shared content modules + the Recettear crossover (api 1.11, 2026-11-25)** — `../sotes-mods/mods/recettear`
  ("Recettear: Tonkiness Branch"): a door added to the storeroom (210141, widened 4 columns) → a new shop room 210146 where
  Recette + Tear (their own sprites, composed from Recettear's 32 px cell atlases via `formdata.bin` + `idx/*.idx`, side
  view; their own portraits in the dialogue box; Recettear's shop theme) run a branch: wholesale stock from Tear, customers
  walk in, a haggle (max % per customer kind, near-pin, counter-offers, combos), merchant xp / levels, a 4-instalment loan,
  foot traffic earned by visiting rooms, a cellar (210147) with Recettear's slime / mushroom as monster types.  State =
  story flags 9910000xx / 992000000 + item id.  Loader pieces (MOD-FORMAT "First-time setup", "Shared content modules"):
  - **`core/setup.c`** — `setup.lua` + `[setup]`: DllMain checks for a pending setup (files only) and then hooks
    CreateWindowEx / DialogBoxParam / CreateDialogParam (A + W) so the MAIN thread waits in its first window call; the
    loader thread shows the consent dialog (MessageBoxW, default No), runs setup.lua behind a progress window, records
    `mod_data\<mod>\setup.state`, opens the gate.  No pending setup = no hook.  `setup_trust=` in oss_loader.cfg = no dialog
    (tests).  Looked at under wine (dialog, progress); 21 s for the Recettear conversion in interpreted Lua.
  - **`core/lua/fs.lua`** (mod.fs, mod.steam), **`image.lua`** (mod.image), **`maps.lua`** (mod.game.maps: testroom's Map
    code promoted; composable edits; overlays for the map module only), **`core/music.c`** + sound.room_music, 24-bit
    banks + portraits in s:say, catalog price / icon.  testroom 0.4.1 uses mod.game.maps; both mods load together
    (`sml up --mods testroom,recettear`): different maps, rooms, DATA ids, handles, codes.
  - **RE facts (port-repo findings owed):** resource ids collide across modules (map DATA 1026 in the exe vs a sheet in
    sotesd.dll: an any-module overlay broke the sheet, "Failed Surface Load'1026") — resov now treats NULL and the exe
    handle as one module; the dialogue portrait = runner +0x84 bank / +0x88 frame (same on SE), box 408 wide, text 36
    cols; portrait banks = 24-bit sheets of 160 x 176 cells (SE banks 447.., like any other bank: slot_clone works);
    slot_clone leaves +0x38 = 0 and the frame array is sized from the sheet at decode, so only the trim records limit a
    clone's cell count; item def +0x60 = price (CP), +0x54 = icon, both editions; bgm_pick → 0 = the engine's own fade
    to silence; house map 1025 ground floor: cols 21–28 are behind the staircase (plane 1), no free 4-column wall.
  - **wine:** dialogue text looks unevenly spaced — the engine draws Courier New per character at a 7 px pitch and the
    prefix has no Courier New (fc-list: none), so a substitute's glyphs sit in 7 px cells.  Not a mod / encoding issue;
    check on Windows.
  - **Music level (USER: "way louder than stock"):** the track played at a fixed -7 dB while the game's BGM runs at its
    music-volume setting: the music manager (`*(sys +0x2884)` enold / `+0x2960` SE EN; found by shape at runtime: +0x18
    track table, +0x1c count, **+0x28 master volume**, 1/100 dB — what 0x5bbe20 writes from the config; seen -800 on a
    fresh enold, -1600 on the SE test config).  Now: level = that master volume (re-read every 20 frames) + a gain to the
    game's tracks' mean (-14.7 dB, measured with ffmpeg on the WMA temp files; Recettear's open.wav is -16.1) + the mod's
    trim.  Port-repo finding owed.  Not checked by ear.
  - **Stock BGM under the shop theme on the first visit (USER, fixed 2026-11-26):** `bgm_pick` is NOT per frame —
    retail asks it at room load (0x40c380, before the loader's frame hook sees the new area), now and then from the
    room loop outside events, and at event-script BGM changes (`si_40a5d0(sys, id, 1, 0, 20, 1)`; `room_bgm_restart`
    0x4cca70 has bgm_pick INLINED, unhookable).  The first visit opens in the intro event ⇒ no re-pick ⇒ track 7 kept
    playing.  Now: ours starting calls `si_40a5d0(sys, 0, 1, 0, 20, 1)` (SE 0x408450 same shape: manager `+0x2960`,
    current id `+0x2964` = manager + 4 on all editions); ours stopping with the game's id still 0 calls `bgm_pick` (the
    `this` the hook last saw) and changes back to its answer — deferred to a frame with a live room (`[g_world]` and
    `+0x1038` non-null: a Game Over has neither and bgm_pick faulted there in the Hall's wipe test), dropped if the
    game set a track itself first.  Probe `music_status().game_bgm`; `tests/recettear.sh`
    checks it is 0 in the intro.  Music manager: track table `+0x18` (56 B: +0 dev, +4 id), tracks `+0x20` (576 B per
    id; +40 → state, +20 u16 = 2 while fading out).  Port-repo finding owed.
  - **Windows fixes after the first hand run:** the setup gate held a system DLL's window (loader lock → no dialog): it now
    holds only calls from the exe image; `map.get()` searched the whole area table per call (0.4 ms; mod rooms last) —
    choppy with api 1.11's per-frame callers: one-entry cache.
  - **Not done:** enold / ense-jp runs of the mod (ense-en only), selling the player's own loot (needs an item-remove
    op), new item definitions (Recettear's items + icons), more Recettear cast (sprites for 15 are converted).
- **New items (api 1.12, 2026-11-26)** — `core/lua/items.lua` (embedded, after sprites.lua): `items.define{id, like, …}` /
  `def` / `icon` / `icons` / `equip` / `use` (SE) / `drop`, `actors.define{drops, coins}`; MOD-FORMAT "New items".  Gate
  **`tests/items.sh`** + `tests/mods/itemtest` (retail rows + recoloured retail icons only) PASS ense-en / ense-jp / enold.
  `../sotes-mods` recettear 0.2.0: five Recettear items (setup 2 reads `data/item.txt` + `bmp/item/itemCC.bmp`, cell =
  id % 100), Tear's starter kit (intro end, or her next talk for older saves; flag 991000008), cellar drops;
  `tests/recettear.sh` PASS with the kit step.  RE facts (**port-repo findings owed** — a port session runs in parallel):
  - **The item table** is one static array scanned inline from its base to a 0 id everywhere (SE then the generated-gear
    table sys+0x308: 512 × 940 B, ids **910000 + slot**, built from the save / W-map drops by 0x54ea90, rows not in the
    bag or on the floor are cleared).  Every code reference is the BASE (`[T]`, `[reg*4+T]`, imm32 T): 77 / 106 / 106,
    and the 4-byte value occurs nowhere else in the file → relocation = one dword per site (`tools/itemsites.py`).
  - Row fields (both editions): +4 name[0x50], +0x54 u16 icon, +0x58 use effect (SE: 8 HP, 17 MP, 18 permanent stat,
    9 revive, 10 cure, 19 recall, 20 photo, 21 key, 24 tome), +0x5c target, +0x60 price, +0x64 unit, u16 +0x66 list
    kind, +0x68/+0x6c/+0x70 effect numbers, +0x78 equip slot, +0x7c class fit, +0x80..+0x94 stats, +0xac desc[0x200],
    +0x2ac category (≥ 900 key), +0x2b8 member-bound.  enold 0x5b1f10 case 10 (= SE 18): stat +0x68 (1..6 atk / def /
    spirit / resist / max HP / max MP) gains +0x6c + rand·+0x70.  **Gear records carry count 0** (one record each).
  - SE carry caps (room_item_add 0x404db0): 80 unstored normal items, 128 clothes (slot 5..8).  A save holding an
    unknown id loads fine; the game drops those records.  Wearer id = pslot +0xa10 SE / +0x9f0 enold.
  - **The icon sheet** (DATA 1451 in the exe, 256 × 1024 8-bit, 128 palette entries unused) feeds TWO banks: the menus'
    (50 / 56 / 60) and the world's (437 / 446 / 450) — the pickup sparkle (particle 100143, SE 0x575770 stores the id at
    +0x25c) draws the item's icon from the latter.  The slicer (SE 0x412a10) makes per-cell trim records (+0x34) on the
    FIRST decode and reuses them; a taller sheet needs them cleared ("Failed Surface Load" otherwise).
  - Drops: `foe_drops` (SE 0x5dcca0, thiscall char, coins, item, chance ‰) → `pickup_spawn(kind, body, id)` (item kind
    100162 enold / **100168 SE**: a small chest, bank 444 frame 24); touched only by the leader in state ≤ 0
    (+0x204); "You got %s." in the world's 8-line queue; pickups time out.  SE item use = **0x5da1f0** (thiscall room,
    pslot, u16 record, msg, u16*, 0, dry); JP 0x5d7e90 (`symgen_manual.tsv`).
  - Not done: items on enold `use` (fastcall 0x5b1f10 unbound), a Lua `on_use` effect hook, selling Recettear goods
    in the shop (s:shop takes ids: works with new ids, untested), Windows hand-play of the new items.
- **The Hall of Trials (api 1.13, 2026-11-26)** — `../sotes-mods` recettear 0.3.0: Recettear's first dungeon as side-view
  cave floors (Recette's menu "The Hall of Trials"; mod files `cave.lua` generator, `dungeon.lua` run logic).  Loader:
  `items.take` (retail item_take), `maps.set` (re-serve a defined map before each visit), `Map:serialize` writes rows /
  planes (a resized map was served with the source's row count → objects read out of the cells → crash in 0x5b4130),
  `s:say` with no actor = the leader (retail's kind-0 box with no actor shows NOTHING and its wait returns at once —
  every `script.run` line was silently lost).  **Gate:** `tests/hall_of_trials.sh` PASS ense-en (enter by menu, banner,
  monsters, a retail chest, circle → floor 2, den → home + shelves, fallen, a 2nd seed, two REAL wipes: Try Again +
  Return To Safety).  A walker bot rode 4 seeds floor 1 → den on terrain alone.  enold / ense-jp: not run (the mod
  targets sotes_en).  RE facts (all SE-checked; **port-repo findings owed** — a port session runs in parallel):
  - **Mountain Cave tiles** (DATA 1047..1066): plane 0 backdrop 131001 (set 1450, the lit wall; frame 0 plain) /
    131002 frames 20-22 (dark rock); plane 1 decor 131021 (1470: 13/19/27 stand on a floor, 8/16/24 hang from a
    ceiling); plane 2 terrain 131011 (1460): a piece = 64 px (2 × 2 cells, anchored top-left, the other 3 cells empty),
    black rock + its edge line; frame ↔ shape fixed: open U → 2/16-19 (shape 2), D → 8/20-22 (8), L → 11/28/29 (11),
    R → 5/24/25 (5), UL 1, UR 3, DL 9, DR 7, inner corners (only a diagonal open) UL 12 / UR 4 / DL 10 / DR 6, else 0
    — read off every terrain piece's open neighbours in the game's rooms.  `co` = the tile's global id (per frame).
    Arch = plane-0 131041 frame 2 (set 1480): 128 × 160 px, the cells under it EMPTY (DATA 1049's gate); torch =
    object 70371.  Jump (Arche): a 128 px step yes, 192 no.
  - **Map character records**: A[7] (Lua index; 0-based 6) = spawn chance at load — 0 → 70 %, 1 / 9 → 100 %, 2 → 25 %
    (SE sub_5b4e60, run after the object loader 0x5b4130: a failed roll unloads the character); monsters need 1 to always appear (most of DATA 1047's have 0).
  - **Chests** = object 70220: A[2] id (handle = room × 1000 + id when < 1000, composed by the object loader), A[7] item
    (1 / 2 / 3 = copper / silver / gold, count A[8]), A[8] count.  Opened by the talk / examine keys (touch_pass →
    touch_actor → switch_set → script mode 3 → SE 0x405890 "You found %s inside the %s." / bag full → put back).  Our
    item ids work.  The opened state = the **object perpetuity table**: *(room +0x40ac) +0x1804, 2048 × {handle, state,
    map} (count +0x7804), written at room end (0x58e330), read back at entry; overflow = a fatal exit — so generated
    rooms must REUSE handles and free their records (the mod zeroes room-key's records before serving a floor).
  - **Game Over**: the defeat counter room +0x40b0 (SE same) rises with either choice; Try Again loads the checkpoint
    10020 — written ONLY at room end with result 1 / 2 (a normal exit) and world +0x37b0 (SE; enold +0x27ac) null, so a
    forced warp never writes one: the checkpoint predates any warp-entered area; Return To Safety loads 10030 (from the
    same point, healed, −10 % money) at the retry room +0x40d0.  World +0x37b0 ≠ 0 also makes the scene runner
    auto-advance messages (SE 0x435736).
  - `item_take` VAs (symgen_manual.tsv): enold 0x406500 / SE 0x4039e0 / JP 0x403a30; `this` only needs +8 = the room.
  - Recettear side (openrecet has the formats): the dungeon-1 enemy roster = enemylist.txt `ダンジョン１`, item
    treasure = item.txt `ダ(1M)`; red slime chr08, green chr05 (chr04 is the blue one), kobold chr20, green roper chr24;
    the EN dungeon name is only in bmp/title/dungeon_title1.tga ("The Hall of Trials").
- **The Hall of Trials 0.4 (2026-11-26, no loader change)** — `../sotes-mods` 2e69daa: `floors.lua` replaces `cave.lua`
  (a maze of chambers: doorways + shafts on one-way ledges; brick halls 1F / 2F / vault, caves 3F / 4F), monsters'
  stats written at spawn.  `tests/hall_of_trials.sh` PASS ense-en (+ maze reachability, green slime 18 / 30); rooms are
  now 245900 + n (brick) / 240900 + n (cave) — the test asks `hall.room_of(n)`.  Give the run ~400 idle frames after
  `continue` before the test (its first talk raced the arrival once).  Dev aids: `recettear.hall().reload()` re-reads
  floors.lua from the run's mods dir; an offline preview = host `luajit` + core/lua/maps.lua with stub `res` → the
  served bytes → a PIL renderer over sheets dumped with `sprites.sheet(bank)` (scratch only, not committed).
  RE facts (SE-checked in game; **port-repo findings owed**):
  - **Where things stand in the cave** (DATA 1049): terrain pieces sit on a 64 px grid; the walkable surface is 32 px
    INSIDE a top piece (shape 2 = its lower half), so the arch (131041, 128 x 160) has its bottom at piece top + 32,
    floor decor (plane 1, 131021) is anchored one CELL below the piece grid (bottom = piece top + 32), ceiling decor
    starts 32 px inside the ceiling piece, a chest record's y = surface − 64, a torch's = surface − 176.  0.3 put all
    of these on the piece boundary (the "floating" arch and rocks).
  - **Cave dressing**: lit wall 131001 uses the terrain's frame ↔ open-side convention (1 2 3 / 11 0 5 / 9 8 7, top
    variants 24 25, bottom 28 29, interior 0 16 17) over dark 131002 (21 / 22); 131021 columns = head / shaft.. / foot
    in three kinds (8 9 13, 16 17 19, 24 25 27), hanging 1 | 16 18 | 24 26, standing 0 | 28 27; **131004 frame 15 = a
    plank: wall art + a one-way ledge, 64 px wide, feet at piece top + 32** (climbed in game).
  - **The grey ruins** (DATA 1057..1066, rooms 2451xx; sheets 1052 / 1054 / 1055 / 1057 / 1051): 32 px cells.  Terrain
    121001: same convention (top 2 16 17, under 8 18 19, left-open 11 22 23, right-open 5 20 21, inner corners 12 4
    10 6, interior 0 = black); retail gives every under-side frame (7 8 9 18 19) shape 1, the rest 0.  Surface = the
    cell's top.  Backdrop 11001 frames 16..19; panels 11000 (corners 1 3 9 7, edges 2 8 11 5, inside 0 20..23);
    11060 (64 px): frieze 12..17, reliefs 1 2, niche 4, brazier 5; pillars 11050 on plane 1 (64 px: capital 2, shaft
    1, base 0; ivy 52 56 / 55 54); **11211 frame 25 = a 32 px stone shelf, one-way** (jumped up through and stood on
    in game); doorway 11310 (128 x 128, bottom on the floor, the cells under it empty): 0 stairs up, 1 stairs down, 2
    a wooden door; door device y = floor − 32, torch y = floor − 144.  121002 frames 24 / 25 = a 1:2 stair pair
    (+ inner corner 12), 121003 (sheet 1057) 16 / 17 floor variants, 18 / 19 the stair's under-side.
  - Cells may use any family's pieces whatever the room (a brick map loads in a cave room's record and back); cell
    word 2 ("set") is not read by the decoder (port: map_decode.c).
  - **Arche's jump** (SE, flat floor): apex 48 px for a tap, 59 px with the key held 28 frames, 79 at 40, 106 at 60.
    A 128 px step is NOT reachable (0.3's note said it was); the ledges rise 64.  Walking starts slowly (14 px in the
    first 30 frames), the first frames of the opposite direction only turn her.
  - **A monster's live stat block** (char +0x760 SE / +0x750 enold): +0x54 / +0x58 HP, +0x64 ATK, +0x68 DEF, +0x6c
    SPI, +0x70 RES (as the party's), then SE +0xe8 level, **+0xf4 EXP given, +0xf8 coins, +0xfc drop item, +0x100
    drop chance** (enold one dword lower from 0xd4 on — the EXP / coin offsets there are inferred, not run).  Seen on
    the SE's default difficulty: Green Slime 51010 34 HP / 18 / 14 / 3 EXP, Blue 51011 55 / 30 / 26 / 10, Kobold
    51030 112 / 40 / 32 / 58, Myconid 51024 97 / 44 / 28 / 60 (the table's values scaled by difficulty).
  - Area table (SE): records of 344 bytes; +0 key, +4 area, +12 map DATA id, exits from +28 ({to, gate, ?} triples),
    +0x10c / +0x110 / +0x114 tileset / type / town.
  - Recettear side (openrecet): the Hall is ONE look (xfile/uturikomi00: renga_kabe brick wall, renga_hasira pillar,
    red_jutan carpet, uturikomi_yuka floor) on a 3 x 5 / 5 x 5 backtracker maze, no boss (5F: a chest + the return
    door), trapped chests spawn slimes; `bmpdata.bin` carries newer data/enemy.txt + item.txt than lnkdatas.bin and
    the game reads it first — **setup.lua still reads lnkdatas.bin only** (item rows may be the older ones).
  - Not done: Recettear's own textures as tiles (piece → bank is hardcoded in the decoder: needs a decode hook or a
    post-decode rewrite of the cells' bank), traps / trapped chests, stairs (121002) inside chambers, enold / JP.
- **Options pages + wardrobe (api 1.14, 2026-11-28)** — `core/lua/options.lua` = `mod.ui.native` (MOD-FORMAT "Pages in
  the game's own Options"); `../sotes-mods` display 0.1.0 (rows on `mod.gfx`, the graphics layer) + wardrobe 0.1.0.
  **Gate:** `tests/options.sh R` (`--mods optdemo`, title) PASS ense-en + ense-jp.  Wardrobe looked at on ense-en
  (Arche field + sword sheets, Sana / Stella as spawned clones); JP finds the same 9 sheets.  RE facts (SE EN; JP =
  same code, VAs in symgen_manual.tsv `opt_*` / `ui_*`; **port-repo findings owed**):
  - **Options list** (title 0x58b0d0; in game the system menu 0x5bf2a0 case 23 via the window+list helper 0x40cf90):
    rows kind 0 ids 40 Game & Control, 41 Graphics, 42 Sound, 44 Keyboard, 43 Gamepad Buttons, 47 Gamepad Type, 35 Back
    (`'('..'/'`); the loop's `switch (selected id)` → page 0x587500(this, id) (40/41/42/47) or 0x58b500 (43/44);
    unknown ids `continue`.  Both lists use the title string 0x923f30 (JP 0x91eec0).
  - **Pages** = 0x587500(this, id): `)` (41) = "Options: Screen Settings": window (160, 16, 456, 28 rows + 72), list
    (40, 56, cap 10, 2 cols, page 10), rows 6 14 15 25 8 27 7 + buttons kind 3: 36 Default, 37 Cancel, 35 Save and
    Exit (`$ % #`).  Back on a page = Save (falls into the commit).  Values: `settings[id] +12`; choice pop-up 0x588cd0
    (choices 0x589470(id, out[]) → values; picked row's id = the value → 0x588690 set); refresh after a pick.
  - **Settings table** `*(sys +0x330)` (JP +0x32c) = {arr, u16 count 115}, 28-B records keyed by option id
    (+0 config key 1010.., +4 default, +8 applied, +12 edited, +16 value→level map, +22 map count, +24 mapped);
    0x5886b0 +8→+12 (open), 0x5886e0 +12→+8 (Save; the config write follows: 0x58cca0 / 0x58ced0 / 0x588760).
  - **List control** = +0x174 hdr {+4 cap, +8 cols, +0xc page, +0x10 count, +0x14 cursor}, +0x17c rows ×16 {kind, id,
    enabled, cells}; add 0x5e8930 (→ -1 when full), text 0x5e8d20, greyed rows still take the cursor.  Window rows
    are 28 px; a list window is 28 n + 72 high (titled).  Help box: title y 392 (1 line of ~60 chars wraps to 2),
    in game y 346 (2 lines).
  - **Party sheets** (8-bit, 80×80): Arche 1392 (+1393 sword, 1394 big swings, 1395 pyjamas, 21013), Sana 1396 (+1397),
    Stella 1398 (+1399); palette ramps per part: hair 44–47, eyes 40–41, skin 32–35, Arche headband 64–67 / dress 80–83
    / cape 88–95 / boots 96–99; Sana hat 64–71 / coat 80–83 + 88–91 / sleeves 84–87; Stella ribbons 64–67 / dress
    84–87 / skirt front 88–91.  Townsfolk sheets 1136 / 1137 share Sana's hair + eye ramps (not her skin).  The bank
    decode (0x412600) reopens the sheet DATA every time it runs: free the frames (0x40cf00 slot_frames_free_all) and an
    overlaid palette shows on the next draw.  Portraits (HUD / dialogue, ~330 banks of 160×176 24-bit): not recoloured.
- **Graphics layer (api 1.14, 2026-11-28)** — `core/gfx.c` (+ presenter half in `ddraw_present.cpp`), `mod.gfx` (MOD-FORMAT
  "The graphics layer"); player page = `../sotes-mods/mods/display` (on `mod.ui.native`).  SE EN / JP; enold: off (its HUD
  calls differ).  Looked at under wine 16:9 (854 x 480): free roam, the F1 menu + item list, a 1- and 3-member HUD, a
  battle's target window, speaker / narration / portrait boxes, a cutscene's letterbox, a retail warp's dissolve, the
  title + its carousel, the save list.  **Not seen on real Windows DirectDraw yet** (owner's hand-play copy has it).
  - **Wide back buffer:** `zdd_create_primary_surface` (hooked EARLY, a waiter thread like voice: it runs at boot, before
    sym_init) gets width 1280 for 640x480; the logical view `g_vw` (aspect) changes live; the presenter crops to it.
    Everything else hooks on the first frame (`gfx_late`): sym_init hashes every function head, and a detour there
    fails the check (camera_follow_step is an edition ANCHOR — hooking it early disabled all symbols once).
  - **Camera:** view +0x64 (64000 = 640 px) := vw*100 in cam_follow / camera_snap / the frame render (centre kept);
    narrower rooms centred (cur_x = tgt_x = (map_w − vw)/2).  Retail's tile walk (`vp_w/3200 + 2` columns), the pool
    flush cull (`vp_w/100 > x`) and the camera clamp all read it.
  - **Parallax** (SE 0x48b860): 8 sky strips (frames 0..7, can't extend: stretched ×vw/640 by call site) + two layers of
    9 × 80 px (frames wrap by the layer's count): counters `mov [esp+10h], 9` / `mov ebp, 9` patched to 18.
  - **Remap by render context** (a stack pushed by detours): WORLD = parallax + pool flush + the marker HUD call
    (SE 0x48f190: "PLAYER" etc., view-projected, clamped to vp_w); HUD = SE 0x48f9a0 (panels: top-left block + bottom
    row split at x 235: party list + coins left | hotbar + target window right; GDI text per string); STRETCH = fade grid
    (scene_fade_grid_render), the top bars (SE 0x493f30), the frame render's own direct blt_onto calls (the bottom
    letterbox loop `x+64 <= 640`) and the sky; CENTER (+cx, clipped to the 4:3 column) = everything else (menus, boxes,
    title).  Remap points: IDirectDrawSurface7 Blt / BltFast / GetDC (viewport origin + clip) / ReleaseDC on the back
    buffer (MinHook on the shared vtable targets, filtered by surface), retail's software `blt_alpha` (dst x; a full-width
    alpha overlay is tiled across), TextOutA / ExtTextOutA for HUD text.  Copies OUT of the back buffer in CENTER read the
    centred 640; the HUD's target portrait = a crop of the screen at the target's projected spot (not shifted).
  - **Message boxes** (box_place SE 0x497500, stdcall 8): projects the speaker through view cur_x itself, clamps to
    [32, 608 − w] → called with cur_x + cx*100 so the box (then drawn +cx) sits over the speaker.
  - **Menus' backdrop:** the frame render's `field_20` path re-renders the scene ONCE into a cached 640 x 480 surface
    (SE 0x489340 id 1003; renderer 0x493fe0) and blits it each frame: 0x493fe0 runs with a centred 640 view; the sides =
    the last live frame's world strips (saved after each pool flush, repainted after that blit); side strips blanked
    after every present; its sky loop's strips are stretched like the live frame's (offset by the centring): no seam.
  - **High refresh** (`fps` auto / N): the room loop ticks at ~62.5 Hz (16 ms GetTickCount budget) and renders + flips
    between ticks as fast as the presenter lets it.  Samples at each tick's camera follow (end of the update): camera
    + body[0..7] x/y of every live entity in the six SE bands (+0x1060 ×64, +0x1160 ×32, +0x11e0 ×128, +0x13e0 ×2048,
    +0x33e0 ×96, +0x3560 ×128; alive +0x1d0; bodies +0x40, count u16 +0x44, stride 0x294).  Each world render (at the
    parallax call) is drawn at alpha between the last two ticks — the next vblank vs a phase-locked tick clock — and the
    true values are written back after the frame render.  The camera blends to whole pixels, entities blend their
    offset from it (the projector floors x/100 and cam/100 apart: a fractional camera wobbles sprites 1 px).  Snaps:
    new / vanished / moved-after-the-tick entities, jumps > 128 px, camera jumps > 256 px, no tick for 3 periods.
    Trace (wine, 16:9, ~180 presents/s): camera + leader advance 0.15 px/ms at every present, no back-steps; the
    leader's screen x flips 299/300 where retail's own camera ease puts it on a pixel boundary.
  - **Port-repo findings owed** (OpenSummoners `engine-quirks.md` / SE map; not written there — a port session runs in
    parallel): SE frame render 0x488e80 structure (world branch, `field_20` cached-scene path 0x489340/0x493fe0, bottom
    letterbox loop, top bars 0x493f30, HUD 0x48f9a0 / marker 0x48f190, boxes 0x48f590, windows 0x5e5880), parallax
    0x48b860 strip counts, box_place SE = stdcall 8 with the projection inlined, the SE entity bands + body stride,
    the screenshot key (0x494780: BitBlt 640x480 of the back buffer → fs_s%d.bmp).
- **Owner hand-play fixes (2026-11-28)** — all checked under wine 16:9 (looked at) + the wardrobe one on the owner's
  Windows copy (dev server, PrintWindow is stale on the D3D11 window: shoot the PRESENTED frame from a late on_frame).
  - **Wardrobe colours never showed on Windows:** `mod.gfx.blit` used the raw cel getter (rd_418470 / SE 0x4125d0) whose
    decode (SE 0x412600) applies the bank's CACHED palette (slot +0 entry [variant] +4); retail's draw entry
    `game_arm_parallax_grade` (SE 0x411da0, thiscall sys, bank, frame) rebuilds that palette from the sheet (= the
    resource overlay, sub 0x411a40) + the brightness / contrast grade (sys +0x2a8c / +0x2a90, owner's 700 / 850) when the
    frames are gone.  The preview re-decoded with the old palette and then the world draw saw frames present and never
    rebuilt.  Wine never primed that cache before the test → looked fine.  blit with a bank index now goes through 0x411da0.
  - **Paused backdrop scenery shifted** (the snapshot 0x493fe0 runs with a centred 640 view): its two scenery layers
    (`parallax_strip` 0x494490, stdcall dst, view, layer, factor ‰ 250 / 500) scroll factor × camera → landed cx (1 − f)
    = 80 / 53 px right.  Hooked: each strip gets the camera at which f × cam = live f × cam + cx.  Live vs paused shot
    diff 0.0 on every layer.
  - **Right-edge tile column dropped:** `gfx_map_tiles` (SE 0x48bac0, symgen_manual) walks vp_w/3200 + 2 columns from
    one left of the camera — exact for 640, one short at 854 when the camera is > 10 px into a tile.  `lea edx,
    [edx+eax+2]` → +3 (shown before / after at a 23 px offset).
  - **Title screens** (no room: logos, opening, title, save list; `gfx_title_mode`): the presenter fills the side bars of
    the presented copy (blurred, dimmed, mirrored continuation of the picture; the opening's full-width alpha fade-ins had
    been tiled into the bars as a ghost and then snapped black = the flash) + a loader badge top right.
  - ImGui overlay starts hidden (`ui_show=1`); `mod.ui.native` pages take 8 rows (the 8th lifts window + list 6 px);
    `status().ready` = page window open progress (+0x54 ≥ 1000 or +0x58; window draw SE 0x5e5e00).  Wardrobe 0.2.0:
    Preset row (8 whole-outfit looks, "Custom" when mixed), preview waits for `ready`.  `sml up --modcfg mod.key=v`.
  - **"This data cannot be loaded." (owner's slot 14 = savedata13):** the save list runs `save_plausible` (SE 0x57f0b0 /
    JP 0x57d3e0, symgen_manual) on every Continue: it rebuilds the party from the save and, while story flag 100100101
    <= 500, refuses gear bonuses (slot +0xaa4..+0xab0) > 10, HP / MP (+ bonus) > 200, base stats > 50, members other
    than Arche / Sana (+ code 100000104), +0xb0c + 0xb14 + 0xb18 > 4.  recettear's Longsword (Bronze Sword clone,
    attack 14) in the prologue kit tripped it (attack 10 loads, 11 refused — wine, the owner's file).  Without the mod
    the unknown ids are dropped and it passes.  Fix (items.lua): for the length of the check each defined item carries
    its retail root's six stats.  Also: a save in a mod's room (testroom 210142) loaded without that mod drops to the
    title silently.  Title badge: 3 short lines in the right side bar at wide views (the save list's 1/10 is top right).
  - **High refresh, frame by frame on the owner's Windows box** (dev server + `mod.gfx.trace()` 4096 renders + ticks;
    analysis scripts compare each frame's camera to the tick truth): (1) **ticks came in pairs** (0-4 ms, then 28-32 ms):
    the room loop's 16 ms budget reads GetTickCount, 15.6 ms steps on Windows (1 ms on wine — why wine looked smooth).
    While interpolating, the exe's GetTickCount import now answers from QPC (same epoch, 1 ms, monotonic) +
    timeBeginPeriod(1) (the vsync-off cap's Sleep overslept: 107 of 240 fps) → ticks every 15-16 ms, cap holds 244.
    (2) the tick phase locked to the AVERAGE arrival: on-time ticks looked early, alpha clamped 0 (13 % of frames) →
    now the earliest-arrival grid (3 %).  (3) vsync: alpha aimed at the NEXT vblank → > 1 until the next tick ran →
    held frames, the camera moved every other vblank (~72 Hz at 144) → aim at the pass's own vblank: every vblank
    blended (6.82-7.06 ms), implied tick phase jitter 0.34 ms, error vs tick truth <= 1 px (whole-pixel floor), the
    leader rock-steady on screen.  Sub-pixel scrolling rejected: the software renderer puts sprites on whole pixels, a
    sub-pixel image shift would make the camera-followed leader shimmer.  Owner's settings were vsync off / 240.
  - **Port-repo findings owed** (OpenSummoners engine-quirks / SE map): the room loop's GetTickCount pacing (16 ms
    budget, catch-up), save_plausible's rules, and the four RE facts above (palette cache + grade
    rebuild, parallax_strip factors, map tile column count, window open progress +0x54).
- **Showcase capture (2026-11-28):** `mod.gfx.dump(path[, width, step])` (every PRESENTED frame, title fill + badge
  included, raw bgr24 854 x 480) + `mod.gfx.vclock(on)` (GetTickCount virtual: +16 ms per present = one room-loop tick
  per frame however slow the disk; the real clock resumes from there).  (The video and its
  tooling were removed on 2026-12-22: no pictures or video of the game in public.)  Learned: **LuaJIT runs an FFI
  callback (every typed hook) on the Lua thread of the LAST FFI op** — a mod that uses FFI inside a coroutine and yields
  makes the next hooked game call run on that suspended coroutine ("cannot resume running coroutine"): after
  resuming, do one FFI op on the main thread (`ffi.typeof("int")`).  The title menu's return 29 = Options
  (build_title_drive case 29 -> 0x58b0d0), as 28 = save list.  sml: `--modcfg mod.key=v`, `--mods /path/to/tool_mod`.
- **Next (modding PoC):** a monster with its own skills / projectiles (skill records + their clips), a portrait / voice in s:say, camera shake, Windows hand-play of the hall.
- **Next:** more `tests/*.lua` → a fuller Windows runner (`tools/win/` is launch + Lua only: no `--saves` isolation — it uses the real install + Steam saves, backs up / restores `version.dll` by hand) (own scheduled task, never `oss-rhost-runner`).  Host tests (`make -C core tests`) still
  assume WSL interop — port them to run under wine.

## State: P0–P5 DONE + **DDraw present (borderless + windowed takeover)** + **in-game overlay** + **`mod.config`** + **semantic `mod.game` ops** + **mod API versioning** + **early-boot phase & the `OssModEarlyInit` ABI** + **built-in JP voice restore** (2026-07-20). Next = **P8 launcher** + P7 trainer as a mod.

### Session 2026-07-20 (early-boot ABI + a live RE pass)
- **`OssModEarlyInit`** — the general early-boot native ABI (`core/oss_mod_api.h` "EARLY-BOOT ABI"):
  a mod patches the game DURING its own boot (before the engine inits) with a small vtable —
  `log`/guarded `mem`/`patch`(RWX code)/`config`/**`when_text_ready`** (the shared decrypt-wait that
  generalizes the voice restore's SteamStub poll).  Loaded in a new early native pass in `loader.c`;
  `examples/early_probe` + a host `EARLY_ABI_OK` test; validated in-game.
- **Live RE (vs save 15)** — recorded in **`../OpenSummoners`**: `docs/findings/save15-live-stats.md`
  (the character **stat block** — name/HP/MP/the 4 combat stats/levels/exp; the **adventure-stats**
  struct; the per-char **save record**; and the negative result that SE has **no fixed-index party
  array**) and `docs/findings/title-menu-state.md` (the title runner + input-ring + injection).
- **`mod.game.roster`** now exposes the full stats (attack/defense/spirit/resist, combat & adventurer
  level, `char_level` = their sum, exp/exp_max); `mod.game.input.press(id)` injects UI buttons for
  **arbitrary menu navigation**.
- **Auto-load "defaults to Start" bug — FIXED:** the title-menu selection **cursor** is the standard
  `menu_ctrl` cursor (`*(ctrl+0x174)+0x14`), and `ctrl` = `menu_list_latch`'s ecx (`0x43ce50`).
  `save.load` now hooks that latch to capture the live title ctrl, injects nav `3` to provoke the
  first latch (it only runs on a consumed button), forces the cursor onto the **Continue** row
  (`action 0x1c`), then commits with **`0x24`** (the RE-verified title commit; the old code injected
  `0x25`, which the title never polls).  No Continue row (no save) → refuses to start a new game.
  Disasm-verified; **end-to-end in-game run still to confirm**.  See `../OpenSummoners`
  `docs/findings/title-menu-state.md`.

The loader now also OWNS THE DISPLAY: it hooks the DirectDraw present, and either mirrors the game in
the companion window (`ddraw=1`, default) or TAKES OVER the game window with a vsync'd, sharp-bilinear
D3D11 swapchain — **`ddraw_takeover=1`** borderless-fullscreen OR **`=2`** a resizable normal window
(both user-confirmed smooth).  In takeover the `mod.ui` host draws as an **in-game overlay** on top of
the game frame (F10 toggles) — retiring the companion window there.  See "DDraw present backend",
"Phase C — the in-game overlay", and "Mod config + semantic ops + versioning".

The loader is a usable modding API — in Lua AND native C: guarded memory (`mod.mem`, incl. `patch` for
code), live RE'd game state + **semantic ops** (`mod.game.*` — roster/coords/mouse, plus `attract`/
`save` that expose RE'd menu-drives so a mod ORCHESTRATES instead of reimplementing), per-frame/one-shot
engine work (`mod.on_frame`/`mod.main`), chained hooks (`mod.hook`), ImGui panels (`mod.ui`), and
**per-mod settings** (`mod.config`, schema in `mod.toml [config]`).  Mods declare the API they need
(`[loader] api`); the loader **refuses an incompatible one**.

The loader is a usable modding API — in Lua AND native C: a mod reads guarded memory
(`mod.mem` / `api->mem_*`), reads live RE'd game state (`mod.game.*`), runs per-frame/one-shot
on the engine thread (`mod.on_frame`/`mod.main` / `api->on_frame`/`main_enqueue`), **hooks
any function alongside other mods** (`mod.hook` — Tier-1 observe + Tier-2 typed; native
`api->hook_entry` shares the same chain), and adds **ImGui panels/windows** to a loader-owned
companion window (`mod.ui`).

| phase | what | status |
|---|---|---|
| P0 | proxy `version.dll` + LuaJIT host + `mods\` scan (native + Lua) | ✅ |
| P1 | `mod.mem` (guarded) + togglable `mod.game.*` bindings (roster, coordinates) | ✅ |
| P2 | main-thread executor: WndProc bootstrap → safepoint hook `0x437c70` → `mod.main`/`on_frame` | ✅ |
| P3 | chained hook registry — **Tier-1 observers** (`mod.hook.entry`) **+ Tier-2 typed** (`mod.hook.typed`) | ✅ |
| P4 | native-mod C ABI: `OssModInit(const OssApi*)`, shared hook + executor registries | ✅ |
| P5 | ImGui UI: loader-owned companion window — `mod.ui` + a lock-free snapshot pipeline | ✅ (host + in-game) |
| P6 | JP voice restore — landed as a **built-in** (early-boot phase, `core/voice.c`), + the general **`OssModEarlyInit`** ABI it generalizes into | ✅ |
| P7 | trainer → a mod; coexistence verified | ⬜ |
| P8 | launcher (package manager: git-repo sources, install/update, Launch) | ⬜ (NEXT) |

## Mod config + semantic ops + versioning (NEW — 2026-07-19, groundwork for P8)

Direction set this session: **known RE work becomes a semantic loader op; a mod collapses to telling
the loader what to do + its config.** Arbitrary `mod.mem.patch`/`mod.hook` stay for the un-upstreamed
frontier.  Landed:

- **`mod.config`** — a mod declares its settings in **`mod.toml [config]`** (`type` bool/int/float/
  string, `default`, `label`, `min`/`max`); `mod.config.get/set/schema`.  Schema parsed by a small
  pure-Lua TOML subset reader in the loader (`CONFIG_LUA` in `lua_host.c`) — the SAME file a Go/Rust/Zig
  launcher will read to render the SAME table.  Values in **`oss_mods.cfg`** (namespaced `<id>.<key>`,
  machine-managed, separate from `oss_loader.cfg`), **debounced** write (a slider drag → one write, via
  `config_mod_flush` on the safepoint).  `examples/config_demo` renders a generic editor from the schema.
- **Semantic `mod.game` ops (SotES)** — `mod.game.attract.set(on)` (attract/demo toggle) and
  `mod.game.save.load(slot)` (drive title→picker→save).  The old `core/sotes_autoload.c` + `autoload=`
  flag are **retired** — the mechanism moved into `sotes_bindings.c`, and auto-loading a save is now the
  **`autoload` mod** (in `../sotes-mods`, the first core→mod extraction): a few lines calling `save.load`.
- **`mod.mem.patch(va, bytes)`** — general code patching (RWX + memcpy + icache flush).
- **Mod API versioning** — `OSS_API_VERSION` (MAJOR.MINOR); a mod's `[loader] api` is checked before it
  runs and an incompatible one is **REFUSED** (major mismatch = breaking; minor-too-new = missing
  features; absent ⇒ "1.0").  `mod.api_version` for runtime checks.  See MOD-FORMAT "Versioning".

All validated in-game (EN-SE): config round-trips + persists, the autoload mod reaches gameplay via
`mod.game.save`, an api-"2.0" mod is refused.

**Next (P8 launcher):** a single-binary package manager (Go/Rust/Zig — decide when starting; ImGui/C++
also on the table) per `REGISTRY.md`, reading `mod.toml [config]` to render the generic settings editor
and writing `oss_mods.cfg`.  Ships `../sotes-mods` as the default source.  The registry lives in
`../sotes-mods` (already scaffolded: `registry.json` + `mods/autoload`).

## DDraw present backend + borderless-fullscreen (NEW — `core/ddraw_present.{h,cpp}`, 2026-07-19)

SotES renders through a DirectDraw7 software blitter and PRESENTS once per frame in **zdd_present
(EN-SE `0x5e1470`, `profile.present_va`)** — thiscall, ECX = the ZDD screen ctx (mode field `+0x164`),
finished back-buffer surface at `*(*(ECX+0x16c)+0x2c)` (640×480, **24bpp** in EN-SE windowed).  The
executor hooks it (asm thunk like the safepoint), and `ddraw_present.cpp` re-presents the frame through
our own **vsync'd D3D11 swapchain**.  Two modes (config):

- **`ddraw=1`** (default): capture the back-buffer into a lock-free triple buffer; the UI thread draws
  it as a game mirror behind the companion UI.  *Proven.*
- **`ddraw_takeover=1`** (opt-in): OWN the game window — the present thunk **`ret 4`'s to SKIP the
  game's own (unsynced ~130fps GDI BitBlt) present** and we drive the window: **borderless-fullscreen**
  (`WS_POPUP` over the monitor), **sharp-bilinear** upscale, aspect-correct pillarbox, `Present(1,0)`
  (smooths + paces).  Makes windowed play look/feel like a smooth exclusive-fullscreen.  Companion
  window auto-hides (F8 to show).  *User-confirmed in-game "feels good".*

Also **`mod.game.mouse.get()`** → `{screen_x, screen_y, over, world_x, world_y}`: the cursor in the
game's 640×480 space (the ddraw layer undoes the pillarbox / client scale) + world centi-px via the
camera (`render_root+0x104c` → view obj; origin `+0x60/+0x5c`, span `+0x64/+0x68`).  *Validated to the px.*

## Phase C — the in-game overlay (DONE, 2026-07-19)

The `mod.ui` panels now draw ON TOP of the game frame, inside the game window, in borderless takeover —
retiring the companion window there.  The P5-anticipated "renderer-hook backend consuming the SAME
snapshot": **`mod.ui` is unchanged.**  Implemented (`ddraw: Phase C` commit):

- **ONE ImGui context, owned by the ENGINE thread** — `ui_overlay_present()` (`ui.cpp`), called from
  `ddp_engine_present()` after the game-frame quad, before `Present(1,0)`.  In takeover `ui_start`
  does NOT spawn the companion UI thread (the ⚠ from the plan — ImGui's global current-context would
  be raced across two threads), so there's exactly one context on one thread.  The engine thread is
  BOTH producer (`ui_build`) and consumer, so the lock-free triple buffer just degenerates to
  same-thread latest-wins — the existing `draw_from_snapshot`/`replay_cmds`/`snap_fetch` are reused
  as-is (all already in `ui.cpp`; no factoring needed).
- **Input** — the executor's `boot_wndproc` forwards to `ui_overlay_wndproc()`; the overlay is
  **MOUSE-ONLY** (no ImGui keyboard-nav), so gameplay keys belong entirely to the game (you keep full
  control with the overlay up).  The game ignores the mouse — no contention.  Toggle is **F10** (F8
  collides with SotES' in-game menu; F10 is a system key so we consume it to avoid menu-mode).
- **Validated in-game** (unpacked EN-SE, `ddraw_takeover=1`): overlay drew on the engine-thread ImGui
  over the game frame, gameplay reached via autoload, F10 toggles, mouse clicks reached the `mod.ui`
  callbacks (button presses logged), keyboard still drove the character — no crash.

**Next:** flip `ddraw_takeover` default-on after edge-testing — multi-monitor (`MonitorFromWindow`
picks the game's monitor — verify placement), alt-tab in/out of the borderless window, and restoring
the `WS_POPUP` style + overlay ImGui teardown on clean unload (`DllMain` `DLL_PROCESS_DETACH`,
reserved==NULL).  Then **P6 voice**.

**In-game validation** (unpacked EN-SE `sotes-trainer-oss.exe`, 2026-07-19): executor armed
on the real `0x437c70` (game ran 24 min, no crash); `mod.game.roster` read all 3 live party
members (correct coords/HP + `active` detect); the hook registry's codegen thunk installed
on `kb_poll`, register capture correct (`ctx.ecx == the real this`), 2 cbs on 1 VA both
fired, `remove` worked. Evidence: `TESTING.md`.

**Tier-2 validation** — host (`make -C core tests` → `>> TYPED_HOOK_OK`): an FFI-closure
detour **modifies args, blocks, and modifies the return** across **cdecl / __stdcall /
__thiscall** (callee-stack-cleanup + ecx-capture — the crashy bits — all clean); the
**off-thread gate** skips the Lua chain; cross-tier exclusion holds both ways. **AND in-game**
(2026-07-19, `examples/hook_typed`): the typed hook installed on the live `kb_poll` thiscall,
the FFI closure marshaled the real `ecx` (keyboard device) as `ctx.args[1]` **every frame**
(`this match=true`, hits 119→599), and `mod.hook.remove` froze it cleanly (game stayed up).

## Build / run

Self-contained flake (no dep on OpenSummoners). Everything in `nix develop`:
```
nix develop --command make -C core            # -> build/version.dll  (LuaJIT cross-built once, cached)
```
Host-side tests: `core/test/{lj_smoke,host_stub,exec_test}.c` + `examples/*` (run from NTFS,
not `\\wsl$`). In-game: see `TESTING.md` (stage into the game dir, launch with
`tools/dev-launch.sh`, read `oss_modloader.log`, restore).

## Core files (`core/`)

- `loader.c` — DllMain, proxy attach, `config_load`, `mods\` scan (defers Lua mods to the
  executor); after arming, starts the UI host (`ui_start`, unless `ui=0`).
- `lua_host.c` — LuaJIT bring-up (JIT compiled OUT, FFI on), per-mod env + `pcall` isolation,
  builds each mod's `mod` table (mem/game/main/on_frame/hook/**ui**).  Lua is single-threaded on
  the engine thread (the UI thread never touches it — no lock).
- `ui.cpp` / `ui.h` — the ImGui/DX11 UI host (P5): the UI thread + companion window, the lock-free
  snapshot **triple buffer** + **atomic input slots**, the `mod.ui` binding + widgets.  `ui_build()`
  (engine thread, from the safepoint) records the snapshot; the UI thread replays it.  Only C++ TU.
- `mem.c` — guarded r/w (VirtualQuery), scan, module/reloc. `mem.h` guards used by bindings.
- `game_bindings.c` — the togglable `mod.game.*` registry (dynamic-resolve metatable + enable/disable).
- `sotes_bindings.c` — SotES roster+coordinates, profile-gated. **PORT-DEBT: heap-scan (task #7).**
- `executor.c` — WndProc bootstrap (positive `profile.window_class` match — see gotchas),
  safepoint hook (register-capture asm thunk), job queue + on_frame, launcher dismiss
  (`skip_launcher`/`windowed`), `exec_main_tid`/`exec_main_tid_ptr`/`exec_ti_mgr`/`exec_game_hwnd`.
  The safepoint also calls `ui_build()` (records the UI snapshot on the engine thread).
- `hooks.c` — the chained hook registry (both tiers): Tier-1 per-VA codegen thunk →
  `hook_dispatch` → observer chain; Tier-2 per-VA main-thread gate → FFI-closure dispatcher
  (the embedded `TIER2_LUA`) → typed chain. `g_hk[]` carries a `tier` (VA is T1 xor T2).
- `oss_mod_api.h` — the STABLE native-mod ABI (the only header a native mod needs): `OssApi`
  vtable, `OssHookCtx`, `OssModInit`.  `native_bridge.c` — fills that vtable from mem/executor/
  hooks and hands it to each native mod (`oss_api()`).
- `profile.c` — the C game profile (safepoint VA, **window class**, launcher class + control ids).
- `config.c` — `oss_loader.cfg` (key=value) reader. `minhook/` — vendored trampoline backend.
- `prof.c` — opt-in per-frame profiler (`profile=1`): times the safepoint / ui_build / roster on the
  engine thread, logs avg/max µs every 5 s.  `sotes_autoload.c` — dev save auto-load (menu-drive) +
  keepactive lives in `executor.c` (`exec_keepactive`, `exec_defer_fn`, `exec_sp_now`).

## P3 Tier-2 — typed hooks (LANDED)

`mod.hook.typed(va, "<ret> [__conv](args)", {pre=,post=})`. How it works (all in `hooks.c`
+ an embedded Lua chunk `TIER2_LUA`):

- **An FFI closure IS the detour** (the locked design). `ffi.cast(ctype, dispatch)` makes the
  Lua chain-dispatcher C-callable; MinHook points the VA at it (via the gate, below). The
  dispatcher marshals typed args into `ctx.args`, runs pre (may mutate args / set
  `ctx.blocked`+`ctx.ret`), calls the original via `ffi.cast(ctype, trampoline)` unless
  blocked, runs post (may rewrite `ctx.ret`). Each cb in `pcall` (fault → disabled + logged).
- **A tiny C main-thread GATE fronts the closure** (`gen_gate_thunk`): `mov eax,fs:[0x24]; cmp
  [&g_main_tid]; jne -> jmp tramp; jmp closure`. This is the keystone fix — a pure FFI-closure
  detour would enter the shared `lua_State` on *whatever* thread calls the target; an
  off-engine-thread call would corrupt every mod. The gate runs Lua only on the engine thread
  and otherwise runs the original untouched. (EAX/EFLAGS are dead at a call boundary; ECX/EDX/
  stack pass through, so thiscall `this` reaches the closure.)
- **Verified fact:** LuaJIT x86 callbacks handle `__cdecl/__stdcall/__thiscall/__fastcall`
  incl. the non-cdecl callee stack cleanup (`lj_ccallback.c:610-663`) — so a typed detour with
  the target's real convention is stack-correct. The sig string **must match the real
  convention + arg count** (wrong count → stack corruption; that's why Tier-1 is the default).
- **One tier per VA** (one MinHook per target): a unified `g_hk[]` with a `tier` field; Tier-1
  and Tier-2 refuse each other on the same VA (+log). Within a tier, mods chain.
- **Handles:** Tier-2 handles are `>= 0x40000000`; `mod.hook.remove` routes by handle. Removal
  marks the chain entry dead (MinHook + the closure stay installed — a later reclaim).

Host-proven exhaustively by `core/test/hook_typed_test.c` (`make -C core tests`). Not yet run
in-game — `examples/hook_typed/init.lua` is the smoke test (typed `kb_poll`, observe-only).

## P4 native-mod C ABI (LANDED)

`mods\<name>.dll` exports `int OssModInit(const OssApi *api)`; the loader resolves it
(`GetProcAddress`) and **defers it to the first safepoint** so it runs on the engine thread
like a Lua mod's init.  `OssApi` (`core/oss_mod_api.h` — the whole contract, versioned by
`abi_version` + `struct_size`, append-only) wires to the internal services via
`core/native_bridge.c`:

- `log`; guarded `mem_read/write/readable/writable/base/reloc/scan` (the AOB scan core was
  lifted out of `l_scan` into `mem_scan_aob`).
- `main_enqueue`/`on_frame` — the C-side of `mod.main`/`mod.on_frame`.  The executor's job
  queue + on_frame list now hold a tagged entry (Lua ref OR C fn+user).
- `hook_entry`/`hook_remove` — a native `OssHookEntryFn` joins the SAME per-VA Tier-1 chain as
  Lua `mod.hook.entry` (the `hcb` slot is tagged; the dispatcher builds the Lua ctx table only
  when a Lua cb is present, so a native-only hook needs no Lua).  Entry handles are now
  `0x10000 | (rec<<8) | slot` (never 0, since the ABI uses 0 = fail).
- A DLL with NO `OssModInit` still loads as a legacy standalone native mod (the trainer/voice
  today) — its DllMain runs, no ABI handoff.

Host-proven by `core/test/native_mod_test.c` (`>> NATIVE_ABI_OK`).  Example: `examples/
native_hello/` (a real `.dll` — `make -C examples/native_hello`).  **Not yet run in-game**
(host-verified; the trainer/voice migrations P6/P7 will exercise it live).

Native gaps (deferred, ABI-compatible to add): **no SEH isolation** for native cbs (a faulting
native mod can fault the game; Lua gets pcall); no native **Tier-2 typed** hooks; no native
`mod.game.*` accessor.

## P5 UI host (LANDED — `core/ui.cpp` + `ui.h`)

A loader-owned **companion window** (ImGui/DX11, its own thread + DX11 device — the trainer's
stock-example helper, HW→WARP, `R8G8B8A8`, DISCARD, `Present(1,0)`), fed by a **lock-free,
decoupled pipeline** to/from the engine thread.  (The first cut ran the mod.ui callbacks on the UI
thread under a shared "Lua Big Lock" that every engine-thread Lua entry point also took; in-game
that coupled the game's main thread to the UI thread + locked the hook hot-path → **visible lag**.
Replaced — the LBL is **gone**; Lua is single-threaded on the engine thread again.)

- **engine thread — `ui_build()`** (called from the executor safepoint, self-throttled ~30 Hz via
  `GetTickCount`): runs the mod.ui callbacks, which **record a plain-data snapshot** (per-surface
  command lists), and publishes it through a **lock-free triple buffer** (`g_ctl` CAS; latest-wins —
  an unconsumed frame is overwritten, never queued).  `SetEvent(g_dirty)` only when the snapshot
  actually changed.  This is the *only* place Lua runs for the UI.
- **UI thread** — **event-driven** (`MsgWaitForMultipleObjects` on input / the dirty event / a 250 ms
  heartbeat; renders only on input, a changed snapshot, or an active drag → **~zero idle cost**).
  Fetches the latest snapshot lock-free and **replays** it into ImGui; **never touches lua_State**.
  Interactions go back through **per-widget atomic slots** (`g_input[]`, id = `surf*MAX_W+ix`; value
  latest-wins, button clicks sticky-OR until the engine drains+clears them at the next build).
- **`mod.ui` unchanged** (immediate-mode on the surface): `panel`/`window` + `text[_disabled/
  _wrapped/_colored]`/`bullet`/`separator`/`spacing`/`same_line`/`button`/`small_button`/`checkbox`/
  `slider_int`/`slider_float`/`progress`.  Widgets are inert unless `g_building` (engine thread,
  inside `ui_build`), so a stray call elsewhere is a no-op not a crash.  A **UI-thread live-value
  cache** (`g_live[]`) keeps sliders/checkboxes smooth between the throttled builds — it re-seeds
  from the snapshot only when the mod changed the value AND the widget isn't `IsItemActive()`, so
  the engine's lagged sample can't fight a live drag.  ~1 build-cycle input latency, imperceptible.
  A faulting callback disables just that surface (`pcall`).  Toggle **F8** (`ui_key`); build rate
  `ui_hz` (default 30); `ui=0` disables.

**Nothing locks between the two threads** (the requirement): the snapshot is a lock-free triple
buffer and input is a fixed atomic-slot array — both latest-wins / drop-old, so a slow UI never
stalls the game and a busy game never stalls the UI, and stale data is dropped, not accumulated.

**In-game overlay: DONE** (Phase C — see that section).  It landed exactly as the P5 note predicted:
an **internal renderer-hook backend** (the engine-thread D3D11 present) consuming the SAME snapshot,
so `mod.ui` didn't change.  In takeover it replaces the companion window (which isn't started there);
the transparent-DWM-window approach stayed retired.

**Build:** `ui.cpp` + the ImGui TUs compile with **g++**; the whole DLL links with **g++ +
`-static -static-libgcc -static-libstdc++`** (the game's DLL path has no `libstdc++-6`/`libgcc_s`),
libs `-lgdi32 -ld3d11 -ldxgi -ld3dcompiler -ldwmapi -limm32`.  DLL ~1.4 MB, imports only system
DLLs.  Host tests link the UI objects (via g++) and stay green.

**Validated:** `make -C core tests` green (`EXEC_OK` / `TYPED_HOOK_OK` / `NATIVE_ABI_OK` — the LBL
removal + the Tier-2 `make_dispatch` revert didn't regress).  `core/test/ui_smoke.c` drives the full
build→triple-buffer→replay path host-side (`make -C core ../build/ui_smoke.exe && (cd build &&
./ui_smoke.exe 3)` → `>> UI_SMOKE_OK`).  **In-game** (real EN-SE): the companion window came up on
the armed safepoint (`[ui] companion window up`, `ui_build` running every frame), no crash, no draw
faults.

UI gaps (deferred): no `mod.ui` in the native ABI (Lua-
only); no input-text / combo / tree widgets (curated set — extend as needed); no per-surface remove
(`ui.panel`/`window` return a handle for a future `ui.remove`); positional input keys can
misattribute one frame if a mod reorders its widgets (self-correcting).

## Open debts / follow-ups

- **#7 — roster heap-scan** (`PORT-DEBT(sotes-roster-heapscan)`): **mostly retired** (commit
  `perf: roster …`).  `sotes_bindings.c` now (a) does NOTHING at the title/menu (`render_root
  *(0x92dd38)==0` → no party → no scan: killed the ~65 ms menu walk → ~3 µs) and (b) in-scene scans
  the two **SE-verified render bands** (EFFECT `render_root+0x1160`×32, CHARACTER `render_root+0x11e0`
  ×128; ~160 reads) for the party codes; the full-heap walk stays only as an ultimate fallback (never
  hit in testing).  Validated in-game: identical roster (Arche/Sana/Stella), scene-transition cost
  200-600 ms → ~2.4 ms.  **Remaining (deferred):** the base-game "canonical" party array
  `map_obj+0x4030` doesn't reach the SE party via any `render_root+off` single/double indirection I
  could pin live (needs deeper SE memory tracing) — the bands suffice for now.
- **#12 — Tier-2 follow-ups:** (a) run the in-game smoke test (`examples/hook_typed`); (b)
  quiescent teardown — `remove` leaves the MinHook + FFI closure installed (dead-marked in the
  chain); reclaim on empty. (c) unify tiers on one VA (a typed hook that also runs Tier-1
  observers) — deferred; the xor rule is safe + simple for now.
- Executor's safepoint hook could become the first CLIENT of the `hooks.c` registry (unify);
  kept separate for now to not disturb the proven executor.

## Gotchas (hard-won)

- **RE addresses: the OpenSummoners `docs/decompiled/by-address/*.c` files are the BASE-GAME unpack
  (`sotes.unpacked.exe`, md5 `278bad…`) — a DIFFERENT edition than our target, the EN Special Edition
  (`sotes-ense-en.exe` == `sotes_en.exe` == `sotes-trainer-oss.exe`, md5 `3fe1bc9f…`).** The ddraw
  code is SHIFTED between editions: the RE labels `zdd_present` `0x5b8fc0`, but in EN-SE that address
  is mid-instruction (junk); the real present is **`0x5e1470`** (found by signature: the `+0x164`
  mode jump-table + the windowed `GetDC`+`BitBlt(0xcc0020)` case).  The mod loader's OTHER addresses
  (safepoint `0x437c70`, `render_root *0x92dd38`) happen to match because they were validated on EN-SE.
  **Lesson: never take a NEW hook VA straight from the by-address RE files — verify it's a real entry
  in EN-SE first** (`objdump -d -b pei-i386 --start-address=…`, or grep the `.text` disasm for the
  function's signature).  Editions also differ in surface format: EN-SE's back-buffer is **24bpp RGB888**
  (windowed, mode 2), not the base game's 16bpp.
- App-dir `version.dll` side-load works only from **NTFS**, not `\\wsl$` (Windows blocks remote-dir DLL load).
- **The game IDLES its input poll when its window is UNFOCUSED** — the safepoint (`0x437c70`) stops firing and the log freezes at `[exec] safepoint hook armed` (looks exactly like a hang/crash, but the game is fine at the title). **`keepactive` is now a DEFAULT-ON built-in** (re-posts `WM_ACTIVATEAPP(TRUE)` *only when the game isn't foreground*, so normal play is untouched; needed so the companion UI window doesn't freeze the game when clicked). Disable with `keepactive=0`. *This cost hours of misdiagnosis once — a known-good build "hung" the moment the window lost foreground.* If a run stops at "safepoint hook armed" with no `[mod]`/`[prof]` lines, suspect focus first, not the code.
- **Built-in defaults changed** (2026-07-19): `keepactive` and `skip_launcher` are now **default-ON**; the loader also arms the executor + UI **even with no `mods\` folder** (recognized game / `oss_loader.cfg` also trigger it) — the built-in QoL is independent of any mods being present. And it **only loads `mods\*.dll` that export `OssModInit`** (non-API DLLs are skipped, not run).
- **Reach gameplay + profile:** drop the **`autoload` mod** (`../sotes-mods/mods/autoload`) into `mods\` — it calls `mod.game.save.load` to drive the title/picker into a save (slot via its `[config]`, default newest).  (Was the `autoload=1` core flag — now a mod; the RE'd drive is `mod.game.save` in `sotes_bindings.c`.)  `profile=1` logs per-frame loader overhead every 5 s (`prof.c`). Real-gameplay numbers: `0x437c70` fires **~1000×/sec**, the loader is ~1% of the engine thread steady-state (safepoint + ui_build ≈ 9 µs), the UI machinery is negligible.
- The stock dir's `mods\sotes_trainer.dll` **also hooks `0x437c70`** — but the loader now **auto-skips any DLL that doesn't export `OssModInit`** (probed via `DONT_RESOLVE_DLL_REFERENCES`, so its DllMain never runs), so a stray legacy trainer/voice DLL in `mods\` can't fight the executor. One MinHook per target VA. (Port them to the API to load them.)
- WSL launch: `cmd /c start` blocks on the process-tree job → use `tools/dev-launch.sh` (PowerShell `Start-Process`).
- **Bootstrap must POSITIVELY match the game window** (`profile.window_class`, SotES `CLASS_LIZSOFT_SOTES`), never "first non-launcher top-level window": the game spawns an early TRANSIENT top-level window (+ a DirectShow `ActiveMovie` + IME windows) that the old heuristic latched and subclassed — then it got destroyed, silently dropping the subclass + the posted `WM_OSS_BOOT`, so the executor never armed (intermittent; looked like a Tier-2 failure but wasn't). Enumerate a live instance to fingerprint the real window: `tools/win-fingerprint.ps1 -TargetPid <pid>` (class/title/style/owner/size).
- Kills: exact pid via `tasklist.exe`/`taskkill.exe`, never `pkill` (siblings share the frida-server). After a kill, the exe file lock releases async — retry the `version.dll` restore.
- i686 mingw prefixes C symbols with `_`; the asm observer thunk uses `asm("name")` labels to match (see `executor.c`/`hooks.c`).
- LuaJIT is Lua **5.1** (`setfenv`, no `goto`/integer division semantics of 5.3).
- **UI: the two threads must NEVER share the lua_State — that was the LBL, and it lagged the game.**
  Lua runs only on the engine thread (`ui_build` at the safepoint records the snapshot). The UI
  thread consumes a lock-free **triple buffer** (snapshot) + writes **atomic input slots** — no lock,
  latest-wins, drops old data. If you extend the UI, keep this discipline: the UI thread reads the
  snapshot + writes atomics, and nothing more; anything Lua goes through `ui_build` on the engine
  thread. The mod.ui widgets are inert unless `g_building`, so a stray widget call off-build no-ops.
- **UI: `mod.ui` callbacks run on the ENGINE thread now** (inside `ui_build`, throttled ~30 Hz), not
  the UI thread — so they may read game state directly, but heavy work there costs the game frame
  (like `on_frame`); push it through `mod.main`. Input has ~1 build-cycle latency (imperceptible).
- **UI: linking is g++ now.** The final DLL + the host tests link with `i686-w64-mingw32-g++` and
  `-static-libstdc++` (the ImGui TUs pull in libstdc++). A plain-gcc link will fail to resolve C++
  symbols; a non-static link produces a DLL the game can't `LoadLibrary` (no libstdc++-6 on its path).
- **UI: the in-game overlay (takeover) and the companion window are MUTUALLY EXCLUSIVE — never run
  both.** They'd be two ImGui contexts on two threads racing ImGui's global current-context.  `ui_start`
  starts the companion ONLY when not in takeover; the overlay (engine thread, `ui_overlay_present`) runs
  ONLY in takeover.  Keep that invariant if you touch either.  Both consume the SAME snapshot — do NOT
  resurrect the transparent-DWM-window overlay; the snapshot abstraction is what makes the swap
  mod-invisible.  The overlay is MOUSE-ONLY (keyboard stays with the game); toggle is F10, not F8
  (F8 is SotES' in-game menu key).

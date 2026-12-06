# SotES Mod Loader — agent entry point

`version.dll` proxy + LuaJIT + native mods for retail *Fortune Summoners* (enold / SE EN / SE JP). Mods: `../sotes-mods`.
Canonical RE home for the same exe: `../OpenSummoners` (record engine findings there).

- Orient: `docs/HANDOFF.md` → `docs/DESIGN.md` → `docs/MOD-FORMAT.md` → `docs/TESTING.md`. Steam Deck: `docs/STEAMDECK.md`.
- Build: `nix develop --command make -C core` → `build/version.dll`; launcher: `launcher/README.md`.
- Subagent call budget (owner rule): no tool call blocks > ~4 min and no idle wait > ~4 min; long jobs run detached and
  are polled in steps of ≤ ~3 min (`timeout 170 …`); never end a turn to wait on a background notification.

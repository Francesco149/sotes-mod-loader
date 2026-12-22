# SotES Mod Loader — agent entry point

`version.dll` proxy + LuaJIT + native mods for retail *Fortune Summoners* (enold / SE EN / SE JP). Mods: `../sotes-mods`.
Canonical RE home for the same exe: `../OpenSummoners` (record engine findings there).

- Orient: `docs/HANDOFF.md` → `docs/DESIGN.md` → `docs/MOD-FORMAT.md` → `docs/TESTING.md`. Steam Deck: `docs/STEAMDECK.md`.
- Build: `nix develop --command make -C core` → `build/version.dll`; launcher: `launcher/README.md`.
- `tools/sml down <run>`, by name: `down --all` stops other sessions' runs too.
- **No pictures or video of the game** (either game: screenshots, sprites, footage) in this repo, `../sotes-mods`, the site,
  releases or issues: features are described in text. Test shots stay in scratch dirs.

#!/usr/bin/env bash
# tools/release_linux.sh — the Linux / Steam Deck launcher: one file, the loader DLL embedded.
#
#   tools/release_linux.sh            # make -C core (the loader), then the launcher
#   SKIP_CORE=1 tools/release_linux.sh  # use the build/version.dll already there
#
# Output: build/dist/FortuneSummonersModLauncher (x86_64, glibc >= 2.28: SteamOS and older distros).
# The launcher's cargo build runs in the flake's `.#launcher` shell (cargo-zigbuild + zig); see launcher/README.md.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"
DLL="$ROOT/build/version.dll"
if [ -z "${SKIP_CORE:-}" ]; then
    nix develop --command make -C core
fi
[ -f "$DLL" ] || { echo "no $DLL (build the loader: nix develop --command make -C core)" >&2; exit 1; }
grep -aq 'oss_loader.cfg' "$DLL" || { echo "$DLL is not a loader build" >&2; exit 1; }
SML_EMBED_DLL="$DLL" nix develop .#launcher --command cargo zigbuild --manifest-path launcher/Cargo.toml \
    -p sml-gui --release --target x86_64-unknown-linux-gnu.2.28
BIN="$ROOT/launcher/target/x86_64-unknown-linux-gnu/release/sotes-launcher"
mkdir -p build/dist
OUT="$ROOT/build/dist/FortuneSummonersModLauncher"
cp "$BIN" "$OUT"
chmod 755 "$OUT"
# the embedded loader must be this build's, byte for byte
python3 - "$OUT" "$DLL" <<'EOF'
import sys
exe, dll = (open(p, 'rb').read() for p in sys.argv[1:3])
sys.exit(0 if dll in exe else "FortuneSummonersModLauncher doesn't embed this build's version.dll (SML_EMBED_DLL)")
EOF
echo "$OUT ($(stat -c %s "$OUT") bytes, loader $(sha256sum "$DLL" | cut -c1-12) embedded)"

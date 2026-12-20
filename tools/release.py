#!/usr/bin/env python3
"""release.py — the player's downloads (same shape as the Recettear loader's):
build/dist/sotes-mod-loader-<version>.zip (Windows) + the same zip as build/dist/sotes-mod-loader.zip (a stable name: the
website links releases/latest/download/sotes-mod-loader.zip, which a versioned name would break at every release until
the site redeploys) and build/dist/FortuneSummonersModLauncher (Linux / Steam Deck:
one file, the loader DLL embedded; upload it as its own release asset so
https://github.com/Francesco149/sotes-mod-loader/releases/latest/download/FortuneSummonersModLauncher works).

  tools/release.py [--no-build]
  tools/release.py --registry         # AFTER the GitHub release is up: ../sotes-mods/registry.json `launcher` = this
                                      # build/dist launcher (version, url, sha256).  Commit + push it there: that is what
                                      # makes installed Linux / Deck launchers offer the update (docs/REGISTRY.md)

Zip contents: sotes-launcher.exe (launcher/, 64-bit; installs the version.dll beside it), version.dll (core/, the
loader), README.txt, LICENSES/.  No game files, no mods (the launcher installs those from the registry).
Version = OSS_ML_VERSION (core/loader_internal.h).  Builds every part first (nix devshells) unless --no-build.
"""
import argparse, hashlib, os, re, shutil, subprocess, sys, zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, "launcher", "target", "x86_64-pc-windows-gnu", "release", "sotes-launcher.exe")
LINUX = os.path.join(ROOT, "launcher", "target", "x86_64-unknown-linux-gnu", "release", "sotes-launcher")
DLL = os.path.join(ROOT, "build", "version.dll")

README = """SotES Mod Loader {ver}
======================

Mods for Fortune Summoners: Secret of the Elemental Stone (Steam: the Special Edition, English and Japanese, and
the 2012 English release).  You need your own copy of the game.  Website: https://francesco149.github.io/sotes-mod-loader/

Install (Windows)
  1. Unzip this folder anywhere (not inside the game folder).
  2. Run sotes-launcher.exe.  It finds the Steam install; otherwise it asks for the game folder.
     Unsigned: SmartScreen may ask - More info -> Run anyway.
  3. Pick the mods (all are picked to begin with) and press "Install", then "Play".  The launcher puts the loader
     (version.dll) and the mods beside the game exe; the game's own files and your saves are not changed.
     From then on, start the game from Steam as usual.

Update, or something is off
  Run the new sotes-launcher.exe: "Update and repair" fixes an older or broken install (also one with the old Japanese
  voice patch) and puts the settings back to the recommended ones.  Any time: Launch tab -> "Set up / repair".

Steam Deck / Linux (Steam + Proton)
  Download FortuneSummonersModLauncher (a separate file on the release page), double-click it in Desktop Mode,
  press "Install", return to Gaming Mode: "Fortune Summoners Mods" in your library plays
  (English / Japanese / the 2012 edition / stock), switches mods, holds the settings and updates everything
  ("Update": the mods, the mod loader and itself; launchers before 0.2.3 can't: download this one once).  It also makes the game's
  music playable under Proton from your own game files.  Hold L1 during the loading screen for a run without mods.

In game
  - Options (title screen, or F1 -> System -> Options) has the mods' pages after Graphics Settings.
  - F10 = the mods' panels.

Uninstall
  Launch tab -> "Uninstall proxy".  Delete the mods\\ and mod_data\\ folders, oss_loader.cfg, oss_mods.cfg and
  oss_modloader.log from the game folder if you want no trace.

Trouble
  The game folder's oss_modloader.log says what the loader did.

Licences of the bundled parts: LICENSES\\.
"""


def sh(*cmd, env=None):
    print("+", " ".join(cmd)); subprocess.run(cmd, cwd=ROOT, check=True, env=env)


def nix_path(var):
    return subprocess.run(["nix", "develop", "--command", "sh", "-c", f"echo ${var}"], cwd=ROOT,
                          capture_output=True, text=True, check=True).stdout.strip().splitlines()[-1]


def registry(ver):
    """the registry's `launcher` row from the release's own asset: what players download must be what is pinned"""
    sys.path.insert(0, os.path.join(ROOT, "..", "sotes-mods", "tools"))
    from release_mod import dump
    import json
    b = open(os.path.join(ROOT, "build", "dist", "FortuneSummonersModLauncher"), "rb").read()
    sha = hashlib.sha256(b).hexdigest()
    rel = json.loads(subprocess.run(["gh", "release", "view", f"v{ver}", "--json", "assets"], cwd=ROOT, capture_output=True,
                                    text=True, check=True).stdout)
    asset = next(a for a in rel["assets"] if a["name"] == "FortuneSummonersModLauncher")
    if asset["digest"] != "sha256:" + sha:
        sys.exit(f"v{ver}'s FortuneSummonersModLauncher is not build/dist's: {asset['digest']} vs {sha}")
    p = os.path.join(ROOT, "..", "sotes-mods", "registry.json")
    reg = json.load(open(p, encoding="utf-8"))
    reg["launcher"] = {"version": ver, "linux": {"url": asset["url"], "sha256": sha, "size": len(b)}}
    open(p, "w", encoding="utf-8").write(dump(reg))
    print(f"{os.path.normpath(p)}: launcher {ver} {sha[:12]} — commit + push it")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--no-build", action="store_true"); ap.add_argument("--registry", action="store_true")
    a = ap.parse_args()
    ver = re.search(r'OSS_ML_VERSION "([^"]+)"', open(os.path.join(ROOT, "core", "loader_internal.h")).read()).group(1)
    if a.registry:
        return registry(ver)
    if not a.no_build:
        sh("nix", "develop", "--command", "make", "-C", "core", "-j16")
        env = dict(os.environ, SML_EMBED_DLL=DLL)      # both carry the loader (Windows: run from inside the zip works too)
        sh("nix", "develop", ".#launcher", "--command", "cargo", "build", "--manifest-path", "launcher/Cargo.toml",
           "-p", "sml-gui", "--release", "--target", "x86_64-pc-windows-gnu", env=env)
        sh("nix", "develop", ".#launcher", "--command", "cargo", "zigbuild", "--manifest-path", "launcher/Cargo.toml",
           "-p", "sml-gui", "--release", "--target", "x86_64-unknown-linux-gnu.2.28", env=env)
    name = f"sotes-mod-loader-{ver}"
    out = os.path.join(ROOT, "build", "dist", name)
    shutil.rmtree(out, ignore_errors=True); os.makedirs(os.path.join(out, "LICENSES"))
    shutil.copy(EXE, out); shutil.copy(DLL, out)
    open(os.path.join(out, "README.txt"), "w", newline="\r\n").write(README.format(ver=ver))
    lic = {"sotes-mod-loader.txt": os.path.join(ROOT, "LICENSE"),
           "MinHook.txt": os.path.join(ROOT, "core", "minhook", "LICENSE.txt"),
           "DearImGui.txt": os.path.join(nix_path("IMGUI_DIR"), "LICENSE.txt"),
           "LuaJIT.txt": os.path.join(nix_path("LUAJIT_SRC"), "COPYRIGHT"),
           "DejaVuSans.txt": os.path.join(ROOT, "launcher", "gui", "assets", "DejaVu-LICENSE.txt")}
    for dst, src in lic.items():
        shutil.copy(src, os.path.join(out, "LICENSES", dst)); os.chmod(os.path.join(out, "LICENSES", dst), 0o644)
    z = out + ".zip"
    with zipfile.ZipFile(z, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as zf:
        for d, _, fs in os.walk(out):
            for f in sorted(fs):
                p = os.path.join(d, f); zf.write(p, os.path.join(name, os.path.relpath(p, out)))
    print(f"{z}: {os.path.getsize(z) / 1e6:.1f} MB  sha256 {hashlib.sha256(open(z, 'rb').read()).hexdigest()}")
    stable = os.path.join(ROOT, "build", "dist", "sotes-mod-loader.zip")   # upload both (see the docstring)
    shutil.copy(z, stable)
    lin = os.path.join(ROOT, "build", "dist", "FortuneSummonersModLauncher")
    shutil.copy(LINUX, lin); os.chmod(lin, 0o755)
    if open(DLL, "rb").read() not in open(lin, "rb").read():
        sys.exit("FortuneSummonersModLauncher doesn't embed this build's version.dll (SML_EMBED_DLL)")
    if open(DLL, "rb").read() not in open(EXE, "rb").read():
        sys.exit("sotes-launcher.exe doesn't embed this build's version.dll (SML_EMBED_DLL)")
    print(f"{lin}: {os.path.getsize(lin) / 1e6:.1f} MB  sha256 {hashlib.sha256(open(lin, 'rb').read()).hexdigest()}")
    print(f"release: gh release create v{ver} {z} {stable} {lin} -t 'SotES Mod Loader {ver}' -F NOTES.md --latest, then tools/release.py --registry")


if __name__ == "__main__":
    main()

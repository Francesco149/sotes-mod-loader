//! The game install directory: locating/validating it, the on-disk paths the loader reads
//! (`mods\`, `oss_loader.cfg`, `oss_mods.cfg`, the log), and the loader **proxy** install.
//!
//! Proxy model (root README "Install"): the loader ships as a drop-in `version.dll` that forwards the real version API
//! to the system's own DLL at run time (the game exe is never modified). So:
//!   - **install** — put our `version.dll` in the game dir. One from an older tool of this family (an older loader, the
//!     2026 Japanese voice patch — the loader has that fix built in) is replaced; any other one is kept as
//!     `version.dll.oss-orig`.
//!   - `realver.dll` (a copy of the system DLL; loaders up to 0.1.x forwarded to it) is now only the loader's fallback:
//!     written when the system DLL is at hand, replaced when an older tool left a proxy under that name.
//!   - **uninstall** — remove ours, put `version.dll.oss-orig` back.
//!
//!   - **stock mode** — park our `version.dll` as `version.dll.oss-off` (the game starts without the
//!     loader; mods + settings stay); the next install / modded play puts it back.
//!
//! It's all plain file moves/copies, so the whole thing unit-tests on Linux against temp dirs.
//! A game-dir `version.dll` is identified as "ours" by a byte (sha256) match against the loader
//! DLL we install; a loader of another build by its marker string (`oss_loader.cfg`, its cfg file
//! name — every build carries it) — so an older loader is refreshed, never backed up as realver.

use anyhow::{bail, Context, Result};
use std::path::{Path, PathBuf};

/// A game install directory + the loader-relevant paths within it.
#[derive(Debug, Clone)]
pub struct GameDir {
    pub root: PathBuf,
}

impl GameDir {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into() }
    }

    pub fn exists(&self) -> bool {
        self.root.is_dir()
    }

    /// Whether the given game exe is present (the basic "is this the right folder?" check).
    pub fn has_exe(&self, exe_name: &str) -> bool {
        self.root.join(exe_name).is_file()
    }

    /// Search common install locations for a dir containing one of `exes` (tried in order per
    /// location). Returns the matching dir + the exe name found. Order: the dev scratch copy, then
    /// every Steam library's `steamapps/common/*`. Used to pre-fill the game dir on first launch.
    pub fn autodetect(exes: &[&str]) -> Option<(GameDir, String)> {
        for dir in Self::candidate_dirs() {
            for exe in exes {
                if dir.join(exe).is_file() {
                    return Some((GameDir::new(dir), (*exe).to_owned()));
                }
            }
        }
        None
    }

    /// Candidate game dirs to probe, in priority order.
    fn candidate_dirs() -> Vec<PathBuf> {
        let mut dirs = vec![PathBuf::from(r"C:\oss-ennse-voice-repro\stock")]; // dev scratch copy
        for lib in crate::steam::libraries() {
            if let Ok(rd) = std::fs::read_dir(lib.join("steamapps").join("common")) {
                dirs.extend(rd.flatten().map(|e| e.path()).filter(|p| p.is_dir()));
            }
        }
        dirs
    }

    pub fn version_dll(&self) -> PathBuf {
        self.root.join("version.dll")
    }
    pub fn realver_dll(&self) -> PathBuf {
        self.root.join("realver.dll")
    }
    /// A `version.dll` of something else that was here before the loader (put back by the uninstall).
    pub fn orig_dll(&self) -> PathBuf {
        self.root.join("version.dll.oss-orig")
    }
    /// The loader parked by stock mode.
    pub fn parked_dll(&self) -> PathBuf {
        self.root.join("version.dll.oss-off")
    }
    pub fn mods_dir(&self) -> PathBuf {
        self.root.join("mods")
    }
    pub fn oss_loader_cfg(&self) -> PathBuf {
        self.root.join("oss_loader.cfg")
    }
    pub fn oss_mods_cfg(&self) -> PathBuf {
        self.root.join("oss_mods.cfg")
    }
    pub fn log_path(&self) -> PathBuf {
        self.root.join("oss_modloader.log")
    }

    /// Resolve a registry `dest` (a path RELATIVE to the game dir, `/` or `\` separated) to an
    /// absolute path under the game dir. `None` if it isn't a safe relative path (empty, absolute,
    /// drive/UNC, or containing `..`) — an install must never write outside the game dir.
    pub fn resolve_dest(&self, rel: &str) -> Option<PathBuf> {
        if rel.is_empty() || rel.starts_with('/') || rel.starts_with('\\') || rel.contains(':') {
            return None;
        }
        let mut p = self.root.clone();
        for comp in rel.split(['/', '\\']) {
            match comp {
                "" | "." => continue,
                ".." => return None,
                c => p.push(c),
            }
        }
        Some(p)
    }
}

/// The state of the loader proxy in a game dir.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ProxyState {
    /// No `version.dll` — the loader is absent (the game loads the system version.dll).
    NotInstalled,
    /// Our loader `version.dll`, this build — healthy.
    Installed,
    /// A loader `version.dll` of another build (it carries the loader's marker) — install refreshes it.
    Outdated,
    /// A `version.dll` that isn't our loader is present — the old Japanese voice patch (install replaces it) or
    /// something else (install keeps it as `version.dll.oss-orig`).
    Foreign,
    /// Stock mode: the loader is parked as `version.dll.oss-off` (the game starts without it);
    /// `set_stock(false)` / `install` put it back.
    Disabled,
}

/// Every loader build carries this string (its cfg file name): how an older build is told from a
/// foreign DLL.
pub const LOADER_MARKER: &[u8] = b"oss_loader.cfg";

/// Whether a file carries the loader marker (unreadable / missing = no).
pub fn has_marker(path: &Path) -> bool {
    std::fs::read(path).is_ok_and(|b| b.windows(LOADER_MARKER.len()).any(|w| w == LOADER_MARKER))
}

/// What a loader build says about its version ("oss_loader_version=0.2.3;", since 0.2.3).
const VERSION_MARK: &[u8] = b"oss_loader_version=";

/// The version of a loader DLL (`None` = older than 0.2.3, or not a loader).
pub fn loader_version(path: &Path) -> Option<String> {
    let b = std::fs::read(path).ok()?;
    let at = b.windows(VERSION_MARK.len()).position(|w| w == VERSION_MARK)? + VERSION_MARK.len();
    let v: Vec<u8> = b[at..].iter().copied().take(24).take_while(|c| *c != b';').collect();
    String::from_utf8(v).ok().filter(|v| v.starts_with(|c: char| c.is_ascii_digit()))
}

/// Strings only `version.dll` proxies of this family carry: the old voice patch's log, the static forwards to
/// `realver.dll` every one of them had.  Such a DLL is never worth keeping, and never a forward target.
const FAMILY_MARKERS: [&[u8]; 3] = [LOADER_MARKER, b"oss_voice.log", b"realver.GetFileVersionInfoA"];

/// Whether a DLL is one of this family's proxies (a loader of any build, the old voice patch).
pub fn is_family_proxy(path: &Path) -> bool {
    std::fs::read(path).is_ok_and(|b| FAMILY_MARKERS.iter().any(|m| b.windows(m.len()).any(|w| w == *m)))
}

/// Installs / repairs / removes the loader proxy in a game dir.
pub struct ProxyInstaller {
    /// Our built `version.dll` (the proxy to drop in). Also the identity oracle: a game-dir
    /// `version.dll` is "ours" iff it byte-matches this.
    pub loader_dll: PathBuf,
    /// Where `realver.dll` (the loader's fallback) is copied from: the 32-bit system version.dll.
    pub system_version_dll: PathBuf,
}

impl ProxyInstaller {
    /// The 32-bit system `version.dll` (WOW64 holds 32-bit DLLs on 64-bit Windows).
    pub const SYSTEM_VERSION_DLL: &'static str = r"C:\Windows\SysWOW64\version.dll";

    pub fn new(loader_dll: impl Into<PathBuf>, system_version_dll: impl Into<PathBuf>) -> Self {
        Self {
            loader_dll: loader_dll.into(),
            system_version_dll: system_version_dll.into(),
        }
    }

    /// The normal Windows setup: back up `realver.dll` from `C:\Windows\SysWOW64\version.dll`.
    pub fn windows(loader_dll: impl Into<PathBuf>) -> Self {
        Self::new(loader_dll, Self::SYSTEM_VERSION_DLL)
    }

    fn is_ours(&self, path: &Path) -> Result<bool> {
        if !path.exists() {
            return Ok(false);
        }
        let a = crate::verify::sha256_hex_file(path)
            .with_context(|| format!("hashing {}", path.display()))?;
        let b = crate::verify::sha256_hex_file(&self.loader_dll)
            .with_context(|| format!("hashing loader {}", self.loader_dll.display()))?;
        Ok(a == b)
    }

    /// The loader at `path` is a newer release than the one this launcher carries: never replaced by it.  (An old launcher
    /// put its old loader back at every Play; after a game update that one didn't know the game any more.)
    fn is_newer(&self, path: &Path) -> bool {
        match (loader_version(path), loader_version(&self.loader_dll)) {
            (Some(there), Some(ours)) => crate::registry::newer(&there, &ours),
            (Some(_), None) => has_marker(&self.loader_dll),
            _ => false,
        }
    }

    pub fn detect(&self, g: &GameDir) -> Result<ProxyState> {
        let v = g.version_dll();
        let parked = g.parked_dll().is_file();
        if !v.exists() {
            return Ok(if parked { ProxyState::Disabled } else { ProxyState::NotInstalled });
        }
        let marked = has_marker(&v);
        if parked && !marked {
            return Ok(ProxyState::Disabled);
        }
        if self.loader_dll.is_file() && (self.is_ours(&v)? || self.is_newer(&v)) {
            Ok(ProxyState::Installed)
        } else if marked {
            Ok(ProxyState::Outdated)
        } else {
            Ok(ProxyState::Foreign)
        }
    }

    /// Stock mode on: park the loader as `version.dll.oss-off` (`realver.dll` stays: it's just the
    /// system DLL under another name).  Off: put it back.  Idempotent; mods and settings stay.
    pub fn set_stock(&self, g: &GameDir, stock: bool) -> Result<()> {
        let (v, p) = (g.version_dll(), g.parked_dll());
        if stock {
            if v.exists() && has_marker(&v) {
                if p.exists() {
                    std::fs::remove_file(&p).with_context(|| format!("removing {}", p.display()))?;
                }
                std::fs::rename(&v, &p).with_context(|| format!("parking {}", v.display()))?;
            }
        } else if p.exists() {
            if v.exists() {
                if has_marker(&v) {
                    // a loader is in place already (a fresh install): the parked copy is stale
                    std::fs::remove_file(&p).with_context(|| format!("removing {}", p.display()))?;
                    return Ok(());
                }
                bail!("a foreign version.dll appeared while the loader was parked — move it away first");
            }
            std::fs::rename(&p, &v).with_context(|| format!("restoring {}", p.display()))?;
        }
        Ok(())
    }

    /// Idempotent install/repair. Returns the resulting state (`Installed` on success).
    pub fn install(&self, g: &GameDir) -> Result<ProxyState> {
        if !g.exists() {
            bail!("game dir does not exist: {}", g.root.display());
        }
        if !self.loader_dll.is_file() {
            bail!("loader version.dll not found: {}", self.loader_dll.display());
        }
        self.set_stock(g, false)?; // an install / refresh leaves stock mode
        let v = g.version_dll();
        let r = g.realver_dll();

        match self.detect(g)? {
            ProxyState::Disabled => bail!("the parked loader could not be restored"),
            ProxyState::Foreign if !is_family_proxy(&v) => {
                let o = g.orig_dll();
                if o.exists() {
                    std::fs::remove_file(&v).with_context(|| format!("removing {}", v.display()))?;
                } else {
                    std::fs::rename(&v, &o).with_context(|| format!("keeping {} as {}", v.display(), o.display()))?;
                }
            }
            _ => {}
        }
        if is_family_proxy(&r) {
            std::fs::remove_file(&r).with_context(|| format!("removing the stale {}", r.display()))?;
        }
        if !r.exists() && self.system_version_dll.is_file() {
            let _ = std::fs::copy(&self.system_version_dll, &r); // only the loader's fallback: fine without
        }
        if !self.is_newer(&v) {
            let same = self.is_ours(&v).unwrap_or(false);
            self.write_proxy(&v)?;
            if !same {
                // another loader: the old one's failed starts don't count (no "the game didn't finish starting" question)
                let _ = std::fs::remove_file(g.root.join("oss_boot.state"));
            }
        }

        let st = self.detect(g)?;
        if st != ProxyState::Installed {
            bail!("proxy install did not reach Installed (got {st:?})");
        }
        Ok(st)
    }

    /// Remove the proxy: our `version.dll` and `realver.dll` go, a `version.dll.oss-orig` comes back. Idempotent; a
    /// *foreign* version.dll is left untouched.
    pub fn uninstall(&self, g: &GameDir) -> Result<()> {
        let (v, r, o) = (g.version_dll(), g.realver_dll(), g.orig_dll());
        if v.exists() && (has_marker(&v) || self.is_ours(&v).unwrap_or(false)) {
            std::fs::remove_file(&v).with_context(|| format!("removing {}", v.display()))?;
        }
        let _ = std::fs::remove_file(g.parked_dll());
        if v.exists() {
            return Ok(());
        }
        if r.exists() {
            std::fs::remove_file(&r).with_context(|| format!("removing {}", r.display()))?;
        }
        if o.exists() {
            std::fs::rename(&o, &v).with_context(|| format!("restoring {}", o.display()))?;
        }
        Ok(())
    }

    fn write_proxy(&self, version_dll: &Path) -> Result<()> {
        // beside it, then renamed over: a half-written DLL never stands where the game loads it
        let tmp = version_dll.with_extension("dll.oss-new");
        std::fs::copy(&self.loader_dll, &tmp)
            .and_then(|_| std::fs::rename(&tmp, version_dll))
            .map_err(|e| { let _ = std::fs::remove_file(&tmp); e })
            .with_context(|| format!("writing proxy {}", version_dll.display()))?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    // Fake "DLL" contents so identity + backup can be asserted by bytes.
    const LOADER: &[u8] = b"OUR-LOADER-version.dll";
    const SYSTEM: &[u8] = b"SYSTEM-version.dll";
    const GAME_SHIPPED: &[u8] = b"GAME-SHIPPED-version.dll";

    /// A temp game dir + a ProxyInstaller wired to fake loader/system DLLs.
    fn fixture() -> (tempfile::TempDir, GameDir, ProxyInstaller) {
        let td = tempfile::tempdir().unwrap();
        let root = td.path();
        let game = root.join("game");
        fs::create_dir(&game).unwrap();
        let loader = root.join("build/version.dll");
        fs::create_dir_all(loader.parent().unwrap()).unwrap();
        fs::write(&loader, LOADER).unwrap();
        let system = root.join("SysWOW64/version.dll");
        fs::create_dir_all(system.parent().unwrap()).unwrap();
        fs::write(&system, SYSTEM).unwrap();
        let inst = ProxyInstaller::new(loader, system);
        (td, GameDir::new(game), inst)
    }

    #[test]
    fn install_from_clean_dir() {
        let (_td, g, inst) = fixture();
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::NotInstalled);

        assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
        assert_eq!(fs::read(g.version_dll()).unwrap(), LOADER); // proxy = our loader
        assert_eq!(fs::read(g.realver_dll()).unwrap(), SYSTEM); // forward target = system dll
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::Installed);
    }

    #[test]
    fn install_is_idempotent() {
        let (_td, g, inst) = fixture();
        inst.install(&g).unwrap();
        // Tamper realver to a distinct value, reinstall: realver must be PRESERVED (not re-copied).
        fs::write(g.realver_dll(), b"KEEP-ME").unwrap();
        assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
        assert_eq!(fs::read(g.realver_dll()).unwrap(), b"KEEP-ME");
        assert_eq!(fs::read(g.version_dll()).unwrap(), LOADER);
    }

    #[test]
    fn foreign_version_dll_is_kept_then_restored() {
        let (_td, g, inst) = fixture();
        fs::write(g.version_dll(), GAME_SHIPPED).unwrap();
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::Foreign);
        inst.install(&g).unwrap();
        assert_eq!(fs::read(g.version_dll()).unwrap(), LOADER);
        assert_eq!(fs::read(g.orig_dll()).unwrap(), GAME_SHIPPED);
        assert_eq!(fs::read(g.realver_dll()).unwrap(), SYSTEM); // never a forward target
        inst.uninstall(&g).unwrap();
        assert_eq!(fs::read(g.version_dll()).unwrap(), GAME_SHIPPED);
        assert!(!g.realver_dll().exists() && !g.orig_dll().exists());
    }

    /// The 2026 voice patch: version.dll + realver.dll; also the broken shapes (no realver, the patch AS realver).
    #[test]
    fn old_voice_patch_is_replaced() {
        let patch: &[u8] = b"MZ %soss_voice.log realver.GetFileVersionInfoA";
        for realver in [Some(SYSTEM), None, Some(patch)] {
            let (_td, g, inst) = fixture();
            fs::write(g.version_dll(), patch).unwrap();
            if let Some(r) = realver {
                fs::write(g.realver_dll(), r).unwrap();
            }
            assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
            assert_eq!(fs::read(g.version_dll()).unwrap(), LOADER);
            assert_eq!(fs::read(g.realver_dll()).unwrap(), SYSTEM);
            assert!(!g.orig_dll().exists());
            inst.uninstall(&g).unwrap();
            assert!(!g.version_dll().exists() && !g.realver_dll().exists());
        }
    }

    #[test]
    fn installs_without_a_system_dll_at_hand() {
        let (td, g, _) = fixture();
        let inst = ProxyInstaller::new(td.path().join("build/version.dll"), "/nonexistent/version.dll");
        assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
        assert!(!g.realver_dll().exists());
    }

    #[test]
    fn uninstall_leaves_a_clean_dir() {
        let (_td, g, inst) = fixture();
        inst.install(&g).unwrap();
        inst.uninstall(&g).unwrap();
        assert_eq!(fs::read_dir(&g.root).unwrap().count(), 0);
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::NotInstalled);
    }

    /// A loader build carries the marker; an older build is refreshed (never backed up as realver).
    #[test]
    fn outdated_loader_refreshed_and_stock_mode() {
        let (_td, g, _) = fixture();
        let root = g.root.parent().unwrap().to_path_buf();
        fs::write(root.join("build/version.dll"), b"NEW oss_loader.cfg").unwrap();
        let inst = ProxyInstaller::new(root.join("build/version.dll"), root.join("SysWOW64/version.dll"));
        fs::write(g.version_dll(), b"OLD oss_loader.cfg").unwrap(); // older loader, no realver
        fs::write(g.root.join("oss_boot.state"), "fails=2").unwrap();
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::Outdated);
        assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
        assert_eq!(fs::read(g.realver_dll()).unwrap(), SYSTEM); // from the system, not the old loader
        assert_eq!(fs::read(g.version_dll()).unwrap(), b"NEW oss_loader.cfg");
        assert!(!g.root.join("oss_boot.state").exists()); // the old loader's failed starts are forgotten…
        fs::write(g.root.join("oss_boot.state"), "fails=2").unwrap();
        inst.install(&g).unwrap();
        assert!(g.root.join("oss_boot.state").exists()); // …the same loader's are not
        // stock: parked, then back on the next install
        inst.set_stock(&g, true).unwrap();
        assert!(!g.version_dll().exists() && g.parked_dll().is_file());
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::Disabled);
        inst.set_stock(&g, true).unwrap(); // idempotent
        assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
        assert!(!g.parked_dll().exists());
        inst.set_stock(&g, true).unwrap();
        inst.set_stock(&g, false).unwrap();
        assert_eq!(inst.detect(&g).unwrap(), ProxyState::Installed);
        inst.set_stock(&g, true).unwrap();
        inst.uninstall(&g).unwrap();
        assert!(!g.parked_dll().exists());
    }

    /// An older launcher's Play must not put its older loader back; a newer one replaces an older (or unmarked) loader.
    #[test]
    fn never_downgrades_the_loader() {
        let (_td, g, _) = fixture();
        let root = g.root.parent().unwrap().to_path_buf();
        let inst = ProxyInstaller::new(root.join("build/version.dll"), root.join("SysWOW64/version.dll"));
        let dll = |v: &str| format!("MZ oss_loader.cfg oss_loader_version={v};\0").into_bytes();
        for (ours, there, kept) in [
            (dll("0.2.3"), dll("0.2.10"), true),
            (b"MZ oss_loader.cfg".to_vec(), dll("0.2.3"), true),
            (dll("0.2.10"), dll("0.2.3"), false),
            (dll("0.2.3"), b"MZ oss_loader.cfg".to_vec(), false),
            (dll("0.2.3"), [dll("0.2.3"), b"dev build".to_vec()].concat(), false),
        ] {
            fs::write(root.join("build/version.dll"), &ours).unwrap();
            fs::write(g.version_dll(), &there).unwrap();
            assert_eq!(inst.detect(&g).unwrap(), if kept { ProxyState::Installed } else { ProxyState::Outdated });
            assert_eq!(inst.install(&g).unwrap(), ProxyState::Installed);
            assert_eq!(fs::read(g.version_dll()).unwrap(), if kept { there.clone() } else { ours });
            // the same through stock mode and back
            fs::write(g.version_dll(), &there).unwrap();
            inst.set_stock(&g, true).unwrap();
            inst.install(&g).unwrap();
            assert_eq!(fs::read(g.version_dll()).unwrap() == there, kept);
        }
        assert_eq!(fs::read_dir(&g.root).unwrap().count(), 2); // version.dll + realver.dll, no leftovers
    }

    #[test]
    fn install_without_loader_dll_errors() {
        let (_td, g, _inst) = fixture();
        let bad = ProxyInstaller::new("/nonexistent/version.dll", "/nonexistent/system.dll");
        assert!(bad.install(&g).is_err());
    }

    #[test]
    fn resolve_dest_stays_inside_game_dir() {
        let g = GameDir::new("/games/sotes");
        assert_eq!(
            g.resolve_dest("mods/autoload/init.lua").unwrap(),
            PathBuf::from("/games/sotes/mods/autoload/init.lua")
        );
        assert_eq!(
            g.resolve_dest("mods\\x\\a.dll").unwrap(),
            PathBuf::from("/games/sotes/mods/x/a.dll")
        );
        assert!(g.resolve_dest("../escape").is_none());
        assert!(g.resolve_dest("/abs").is_none());
        assert!(g.resolve_dest("C:\\win").is_none());
        assert!(g.resolve_dest("").is_none());
    }
}

//! Platform glue (ported from the Recettear launcher): the loader DLL embedded in the launcher binary, the
//! launcher's data dir, self-install (a stable copy that a Steam shortcut / menu entry can point at), the Steam
//! shortcut + desktop entry, the Proton prefix override, the music fix's data, starting the game.
//!
//! Linux: the game is started through Steam (`steam steam://rungameid/<appid>`), so Proton, the overlay, play time
//! and cloud behave as usual; the loader is enabled by the per-exe DLL override in the game's prefix
//! (`sml_core::steam`).  Windows: the exe is started directly (Steam adopts it: SteamAppId).

use anyhow::{bail, Context, Result};
use sml_core::gamedir::{GameDir, ProxyInstaller, ProxyState};
use sml_core::install::{InstalledManifest, SETUP_REV};
use sml_core::steam::{self, AppInstall};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};

/// The loader `version.dll` built into this binary (`SML_EMBED_DLL=…/version.dll` at build time; empty otherwise).
pub const EMBEDDED_DLL: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/version.dll"));
/// Our own Steam library artwork (made for the launcher by assets/make_art.py; no game art).
const ART_GRID: &[u8] = include_bytes!("../assets/steam_grid.png"); // 920×430 (horizontal capsule)
const ART_PORTRAIT: &[u8] = include_bytes!("../assets/steam_portrait.png"); // 600×900
const ART_HERO: &[u8] = include_bytes!("../assets/steam_hero.png"); // 1920×620
const ART_LOGO: &[u8] = include_bytes!("../assets/steam_logo.png"); // 675×200
const ICON: &[u8] = include_bytes!("../assets/icon.png"); // 256×256

pub const SHORTCUT_NAME: &str = "Fortune Summoners Mods";
pub const BIN_NAME: &str = if cfg!(windows) { "sotes-launcher.exe" } else { "FortuneSummonersModLauncher" };

/// The default `oss_loader.cfg` the setup writes when the game has none (Linux / Steam Deck; edit freely).  Windows gets
/// no file: the loader's own defaults (borderless, sharp, the screen's aspect and refresh rate) are the recommended settings.
pub const DEFAULT_LOADER_CFG: &str = "\
# Steam Deck defaults (written by the launcher's setup; edit freely)
ddraw_takeover=1
ddraw_integer=0
aspect=auto
fps=auto
";

/// The 2012 edition's default `oss_loader.cfg`: [`DEFAULT_LOADER_CFG`] without the keys its build lacks
/// (no widescreen / high refresh).
pub fn default_loader_cfg(classic: bool) -> String {
    DEFAULT_LOADER_CFG
        .lines()
        .filter(|l| !(classic && CLASSIC_NO_KEYS.iter().any(|k| l.trim_start().starts_with(&format!("{k}=")))))
        .map(|l| format!("{l}\n"))
        .collect()
}

/// `oss_loader.cfg` keys that do nothing on the 2012 edition.
pub const CLASSIC_NO_KEYS: &[&str] = &["aspect", "fps"];

/// The 2012 edition's default mods (the others need the Special Edition).
pub const CLASSIC_MODS: &[&str] = &["dashboard", "trainer"];

/// Steam Input for the 2012 edition (its default Deck layout is keyboard + mouse).
pub const CLASSIC_PAD_NOTE: &str = "2012 edition: set Steam's controller layout to Gamepad";
/// The same, explained (the `--setup` output).
pub const CLASSIC_PAD_NOTE_LONG: &str = "2012 edition: Steam's default controller layout sends WASD keys; pick 'Gamepad' in the game's Controller settings, then remap in the game's Options → Gamepad Setup (its defaults put Menu on R3, healing on A)";

/// The 2012 edition's folder (`sotes.exe` without the SE's `sotes_en.exe`).
pub fn is_classic(g: &GameDir) -> bool {
    g.has_exe("sotes.exe") && !g.has_exe("sotes_en.exe")
}

/// The mods the setup installs: every mod of the sources with a release, except these.
pub const SETUP_SKIP_MODS: &[&str] = &[
    "autoload",    // a dev tool (reloads mods on change)
];

/// Per-user data dir: `~/.local/share/sotes-mod-loader` (XDG) / `%LOCALAPPDATA%\sotes-mod-loader`.
pub fn data_dir() -> PathBuf {
    let base = std::env::var_os("LOCALAPPDATA")
        .map(PathBuf::from)
        .or_else(|| std::env::var_os("XDG_DATA_HOME").map(PathBuf::from))
        .or_else(|| std::env::var_os("HOME").map(|h| PathBuf::from(h).join(".local").join("share")))
        .unwrap_or_else(|| PathBuf::from("."));
    base.join("sotes-mod-loader")
}

/// The loader DLL to install: the embedded copy written to the data dir (Linux / Deck build), else `version.dll`
/// beside this exe (the Windows release zip).  The embedded copy wins: a stray `version.dll` beside a downloaded
/// launcher must not be installed over the build's own.  `None` = this build carries no loader.
pub fn loader_dll() -> Option<PathBuf> {
    if EMBEDDED_DLL.is_empty() {
        return std::env::current_exe().ok().and_then(|p| p.parent().map(|d| d.join("version.dll"))).filter(|p| p.is_file());
    }
    let p = data_dir().join("version.dll");
    if std::fs::read(&p).ok().as_deref() != Some(EMBEDDED_DLL) {
        std::fs::create_dir_all(data_dir()).ok()?;
        let tmp = p.with_extension("dll.tmp");
        std::fs::write(&tmp, EMBEDDED_DLL).ok()?;
        std::fs::rename(&tmp, &p).ok()?;
    }
    Some(p)
}

/// The Steam app a game folder is (Linux / Steam installs only).
pub fn steam_app(g: &GameDir) -> Option<AppInstall> {
    if cfg!(windows) {
        return None;
    }
    steam::app_of(&g.root)
}

/// Where `realver.dll` comes from: Windows the system's 32-bit `version.dll`; Linux + Steam the prefix's
/// (or, before the first start, the Proton build's) — see `steam::realver_source`.
pub fn system_version_dll(g: Option<&GameDir>) -> PathBuf {
    if let Some(app) = g.and_then(steam_app) {
        if let Some(p) = steam::realver_source(&app, &steam::libraries()) {
            return p;
        }
    }
    PathBuf::from(ProxyInstaller::SYSTEM_VERSION_DLL)
}

/// The installed copy of the launcher (what the Steam shortcut and the menu entry start).
pub fn installed_exe() -> PathBuf {
    data_dir().join(BIN_NAME)
}

/// Whether this process is the installed copy.
pub fn running_installed() -> bool {
    let me = std::env::current_exe().ok().and_then(|p| std::fs::canonicalize(p).ok());
    let inst = std::fs::canonicalize(installed_exe()).ok();
    me.is_some() && me == inst
}

/// Copy this binary to the data dir (replacing an older copy; the running one is never overwritten in place).
pub fn self_install() -> Result<PathBuf> {
    let dst = installed_exe();
    if running_installed() {
        return Ok(dst);
    }
    let me = std::env::current_exe().context("locating this program")?;
    std::fs::create_dir_all(data_dir())?;
    let tmp = dst.with_extension("new");
    std::fs::copy(&me, &tmp).with_context(|| format!("copying to {}", tmp.display()))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        std::fs::set_permissions(&tmp, std::fs::Permissions::from_mode(0o755))?;
    }
    std::fs::rename(&tmp, &dst).with_context(|| format!("installing {}", dst.display()))?;
    Ok(dst)
}

/// Put a newer launcher (a verified download) in the installed copy's place.  The running one keeps its old file.
pub fn replace_installed(bytes: &[u8]) -> Result<()> {
    use std::io::Write;
    if !bytes.starts_with(b"\x7fELF") {
        bail!("the download isn't a Linux program");
    }
    let dst = installed_exe();
    let tmp = dst.with_extension("new");
    let write = || -> Result<()> {
        let mut f = std::fs::File::create(&tmp)?;
        f.write_all(bytes)?;
        f.sync_all()?;
        #[cfg(unix)]
        {
            use std::os::unix::fs::PermissionsExt;
            std::fs::set_permissions(&tmp, std::fs::Permissions::from_mode(0o755))?;
        }
        std::fs::rename(&tmp, &dst)?;
        Ok(())
    };
    write().map_err(|e| { let _ = std::fs::remove_file(&tmp); e }).with_context(|| format!("installing {}", dst.display()))
}

/// The variable that carries the update's result lines over [`restart`].
pub const UPDATED_VAR: &str = "SML_UPDATED";

/// Become the installed launcher: same process (Steam keeps tracking the shortcut), same arguments.  Returns only on failure.
pub fn restart(updated: &str) -> anyhow::Error {
    #[cfg(target_os = "linux")]
    {
        use std::os::unix::process::CommandExt;
        // the old window's X / GL / pad handles must not live on in the new program (the window would stay, dead)
        if let Ok(rd) = std::fs::read_dir("/proc/self/fd") {
            for fd in rd.flatten().filter_map(|e| e.file_name().to_str().and_then(|s| s.parse::<i32>().ok())).filter(|fd| *fd > 2) {
                // SAFETY: only sets a flag on a descriptor number; a closed one is an error we ignore
                unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) };
            }
        }
        let e = std::process::Command::new(installed_exe()).args(std::env::args_os().skip(1)).env(UPDATED_VAR, updated).exec();
        anyhow::Error::new(e).context("restarting the launcher")
    }
    #[cfg(not(target_os = "linux"))]
    {
        let _ = updated;
        anyhow::anyhow!("the launcher updates itself on Linux only")
    }
}

/// The icon file (written once to the data dir) for shortcuts / menu entries.
fn icon_path() -> Option<PathBuf> {
    let p = data_dir().join("icon.png");
    if std::fs::read(&p).ok().as_deref() != Some(ICON) {
        std::fs::create_dir_all(data_dir()).ok()?;
        std::fs::write(&p, ICON).ok()?;
    }
    Some(p)
}

/// Add / refresh the "Fortune Summoners Mods" non-Steam shortcut (with our artwork) for the most recent Steam user.
/// Returns (user dir, appid).  Steam shows it after its next start (on a Deck: back to Game Mode).
pub fn add_steam_shortcut() -> Result<(PathBuf, u32)> {
    let exe = installed_exe();
    if !exe.is_file() {
        bail!("the launcher isn't installed yet ({})", exe.display());
    }
    let Some(user) = steam::user_dirs().into_iter().next() else {
        bail!("no Steam user found (log in to Steam once)");
    };
    let s = steam::Shortcut {
        name: SHORTCUT_NAME.into(),
        exe: exe.clone(),
        start_dir: data_dir(),
        launch_options: "--gamemode".into(),
        icon: icon_path(),
    };
    let art: BTreeMap<&str, &[u8]> =
        [(".png", ART_GRID), ("p.png", ART_PORTRAIT), ("_hero.png", ART_HERO), ("_logo.png", ART_LOGO)].into_iter().collect();
    let id = steam::add_shortcut(&user, &s, &art)?;
    Ok((user, id))
}

/// Whether the shortcut exists for the most recent Steam user.
pub fn has_steam_shortcut() -> bool {
    steam::user_dirs().first().is_some_and(|u| steam::has_shortcut(u, SHORTCUT_NAME))
}

/// A desktop menu entry (Linux: `~/.local/share/applications/fortune-summoners-mods.desktop`).
pub fn add_desktop_entry() -> Result<Option<PathBuf>> {
    if cfg!(windows) {
        return Ok(None);
    }
    let Some(home) = std::env::var_os("HOME").map(PathBuf::from) else { return Ok(None) };
    let apps = std::env::var_os("XDG_DATA_HOME").map(PathBuf::from).unwrap_or_else(|| home.join(".local/share")).join("applications");
    std::fs::create_dir_all(&apps)?;
    let p = apps.join("fortune-summoners-mods.desktop");
    let icon = icon_path().map(|p| p.display().to_string()).unwrap_or_default();
    std::fs::write(
        &p,
        format!(
            "[Desktop Entry]\nType=Application\nName={SHORTCUT_NAME}\nComment=SotES Mod Loader: mods, settings, play modded or stock\n\
             Exec=\"{}\"\nIcon={icon}\nTerminal=false\nCategories=Game;\n",
            installed_exe().display()
        ),
    )?;
    Ok(Some(p))
}

/// What a Proton prefix says about the loader (Linux, Steam installs).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PrefixState {
    /// Not applicable (Windows, or the game isn't in a Steam library).
    NotSteam,
    /// The game never ran under Proton yet: no prefix to put the override in.
    NoPrefix,
    Off,
    On,
}

pub fn prefix_state(g: &GameDir) -> PrefixState {
    let Some(app) = steam_app(g) else { return PrefixState::NotSteam };
    match steam::override_state(&app.user_reg(), &app.exes(), steam::PROXY_DLL) {
        None => PrefixState::NoPrefix,
        Some(true) => PrefixState::On,
        Some(false) => PrefixState::Off,
    }
}

/// Make sure the prefix loads the game folder's version.dll for every exe of the app (no-op where it doesn't apply).
pub fn ensure_override(g: &GameDir) -> Result<PrefixState> {
    let st = prefix_state(g);
    if st == PrefixState::Off {
        let app = steam_app(g).expect("prefix_state checked");
        steam::set_overrides(&app.user_reg(), &app.exes(), steam::PROXY_DLL, true)?;
        return Ok(PrefixState::On);
    }
    Ok(st)
}

/// Wine's software DirectDraw (`renderer=no3d`, `steam::NO3D`) in the game's prefix: `None` = not a Steam install / no
/// prefix yet.
pub fn no3d_state(g: &GameDir) -> Option<bool> {
    let app = steam_app(g)?;
    steam::reg_state(&app.user_reg(), &app.exes(), &steam::NO3D)
}

/// Set / remove `renderer=no3d` for every exe of the game's app (the game must be closed).  `Ok(None)` = nothing to
/// do here (not Steam / no prefix yet); else whether the file changed.
pub fn set_no3d(g: &GameDir, on: bool) -> Result<Option<bool>> {
    let Some(app) = steam_app(g) else { return Ok(None) };
    if !app.user_reg().is_file() {
        return Ok(None);
    }
    steam::set_reg(&app.user_reg(), &app.exes(), &steam::NO3D, on).map(Some)
}

/// Start the game.  Linux + Steam install: through Steam (detached; returns at once).  Otherwise: the exe.
pub fn launch(g: &GameDir, exe_name: &str) -> Result<String> {
    if let Some(app) = steam_app(g) {
        let url = format!("steam://rungameid/{}", app.game.appid);
        // the native client, else Flatpak Steam.  Never xdg-open: without Steam it opens a browser.
        let flatpak = std::env::var_os("HOME").is_some_and(|h| PathBuf::from(h).join(".var/app/com.valvesoftware.Steam").is_dir());
        let mut tries: Vec<(&str, Vec<&str>)> = vec![("steam", vec![url.as_str()])];
        if flatpak {
            tries.push(("flatpak", vec!["run", "com.valvesoftware.Steam", url.as_str()]));
        }
        for (cmd, args) in tries {
            let mut c = std::process::Command::new(cmd);
            c.args(&args).stdin(std::process::Stdio::null()).stdout(std::process::Stdio::null()).stderr(std::process::Stdio::null());
            #[cfg(unix)]
            {
                use std::os::unix::process::CommandExt;
                c.process_group(0); // outlives the launcher (it exits right after in Game Mode)
            }
            if c.spawn().is_ok() {
                return Ok(format!("asked Steam to start Fortune Summoners ({}, {cmd} {url})", app.game.name));
            }
        }
        bail!("Steam wasn't found (no `steam` command, no Flatpak Steam)");
    }
    let exe = g.root.join(exe_name);
    if !exe.is_file() {
        bail!("game exe not found: {}", exe.display());
    }
    let appid = if exe_name.eq_ignore_ascii_case("sotes.exe") && !g.root.join("sotes_en.exe").is_file() {
        steam::CLASSIC.appid
    } else {
        steam::SE.appid
    };
    std::process::Command::new(&exe)
        .current_dir(&g.root)
        .env("SteamAppId", appid.to_string())
        .env("SteamGameId", appid.to_string())
        .spawn()
        .with_context(|| format!("starting {}", exe.display()))?;
    Ok(format!("started {}", exe.display()))
}

/// The Steam Deck / SteamOS Game Mode session (gamescope).
pub fn in_gamescope() -> bool {
    std::env::var("XDG_CURRENT_DESKTOP").is_ok_and(|v| v.eq_ignore_ascii_case("gamescope"))
        || std::env::var_os("GAMESCOPE_WAYLAND_DISPLAY").is_some()
}

/// A Steam Deck / SteamOS device.
pub fn on_deck() -> bool {
    in_gamescope() || std::env::var_os("SteamDeck").is_some() || Path::new("/etc/steamos-release").exists()
}

/// Whether the setup should open by itself on Windows: no game found yet, or a game folder the setup never finished in
/// (a first install; one made by a launcher before 0.2, which installed no mods and no settings) or whose loader isn't
/// this build's (an update, the old voice patch, a half install).  Stock mode is the player's choice: left alone.
pub fn windows_needs_setup() -> bool {
    let cfg = sml_core::launcher_cfg::LauncherConfig::load();
    let dirs = windows_game_dirs(&cfg.game_path);
    if dirs.is_empty() {
        return true;
    }
    let Some(loader) = loader_dll() else { return false };
    let pi = ProxyInstaller::new(loader, PathBuf::new());
    dirs.iter().any(|g| match pi.detect(g) {
        Ok(ProxyState::Disabled) => false,
        Ok(ProxyState::Installed) => InstalledManifest::load(g).map_or(0, |m| m.setup_rev) < SETUP_REV,
        _ => true,
    })
}

/// The game folders on Windows: every installed Steam app of the game + the folder picked by hand.
pub fn windows_game_dirs(picked: &str) -> Vec<GameDir> {
    let mut out: Vec<GameDir> = steam::installed_games().into_iter().map(|a| GameDir::new(a.dir)).collect();
    let p = PathBuf::from(picked.trim());
    if !picked.trim().is_empty() && steam::ALL_EXES.iter().any(|e| p.join(e).is_file()) && !out.iter().any(|g| g.root == p) {
        out.push(GameDir::new(p));
    }
    out
}

/// Write the default cfg ([`default_loader_cfg`]) when the game has no `oss_loader.cfg` yet (Linux).  Returns whether it wrote.
pub fn write_default_cfg(g: &GameDir) -> Result<bool> {
    if cfg!(windows) || g.oss_loader_cfg().exists() {
        return Ok(false);
    }
    std::fs::write(g.oss_loader_cfg(), default_loader_cfg(is_classic(g)))?;
    Ok(true)
}

/// The Proton line for the UI.  `None` off Linux / before the first Proton start.
pub fn proton_line(g: &GameDir) -> Option<String> {
    let app = steam_app(g)?;
    let p = steam::proton_info(&app)?;
    let name = p.tool.replace("Proton - ", "Proton ");
    let build = p.build.as_deref().unwrap_or(&p.version);
    Some(format!("{name} ({build}) — {}", app.game.name))
}

/// The music fix's data for the UI: `(have, total)` .ogg files.
pub fn bgm_status(g: &GameDir) -> Option<(usize, usize)> {
    sml_core::bgm::status(&g.root).ok()
}

/// A background music build (the setup's / "Rebuild music"): a progress line, then the result.
#[derive(Clone, Default)]
pub struct BgmJob {
    pub line: Arc<Mutex<String>>,
    pub result: Arc<Mutex<Option<Vec<String>>>>,
}

impl BgmJob {
    pub fn finished(&self) -> Option<Vec<String>> {
        self.result.lock().unwrap().clone()
    }
    pub fn progress(&self) -> String {
        self.line.lock().unwrap().clone()
    }
}

/// Build `oss_bgm/` in each game dir (`(label, dir)`), one after the other.  `print` = also print progress to
/// stdout (the `--setup` CLI).  Returns the result lines (`✓` / `!` / `✗`).
pub fn build_bgm(dirs: &[(String, PathBuf)], force: bool, line: &Mutex<String>, print: bool) -> Vec<String> {
    let mut out = Vec::new();
    for (label, dir) in dirs {
        if force {
            let _ = std::fs::remove_dir_all(dir.join(sml_core::bgm::BGM_DIR));
        }
        let last = std::sync::atomic::AtomicUsize::new(usize::MAX);
        let progress = |done: usize, total: usize| {
            *line.lock().unwrap() = format!("music fix ({label}): {done} / {total} tracks");
            // the CLI: a line every 10 tracks + the last
            let step = done / 10;
            if print && (done == total || last.swap(step, std::sync::atomic::Ordering::SeqCst) != step) {
                println!("  music fix ({label}): {done} / {total}");
            }
        };
        let t0 = std::time::Instant::now();
        out.push(match sml_core::bgm::build(dir, false, &progress) {
            Ok(r) if r.tracks == 0 => format!("! music fix ({label}): no WMA tracks found in the game's DLLs"),
            Ok(r) if r.failed.is_empty() => format!("✓ music fix ({label}): {} ({:.0} s)", r.summary(), t0.elapsed().as_secs_f32()),
            Ok(r) => format!("✗ music fix ({label}): {}", r.summary()),
            Err(e) => format!("! music fix ({label}): {e:#}"),
        });
    }
    out
}

/// Start [`build_bgm`] on a thread.
pub fn start_bgm(dirs: Vec<(String, PathBuf)>, force: bool) -> BgmJob {
    let job = BgmJob::default();
    let j = job.clone();
    *j.line.lock().unwrap() = "music fix: starting…".into();
    std::thread::spawn(move || {
        let r = build_bgm(&dirs, force, &j.line, false);
        for l in &r {
            log(&format!("bgm: {l}"));
        }
        *j.result.lock().unwrap() = Some(r);
    });
    job
}

/// Append a line to `<data dir>/launcher.log` (Game Mode has no console: pad devices, launches, setup steps).
pub fn log(line: &str) {
    use std::io::Write;
    let _ = std::fs::create_dir_all(data_dir());
    if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(data_dir().join("launcher.log")) {
        let t = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
        let _ = writeln!(f, "{t} {line}");
    }
}

pub fn path_str(p: &Path) -> String {
    p.display().to_string()
}

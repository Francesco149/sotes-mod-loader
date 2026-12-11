//! Steam integration (ported from the Recettear launcher's `steam.rs`): libraries, the game's app folders, Proton's
//! per-exe DLL override, the "is the game running" check, the Proton in use (+ where to copy a `realver.dll` from),
//! and non-Steam shortcuts (`userdata/<id>/config/shortcuts.vdf`, binary KeyValues).
//!
//! Fortune Summoners is two Steam apps: the Special Edition (1381770, `sotes/`, `sotes_en.exe` + `sotes.exe` — Steam
//! asks "Play English / Japanese") and the 2012 English release (203510, `Fortune Summoners/`, `sotes.exe`).
//!
//! Linux (Steam Deck / desktop): Proton loads the game folder's `version.dll` (the loader) only with a per-exe
//! override in the game's prefix (`compatdata/<appid>/pfx/user.reg`,
//! `[Software\\Wine\\AppDefaults\\<exe>\\DllOverrides]` `"version"="native,builtin"`).  The prefix exists after the
//! first launch; wineserver rewrites `user.reg` while the game runs, so edit it with the game closed.

use anyhow::{bail, Context, Result};
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

/// One Steam app of the game.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Game {
    pub appid: u32,
    /// The appmanifest's usual `installdir` (the manifest's own value wins).
    pub installdir: &'static str,
    /// The exes Steam starts (English first).
    pub exes: &'static [&'static str],
    pub name: &'static str,
}

/// Fortune Summoners: Secret of the Elemental Stone — Special Edition (English + Japanese).
pub const SE: Game = Game { appid: 1381770, installdir: "sotes", exes: &["sotes_en.exe", "sotes.exe"], name: "Special Edition" };
/// The 2012 English release.
pub const CLASSIC: Game = Game { appid: 203510, installdir: "Fortune Summoners", exes: &["sotes.exe"], name: "2012 edition" };
pub const GAMES: [Game; 2] = [SE, CLASSIC];

/// The loader proxy's DLL name (no extension, as Wine's DllOverrides want it).
pub const PROXY_DLL: &str = "version";
/// Every exe of the game (for the running check).
pub const ALL_EXES: &[&str] = &["sotes_en.exe", "sotes.exe"];

// ── libraries ──────────────────────────────────────────────────────────────────────────────────────────────

/// A command without a console window of its own (Windows: the launcher is a GUI program).
fn quiet(cmd: &str) -> std::process::Command {
    #[allow(unused_mut)]
    let mut c = std::process::Command::new(cmd);
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        c.creation_flags(0x0800_0000); // CREATE_NO_WINDOW
    }
    c
}

/// A string value of the Windows registry (`reg query`).
fn reg_query(key: &str, value: &str) -> Option<String> {
    let out = quiet("reg").args(["query", key, "/v", value]).output().ok()?;
    parse_reg_query(&String::from_utf8_lossy(&out.stdout), value)
}
fn parse_reg_query(text: &str, value: &str) -> Option<String> {
    text.lines().find_map(|l| {
        let l = l.trim();
        let (name, rest) = l.split_once("    ")?;
        let (_ty, data) = rest.trim().split_once("    ")?;
        name.eq_ignore_ascii_case(value).then(|| data.trim().to_owned()).filter(|d| !d.is_empty())
    })
}

/// `canonicalize` without Windows' `\\?\` prefix (it would show in the UI and confuse a game started from it).
fn canon(p: &Path) -> std::io::Result<PathBuf> {
    let r = std::fs::canonicalize(p)?;
    let s = r.to_string_lossy();
    Ok(match s.strip_prefix(r"\\?\") {
        Some(t) if t.as_bytes().get(1) == Some(&b':') => PathBuf::from(t),
        _ => r,
    })
}

/// Steam client roots on this machine (existing dirs, symlinks resolved, de-duplicated).
pub fn steam_roots() -> Vec<PathBuf> {
    let mut cands: Vec<PathBuf> = Vec::new();
    if cfg!(windows) {
        // where Steam says it is (any drive), then the usual folders
        for (key, val) in [(r"HKCU\Software\Valve\Steam", "SteamPath"), (r"HKLM\SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath")] {
            cands.extend(reg_query(key, val).map(|v| PathBuf::from(v.replace('/', "\\"))));
        }
        cands.extend(
            ["ProgramFiles(x86)", "ProgramFiles"].iter().filter_map(|e| std::env::var_os(e)).map(|pf| PathBuf::from(pf).join("Steam")),
        );
        cands.push(PathBuf::from(r"C:\Program Files (x86)\Steam"));
    } else if let Some(home) = std::env::var_os("HOME").map(PathBuf::from) {
        for rel in [".local/share/Steam", ".steam/steam", ".steam/root", ".var/app/com.valvesoftware.Steam/.local/share/Steam"] {
            cands.push(home.join(rel));
        }
    }
    let mut out: Vec<PathBuf> = Vec::new();
    for c in cands {
        if let Ok(r) = canon(&c) {
            if r.is_dir() && !out.contains(&r) {
                out.push(r);
            }
        }
    }
    out
}

/// Every Steam library (a dir holding `steamapps/`): the roots + `libraryfolders.vdf` entries (SD cards, other drives).
pub fn libraries() -> Vec<PathBuf> {
    let mut libs = Vec::new();
    for root in steam_roots() {
        libs.push(root.clone());
        if let Ok(vdf) = std::fs::read_to_string(root.join("steamapps").join("libraryfolders.vdf")) {
            libs.extend(vdf_values(&vdf, "path").into_iter().map(PathBuf::from));
        }
    }
    let mut out: Vec<PathBuf> = Vec::new();
    for l in libs {
        let r = canon(&l).unwrap_or(l);
        if r.join("steamapps").is_dir() && !out.contains(&r) {
            out.push(r);
        }
    }
    out
}

/// The values of every `"key" "value"` line in a text VDF (`\\` unescaped).
pub fn vdf_values(vdf: &str, key: &str) -> Vec<String> {
    let pat = format!("\"{key}\"");
    vdf.lines()
        .filter_map(|line| {
            let rest = line.trim().strip_prefix(&pat)?;
            let after = &rest[rest.find('"')? + 1..];
            Some(after[..after.find('"')?].replace("\\\\", "\\"))
        })
        .collect()
}

/// A Steam app's install: its folder and the library it is in.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AppInstall {
    pub game: Game,
    pub dir: PathBuf,
    pub library: PathBuf,
}

impl AppInstall {
    pub fn compatdata(&self) -> PathBuf {
        self.library.join("steamapps").join("compatdata").join(self.game.appid.to_string())
    }
    /// The app's Proton prefix registry (Linux); may not exist yet (the game never ran).
    pub fn user_reg(&self) -> PathBuf {
        self.compatdata().join("pfx").join("user.reg")
    }
    /// The game's exes present in its folder.
    pub fn exes(&self) -> Vec<&'static str> {
        self.game.exes.iter().copied().filter(|e| self.dir.join(e).is_file()).collect()
    }
}

/// Find an installed app through its `appmanifest_<appid>.acf` in any library; the folder must hold one of its exes.
pub fn find_app(game: &Game) -> Option<AppInstall> {
    find_app_in(&libraries(), game)
}

pub fn find_app_in(libs: &[PathBuf], game: &Game) -> Option<AppInstall> {
    for lib in libs {
        let acf = lib.join("steamapps").join(format!("appmanifest_{}.acf", game.appid));
        let Ok(text) = std::fs::read_to_string(&acf) else { continue };
        let installdir = vdf_values(&text, "installdir").into_iter().next().unwrap_or_else(|| game.installdir.into());
        let dir = lib.join("steamapps").join("common").join(installdir);
        if game.exes.iter().any(|e| dir.join(e).is_file()) {
            return Some(AppInstall { game: *game, dir, library: lib.clone() });
        }
    }
    None
}

/// Whether another Steam game is installed: its app manifest in any library, or its folder under `common`.
pub fn other_game_installed(appid: u32, dir: &str) -> bool {
    other_game_in(&libraries(), appid, dir)
}
pub fn other_game_in(libs: &[PathBuf], appid: u32, dir: &str) -> bool {
    libs.iter().map(|l| l.join("steamapps")).any(|s| {
        s.join(format!("appmanifest_{appid}.acf")).is_file() || (!dir.is_empty() && !dir.contains(['/', '\\', '.']) && s.join("common").join(dir).is_dir())
    })
}

/// Every installed app of the game (SE first).
pub fn installed_games() -> Vec<AppInstall> {
    let libs = libraries();
    GAMES.iter().filter_map(|g| find_app_in(&libs, g)).collect()
}

/// The Steam library a game folder sits in (`<lib>/steamapps/common/<game>`), if it does.
pub fn library_of(game_dir: &Path) -> Option<PathBuf> {
    let common = game_dir.parent()?;
    let steamapps = common.parent()?;
    (common.file_name()? == "common" && steamapps.file_name()? == "steamapps").then(|| steamapps.parent().map(Path::to_path_buf))?
}

/// The app a game folder belongs to (its library's appmanifests, else the folder's exes).
pub fn app_of(game_dir: &Path) -> Option<AppInstall> {
    let lib = library_of(game_dir)?;
    let canon = |p: &Path| std::fs::canonicalize(p).unwrap_or_else(|_| p.to_path_buf());
    let want = canon(game_dir);
    for g in GAMES {
        if let Some(a) = find_app_in(std::slice::from_ref(&lib), &g) {
            if canon(&a.dir) == want {
                return Some(a);
            }
        }
    }
    None
}

// ── Proton prefix settings (user.reg) ─────────────────────────────────────────────────────────────────────────

/// One per-exe value under `[Software\\Wine\\AppDefaults\\<exe>\\<subkey>]`: `"<name>"="<data>"`.  A present value
/// counts as set when its (lower-case) line contains `check`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct RegSetting {
    pub subkey: &'static str,
    pub name: &'static str,
    pub data: &'static str,
    pub check: &'static str,
}

/// The loader: Proton loads the game folder's `version.dll` (native first).
pub const DLL_OVERRIDE: RegSetting = RegSetting { subkey: "DllOverrides", name: PROXY_DLL, data: "native,builtin", check: "\"native" };
/// Wine's software DirectDraw (`renderer=no3d`): the game is pure DirectDraw and the loader presents through
/// D3D11 / DXVK, so wined3d's GPU path is wasted (measured on the Deck: game CPU 117 % → 76 %; at a 3 W TDP
/// 56 fps instead of 49).
pub const NO3D: RegSetting = RegSetting { subkey: "Direct3D", name: "renderer", data: "no3d", check: "\"no3d\"" };

/// `[Software\\Wine\\AppDefaults\\<exe>\\<subkey>]` as written in user.reg (backslashes doubled).
pub fn reg_key_for(exe: &str, subkey: &str) -> String {
    format!(r"[Software\\Wine\\AppDefaults\\{exe}\\{subkey}]")
}

/// The DllOverrides key of `exe`.
pub fn reg_key(exe: &str) -> String {
    reg_key_for(exe, DLL_OVERRIDE.subkey)
}

fn is_key(line: &str, key: &str) -> bool {
    line.len() >= key.len() && line[..key.len()].eq_ignore_ascii_case(key)
}

fn is_val(line: &str, name: &str) -> bool {
    line.trim().to_ascii_lowercase().starts_with(&format!("\"{}\"=", name.to_ascii_lowercase()))
}

/// Whether `user.reg` text carries setting `r` for `exe`.
pub fn reg_has(text: &str, exe: &str, r: &RegSetting) -> bool {
    let key = reg_key_for(exe, r.subkey);
    let lines: Vec<&str> = text.lines().collect();
    for (i, l) in lines.iter().enumerate() {
        if is_key(l, &key) {
            for m in &lines[i + 1..] {
                if m.starts_with('[') {
                    break;
                }
                if is_val(m, r.name) {
                    return m.to_ascii_lowercase().contains(r.check);
                }
            }
        }
    }
    false
}

/// `user.reg` text with setting `r` for `exe` set (`on`) or removed (the key dropped when it held only ours).
/// `stamp` = a new key's timestamp (Wine writes the unix time after the key).
pub fn reg_with(text: &str, exe: &str, r: &RegSetting, on: bool, stamp: u64) -> String {
    let key = reg_key_for(exe, r.subkey);
    let val = format!("\"{}\"=\"{}\"", r.name, r.data);
    let lines: Vec<&str> = text.lines().collect();
    let mut out: Vec<String> = Vec::new();
    let mut found = false;
    let mut i = 0;
    while i < lines.len() {
        let l = lines[i];
        if is_key(l, &key) {
            found = true;
            let mut block: Vec<String> = vec![l.to_owned()];
            i += 1;
            while i < lines.len() && !lines[i].starts_with('[') {
                if !is_val(lines[i], r.name) {
                    block.push(lines[i].to_owned());
                }
                i += 1;
            }
            if on {
                let hdr: Vec<String> = block.iter().filter(|x| x.starts_with('[') || x.starts_with('#')).cloned().collect();
                let rest: Vec<String> =
                    block.iter().filter(|x| !(x.starts_with('[') || x.starts_with('#')) && !x.trim().is_empty()).cloned().collect();
                block = hdr;
                block.push(val.clone());
                block.extend(rest);
                block.push(String::new());
            } else {
                let rest = block[1..].iter().any(|x| !x.trim().is_empty() && !x.starts_with('#'));
                if !rest {
                    block.clear();
                } else if block.last().is_some_and(|x| !x.trim().is_empty()) {
                    block.push(String::new());
                }
            }
            out.extend(block);
            continue;
        }
        out.push(l.to_owned());
        i += 1;
    }
    if on && !found {
        if out.last().is_some_and(|x| !x.trim().is_empty()) {
            out.push(String::new());
        }
        out.push(format!("{key} {stamp}"));
        out.push(val);
        out.push(String::new());
    }
    let mut s = out.join("\n");
    if out.last().map_or(true, |x| !x.is_empty()) {
        s.push('\n');
    }
    s
}

/// Setting `r` for every exe in `exes`.
pub fn reg_with_all(text: &str, exes: &[&str], r: &RegSetting, on: bool, stamp: u64) -> String {
    exes.iter().fold(text.to_owned(), |t, exe| if reg_has(&t, exe, r) == on { t } else { reg_with(&t, exe, r, on, stamp) })
}

/// The prefix's state of `r` for all `exes`: `None` = no prefix yet (start the game once from Steam).
pub fn reg_state(user_reg: &Path, exes: &[&str], r: &RegSetting) -> Option<bool> {
    std::fs::read_to_string(user_reg).ok().map(|t| exes.iter().all(|e| reg_has(&t, e, r)))
}

fn unix_now() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

/// Set / remove `r` for `exes` in a prefix's `user.reg` (a one-time `user.reg.oss-backup` first; atomic replace).
/// The game must be closed (wineserver rewrites the file).  Returns whether the file changed.
pub fn set_reg(user_reg: &Path, exes: &[&str], r: &RegSetting, on: bool) -> Result<bool> {
    let text = std::fs::read_to_string(user_reg).with_context(|| format!("reading {}", user_reg.display()))?;
    let new = reg_with_all(&text, exes, r, on, unix_now());
    if new == text {
        return Ok(false);
    }
    if game_running() {
        bail!("Fortune Summoners is running — close it first (Proton rewrites the prefix while the game runs)");
    }
    let bak = user_reg.with_extension("reg.oss-backup");
    if !bak.exists() {
        std::fs::copy(user_reg, &bak).with_context(|| format!("backing up to {}", bak.display()))?;
    }
    let tmp = user_reg.with_extension("reg.oss-tmp");
    std::fs::write(&tmp, new).with_context(|| format!("writing {}", tmp.display()))?;
    std::fs::rename(&tmp, user_reg).with_context(|| format!("replacing {}", user_reg.display()))?;
    Ok(true)
}

// the DllOverrides helpers (the loader), in terms of the above

fn dll_setting(dll: &str) -> RegSetting {
    // the only DLL ever overridden is the proxy; a different name would need its own const
    debug_assert!(dll.eq_ignore_ascii_case(PROXY_DLL));
    DLL_OVERRIDE
}

/// Whether `user.reg` text carries the `dll` override (native first) for `exe`.
pub fn reg_has_override(text: &str, exe: &str, dll: &str) -> bool {
    reg_has(text, exe, &dll_setting(dll))
}

/// `user.reg` text with the `dll` override for `exe` set (`on`) or removed.
pub fn reg_with_override(text: &str, exe: &str, dll: &str, on: bool, stamp: u64) -> String {
    reg_with(text, exe, &dll_setting(dll), on, stamp)
}

/// The override for every exe in `exes`.
pub fn reg_with_overrides(text: &str, exes: &[&str], dll: &str, on: bool, stamp: u64) -> String {
    reg_with_all(text, exes, &dll_setting(dll), on, stamp)
}

pub fn override_state(user_reg: &Path, exes: &[&str], dll: &str) -> Option<bool> {
    reg_state(user_reg, exes, &dll_setting(dll))
}

pub fn set_overrides(user_reg: &Path, exes: &[&str], dll: &str, on: bool) -> Result<bool> {
    set_reg(user_reg, exes, &dll_setting(dll), on)
}

/// A process whose argument ends in one of the game's exes (Proton's `…/sotes_en.exe`, Wine's `S:\…\sotes.exe`).
/// Windows: the process list by exe name.
pub fn game_running() -> bool {
    if cfg!(windows) {
        let Ok(out) = quiet("tasklist").args(["/FO", "CSV", "/NH"]).output() else { return false };
        let list = String::from_utf8_lossy(&out.stdout).to_ascii_lowercase();
        return ALL_EXES.iter().any(|e| list.contains(&format!("\"{e}\"")));
    }
    let Ok(rd) = std::fs::read_dir("/proc") else { return false };
    let me = std::process::id().to_string();
    for e in rd.flatten() {
        let name = e.file_name();
        let Some(pid) = name.to_str() else { continue };
        if !pid.bytes().all(|b| b.is_ascii_digit()) || pid == me {
            continue;
        }
        if let Ok(cmd) = std::fs::read(e.path().join("cmdline")) {
            if cmd.split(|&b| b == 0).any(|a| is_game_arg(a)) {
                return true;
            }
        }
    }
    false
}

fn is_game_arg(a: &[u8]) -> bool {
    let a = a.trim_ascii().to_ascii_lowercase();
    ALL_EXES.iter().any(|exe| {
        let e = exe.as_bytes();
        a.ends_with(e) && (a.len() == e.len() || matches!(a[a.len() - e.len() - 1], b'/' | b'\\'))
    })
}

// ── the Proton the game runs on ──────────────────────────────────────────────────────────────────────────────

/// What Proton last ran the game: `compatdata/<appid>/config_info` (line 1 the prefix version `11.0-100`, line 2 a
/// path inside the tool, `…/Proton - Experimental/files/share/fonts/`) + that tool's `version` file (the build).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProtonInfo {
    pub version: String,
    pub tool: String,
    pub tool_dir: Option<PathBuf>,
    pub build: Option<String>,
}

pub fn proton_info(app: &AppInstall) -> Option<ProtonInfo> {
    let text = std::fs::read_to_string(app.compatdata().join("config_info")).ok()?;
    parse_proton_info(&text, |tool_dir| std::fs::read_to_string(tool_dir.join("version")).ok())
}

pub fn parse_proton_info(config_info: &str, read_version: impl Fn(&Path) -> Option<String>) -> Option<ProtonInfo> {
    let mut lines = config_info.lines();
    let version = lines.next()?.trim().to_owned();
    if version.is_empty() {
        return None;
    }
    let path = lines.next().unwrap_or("");
    let tool_dir = path.find("/files/").map(|i| PathBuf::from(&path[..i]));
    let tool = tool_dir.as_ref().and_then(|d| d.file_name()).map(|n| n.to_string_lossy().into_owned()).unwrap_or_else(|| "Proton".into());
    let build = tool_dir.as_deref().and_then(&read_version).and_then(|v| v.split_whitespace().nth(1).map(str::to_owned));
    Some(ProtonInfo { version, tool, tool_dir, build })
}

/// Inside a Proton build, its 32-bit builtin `version.dll`.
fn proton_version_dll(tool_dir: &Path) -> Option<PathBuf> {
    ["files/lib/wine/i386-windows/version.dll", "dist/lib/wine/i386-windows/version.dll"]
        .iter()
        .map(|r| tool_dir.join(r))
        .find(|p| p.is_file())
}

/// Where to copy `realver.dll` from (the real version API the loader forwards to): the prefix's
/// `drive_c/windows/syswow64/version.dll`; before the first start (no prefix) the Proton build's 32-bit builtin
/// (the tool named in `config_info`, else any `steamapps/common/Proton*` in any library, newest name first).
pub fn realver_source(app: &AppInstall, libs: &[PathBuf]) -> Option<PathBuf> {
    let pfx = app.compatdata().join("pfx").join("drive_c").join("windows").join("syswow64").join("version.dll");
    if pfx.is_file() {
        return Some(pfx);
    }
    if let Some(p) = proton_info(app).and_then(|i| i.tool_dir).and_then(|d| proton_version_dll(&d)) {
        return Some(p);
    }
    let mut tools: Vec<PathBuf> = Vec::new();
    for lib in libs.iter().chain(std::iter::once(&app.library)) {
        if let Ok(rd) = std::fs::read_dir(lib.join("steamapps").join("common")) {
            tools.extend(rd.flatten().map(|e| e.path()).filter(|p| p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n.starts_with("Proton"))));
        }
    }
    // "Proton - Experimental" first, then the numbered ones (newest name first)
    let name = |p: &PathBuf| p.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    tools.sort_by(|a, b| (!name(a).contains("Experimental"), std::cmp::Reverse(name(a))).cmp(&(!name(b).contains("Experimental"), std::cmp::Reverse(name(b)))));
    tools.dedup();
    tools.iter().find_map(|t| proton_version_dll(t))
}

// ── binary KeyValues (shortcuts.vdf) ─────────────────────────────────────────────────────────────────────────

/// A binary-VDF value.  Unknown type bytes are refused (we never rewrite a file we can't round-trip).
#[derive(Debug, Clone, PartialEq)]
pub enum Kv {
    Map(Vec<(String, Kv)>),
    Str(String),
    Int(i32),
    Float(f32),
    U64(u64),
}

impl Kv {
    pub fn get(&self, key: &str) -> Option<&Kv> {
        match self {
            Kv::Map(v) => v.iter().find(|(k, _)| k.eq_ignore_ascii_case(key)).map(|(_, x)| x),
            _ => None,
        }
    }
    pub fn as_str(&self) -> Option<&str> {
        if let Kv::Str(s) = self { Some(s) } else { None }
    }
}

fn read_cstr(b: &[u8], p: &mut usize) -> Result<String> {
    let end = b[*p..].iter().position(|&c| c == 0).context("unterminated string")?;
    let s = String::from_utf8_lossy(&b[*p..*p + end]).into_owned();
    *p += end + 1;
    Ok(s)
}

fn parse_map(b: &[u8], p: &mut usize) -> Result<Vec<(String, Kv)>> {
    let mut out = Vec::new();
    loop {
        let t = *b.get(*p).context("truncated")?;
        *p += 1;
        if t == 0x08 {
            return Ok(out);
        }
        let key = read_cstr(b, p)?;
        let v = match t {
            0x00 => Kv::Map(parse_map(b, p)?),
            0x01 => Kv::Str(read_cstr(b, p)?),
            0x02 => {
                let v = i32::from_le_bytes(b.get(*p..*p + 4).context("truncated")?.try_into()?);
                *p += 4;
                Kv::Int(v)
            }
            0x03 => {
                let v = f32::from_le_bytes(b.get(*p..*p + 4).context("truncated")?.try_into()?);
                *p += 4;
                Kv::Float(v)
            }
            0x07 => {
                let v = u64::from_le_bytes(b.get(*p..*p + 8).context("truncated")?.try_into()?);
                *p += 8;
                Kv::U64(v)
            }
            _ => bail!("unknown binary VDF type {t:#x} at {}", *p - 1),
        };
        out.push((key, v));
    }
}

/// Parse a binary VDF file body (a sequence of top-level entries, ending with 0x08).
pub fn kv_parse(b: &[u8]) -> Result<Vec<(String, Kv)>> {
    let mut p = 0;
    let v = parse_map(b, &mut p)?;
    Ok(v)
}

fn write_map(out: &mut Vec<u8>, m: &[(String, Kv)]) {
    for (k, v) in m {
        let (t, body): (u8, Vec<u8>) = match v {
            Kv::Map(inner) => {
                let mut x = Vec::new();
                write_map(&mut x, inner);
                (0x00, x)
            }
            Kv::Str(s) => (0x01, [s.as_bytes(), &[0]].concat()),
            Kv::Int(i) => (0x02, i.to_le_bytes().to_vec()),
            Kv::Float(f) => (0x03, f.to_le_bytes().to_vec()),
            Kv::U64(u) => (0x07, u.to_le_bytes().to_vec()),
        };
        out.push(t);
        out.extend_from_slice(k.as_bytes());
        out.push(0);
        out.extend(body);
    }
    out.push(0x08);
}

pub fn kv_write(m: &[(String, Kv)]) -> Vec<u8> {
    let mut out = Vec::new();
    write_map(&mut out, m);
    out
}

// ── non-Steam shortcuts ──────────────────────────────────────────────────────────────────────────────────────

/// A non-Steam shortcut we add (the launcher itself, in Game Mode).
#[derive(Debug, Clone)]
pub struct Shortcut {
    pub name: String,
    pub exe: PathBuf,
    pub start_dir: PathBuf,
    pub launch_options: String,
    pub icon: Option<PathBuf>,
}

/// Steam's id for a non-Steam shortcut: crc32(quoted exe + name) | 0x80000000 (the id the grid artwork
/// files are named after: `<id>.png` / `<id>p.png` / `<id>_hero.png` / `<id>_logo.png`).
pub fn shortcut_appid(exe_quoted: &str, name: &str) -> u32 {
    crc32(format!("{exe_quoted}{name}").as_bytes()) | 0x8000_0000
}

fn crc32(data: &[u8]) -> u32 {
    let mut c: u32 = 0xffff_ffff;
    for &b in data {
        c ^= b as u32;
        for _ in 0..8 {
            c = if c & 1 != 0 { (c >> 1) ^ 0xedb8_8320 } else { c >> 1 };
        }
    }
    !c
}

fn quoted(p: &Path) -> String {
    format!("\"{}\"", p.display())
}

/// Add (or update in place: matched by name) a shortcut in a parsed `shortcuts.vdf`.  Returns its appid.
pub fn shortcuts_upsert(root: &mut Vec<(String, Kv)>, s: &Shortcut) -> Result<u32> {
    if root.is_empty() {
        root.push(("shortcuts".into(), Kv::Map(Vec::new())));
    }
    let Some((_, Kv::Map(list))) = root.iter_mut().find(|(k, _)| k.eq_ignore_ascii_case("shortcuts")) else {
        bail!("shortcuts.vdf has no 'shortcuts' map");
    };
    let exe_q = quoted(&s.exe);
    let appid = shortcut_appid(&exe_q, &s.name);
    let mut fields: Vec<(String, Kv)> = vec![
        ("appid".into(), Kv::Int(appid as i32)),
        ("AppName".into(), Kv::Str(s.name.clone())),
        ("Exe".into(), Kv::Str(exe_q)),
        ("StartDir".into(), Kv::Str(quoted(&s.start_dir))),
        ("icon".into(), Kv::Str(s.icon.as_ref().map(|p| p.display().to_string()).unwrap_or_default())),
        ("ShortcutPath".into(), Kv::Str(String::new())),
        ("LaunchOptions".into(), Kv::Str(s.launch_options.clone())),
        ("IsHidden".into(), Kv::Int(0)),
        ("AllowDesktopConfig".into(), Kv::Int(1)),
        ("AllowOverlay".into(), Kv::Int(1)),
        ("OpenVR".into(), Kv::Int(0)),
        ("Devkit".into(), Kv::Int(0)),
        ("DevkitGameID".into(), Kv::Str(String::new())),
        ("DevkitOverrideAppID".into(), Kv::Int(0)),
        ("LastPlayTime".into(), Kv::Int(0)),
        ("FlatpakAppID".into(), Kv::Str(String::new())),
        ("tags".into(), Kv::Map(Vec::new())),
    ];
    if let Some((_, existing)) = list.iter_mut().find(|(_, e)| e.get("AppName").and_then(Kv::as_str) == Some(&s.name)) {
        // keep what Steam / the user set (play time, tags, hidden), refresh ours
        if let Kv::Map(old) = existing {
            for keep in ["LastPlayTime", "tags", "IsHidden"] {
                if let Some((_, v)) = old.iter().find(|(k, _)| k.eq_ignore_ascii_case(keep)) {
                    if let Some(slot) = fields.iter_mut().find(|(k, _)| k == keep) {
                        slot.1 = v.clone();
                    }
                }
            }
        }
        *existing = Kv::Map(fields);
    } else {
        let idx = list.iter().filter_map(|(k, _)| k.parse::<u32>().ok()).max().map_or(0, |m| m + 1);
        list.push((idx.to_string(), Kv::Map(fields)));
    }
    Ok(appid)
}

/// Steam user dirs (`userdata/<accountid>`), the most recent login first (`config/loginusers.vdf`).
pub fn user_dirs() -> Vec<PathBuf> {
    let mut out = Vec::new();
    for root in steam_roots() {
        let ud = root.join("userdata");
        let Ok(rd) = std::fs::read_dir(&ud) else { continue };
        let mut dirs: Vec<PathBuf> = rd
            .flatten()
            .map(|e| e.path())
            .filter(|p| p.is_dir() && p.file_name().and_then(|n| n.to_str()).is_some_and(|n| n != "0" && n.bytes().all(|b| b.is_ascii_digit())))
            .collect();
        let recent = std::fs::read_to_string(root.join("config").join("loginusers.vdf")).ok().and_then(|t| most_recent_account(&t));
        dirs.sort_by_key(|p| p.file_name().and_then(|n| n.to_str()).and_then(|n| n.parse::<u64>().ok()) != recent);
        for d in dirs {
            if !out.contains(&d) {
                out.push(d);
            }
        }
    }
    out
}

/// The account id (steamid64 − 76561197960265728) of the `"MostRecent" "1"` login in `loginusers.vdf`.
pub fn most_recent_account(vdf: &str) -> Option<u64> {
    let mut cur: Option<u64> = None;
    for line in vdf.lines() {
        let t = line.trim().trim_matches('"');
        if t.len() == 17 && t.bytes().all(|b| b.is_ascii_digit()) {
            cur = t.parse().ok();
        }
        let l = line.trim().to_ascii_lowercase();
        if l.starts_with("\"mostrecent\"") && l.ends_with("\"1\"") {
            return cur.map(|id| id - 76_561_197_960_265_728);
        }
    }
    None
}

/// Add / refresh a shortcut for a Steam user: `config/shortcuts.vdf` (backup `shortcuts.vdf.oss-backup` once;
/// created when missing) + optional grid artwork.  Steam reads the file when it starts: on a Deck, returning to
/// Game Mode restarts it.  Returns the appid.
pub fn add_shortcut(user_dir: &Path, s: &Shortcut, art: &BTreeMap<&str, &[u8]>) -> Result<u32> {
    let cfg = user_dir.join("config");
    std::fs::create_dir_all(&cfg).with_context(|| format!("creating {}", cfg.display()))?;
    let path = cfg.join("shortcuts.vdf");
    let mut root = match std::fs::read(&path) {
        Ok(b) if !b.is_empty() => {
            let bak = cfg.join("shortcuts.vdf.oss-backup");
            if !bak.exists() {
                std::fs::write(&bak, &b).with_context(|| format!("backing up to {}", bak.display()))?;
            }
            kv_parse(&b).context("shortcuts.vdf: unreadable (left untouched)")?
        }
        _ => Vec::new(),
    };
    let appid = shortcuts_upsert(&mut root, s)?;
    let tmp = cfg.join("shortcuts.vdf.oss-tmp");
    std::fs::write(&tmp, kv_write(&root))?;
    std::fs::rename(&tmp, &path)?;
    if !art.is_empty() {
        let grid = cfg.join("grid");
        std::fs::create_dir_all(&grid)?;
        for (suffix, bytes) in art {
            std::fs::write(grid.join(format!("{appid}{suffix}")), bytes)?;
        }
    }
    Ok(appid)
}

/// Whether a user's `shortcuts.vdf` has a shortcut named `name`.
pub fn has_shortcut(user_dir: &Path, name: &str) -> bool {
    std::fs::read(user_dir.join("config").join("shortcuts.vdf"))
        .ok()
        .and_then(|b| kv_parse(&b).ok())
        .and_then(|root| root.into_iter().find(|(k, _)| k.eq_ignore_ascii_case("shortcuts")).map(|(_, v)| v))
        .is_some_and(|list| match list {
            Kv::Map(v) => v.iter().any(|(_, e)| e.get("AppName").and_then(Kv::as_str) == Some(name)),
            _ => false,
        })
}


#[cfg(test)]
mod tests {
    use super::*;

    const REG: &str = "WINE REGISTRY Version 2\n;; All keys relative to \\\\User\n\n#arch=win64\n\n[Software\\\\Wine\\\\AppDefaults\\\\rayne1.exe\\\\DllOverrides] 1700000000\n#time=1da\n\"d3d8\"=\"native\"\n\n[Software\\\\Wine\\\\Fonts] 1700000000\n\"LogPixels\"=dword:00000060\n";

    #[test]
    fn other_game_by_manifest_or_folder() {
        let td = tempfile::tempdir().unwrap();
        let libs = [td.path().to_path_buf()];
        std::fs::create_dir_all(td.path().join("steamapps/common")).unwrap();
        assert!(!other_game_in(&libs, 70400, "Recettear"));
        std::fs::create_dir(td.path().join("steamapps/common/Recettear")).unwrap();
        assert!(other_game_in(&libs, 70400, "Recettear") && !other_game_in(&libs, 70400, ""));
        std::fs::write(td.path().join("steamapps/appmanifest_70400.acf"), "").unwrap();
        assert!(other_game_in(&libs, 70400, ""));
    }

    #[test]
    fn steam_path_from_reg_query() {
        let t = "\r\nHKEY_CURRENT_USER\\Software\\Valve\\Steam\r\n    SteamPath    REG_SZ    d:/games/steam\r\n\r\n";
        assert_eq!(parse_reg_query(t, "SteamPath").as_deref(), Some("d:/games/steam"));
        assert_eq!(parse_reg_query("ERROR: The system was unable to find", "SteamPath"), None);
    }

    #[test]
    fn override_two_exes_add_remove_roundtrip() {
        let exes = SE.exes;
        assert_eq!(exes, ["sotes_en.exe", "sotes.exe"]);
        assert!(!reg_has_override(REG, "sotes_en.exe", "version"));
        let on = reg_with_overrides(REG, exes, "version", true, 1765000000);
        assert!(on.contains("[Software\\\\Wine\\\\AppDefaults\\\\sotes_en.exe\\\\DllOverrides] 1765000000\n\"version\"=\"native,builtin\"\n"));
        assert!(on.contains("[Software\\\\Wine\\\\AppDefaults\\\\sotes.exe\\\\DllOverrides] 1765000000\n\"version\"=\"native,builtin\"\n"));
        assert!(exes.iter().all(|e| reg_has_override(&on, e, "version")));
        assert!(on.contains("rayne1.exe") && on.contains("LogPixels")); // other keys stay
        assert_eq!(reg_with_overrides(&on, exes, "version", true, 1), on); // idempotent (the stamp of an existing key kept)
        let off = reg_with_overrides(&on, exes, "version", false, 1);
        assert!(!reg_has_override(&off, "sotes.exe", "version"));
        assert!(!off.contains("sotes")); // our keys dropped when they held only ours
        assert_eq!(off, REG);
    }

    #[test]
    fn override_kept_beside_other_values() {
        let with = format!("{REG}\n{} 1\n#time=1\n\"dinput8\"=\"native\"\n", reg_key("sotes.exe"));
        let on = reg_with_override(&with, "sotes.exe", "version", true, 5);
        assert!(reg_has_override(&on, "sotes.exe", "version") && on.contains("dinput8"));
        let off = reg_with_override(&on, "sotes.exe", "version", false, 5);
        assert!(!reg_has_override(&off, "sotes.exe", "version") && off.contains("dinput8") && off.contains("sotes.exe"));
        // a builtin-only value is not "on"
        let b = format!("{} 1\n\"version\"=\"builtin\"\n", reg_key("sotes.exe"));
        assert!(!reg_has_override(&b, "sotes.exe", "version"));
        assert!(reg_has_override(&reg_with_override(&b, "sotes.exe", "version", true, 1), "sotes.exe", "version"));
    }

    #[test]
    fn no3d_renderer_both_exes_beside_the_dll_override() {
        let exes = SE.exes;
        let with_dll = reg_with_all(REG, exes, &DLL_OVERRIDE, true, 7);
        let on = reg_with_all(&with_dll, exes, &NO3D, true, 8);
        for e in exes {
            assert!(reg_has(&on, e, &NO3D) && reg_has(&on, e, &DLL_OVERRIDE));
            assert!(on.contains(&format!("{} 8\n\"renderer\"=\"no3d\"\n", reg_key_for(e, "Direct3D"))));
        }
        assert_eq!(reg_with_all(&on, exes, &NO3D, true, 9), on); // idempotent
        let off = reg_with_all(&on, exes, &NO3D, false, 9);
        assert!(exes.iter().all(|e| !reg_has(&off, e, &NO3D) && reg_has(&off, e, &DLL_OVERRIDE)));
        assert!(!off.contains("Direct3D"));
        assert_eq!(off, with_dll); // removal undoes the add exactly
        assert_eq!(reg_with_all(&off, exes, &NO3D, false, 9), off);
        // another renderer value is not "on"; setting replaces it, other values in the key stay
        let gl = format!("{REG}\n{} 1\n\"renderer\"=\"gl\"\n\"csmt\"=dword:00000001\n", reg_key_for("sotes.exe", "Direct3D"));
        assert!(!reg_has(&gl, "sotes.exe", &NO3D));
        let set = reg_with(&gl, "sotes.exe", &NO3D, true, 2);
        assert!(reg_has(&set, "sotes.exe", &NO3D) && set.contains("csmt") && !set.contains("\"gl\""));
        let unset = reg_with(&set, "sotes.exe", &NO3D, false, 2);
        assert!(!reg_has(&unset, "sotes.exe", &NO3D) && unset.contains("csmt"));
    }

    #[test]
    fn set_overrides_backs_up_once() {
        let t = tempfile::tempdir().unwrap();
        let reg = t.path().join("user.reg");
        std::fs::write(&reg, REG).unwrap();
        assert_eq!(override_state(&reg, SE.exes, PROXY_DLL), Some(false));
        assert!(set_overrides(&reg, SE.exes, PROXY_DLL, true).unwrap());
        assert_eq!(override_state(&reg, SE.exes, PROXY_DLL), Some(true));
        assert!(!set_overrides(&reg, SE.exes, PROXY_DLL, true).unwrap());
        assert_eq!(std::fs::read_to_string(t.path().join("user.reg.oss-backup")).unwrap(), REG);
        assert_eq!(override_state(&t.path().join("none.reg"), SE.exes, PROXY_DLL), None);
    }

    #[test]
    fn finds_both_apps_through_appmanifests() {
        let t = tempfile::tempdir().unwrap();
        let lib = t.path().join("sd");
        std::fs::create_dir_all(lib.join("steamapps/common/sotes")).unwrap();
        std::fs::write(lib.join("steamapps/common/sotes/sotes_en.exe"), b"x").unwrap();
        std::fs::write(lib.join("steamapps/appmanifest_1381770.acf"), "\"AppState\"\n{\n\t\"installdir\"\t\t\"sotes\"\n}\n").unwrap();
        let a = find_app_in(&[t.path().join("none"), lib.clone()], &SE).unwrap();
        assert_eq!(a.dir, lib.join("steamapps/common/sotes"));
        assert_eq!(a.exes(), ["sotes_en.exe"]);
        assert_eq!(library_of(&a.dir), Some(lib.clone()));
        assert!(a.user_reg().ends_with("steamapps/compatdata/1381770/pfx/user.reg"));
        assert!(find_app_in(&[lib.clone()], &CLASSIC).is_none());
        std::fs::create_dir_all(lib.join("steamapps/common/Fortune Summoners")).unwrap();
        std::fs::write(lib.join("steamapps/common/Fortune Summoners/sotes.exe"), b"x").unwrap();
        std::fs::write(lib.join("steamapps/appmanifest_203510.acf"), "\"AppState\"\n{\n\t\"installdir\"\t\t\"Fortune Summoners\"\n}\n").unwrap();
        let c = find_app_in(&[lib.clone()], &CLASSIC).unwrap();
        assert_eq!(app_of(&c.dir).map(|a| a.game), Some(CLASSIC));
        assert_eq!(app_of(&a.dir).map(|a| a.game), Some(SE));
    }

    #[test]
    fn realver_from_prefix_else_proton() {
        let t = tempfile::tempdir().unwrap();
        let lib = t.path().to_path_buf();
        let app = AppInstall { game: SE, dir: lib.join("steamapps/common/sotes"), library: lib.clone() };
        assert_eq!(realver_source(&app, &[lib.clone()]), None);
        let px = lib.join("steamapps/common/Proton 9.0/files/lib/wine/i386-windows");
        std::fs::create_dir_all(&px).unwrap();
        std::fs::write(px.join("version.dll"), b"p9").unwrap();
        let ex = lib.join("steamapps/common/Proton - Experimental/files/lib/wine/i386-windows");
        std::fs::create_dir_all(&ex).unwrap();
        std::fs::write(ex.join("version.dll"), b"pe").unwrap();
        assert_eq!(realver_source(&app, &[lib.clone()]), Some(ex.join("version.dll"))); // Experimental first
        std::fs::create_dir_all(app.compatdata()).unwrap();
        std::fs::write(app.compatdata().join("config_info"), format!("9.0-4\n{}/steamapps/common/Proton 9.0/files/share/fonts/\n", lib.display())).unwrap();
        assert_eq!(realver_source(&app, &[lib.clone()]), Some(px.join("version.dll"))); // the tool the game ran on
        let sw = app.compatdata().join("pfx/drive_c/windows/syswow64");
        std::fs::create_dir_all(&sw).unwrap();
        std::fs::write(sw.join("version.dll"), b"pfx").unwrap();
        assert_eq!(realver_source(&app, &[lib.clone()]), Some(sw.join("version.dll"))); // the prefix's own
    }

    #[test]
    fn running_check_matches_exe_names_only() {
        assert!(is_game_arg(b"Z:\\home\\deck\\sotes\\sotes_en.exe"));
        assert!(is_game_arg(b"/x/Fortune Summoners/SOTES.EXE"));
        assert!(is_game_arg(b"sotes.exe"));
        assert!(!is_game_arg(b"/x/notsotes.exe"));
        assert!(!is_game_arg(b"/x/sotes.exe.oss-off"));
    }

    #[test]
    fn binary_vdf_roundtrip_and_upsert() {
        let s = Shortcut {
            name: "Fortune Summoners Mods".into(),
            exe: "/home/deck/.local/share/sotes-mod-loader/FortuneSummonersModLauncher".into(),
            start_dir: "/home/deck/.local/share/sotes-mod-loader".into(),
            launch_options: "--gamemode".into(),
            icon: None,
        };
        let mut root = vec![(
            "shortcuts".to_string(),
            Kv::Map(vec![(
                "0".into(),
                Kv::Map(vec![
                    ("AppName".into(), Kv::Str("Other".into())),
                    ("LastPlayTime".into(), Kv::Int(5)),
                    ("x".into(), Kv::U64(9)),
                    ("f".into(), Kv::Float(1.5)),
                ]),
            )]),
        )];
        let id = shortcuts_upsert(&mut root, &s).unwrap();
        assert!(id & 0x8000_0000 != 0);
        assert_eq!(id, shortcut_appid(&format!("\"{}\"", s.exe.display()), &s.name));
        let bytes = kv_write(&root);
        let back = kv_parse(&bytes).unwrap();
        assert_eq!(back, root);
        assert_eq!(kv_write(&back), bytes); // byte for byte
        let Kv::Map(list) = &back[0].1 else { panic!() };
        assert_eq!(list.len(), 2);
        assert_eq!(list[1].0, "1");
        // upsert again: same entry, play time kept
        let mut again = back.clone();
        if let Kv::Map(l) = &mut again[0].1 {
            if let Kv::Map(f) = &mut l[1].1 {
                f.iter_mut().find(|(k, _)| k == "LastPlayTime").unwrap().1 = Kv::Int(42);
            }
        }
        shortcuts_upsert(&mut again, &s).unwrap();
        let Kv::Map(l2) = &again[0].1 else { panic!() };
        assert_eq!(l2.len(), 2);
        assert_eq!(l2[1].1.get("LastPlayTime"), Some(&Kv::Int(42)));
        assert!(kv_parse(&[0x09, b'a', 0]).is_err());
    }

    #[test]
    fn add_shortcut_file_backup_and_art() {
        let t = tempfile::tempdir().unwrap();
        let user = t.path().join("userdata/123");
        let cfg = user.join("config");
        std::fs::create_dir_all(&cfg).unwrap();
        let orig = kv_write(&[("shortcuts".into(), Kv::Map(vec![]))]);
        std::fs::write(cfg.join("shortcuts.vdf"), &orig).unwrap();
        let s = Shortcut { name: "N".into(), exe: "/a/b".into(), start_dir: "/a".into(), launch_options: "--gamemode".into(), icon: None };
        let art: BTreeMap<&str, &[u8]> = [(".png", &b"g"[..]), ("_hero.png", &b"h"[..])].into_iter().collect();
        let id = add_shortcut(&user, &s, &art).unwrap();
        assert!(has_shortcut(&user, "N"));
        assert_eq!(std::fs::read(cfg.join("shortcuts.vdf.oss-backup")).unwrap(), orig);
        assert_eq!(std::fs::read(cfg.join(format!("grid/{id}_hero.png"))).unwrap(), b"h");
        add_shortcut(&user, &s, &art).unwrap(); // a second run: still one entry, the backup untouched
        let root = kv_parse(&std::fs::read(cfg.join("shortcuts.vdf")).unwrap()).unwrap();
        let Kv::Map(l) = &root[0].1 else { panic!() };
        assert_eq!(l.len(), 1);
        assert_eq!(std::fs::read(cfg.join("shortcuts.vdf.oss-backup")).unwrap(), orig);
    }

    /// `OSS_SHORTCUTS_VDF=/path/to/a/real/shortcuts.vdf cargo test`: a real file round-trips byte for byte.
    #[test]
    fn real_shortcuts_vdf_roundtrips() {
        let Some(p) = std::env::var_os("OSS_SHORTCUTS_VDF") else { return };
        let b = std::fs::read(p).unwrap();
        assert_eq!(kv_write(&kv_parse(&b).unwrap()), b);
    }

    #[test]
    fn proton_info_from_config_info() {
        let ci = "11.0-100\n/home/deck/.local/share/Steam/steamapps/common/Proton - Experimental/files/share/fonts/\n";
        let p = parse_proton_info(ci, |d| {
            assert!(d.ends_with("Proton - Experimental"));
            Some("1796320464 experimental-11.0-20261203b-x86_64\n".into())
        })
        .unwrap();
        assert_eq!(p.tool, "Proton - Experimental");
        assert_eq!(p.build.as_deref(), Some("experimental-11.0-20261203b-x86_64"));
        let old = parse_proton_info("10.0-201\n/x/Proton 10.0/files/lib/\n", |_| None).unwrap();
        assert!(old.tool == "Proton 10.0" && old.build.is_none() && old.version == "10.0-201");
    }

    #[test]
    fn crc_and_recent_login() {
        assert_eq!(crc32(b"123456789"), 0xcbf4_3926);
        let v = "\"users\"\n{\n\t\"76561198048405525\"\n\t{\n\t\t\"MostRecent\"\t\t\"0\"\n\t}\n\t\"76561198048405526\"\n\t{\n\t\t\"MostRecent\"\t\t\"1\"\n\t}\n}\n";
        assert_eq!(most_recent_account(v), Some(76561198048405526 - 76_561_197_960_265_728));
    }
}

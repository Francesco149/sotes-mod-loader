//! The simple, controller-first screen (ported from the Recettear launcher): Steam Deck Game Mode (`--gamemode`,
//! or a gamescope session) and the first-run setup a double-click on the downloaded binary opens.  Big rows;
//! D-pad / stick move, A selects, B goes back, Left / Right change a setting; touch and mouse work too.
//!
//! Play = the real Steam game (play time, cloud, overlay as usual); the launcher closes behind it in Game Mode.
//! The Special Edition is one Steam app with two exes: Steam asks "Play English / Japanese" itself.  Modded /
//! stock is a lasting choice: the game's own tile in the library starts the same way.  Stock parks the loader
//! (`version.dll.oss-off`), so the game is untouched even if the loader itself is what broke.

use crate::pad::Pad;
use crate::platform::{self, PrefixState};
use crate::App;
use eframe::egui;
use sml_core::cfg::KvFile;
use sml_core::gamedir::{GameDir, ProxyInstaller, ProxyState};
use sml_core::steam;
use std::path::PathBuf;
use std::time::{Duration, Instant};

#[derive(Clone, PartialEq)]
pub enum Screen {
    Setup,
    Home,
    Mods,
    Settings,
    /// A message with one OK button (back to Home); `then_close` = close the launcher after it.
    Note { title: String, body: String, then_close: bool },
}

pub struct Gm {
    pub screen: Screen,
    /// Game Mode (close after Play) vs the desktop setup wizard.
    pub game_mode: bool,
    /// Focus the first row on the next frame (screen change / first pad event with nothing focused).
    pub focus_first: bool,
    /// Left / Right from the pad on the focused row (-1 / +1), consumed by Settings.
    pub lr: i32,
    /// Close the launcher at this time (after "Starting…").
    pub close_at: Option<Instant>,
    pub setup_log: Vec<String>,
}

impl Gm {
    pub fn new(screen: Screen, game_mode: bool) -> Self {
        Gm { screen, game_mode, focus_first: true, lr: 0, close_at: None, setup_log: Vec::new() }
    }
    fn go(&mut self, s: Screen) {
        self.screen = s;
        self.focus_first = true;
    }
}

const GOLD: egui::Color32 = egui::Color32::from_rgb(243, 214, 140);
const TEXT: egui::Color32 = egui::Color32::from_rgb(232, 230, 240);
const DIM: egui::Color32 = egui::Color32::from_rgb(160, 156, 180);
const OK: egui::Color32 = egui::Color32::from_rgb(120, 200, 120);
const WARN: egui::Color32 = egui::Color32::from_rgb(230, 160, 70);
const BG: egui::Color32 = egui::Color32::from_rgb(20, 18, 40);

/// The mods on / off switch in `oss_mods.cfg`: `oss.enabled.<id> = false` (absent = on).
pub const MOD_ENABLED_PREFIX: &str = "oss.enabled.";

/// One Settings row: an `oss_loader.cfg` key and its choices `(shown, stored)`; the first matching the file's
/// value is current (else `default`).
struct Opt {
    label: &'static str,
    key: &'static str,
    values: &'static [(&'static str, &'static str)],
    default: &'static str,
}

/// The handheld settings (the rest stay in the desktop launcher).  `scaling` is special: see [`scaling_get`].
const OPTS: &[Opt] = &[
    Opt { label: "Display", key: "ddraw_takeover", values: &[("borderless", "1"), ("windowed", "2"), ("off (the game's own)", "0")], default: "0" },
    Opt { label: "Scaling", key: SCALING_KEY, values: &[("sharp", "sharp"), ("pixel", "pixel"), ("smooth", "smooth")], default: "pixel" },
    Opt { label: "Aspect ratio", key: "aspect", values: &[("4:3", "4:3"), ("16:10", "16:10"), ("16:9", "16:9"), ("auto", "auto")], default: "auto" },
    Opt { label: "Frame rate", key: "fps", values: &[("60", "60"), ("auto (the screen's)", "auto")], default: "60" },
    Opt { label: "VSync", key: "vsync", values: &[("on", "1"), ("off", "0")], default: "1" },
    Opt { label: "Music fix (Proton)", key: "bgmfix", values: &[("auto", "auto"), ("on", "on"), ("off", "off")], default: "auto" },
];

/// Scaling: `ddraw_filter` = sharp / pixel / smooth, mirrored into the loader's `ddraw_integer` (pixel = 1).
const SCALING_KEY: &str = "ddraw_filter";

fn scaling_get(kv: &KvFile) -> String {
    match kv.get(SCALING_KEY) {
        Some(v) if ["sharp", "pixel", "smooth"].contains(&v) => v.to_owned(),
        _ => match kv.get("ddraw_integer").map(|v| v.trim()) {
            Some("0") | Some("false") | Some("off") => "sharp".into(),
            _ => "pixel".into(), // the loader's default: ddraw_integer=1
        },
    }
}

fn opt_get(o: &Opt, kv: &KvFile) -> String {
    if o.key == SCALING_KEY {
        return scaling_get(kv);
    }
    kv.get(o.key).map(|v| v.trim().to_owned()).unwrap_or_else(|| o.default.to_owned())
}

fn opt_set(o: &Opt, kv: &mut KvFile, stored: &str) {
    kv.set(o.key, stored);
    if o.key == SCALING_KEY {
        kv.set("ddraw_integer", if stored == "pixel" { "1" } else { "0" });
    }
}

/// A big full-width row button.
fn row(ui: &mut egui::Ui, text: &str, sub: Option<&str>, accent: bool) -> egui::Response {
    let mut job = egui::text::LayoutJob::default();
    job.append(text, 0.0, egui::TextFormat { font_id: egui::FontId::proportional(26.0), color: if accent { GOLD } else { TEXT }, ..Default::default() });
    if let Some(s) = sub {
        job.append(&format!("   {s}"), 0.0, egui::TextFormat { font_id: egui::FontId::proportional(18.0), color: DIM, ..Default::default() });
    }
    let fill = if accent { egui::Color32::from_rgb(64, 44, 96) } else { egui::Color32::from_rgb(38, 34, 64) };
    let r = ui.add_sized([ui.available_width(), 54.0], egui::Button::new(job).fill(fill).corner_radius(10.0));
    if ui.memory(|m| m.has_focus(r.id)) {
        // the controller's cursor (egui's own focus; Response::has_focus also needs OS window focus): a gold frame on the focused row
        ui.painter().rect_stroke(r.rect.expand(2.0), 12.0_f32, egui::Stroke::new(3.0_f32, GOLD), egui::StrokeKind::Outside);
    }
    r
}

impl App {
    /// Map a pad event: directions → arrow keys (egui moves focus with them), A → Enter (activates the focused
    /// widget), B → back; Left / Right go to the focused setting on the Settings screen.
    pub(crate) fn gm_pad_events(&mut self, raw: &mut egui::RawInput) {
        let mut evs: Vec<Pad> = self.pad_rx.as_ref().map(|rx| rx.try_iter().collect()).unwrap_or_default();
        let Some(gm) = self.gm.as_mut() else { return };
        // the keyboard speaks the same language: Escape / Backspace = B; Left / Right change a setting
        raw.events.retain(|e| match e {
            egui::Event::Key { key: egui::Key::Escape | egui::Key::Backspace, pressed, .. } => {
                if *pressed {
                    evs.push(Pad::B);
                }
                false
            }
            egui::Event::Key { key: k @ (egui::Key::ArrowLeft | egui::Key::ArrowRight), pressed, .. } if gm.screen == Screen::Settings => {
                if *pressed {
                    gm.lr = if *k == egui::Key::ArrowLeft { -1 } else { 1 };
                }
                false
            }
            _ => true,
        });
        for p in evs {
            let key = match p {
                Pad::Up => Some(egui::Key::ArrowUp),
                Pad::Down => Some(egui::Key::ArrowDown),
                Pad::Left | Pad::Right if gm.screen == Screen::Settings => {
                    gm.lr = if p == Pad::Left { -1 } else { 1 };
                    None
                }
                Pad::Left => Some(egui::Key::ArrowLeft),
                Pad::Right => Some(egui::Key::ArrowRight),
                Pad::A | Pad::Start => Some(egui::Key::Enter),
                Pad::B => {
                    match gm.screen {
                        Screen::Mods | Screen::Settings | Screen::Note { .. } => gm.go(Screen::Home),
                        _ => {}
                    }
                    None
                }
                _ => None,
            };
            if let Some(k) = key {
                for pressed in [true, false] {
                    raw.events.push(egui::Event::Key { key: k, physical_key: None, pressed, repeat: false, modifiers: Default::default() });
                }
            }
        }
    }

    pub(crate) fn render_gamemode(&mut self, ctx: &egui::Context) {
        // Game Mode: lay out for 1280×800 and scale to the screen (the Deck's Xwayland reports scale 2, which
        // would draw everything twice as big; a docked 4K TV gets proportionally bigger text)
        if self.gm.as_ref().is_some_and(|g| g.game_mode) {
            let native = ctx.native_pixels_per_point().unwrap_or(1.0);
            let px = ctx.screen_rect().size() * ctx.pixels_per_point();
            let want = (px.x / 1280.0).min(px.y / 800.0).max(0.5);
            let zoom = want / native;
            if (ctx.zoom_factor() - zoom).abs() > 0.01 {
                ctx.set_zoom_factor(zoom);
            }
        }
        if let Some(t) = self.gm.as_ref().and_then(|g| g.close_at) {
            if Instant::now() >= t {
                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
            }
            ctx.request_repaint_after(Duration::from_millis(100));
        }
        self.poll_bgm(ctx);
        let screen = self.gm.as_ref().map(|g| g.screen.clone()).unwrap_or(Screen::Home);
        // a screen change drops the old focus; whenever nothing has focus, the screen's first row takes it
        if self.gm.as_mut().is_some_and(|g| std::mem::take(&mut g.focus_first)) {
            ctx.memory_mut(|m| {
                if let Some(id) = m.focused() {
                    m.surrender_focus(id);
                }
            });
        }
        let focus_first = ctx.memory(|m| m.focused().is_none());
        if focus_first {
            ctx.request_repaint(); // the focus lands next frame: draw it
        }
        egui::TopBottomPanel::bottom("gm_hint").frame(egui::Frame::new().fill(BG).inner_margin(10.0)).show(ctx, |ui| {
            ui.horizontal(|ui| {
                ui.label(egui::RichText::new("A  select     B  back     ✚  move     ◀ ▶  change").size(17.0).color(DIM));
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    let s = self.bgm_job.as_ref().map(|j| j.progress()).unwrap_or_else(|| self.status.clone());
                    ui.add(egui::Label::new(egui::RichText::new(s).size(15.0).color(DIM)).truncate());
                });
            });
        });
        egui::CentralPanel::default().frame(egui::Frame::new().fill(BG).inner_margin(egui::Margin::symmetric(60, 24))).show(ctx, |ui| {
            ui.label(egui::RichText::new("Fortune Summoners Mods").size(38.0).color(GOLD).strong());
            ui.add_space(4.0);
            match screen {
                Screen::Setup => self.gm_setup(ui, focus_first),
                Screen::Home => self.gm_home(ui, ctx, focus_first),
                Screen::Mods => self.gm_mods(ui, focus_first),
                Screen::Settings => self.gm_settings(ui, focus_first),
                Screen::Note { title, body, then_close } => {
                    ui.label(egui::RichText::new(title).size(28.0).color(TEXT));
                    ui.add_space(8.0);
                    ui.label(egui::RichText::new(body).size(20.0).color(TEXT));
                    ui.add_space(20.0);
                    let r = row(ui, "OK", None, true);
                    if focus_first {
                        r.request_focus();
                    }
                    if r.clicked() {
                        if then_close {
                            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
                        } else if let Some(g) = self.gm.as_mut() {
                            g.go(Screen::Home);
                        }
                    }
                }
            }
        });
    }

    /// A finished background music build: its result lines go to the setup log (or a status line).
    fn poll_bgm(&mut self, ctx: &egui::Context) {
        let Some(job) = &self.bgm_job else { return };
        ctx.request_repaint_after(Duration::from_millis(200));
        let Some(lines) = job.finished() else { return };
        self.bgm_job = None;
        self.bgm_have = None;
        self.status = lines.iter().find(|l| !l.starts_with('✓')).cloned().unwrap_or_else(|| "music fix: done".into());
        if let Some(g) = self.gm.as_mut() {
            if !g.setup_log.is_empty() {
                g.setup_log.retain(|l| !l.starts_with("… music fix"));
                g.setup_log.extend(lines);
            }
        }
    }

    /// The game folders this screen acts on: every installed Steam app (Linux), else the chosen game dir.
    pub(crate) fn game_dirs(&self) -> Vec<(String, GameDir)> {
        if !self.steam_apps.is_empty() {
            return self.steam_apps.iter().map(|a| (a.game.name.to_owned(), GameDir::new(a.dir.clone()))).collect();
        }
        self.game.iter().map(|g| ("game".to_owned(), g.clone())).collect()
    }

    fn app_installed(&self, game: steam::Game) -> Option<&steam::AppInstall> {
        self.steam_apps.iter().find(|a| a.game == game)
    }

    fn gm_state_line(&self) -> (String, egui::Color32) {
        let Some(g) = &self.game else { return ("Fortune Summoners not found in your Steam libraries".into(), WARN) };
        let on = self.installed.iter().filter(|m| self.mod_enabled(&m.id)).count();
        match self.proxy {
            Some(ProxyState::Disabled) => ("Stock game: the loader is off".into(), WARN),
            Some(ProxyState::Installed) | Some(ProxyState::Outdated) | Some(ProxyState::NeedsRepair) => match platform::prefix_state(g) {
                PrefixState::NoPrefix => ("Modded — start the game once from Steam first (Proton sets up on the first start)".into(), WARN),
                _ => (format!("Modded — {on} of {} mods on", self.installed.len()), OK),
            },
            _ => ("Loader not installed — Play installs it".into(), WARN),
        }
    }

    pub(crate) fn mod_enabled(&self, id: &str) -> bool {
        !matches!(self.mods_cfg.get(&format!("{MOD_ENABLED_PREFIX}{id}")), Some("false") | Some("0") | Some("off") | Some("no"))
    }

    fn gm_home(&mut self, ui: &mut egui::Ui, ctx: &egui::Context, focus_first: bool) {
        let (line, col) = self.gm_state_line();
        ui.label(egui::RichText::new(line).size(20.0).color(col));
        if let Some(p) = self.game.as_ref().and_then(platform::proton_line) {
            ui.label(egui::RichText::new(p).size(15.0).color(DIM));
        }
        ui.add_space(10.0);
        let stock = self.proxy == Some(ProxyState::Disabled);
        let updates = self.update_count();
        let on = self.installed.iter().filter(|m| self.mod_enabled(&m.id)).count();
        let mods_sub = format!("{on} of {} on", self.installed.len());
        let upd_sub = if self.fetch_rx.is_some() { "checking…".to_string() } else if updates > 0 { format!("{updates} available") } else { "up to date".to_string() };
        let back_on = if stock { "  ·  turns the loader back on" } else { "" };
        let se = self.app_installed(steam::SE).cloned().or_else(|| (self.steam_apps.is_empty() && self.game.is_some()).then(|| steam::AppInstall {
            game: steam::SE,
            dir: self.game.as_ref().unwrap().root.clone(),
            library: PathBuf::new(),
        }));
        let classic = self.app_installed(steam::CLASSIC).cloned();
        let mut first = true;
        let mut focus = |r: &egui::Response| {
            if focus_first && first {
                r.request_focus();
            }
            first = false;
        };
        let mut play: Option<(Option<steam::AppInstall>, &str)> = None;
        if let Some(a) = &se {
            let en = row(ui, "▶  Play English", Some(&format!("Special Edition, with mods — pick “English” in Steam's prompt{back_on}")), true);
            focus(&en);
            let jp = row(ui, "▶  Play Japanese", Some(&format!("Special Edition, with mods — pick “Japanese”{back_on}")), true);
            if en.clicked() {
                play = Some((Some(a.clone()), "English"));
            }
            if jp.clicked() {
                play = Some((Some(a.clone()), "Japanese"));
            }
        }
        if let Some(a) = &classic {
            let r = row(ui, "▶  Play the 2012 edition", Some(&format!("with mods{back_on}  ·  {}", platform::CLASSIC_PAD_NOTE)), se.is_none());
            focus(&r);
            if r.clicked() {
                play = Some((Some(a.clone()), "2012"));
            }
        }
        let play_stock = row(ui, "Play stock (no mods)", Some("if something broke"), false);
        focus(&play_stock);
        let mods = row(ui, "Mods", Some(&mods_sub), false);
        let settings = row(ui, "Settings", Some("display, scaling, aspect, frame rate, music fix…"), false);
        let update = row(ui, "Update mods", Some(&upd_sub), false);
        let quit = row(ui, "Quit", None, false);
        ui.add_space(8.0);
        ui.label(
            egui::RichText::new("Your choice sticks: the game's own tile in the library starts the same way (modded or stock).")
                .size(16.0)
                .color(DIM),
        );
        if let Some((app, which)) = play {
            self.gm_play(ctx, app, which);
        }
        if play_stock.clicked() {
            self.gm_play(ctx, None, "stock");
        }
        if mods.clicked() {
            self.gm.as_mut().unwrap().go(Screen::Mods);
        }
        if settings.clicked() {
            self.gm.as_mut().unwrap().go(Screen::Settings);
        }
        if update.clicked() {
            self.gm_update();
        }
        if quit.clicked() {
            ctx.send_viewport_cmd(egui::ViewportCommand::Close);
        }
    }

    fn note(&mut self, title: &str, body: String, then_close: bool) {
        if let Some(g) = self.gm.as_mut() {
            g.go(Screen::Note { title: title.into(), body, then_close });
        }
    }

    fn installer_for(&self, g: &GameDir) -> Option<ProxyInstaller> {
        let loader = platform::loader_dll().or_else(|| Some(PathBuf::from(&self.loader_dll)).filter(|p| p.is_file()))?;
        Some(ProxyInstaller::new(loader, platform::system_version_dll(Some(g))))
    }

    /// Play modded (`app`) / stock (`None`: the loader parked in every game folder, the first app started).
    fn gm_play(&mut self, ctx: &egui::Context, app: Option<steam::AppInstall>, which: &str) {
        let stock = app.is_none();
        let target = app.or_else(|| self.steam_apps.first().cloned());
        let g = match &target {
            Some(a) if !a.library.as_os_str().is_empty() => GameDir::new(a.dir.clone()),
            _ => match self.game.clone() {
                Some(g) => g,
                None => return self.note("Fortune Summoners not found", "Install it in Steam (any library, SD card too), then open Fortune Summoners Mods again.".into(), false),
            },
        };
        if steam::game_running() {
            return self.note("The game is running", "Quit it first.".into(), false);
        }
        let r: anyhow::Result<()> = if stock {
            self.game_dirs().iter().try_for_each(|(_, d)| ProxyInstaller::new(PathBuf::from(&self.loader_dll), PathBuf::new()).set_stock(d, true))
        } else {
            match self.installer_for(&g) {
                Some(pi) => pi.install(&g).map(|_| ()).and_then(|_| platform::ensure_override(&g).map(|_| ())),
                None => Err(anyhow::anyhow!("this launcher build carries no loader (version.dll)")),
            }
        };
        self.proxy = self.detect_proxy();
        if let Err(e) = r {
            return self.note("Couldn't prepare the game", format!("{e:#}"), false);
        }
        let first_run = !stock && platform::prefix_state(&g) == PrefixState::NoPrefix;
        let exe = if which == "Japanese" || which == "2012" { "sotes.exe" } else { "sotes_en.exe" };
        match platform::launch(&g, exe) {
            Ok(msg) => {
                platform::log(&format!("play ({which}): {msg}"));
                self.status = msg;
                if first_run {
                    let close = self.gm.as_ref().is_some_and(|x| x.game_mode);
                    return self.note(
                        "First start on this device",
                        "Proton is setting the game up, so this first run has no mods.\nQuit the game, then press Play here again: the mods load from then on.".into(),
                        close,
                    );
                }
                if let Some(gm) = self.gm.as_mut() {
                    if gm.game_mode {
                        gm.close_at = Some(Instant::now() + Duration::from_millis(1500));
                    }
                }
                self.status = if stock { "starting the stock game…".into() } else { format!("starting Fortune Summoners ({which}) with mods…") };
                ctx.request_repaint();
            }
            Err(e) => self.note("Couldn't start the game", format!("{e:#}"), false),
        }
    }

    fn update_count(&self) -> usize {
        self.installed.iter().filter(|m| self.latest_available(&m.id).is_some_and(|v| crate::newer(&v, &m.version))).count()
    }

    /// Run `f` with each game folder loaded as the current game (the current one restored after).
    pub(crate) fn for_each_game(&mut self, mut f: impl FnMut(&mut Self, &str)) {
        let keep = self.game_path.clone();
        let keep_exe = self.game_exe.clone();
        for (label, g) in self.game_dirs() {
            self.game_path = platform::path_str(&g.root);
            self.use_game_dir();
            if self.game.is_some() {
                f(self, &label);
            }
        }
        self.game_path = keep;
        self.game_exe = keep_exe;
        if !self.game_path.is_empty() {
            self.use_game_dir();
        }
    }

    fn gm_update(&mut self) {
        if self.fetch_rx.is_some() {
            self.status = "still checking the mod list…".into();
            return;
        }
        let mut done = Vec::new();
        self.for_each_game(|app, label| {
            let todo: Vec<(String, String)> = app
                .installed
                .iter()
                .filter_map(|m| app.latest_available(&m.id).filter(|v| crate::newer(v, &m.version)).map(|v| (m.id.clone(), v)))
                .collect();
            for (id, v) in &todo {
                app.do_install(id, v, Default::default());
                done.push(format!("{label}: {id} → {v}: {}", app.status));
            }
        });
        if done.is_empty() {
            return self.note("Up to date", "Every installed mod is at its latest version.".into(), false);
        }
        self.note("Updated", done.join("\n"), false);
    }

    /// Apply one cfg change to the other game folders too (the same player: same settings everywhere).
    fn sync_key(&self, file: fn(&GameDir) -> PathBuf, key: &str, val: Option<&str>, mods_file: bool) {
        let cur = self.game.as_ref().map(|g| g.root.clone());
        for (_, d) in self.game_dirs() {
            if Some(&d.root) == cur.as_ref() || (!mods_file && platform::is_classic(&d) && platform::CLASSIC_NO_KEYS.contains(&key)) {
                continue;
            }
            let p = file(&d);
            let mut kv = KvFile::load(&p).unwrap_or_default();
            match val {
                Some(v) => kv.set(key, v),
                None => {
                    kv.remove(key);
                }
            }
            let r = if mods_file { kv.write_oss_mods(&p) } else { kv.write_oss_loader(&p) };
            if let Err(e) = r {
                platform::log(&format!("sync {key} to {}: {e}", p.display()));
            }
        }
    }

    fn gm_mods(&mut self, ui: &mut egui::Ui, focus_first: bool) {
        ui.label(egui::RichText::new("Mods — A turns one on / off (applies at the next start)").size(20.0).color(TEXT));
        ui.add_space(10.0);
        let rows: Vec<(String, String, String)> = self
            .installed
            .iter()
            .map(|m| (m.id.clone(), m.manifest.as_ref().map(|x| x.name.clone()).unwrap_or_else(|| m.id.clone()), m.version.clone()))
            .collect();
        let mut flip: Option<String> = None;
        let mut back_clicked = false;
        egui::ScrollArea::vertical().show(ui, |ui| {
            for (i, (id, name, ver)) in rows.iter().enumerate() {
                let on = self.mod_enabled(id);
                let label = format!("{}  {name}", if on { "●" } else { "○" });
                let r = row(ui, &label, Some(&format!("v{ver}  {}", if on { "on" } else { "off" })), on);
                if focus_first && i == 0 {
                    r.request_focus();
                }
                if ui.memory(|m| m.has_focus(r.id)) {
                    r.scroll_to_me(None);
                }
                if r.clicked() {
                    flip = Some(id.clone());
                }
            }
            let back = row(ui, "Back", None, false);
            if focus_first && rows.is_empty() {
                back.request_focus();
            }
            back_clicked = back.clicked();
        });
        if back_clicked {
            self.gm.as_mut().unwrap().go(Screen::Home);
        }
        if let Some(id) = flip {
            let key = format!("{MOD_ENABLED_PREFIX}{id}");
            let val = if self.mod_enabled(&id) {
                self.mods_cfg.set(&key, "false");
                Some("false")
            } else {
                self.mods_cfg.remove(&key);
                None
            };
            self.save_mods_cfg();
            self.sync_key(GameDir::oss_mods_cfg, &key, val, true);
        }
    }

    fn gm_settings(&mut self, ui: &mut egui::Ui, focus_first: bool) {
        ui.label(egui::RichText::new("Settings — ◀ ▶ or A to change (applies at the next start)").size(20.0).color(TEXT));
        // the display mod defers to oss_loader.cfg unless the player set its own rows
        if self.mods_cfg.iter().any(|(k, v)| k.starts_with("display.") && !v.trim().is_empty()) {
            ui.label(egui::RichText::new("Display Settings (the mod's page in the game's Options) has its own values set: those win over the rows here.").size(15.0).color(DIM));
        }
        ui.add_space(8.0);
        let lr = self.gm.as_mut().map(|g| std::mem::take(&mut g.lr)).unwrap_or(0);
        let mut changed: Vec<(&'static str, String)> = Vec::new();
        let mut rebuild = false;
        let mut renderer_msg: Option<String> = None;
        let mut back_clicked = false;
        if self.bgm_have.is_none() && self.bgm_job.is_none() {
            self.bgm_have = Some(self.game.as_ref().and_then(platform::bgm_status)); // reads the game's DLLs: once
        }
        let bgm_have = self.bgm_have.flatten();
        // aspect / fps do nothing on the 2012 edition: hidden when it is the only one
        let dirs = self.game_dirs();
        let only_classic = !dirs.is_empty() && dirs.iter().all(|(_, g)| platform::is_classic(g));
        egui::ScrollArea::vertical().show(ui, |ui| {
            for (i, o) in OPTS.iter().filter(|o| !(only_classic && platform::CLASSIC_NO_KEYS.contains(&o.key))).enumerate() {
                let cur = opt_get(o, &self.loader_cfg);
                let at = o.values.iter().position(|(_, s)| *s == cur);
                let shown = at.map(|a| o.values[a].0.to_owned()).unwrap_or_else(|| cur.clone());
                let r = row(ui, &format!("{}   ◀ {shown} ▶", o.label), None, false);
                if focus_first && i == 0 {
                    r.request_focus();
                }
                let focused = ui.memory(|m| m.has_focus(r.id));
                if focused {
                    r.scroll_to_me(None);
                }
                let step = if r.clicked() { 1 } else if focused { lr } else { 0 };
                if step != 0 {
                    let n = o.values.len() as i32;
                    let next = o.values[((at.map_or(-1, |a| a as i32) + step).rem_euclid(n)) as usize].1;
                    opt_set(o, &mut self.loader_cfg, next);
                    changed.push((o.key, next.to_owned()));
                    if o.key == SCALING_KEY {
                        changed.push(("ddraw_integer", (if next == "pixel" { "1" } else { "0" }).to_owned()));
                    }
                }
            }
            // Wine's DirectDraw renderer (user.reg, not oss_loader.cfg): software = lighter (the loader presents via DXVK)
            let dirs_r: Vec<GameDir> = self.game_dirs().into_iter().map(|(_, g)| g).filter(|g| platform::no3d_state(g).is_some()).collect();
            if let Some(first) = dirs_r.first() {
                let sw = platform::no3d_state(first) == Some(true);
                let r = row(ui, &format!("DirectDraw renderer   ◀ {} ▶", if sw { "software (lighter)" } else { "wined3d" }), None, false);
                let focused = ui.memory(|m| m.has_focus(r.id));
                if focused {
                    r.scroll_to_me(None);
                }
                if r.clicked() || (focused && lr != 0) {
                    let mut msg = format!("DirectDraw renderer: {}", if sw { "wined3d" } else { "software" });
                    for g in &dirs_r {
                        if let Err(e) = platform::set_no3d(g, !sw) {
                            msg = format!("{e:#}");
                        }
                    }
                    renderer_msg = Some(msg);
                }
            }
            let busy = self.bgm_job.is_some();
            let sub = match (busy, bgm_have) {
                (true, _) => "working…".to_string(),
                (_, Some((have, total))) => format!("{have} of {total} tracks converted — redo them all (about a minute)"),
                _ => String::new(),
            };
            let r = ui.add_enabled_ui(!busy, |ui| row(ui, "Rebuild music", Some(&sub), false)).inner;
            rebuild = r.clicked();
            back_clicked = row(ui, "Back", None, false).clicked();
        });
        if back_clicked {
            self.gm.as_mut().unwrap().go(Screen::Home);
        }
        if !changed.is_empty() {
            self.save_loader_cfg();
            for (k, v) in &changed {
                self.sync_key(GameDir::oss_loader_cfg, k, Some(v), false);
            }
        }
        if let Some(m) = renderer_msg {
            platform::log(&m);
            self.status = m;
        }
        if rebuild {
            let dirs = self.game_dirs().into_iter().map(|(l, g)| (l, g.root)).collect();
            self.bgm_job = Some(platform::start_bgm(dirs, true));
        }
    }

    /// First run (the downloaded binary double-clicked): one button does the whole install.
    fn gm_setup(&mut self, ui: &mut egui::Ui, focus_first: bool) {
        let found: Vec<String> = self.game_dirs().iter().map(|(l, g)| format!("{l}: {}", g.root.display())).collect();
        let log = self.gm.as_ref().map(|g| g.setup_log.clone()).unwrap_or_default();
        if !log.is_empty() {
            egui::ScrollArea::vertical().max_height(ui.available_height() - 140.0).show(ui, |ui| {
                for l in &log {
                    let col = if l.starts_with('✗') { WARN } else { TEXT };
                    ui.label(egui::RichText::new(l).size(18.0).color(col));
                }
                if let Some(j) = &self.bgm_job {
                    ui.label(egui::RichText::new(j.progress()).size(18.0).color(GOLD));
                }
            });
            ui.add_space(12.0);
            let close = row(ui, "Close", None, true);
            if focus_first {
                close.request_focus();
            }
            let full = row(ui, "Open the full launcher", Some("all mods, every setting"), false);
            if close.clicked() {
                ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
            }
            if full.clicked() {
                self.gm = None;
            }
            return;
        }
        if found.is_empty() {
            ui.label(egui::RichText::new("Fortune Summoners wasn't found in your Steam libraries. Install it in Steam first.").size(19.0).color(WARN));
        }
        for f in &found {
            ui.label(egui::RichText::new(format!("Found {f}")).size(19.0).color(OK));
        }
        ui.add_space(6.0);
        for l in [
            "This installs the mod loader and the mods, converts the game's music for Proton,",
            "sets handheld display defaults, and adds “Fortune Summoners Mods” to Steam —",
            "open it in Game Mode to play with mods, switch mods, change settings or play stock.",
        ] {
            ui.label(egui::RichText::new(l).size(19.0).color(TEXT));
        }
        ui.add_space(16.0);
        let busy = self.fetch_rx.is_some();
        let go = ui
            .add_enabled_ui(!found.is_empty() && !busy, |ui| row(ui, if busy { "Loading the mod list…" } else { "Install Fortune Summoners Mods" }, None, true))
            .inner;
        if focus_first {
            go.request_focus();
        }
        let skip = row(ui, "Skip — open the full launcher", None, false);
        if go.clicked() {
            let log = self.run_setup(false);
            if let Some(g) = self.gm.as_mut() {
                g.setup_log = log;
                g.focus_first = true;
            }
        }
        if skip.clicked() {
            self.gm = None;
        }
    }

    /// The whole install, step by step; each line reports one step.  `cli` = the music conversion runs here with
    /// its progress on stdout (else on a thread, shown on the setup screen).
    pub(crate) fn run_setup(&mut self, cli: bool) -> Vec<String> {
        let log = self.run_setup_steps(cli);
        for l in &log {
            platform::log(&format!("setup: {l}"));
        }
        log
    }

    fn run_setup_steps(&mut self, cli: bool) -> Vec<String> {
        let mut log: Vec<String> = Vec::new();
        let say = |log: &mut Vec<String>, l: String| {
            if cli {
                println!("{l}");
            }
            log.push(l);
        };
        let dirs = self.game_dirs();
        if dirs.is_empty() {
            say(&mut log, "✗ Fortune Summoners not found (install it in Steam: the Special Edition or the 2012 edition)".into());
            return log;
        }
        if steam::game_running() {
            say(&mut log, "✗ the game is running — quit it and try again".into());
            return log;
        }
        let Some(loader) = platform::loader_dll() else {
            say(&mut log, "✗ this launcher build carries no loader (version.dll)".into());
            return log;
        };
        // the mods every game gets: each source's released mods, minus the skip list and those needing a user file
        let mut defaults: Vec<String> = Vec::new();
        for reg in self.catalog.iter().filter_map(|s| s.result.as_ref().ok()) {
            for m in &reg.mods {
                let Some(v) = m.latest() else { continue };
                let user_file = v.files.iter().any(|f| matches!(f, sml_core::registry::FileSpec::UserSupplied { .. }));
                if !user_file && !platform::SETUP_SKIP_MODS.contains(&m.id.as_str()) && !defaults.contains(&m.id) {
                    defaults.push(m.id.clone());
                }
            }
        }
        if self.catalog.iter().all(|s| s.result.is_err()) {
            let why = self.catalog.iter().filter_map(|s| s.result.as_ref().err()).next().cloned().unwrap_or_else(|| "no source".into());
            say(&mut log, format!("✗ the mod list couldn't be loaded ({why}) — the loader is set up, mods later from Update mods"));
        }
        let mut bgm_dirs: Vec<(String, PathBuf)> = Vec::new();
        for (label, g) in dirs {
            let classic = platform::is_classic(&g);
            // 1. loader + realver
            let src = platform::system_version_dll(Some(&g));
            let had_realver = g.realver_dll().is_file();
            match ProxyInstaller::new(&loader, &src).install(&g) {
                Ok(_) => say(
                    &mut log,
                    if had_realver {
                        format!("✓ {label}: mod loader installed ({})", g.version_dll().display())
                    } else {
                        format!("✓ {label}: mod loader installed, realver.dll from {}", src.display())
                    },
                ),
                Err(e) => {
                    say(&mut log, format!("✗ {label}: loader: {e:#}"));
                    continue;
                }
            }
            // 2. Proton override
            match platform::ensure_override(&g) {
                Ok(PrefixState::On) => {
                    say(&mut log, format!("✓ {label}: Proton told to load the mod loader (user.reg)"));
                    match platform::set_no3d(&g, true) {
                        Ok(Some(_)) => say(&mut log, format!("✓ {label}: Wine's software DirectDraw (renderer=no3d: lighter; Settings → DirectDraw renderer)")),
                        Ok(None) => {}
                        Err(e) => say(&mut log, format!("✗ {label}: DirectDraw renderer: {e:#}")),
                    }
                }
                Ok(PrefixState::NoPrefix) => {
                    say(&mut log, format!("! {label}: start the game once from Steam (Proton sets up on the first start), then use Fortune Summoners Mods"))
                }
                Ok(_) => {}
                Err(e) => say(&mut log, format!("✗ {label}: Proton override: {e:#}")),
            }
            // 3. music (the CLI converts here; the GUI on a thread after this loop)
            if cli {
                let line = std::sync::Mutex::new(String::new());
                for l in platform::build_bgm(&[(label.clone(), g.root.clone())], false, &line, true) {
                    say(&mut log, l);
                }
            } else {
                bgm_dirs.push((label.clone(), g.root.clone()));
            }
            // 4. default loader settings
            match platform::write_default_cfg(&g) {
                Ok(true) if classic => say(&mut log, format!("✓ {label}: handheld settings (borderless, sharp scaling)")),
                Ok(true) => say(&mut log, format!("✓ {label}: handheld settings (borderless, sharp scaling, 16:10, frame rate auto)")),
                Ok(false) => {}
                Err(e) => say(&mut log, format!("✗ {label}: oss_loader.cfg: {e:#}")),
            }
            // 5. default mods (never a downgrade)
            self.game_path = platform::path_str(&g.root);
            self.use_game_dir();
            for id in defaults.iter().filter(|id| !classic || platform::CLASSIC_MODS.contains(&id.as_str())) {
                let have = self.manifest.get(id).map(|m| m.version.clone());
                let latest = self.latest_available(id);
                if let Some(h) = &have {
                    if !latest.as_deref().is_some_and(|l| crate::newer(l, h)) {
                        continue; // installed, nothing newer
                    }
                }
                self.do_install(id, latest.as_deref().unwrap_or(""), Default::default());
                let now = self.manifest.get(id).map(|m| m.version.clone());
                say(
                    &mut log,
                    match (&have, &now) {
                        (_, Some(v)) if now != have => format!("✓ {label}: {id} {v}"),
                        _ => format!("✗ {label}: {id}: {}", self.status),
                    },
                );
            }
            if classic {
                say(&mut log, format!("! {}", platform::CLASSIC_PAD_NOTE_LONG));
            }
        }
        if let Some((_, g)) = self.game_dirs().first() {
            self.game_path = platform::path_str(&g.root);
            self.use_game_dir();
        }
        match platform::self_install() {
            Ok(p) => say(&mut log, format!("✓ launcher installed ({})", p.display())),
            Err(e) => say(&mut log, format!("✗ launcher copy: {e:#}")),
        }
        match platform::add_desktop_entry() {
            Ok(Some(p)) => say(&mut log, format!("✓ menu entry “{}” ({})", platform::SHORTCUT_NAME, p.display())),
            Ok(None) => {}
            Err(e) => say(&mut log, format!("✗ menu entry: {e:#}")),
        }
        match platform::add_steam_shortcut() {
            Ok((user, id)) => say(
                &mut log,
                if platform::on_deck() {
                    format!("✓ added to Steam — Return to Gaming Mode: “{}” is in your library (Non-Steam)", platform::SHORTCUT_NAME)
                } else {
                    format!("✓ added to Steam as “{}” (shortcut {id}, {}; shows after Steam restarts)", platform::SHORTCUT_NAME, user.display())
                },
            ),
            Err(e) => say(&mut log, format!("✗ Steam shortcut: {e:#}")),
        }
        if !bgm_dirs.is_empty() {
            self.bgm_job = Some(platform::start_bgm(bgm_dirs, false));
            log.push("… music fix: converting the game's music in the background".into());
        }
        log
    }
}

/// The setup screen opens when the downloaded copy (not the installed one) starts on Linux: a first install, or
/// a newer download that refreshes the loader and the launcher.  "Skip" opens the full launcher.
pub fn needs_setup() -> bool {
    !cfg!(windows) && !platform::running_installed()
}

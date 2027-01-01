
use crate::extras::{self, Extras, Smoke};
use crate::install::{self, Look, Say};
use crate::{run, Job};
use eframe::egui::{self, Color32, RichText};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{channel, Receiver};
use std::time::{Duration, Instant};

pub const RED: Color32 = Color32::from_rgb(178, 34, 28);
const GOOD: Color32 = Color32::from_rgb(120, 190, 110);
pub const SOSO: Color32 = Color32::from_rgb(230, 175, 80);

enum Msg {
    Say(Say),
    End(Result<(), String>),
}

#[derive(Default)]
struct Mod {
    on: bool,
    path: String,
    mine: bool,
}
impl Mod {
    fn found(&mut self, p: &Option<PathBuf>, tick: bool) {
        if let (Some(p), false) = (p, self.mine) {
            let p = p.display().to_string();
            if self.path != p {
                self.path = p;
                self.on |= tick;
            }
        }
    }
    fn file(&self) -> Option<PathBuf> {
        let p = self.path.trim().trim_matches('"');
        (!p.is_empty()).then(|| PathBuf::from(p)).filter(|p| p.exists())
    }
    fn field(&mut self, ui: &mut egui::Ui, busy: bool, name: &str, url: &str) {
        ui.horizontal(|ui| {
            ui.add_space(18.0);
            if ui.add_enabled(!busy, egui::Button::new("Open its page")).clicked() {
                open(url);
            }
            let w = (ui.available_width() - 90.0).max(120.0);
            let e = egui::TextEdit::singleline(&mut self.path).hint_text("the downloaded file: found by itself, or choose it").desired_width(w);
            if ui.add_enabled(!busy, e).changed() {
                self.mine = true;
            }
            if ui.add_enabled(!busy, egui::Button::new("Browse...")).clicked() {
                let mut d = rfd::FileDialog::new().set_title(format!("{name}: the file you downloaded")).add_filter("Downloads", &["zip", "7z", "rar"]);
                if let Some(at) = self.file().as_deref().and_then(Path::parent).map(Path::to_path_buf).or(install::downloads().into_iter().next()) {
                    d = d.set_directory(at);
                }
                if let Some(p) = d.pick_file() {
                    self.path = p.display().to_string();
                    self.mine = true;
                }
            }
        });
    }
}

struct App {
    redhook: Mod,
    by_hand: bool,
    reality: Mod,
    version: (Option<(PathBuf, u64)>, Option<extras::Version>),
    hook: Mod,
    smoke: Mod,
    game: Option<PathBuf>,
    look: Look,
    looked: Instant,
    package: bool,
    lines: Vec<(Color32, String)>,
    progress: (f32, String),
    worker: Option<Receiver<Msg>>,
    job: Job,
    end: Option<Result<(), String>>,
}

pub fn show(game: Option<PathBuf>, start: Option<Job>, given: Extras) {
    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default().with_inner_size([700.0, 760.0]).with_min_inner_size([600.0, 620.0]),
        ..Default::default()
    };
    let r = eframe::run_native(
        "John Unchained",
        options,
        Box::new(move |cc| {
            cc.egui_ctx.set_theme(egui::Theme::Dark);
            let mut a = App {
                redhook: Mod::default(),
                by_hand: given.redhook.is_some(),
                reality: Mod::default(),
                version: (None, None),
                hook: Mod::default(),
                smoke: Mod::default(),
                look: game.as_deref().map(install::look).unwrap_or_default(),
                game,
                looked: Instant::now(),
                package: install::has_package(),
                lines: vec![],
                progress: (0.0, String::new()),
                worker: None,
                job: Job::Install,
                end: None,
            };
            a.fill();
            a.smoke.on |= a.look.smoke;
            a.given(&given);
            if let Some(j) = start {
                a.start(j, given, &cc.egui_ctx);
            }
            Ok(Box::new(a))
        }),
    );
    if let Err(e) = r {
        rfd::MessageDialog::new()
            .set_title("John Unchained")
            .set_description(format!("The setup's window could not open ({e}).\nIn a command prompt, run this file with: --install --quiet\nThe result is in {}", crate::log_path().display()))
            .show();
    }
}

fn elevate(job: Job, game: &Path, extras: &Extras) -> bool {
    let more: String = extras.to_args().iter().map(|a| format!(" \"{}\"", a.trim_end_matches('\\'))).collect();
    let args = format!("--game \"{}\" {}{more}", game.display().to_string().trim_end_matches('\\'), if job == Job::Install { "--install" } else { "--uninstall" });
    as_admin(&args)
}
pub fn as_admin(args: &str) -> bool {
    let w = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
    let Ok(me) = std::env::current_exe() else { return false };
    let (verb, me, args) = (w("runas"), w(&me.display().to_string()), w(args));
    let r = unsafe {
        windows_sys::Win32::UI::Shell::ShellExecuteW(std::ptr::null_mut(), verb.as_ptr(), me.as_ptr(), args.as_ptr(), std::ptr::null(), 1)
    };
    r as usize > 32
}

pub fn wait_for(pid: u32, ms: u32) {
    use windows_sys::Win32::System::Threading::{OpenProcess, WaitForSingleObject, PROCESS_SYNCHRONIZE};
    unsafe {
        let h = OpenProcess(PROCESS_SYNCHRONIZE, 0, pid);
        if !h.is_null() {
            WaitForSingleObject(h, ms);
            windows_sys::Win32::Foundation::CloseHandle(h);
        }
    }
}

fn open(what: &str) {
    let w = |s: &str| s.encode_utf16().chain([0]).collect::<Vec<u16>>();
    let (verb, what) = (w("open"), w(what));
    unsafe { windows_sys::Win32::UI::Shell::ShellExecuteW(std::ptr::null_mut(), verb.as_ptr(), what.as_ptr(), std::ptr::null(), std::ptr::null(), 1) };
}

impl App {
    fn given(&mut self, e: &Extras) {
        let smoke = if let Smoke::From(p) = &e.smoke { Some(p) } else { None };
        for (m, p) in [(&mut self.redhook, e.redhook.as_ref()), (&mut self.reality, e.reality.as_ref()), (&mut self.hook, e.hook.as_ref()), (&mut self.smoke, smoke)] {
            if let Some(p) = p {
                *m = Mod { on: true, path: p.display().to_string(), mine: true };
            }
        }
        self.smoke.on &= e.smoke != Smoke::Remove;
    }
    fn fill(&mut self) {
        self.redhook.found(&self.look.redhook_download, false);
        if extras::too_new(self.reality_version()) && self.look.reality_download.as_deref().is_some_and(|p| !extras::too_new(extras::reality_version(p))) {
            self.reality.mine = false;
        }
        self.reality.found(&self.look.reality_download, false);
        self.hook.found(&self.look.hook_download, false);
        self.smoke.found(&self.look.smoke_download, true);
    }
    fn reality_version(&mut self) -> Option<extras::Version> {
        let key = self.reality.file().map(|p| {
            let n = std::fs::metadata(&p).map_or(0, |m| m.len());
            (p, n)
        });
        if self.version.0 != key {
            self.version = (key.clone(), key.and_then(|k| extras::reality_version(&k.0)));
        }
        self.version.1
    }
    fn extras(&self) -> Extras {
        Extras {
            redhook: self.redhook.file().filter(|_| self.by_hand),
            hook: self.hook.file(),
            reality: self.reality.file().filter(|_| self.reality.on),
            smoke: match (self.smoke.on, self.smoke.file()) {
                (true, Some(p)) => Smoke::From(p),
                (true, None) => Smoke::Keep,
                _ => Smoke::Remove,
            },
        }
    }
    fn start(&mut self, job: Job, extras: Extras, ctx: &egui::Context) {
        let Some(game) = self.game.clone() else { return };
        self.lines.clear();
        self.job = job;
        self.end = None;
        if !install::can_write(&game) {
            if elevate(job, &game, &extras) {
                ctx.send_viewport_cmd(egui::ViewportCommand::Close);
            } else {
                self.end = Some(Err("The game folder needs administrator rights, and they were declined. Nothing was changed.".into()));
            }
            return;
        }
        let (tx, rx) = channel();
        let ctx = ctx.clone();
        std::thread::spawn(move || {
            let r = run(job, &game, &extras, &mut |s| {
                let _ = tx.send(Msg::Say(s));
                ctx.request_repaint();
            });
            let _ = tx.send(Msg::End(r));
            ctx.request_repaint();
        });
        self.worker = Some(rx);
    }

    fn poll(&mut self) {
        while let Some(m) = self.worker.as_ref().and_then(|w| w.try_recv().ok()) {
            match m {
                Msg::Say(Say::Line(l)) => self.lines.push((Color32::LIGHT_GRAY, l)),
                Msg::Say(Say::Warn(l)) => self.lines.push((SOSO, l)),
                Msg::Say(Say::Progress(p, w)) => self.progress = (p, w),
                Msg::End(r) => {
                    if r.is_ok() && self.job == Job::Uninstall {
                        install::remove_self();
                    }
                    self.end = Some(r);
                    self.worker = None;
                    self.refresh();
                    self.by_hand |= !self.look.redhook && self.end.as_ref().is_some_and(|e| e.as_ref().is_err_and(|e| e.starts_with("RedHook could not")));
                    self.reality.on &= !self.look.reality;
                }
            }
        }
    }
    fn refresh(&mut self) {
        self.look = self.game.as_deref().map(install::look).unwrap_or_default();
        self.looked = Instant::now();
        self.fill();
    }
}

fn row(ui: &mut egui::Ui, ok: Color32, name: &str, what: &str) {
    ui.horizontal_wrapped(|ui| {
        let (r, _) = ui.allocate_exact_size(egui::vec2(10.0, 14.0), egui::Sense::hover());
        ui.painter().circle_filled(r.center(), 4.0, ok);
        ui.label(RichText::new(name).strong());
        ui.label(what);
    });
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _: &mut eframe::Frame) {
        self.poll();
        let busy = self.worker.is_some();
        egui::CentralPanel::default().show(ui, |ui| {
            ui.add_space(6.0);
            ui.label(RichText::new("JOHN UNCHAINED").size(30.0).strong().color(RED));
            ui.label("Red Dead Redemption in VR, with John's whole body in your hands");
            ui.add_space(10.0);

            ui.horizontal_wrapped(|ui| {
                match &self.game {
                    Some(g) => ui.label(RichText::new(g.display().to_string()).monospace()),
                    None => ui.colored_label(SOSO, "The game was not found. Choose the folder with RDR.exe in it."),
                };
                if ui.add_enabled(!busy, egui::Button::new("Change...")).clicked() {
                    if let Some(d) = rfd::FileDialog::new().set_title("The Red Dead Redemption folder (the one with RDR.exe)").pick_folder() {
                        self.end = None;
                        if install::is_game(&d) {
                            self.game = Some(d);
                            self.refresh();
                        } else {
                            self.end = Some(Err(format!("There is no RDR.exe in {}", d.display())));
                        }
                    }
                }
            });
            ui.add_space(6.0);

            let l = self.look.clone();
            let need = |m: &Mod, there: bool| m.on && !there && m.file().is_none();
            let hook = self.reality.on && !l.hook && self.hook.file().is_none();
            let too_new = self.reality_version().filter(|v| self.reality.on && extras::too_new(Some(*v)));
            let ready = !hook && too_new.is_none() && !need(&self.reality, false) && !need(&self.smoke, l.smoke && !self.reality.on);
            if self.game.is_some() {
                match l.build {
                    Some(b) => row(ui, GOOD, "Game", &format!("version {b}")),
                    None => row(ui, SOSO, "Game", "a version the mod does not know (it knows 1.0.40 and 1.0.42)"),
                }
                if l.redhook {
                    row(ui, GOOD, "RedHook", "installed");
                } else if !self.by_hand {
                    row(ui, GOOD, "RedHook", "by K3rhos: downloaded from its GitHub page and set up when you click Install");
                } else {
                    match self.redhook.file() {
                        Some(_) => row(ui, GOOD, "RedHook", "downloaded, will be installed"),
                        None => row(ui, SOSO, "RedHook", "needed. Download it from its page on Nexus Mods (free, you sign in there); it is noticed by itself"),
                    }
                    self.redhook.field(ui, busy, "RedHook", install::REDHOOK_URL);
                }
                match &l.headset {
                    Some(_) => row(ui, GOOD, "Headset software", "found"),
                    None => row(ui, SOSO, "Headset software", "none set (SteamVR, Meta Quest Link, Virtual Desktop...)"),
                }
                if let Some(v) = &l.installed {
                    row(ui, GOOD, "Installed", v);
                }
                ui.add_space(8.0);
                ui.label(RichText::new("Also put in, if you like (other people's mods, from their own pages)").strong());
                ui.add_enabled_ui(!busy, |ui| {
                    ui.checkbox(&mut self.reality.on, "Reality Redemption: new textures and lighting. Goes in first; its own installer opens and you click through it")
                });
                if self.reality.on {
                    if l.reality {
                        ui.horizontal(|ui| {
                            ui.add_space(18.0);
                            ui.colored_label(SOSO, "It is installed already. Ticked, it is installed again, over what other mods changed in update\\game.");
                        });
                    }
                    self.reality.field(ui, busy, "Reality Redemption", extras::REALITY_URL);
                    ui.horizontal(|ui| {
                        ui.add_space(18.0);
                        ui.vertical(|ui| match too_new {
                            Some(v) => ui.colored_label(SOSO, extras::too_new_says(v)),
                            None => ui.label("Version 4.2: from 4.3 on its clouds and grass show in one eye only. The button opens 4.2's page."),
                        });
                    });
                    if !l.hook {
                        ui.horizontal(|ui| {
                            ui.add_space(18.0);
                            ui.label("Its installer also wants ScriptHookRDR. Download it too; the setup puts it in place:");
                        });
                        self.hook.field(ui, busy, "ScriptHookRDR", extras::HOOK_URL);
                    }
                } else if l.reality {
                    ui.horizontal(|ui| {
                        ui.add_space(18.0);
                        ui.label("installed already");
                    });
                }
                ui.add_enabled_ui(!busy, |ui| ui.checkbox(&mut self.smoke.on, "Gun Barrel Smoke: smoke that shows in VR, no bullet trails"));
                if self.smoke.on {
                    self.smoke.field(ui, busy, "Gun Barrel Smoke", extras::SMOKE_URL);
                }
                let waits = hook || too_new.is_some() || (self.by_hand && !l.redhook && self.redhook.file().is_none()) || need(&self.reality, false) || need(&self.smoke, l.smoke && !self.reality.on);
                if waits && !busy {
                    if self.looked.elapsed() > Duration::from_secs(2) {
                        self.refresh();
                        ui.ctx().request_repaint();
                    }
                    ui.ctx().request_repaint_after(Duration::from_secs(2));
                }
            }
            ui.add_space(10.0);

            ui.horizontal(|ui| {
                if self.package {
                    let name = if l.installed.is_some() { "Update / repair" } else { "Install" };
                    let b = egui::Button::new(RichText::new(name).size(20.0).strong().color(Color32::WHITE)).fill(RED).min_size([220.0, 44.0].into());
                    if ui.add_enabled(!busy && ready && self.game.is_some(), b).clicked() {
                        self.start(Job::Install, self.extras(), &ui.ctx().clone());
                    }
                }
                if l.installed.is_some() {
                    let b = egui::Button::new(RichText::new("Uninstall").size(16.0)).min_size([120.0, 44.0].into());
                    if ui.add_enabled(!busy, b).clicked() {
                        self.start(Job::Uninstall, Extras::default(), &ui.ctx().clone());
                    }
                }
                if l.installed.is_some() && !busy {
                    let launcher = self.game.as_ref().map(|g| g.join(r"RDRVR_Launcher\RDRVR_Launcher.exe")).filter(|p| p.is_file());
                    if let Some(p) = launcher {
                        if ui.add(egui::Button::new(RichText::new("Settings & Play").size(16.0)).min_size([150.0, 44.0].into())).clicked() {
                            open(&p.display().to_string());
                        }
                    }
                }
            });
            ui.add_space(8.0);
            if busy {
                ui.add(egui::ProgressBar::new(self.progress.0).text(self.progress.1.clone()));
            }
            match &self.end {
                Some(Ok(())) if self.job == Job::Install => {
                    ui.colored_label(GOOD, RichText::new("Installed. Start your headset, then the game.").size(17.0));
                }
                Some(Ok(())) => {
                    ui.colored_label(GOOD, RichText::new("Removed.").size(17.0));
                }
                Some(Err(e)) => {
                    ui.colored_label(SOSO, RichText::new(e).size(15.0));
                    ui.label(format!("Everything it did is in {}", crate::log_path().display()));
                }
                None => {}
            }
            ui.add_space(4.0);
            egui::ScrollArea::vertical().auto_shrink(false).stick_to_bottom(true).show(ui, |ui| {
                for (c, t) in &self.lines {
                    ui.colored_label(*c, t);
                }
            });
        });
    }
}

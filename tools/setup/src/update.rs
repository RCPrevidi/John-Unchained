
use crate::extras::Extras;
use crate::install::{self, io, Say};
use crate::rpf::{self, Res};
use crate::window::{self, RED, SOSO};
use crate::{run, Job};
use eframe::egui::{self, RichText};
use serde::{Deserialize, Serialize};
use std::fs;
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::mpsc::{channel, Receiver};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const LATEST: &str = "https://api.github.com/repos/RCPrevidi/John-Unchained/releases/latest";
const FILES: &str = "https://github.com/RCPrevidi/John-Unchained/releases/download/";
const SIZE: [f32; 2] = [520.0, 190.0];
const MAX_SIZE: u64 = 600 << 20;
const AGAIN_AFTER: u64 = 6 * 3600;
const NO_WINDOW: u32 = 0x0800_0000;
const STEAM_URL: &str = "steam://rungameid/2668510";

type Version = [u32; 3];

fn version(s: &str) -> Option<Version> {
    let s = s.trim();
    let mut v = [0; 3];
    let parts: Vec<&str> = s.strip_prefix('v').unwrap_or(s).split('.').collect();
    if parts.len() < 2 || parts.len() > 3 {
        return None;
    }
    for (o, p) in v.iter_mut().zip(parts) {
        if p.is_empty() || !p.bytes().all(|b| b.is_ascii_digit()) {
            return None;
        }
        *o = p.parse().ok()?;
    }
    Some(v)
}

#[derive(Clone, Debug, PartialEq)]
pub struct Release {
    pub version: String,
    url: String,
    sha: String,
    size: u64,
}

fn read_release(json: &str) -> Option<Release> {
    #[derive(Deserialize)]
    struct Asset {
        name: String,
        browser_download_url: String,
        size: u64,
        digest: Option<String>,
    }
    #[derive(Deserialize)]
    struct Answer {
        tag_name: String,
        draft: bool,
        prerelease: bool,
        assets: Vec<Asset>,
    }
    let a: Answer = serde_json::from_str(json).ok()?;
    version(&a.tag_name)?;
    if a.draft || a.prerelease {
        return None;
    }
    let v = a.tag_name.trim().trim_start_matches('v').to_string();
    let f = a.assets.into_iter().find(|f| f.name == format!("John-Unchained-{v}-Setup.exe"))?;
    let sha = f.digest?.strip_prefix("sha256:")?.to_ascii_lowercase();
    let ok = f.browser_download_url.starts_with(FILES) && sha.len() == 64 && sha.bytes().all(|b| b.is_ascii_hexdigit()) && f.size > 0 && f.size <= MAX_SIZE;
    ok.then_some(Release { version: v, url: f.browser_download_url, sha, size: f.size })
}

#[derive(Serialize, Deserialize, Default)]
struct Tried {
    sha: String,
    at: u64,
}

fn due(installed: &str, r: &Release, tried: &Tried, now: u64) -> bool {
    let (Some(have), Some(new)) = (version(installed), version(&r.version)) else { return false };
    let lately = tried.sha == r.sha && now >= tried.at && now - tried.at < AGAIN_AFTER;
    new > have && !lately
}

fn now() -> u64 {
    SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs())
}
fn tried_path() -> Option<PathBuf> {
    Some(PathBuf::from(std::env::var_os("LOCALAPPDATA")?).join("RDRVR").join("update_tried.json"))
}
fn tried() -> Tried {
    tried_path().and_then(|p| fs::read_to_string(p).ok()).and_then(|s| serde_json::from_str(&s).ok()).unwrap_or_default()
}
fn curl() -> Command {
    let mut c = Command::new(PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join(r"System32\curl.exe"));
    c.creation_flags(NO_WINDOW).stdin(Stdio::null()).args(["-sSfL", "--proto", "=https"]);
    c
}
fn latest() -> Option<Release> {
    let o = curl().args(["--connect-timeout", "4", "--max-time", "8", "--max-filesize", "2000000", "-H", "Accept: application/vnd.github+json", "-A", "John-Unchained", LATEST]).stderr(Stdio::null()).output().ok()?;
    o.status.success().then(|| String::from_utf8_lossy(&o.stdout).into_owned()).and_then(|s| read_release(&s))
}
fn newer(game: &Path) -> Option<Release> {
    let have = install::installed_version(game)?;
    latest().filter(|r| due(&have, r, &tried(), now()))
}

pub fn check(game: &Path) -> bool {
    let _ = fs::remove_dir_all(folder());
    match newer(game) {
        Some(r) => {
            println!("{}", r.version);
            true
        }
        None => false,
    }
}

fn folder() -> PathBuf {
    std::env::temp_dir().join("John_Unchained_update")
}

fn download(r: &Release, progress: &mut dyn FnMut(f32)) -> Res<PathBuf> {
    let d = folder();
    fs::create_dir_all(&d).map_err(io(&d))?;
    let to = d.join(format!("John-Unchained-{}-Setup.exe", r.version));
    let _ = fs::remove_file(&to);
    if install::free_space(&d) < r.size + (64 << 20) {
        return Err("there is not enough free space on the Windows drive".into());
    }
    let mut c = curl()
        .args(["--connect-timeout", "15", "--speed-limit", "2000", "--speed-time", "30", "--retry", "2", "--max-filesize", &MAX_SIZE.to_string(), "-o"])
        .arg(&to)
        .arg(&r.url)
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .spawn()
        .map_err(|e| e.to_string())?;
    let ok = loop {
        if let Some(s) = c.try_wait().map_err(|e| e.to_string())? {
            break s.success();
        }
        progress(fs::metadata(&to).map_or(0.0, |m| m.len() as f32 / r.size as f32));
        std::thread::sleep(Duration::from_millis(100));
    };
    let good = ok && fs::read(&to).is_ok_and(|b| rpf::sha(&b) == r.sha);
    if !good {
        let _ = fs::remove_file(&to);
        return Err(if ok { "the download is damaged".into() } else { "the download did not come through".into() });
    }
    Ok(to)
}

fn wait_closed(game: &Path, pid: Option<u32>) -> Res<()> {
    let t = Instant::now();
    if let Some(pid) = pid {
        window::wait_for(pid, 60_000);
    }
    loop {
        let r = install::check_free(game);
        if r.is_ok() || t.elapsed() > Duration::from_secs(60) {
            return r;
        }
        std::thread::sleep(Duration::from_millis(500));
    }
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Then {
    Game,
    Launcher,
}
impl Then {
    pub fn from_args(a: &[String]) -> Then {
        match a.iter().position(|x| x == "--then").and_then(|i| a.get(i + 1)).map(String::as_str) {
            Some("game") => Then::Game,
            _ => Then::Launcher,
        }
    }
    fn word(self) -> &'static str {
        if self == Then::Game { "game" } else { "launcher" }
    }
    fn go(self, game: &Path) {
        let what = match self {
            Then::Launcher => game.join(r"RDRVR_Launcher\RDRVR_Launcher.exe").into_os_string(),
            Then::Game if on_steam(game) => STEAM_URL.into(),
            Then::Game => game.join("PlayRDR.exe").into_os_string(),
        };
        let explorer = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join("explorer.exe");
        let _ = Command::new(explorer).arg(what).current_dir(game).spawn();
    }
}
fn on_steam(game: &Path) -> bool {
    game.to_string_lossy().to_ascii_lowercase().replace('/', "\\").contains("\\steamapps\\common\\")
}

enum Msg {
    Step(f32, String),
    End(Res<bool>),
}

fn fetch_and_hand_over(game: &Path, then: Then, wait: Option<u32>, step: &mut dyn FnMut(f32, String)) -> Res<bool> {
    step(0.0, "Looking for the new version".into());
    let Some(r) = newer(game) else { return Ok(true) };
    if let Some(p) = tried_path() {
        let _ = p.parent().map(fs::create_dir_all);
        let _ = fs::write(&p, serde_json::to_string(&Tried { sha: r.sha.clone(), at: now() }).unwrap_or_default());
    }
    let exe = download(&r, &mut |p| step(p, format!("Downloading John Unchained {}", r.version)))?;
    step(1.0, "Waiting for the game to close".into());
    wait_closed(game, wait)?;
    Command::new(&exe).args(["--install", "--updated", "--then", then.word(), "--game"]).arg(game).spawn().map_err(io(&exe))?;
    Ok(false)
}

fn put_in(game: &Path, step: &mut dyn FnMut(f32, String)) -> Res<bool> {
    step(0.0, "Waiting for the game to close".into());
    wait_closed(game, None)?;
    run(Job::Install, game, &Extras::default(), &mut |s| {
        if let Say::Progress(p, w) = s {
            step(p, w);
        }
    })?;
    Ok(true)
}

struct App {
    game: PathBuf,
    then: Then,
    rx: Receiver<Msg>,
    at: (f32, String),
    failed: Option<String>,
}

pub fn show(game: PathBuf, args: &[String]) {
    let then = Then::from_args(args);
    let install = args.iter().any(|a| a == "--updated");
    if install && !install::can_write(&game) {
        let a = format!("--install --updated --then {} --game \"{}\"", then.word(), game.display().to_string().trim_end_matches('\\'));
        if !window::as_admin(&a) {
            then.go(&game);
        }
        return;
    }
    let wait = args.iter().position(|x| x == "--wait").and_then(|i| args.get(i + 1)).and_then(|p| p.parse().ok());
    let options = eframe::NativeOptions { viewport: egui::ViewportBuilder::default().with_inner_size(SIZE).with_resizable(false), ..Default::default() };
    let g = game.clone();
    let r = eframe::run_native(
        "John Unchained",
        options,
        Box::new(move |cc| {
            cc.egui_ctx.set_theme(egui::Theme::Dark);
            let (tx, rx) = channel();
            let (ctx, game) = (cc.egui_ctx.clone(), g.clone());
            std::thread::spawn(move || {
                let mut step = |p: f32, w: String| {
                    let _ = tx.send(Msg::Step(p, w));
                    ctx.request_repaint();
                };
                let r = if install { put_in(&game, &mut step) } else { fetch_and_hand_over(&game, then, wait, &mut step) };
                let _ = tx.send(Msg::End(r));
                ctx.request_repaint();
            });
            Ok(Box::new(App { game: g, then, rx, at: (0.0, String::new()), failed: None }))
        }),
    );
    if r.is_err() {
        then.go(&game);
    }
}

impl eframe::App for App {
    fn ui(&mut self, ui: &mut egui::Ui, _: &mut eframe::Frame) {
        self.draw(ui);
    }
}
impl App {
    fn draw(&mut self, ui: &mut egui::Ui) {
        while let Ok(m) = self.rx.try_recv() {
            match m {
                Msg::Step(p, w) => self.at = (p, w),
                Msg::End(Ok(go)) => {
                    if go {
                        self.then.go(&self.game);
                    }
                    ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
                }
                Msg::End(Err(e)) => self.failed = Some(e),
            }
        }
        egui::CentralPanel::default().show(ui, |ui| {
            ui.add_space(4.0);
            ui.label(RichText::new("JOHN UNCHAINED").size(24.0).strong().color(RED));
            match &self.failed {
                None => {
                    ui.label(if self.then == Then::Game { "A new version. The game starts by itself when it is in." } else { "A new version. This takes a moment." });
                    ui.add_space(12.0);
                    ui.add(egui::ProgressBar::new(self.at.0.clamp(0.0, 1.0)).text(self.at.1.clone()));
                }
                Some(e) => {
                    ui.colored_label(SOSO, format!("The update did not go in: {e}"));
                    ui.add_space(10.0);
                    let name = if self.then == Then::Game { "Play" } else { "Open the launcher" };
                    if ui.add(egui::Button::new(RichText::new(name).size(18.0)).min_size([200.0, 38.0].into())).clicked() {
                        self.then.go(&self.game);
                        ui.ctx().send_viewport_cmd(egui::ViewportCommand::Close);
                    }
                }
            }
        });
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const SHA: &str = "39ebb32d34b9fdd507db9ab90a70187dc215535c1de12da7ba3dfacf07fa56c4";
    fn answer(tag: &str, name: &str, url: &str, digest: &str, pre: bool) -> String {
        format!(r#"{{"tag_name":"{tag}","draft":false,"prerelease":{pre},"x":1,"assets":[{{"name":"other.zip","size":5,"digest":null,"browser_download_url":"u"}},{{"name":"{name}","size":92245048,"digest":{digest},"browser_download_url":"{url}"}}]}}"#)
    }
    fn good(v: &str) -> String {
        answer(&format!("v{v}"), &format!("John-Unchained-{v}-Setup.exe"), &format!("{FILES}v{v}/John-Unchained-{v}-Setup.exe"), &format!("\"sha256:{SHA}\""), false)
    }

    #[test]
    fn versions() {
        assert_eq!(version("v0.7.1"), Some([0, 7, 1]));
        assert_eq!(version(" 0.8 "), Some([0, 8, 0]));
        assert!(version("0.10.0") > version("0.9.9"));
        for s in ["", "v", "1", "1.2.3.4", "0.8.0-beta", "0..1", "a.b.c", "0.99999999999.1", "-1.2"] {
            assert_eq!(version(s), None, "{s}");
        }
    }
    #[test]
    fn answers() {
        let r = read_release(&good("0.8.0")).unwrap();
        assert_eq!((r.version.as_str(), r.sha.as_str(), r.size), ("0.8.0", SHA, 92245048));
        let n = "John-Unchained-0.8.0-Setup.exe";
        let u = format!("{FILES}v0.8.0/{n}");
        let d = format!("\"sha256:{SHA}\"");
        for (what, j) in [
            ("a test release", answer("v0.8.0", n, &u, &d, true)),
            ("no setup of that version", answer("v0.8.1", n, &u, &d, false)),
            ("another place", answer("v0.8.0", n, "https://example.com/x.exe", &d, false)),
            ("no checksum", answer("v0.8.0", n, &u, "null", false)),
            ("half a checksum", answer("v0.8.0", n, &u, "\"sha256:39eb\"", false)),
            ("another kind of checksum", answer("v0.8.0", n, &u, &format!("\"md5:{SHA}\""), false)),
            ("not JSON", "<html>".into()),
            ("nothing", String::new()),
        ] {
            assert_eq!(read_release(&j), None, "{what}");
        }
    }
    #[test]
    fn when() {
        let r = read_release(&good("0.8.0")).unwrap();
        let never = Tried::default();
        assert!(due("0.7.1", &r, &never, 1_000_000));
        assert!(!due("0.8.0", &r, &never, 1_000_000) && !due("0.9.0", &r, &never, 1_000_000) && !due("dev", &r, &never, 1_000_000));
        let t = Tried { sha: SHA.into(), at: 1_000_000 };
        assert!(!due("0.7.1", &r, &t, 1_000_060), "just failed: play first");
        assert!(due("0.7.1", &r, &t, 1_000_000 + AGAIN_AFTER));
        assert!(due("0.7.1", &r, &t, 999_000), "a clock set back never locks it out");
        assert!(due("0.7.1", &r, &Tried { sha: "other".into(), at: 1_000_000 }, 1_000_060));
    }
    #[test]
    fn next() {
        let a = |s: &str| s.split(' ').map(String::from).collect::<Vec<_>>();
        assert_eq!(Then::from_args(&a("--update --then game")), Then::Game);
        assert_eq!(Then::from_args(&a("--update --then")), Then::Launcher);
        assert!(on_steam(Path::new(r"D:\SteamLibrary\SteamApps\common\Red Dead Redemption")));
        assert!(!on_steam(Path::new(r"C:\Games\Red Dead Redemption")));
    }
    #[test]
    fn window_fits() {
        fn low(s: &egui::Shape, texts: &mut String) -> f32 {
            match s {
                egui::Shape::Vec(v) => v.iter().map(|s| low(s, texts)).fold(0.0, f32::max),
                egui::Shape::Text(t) => {
                    texts.push_str(t.galley.text());
                    let b = t.galley.rect.translate(t.pos.to_vec2());
                    assert!(b.left() >= 0.0 && b.right() <= SIZE[0], "{b:?} {}", t.galley.text());
                    b.bottom()
                }
                _ => 0.0,
            }
        }
        let long = "RDRVR_Converter\\rdrvr_vi_convert.exe is in use by another program (the launcher, or a virus scan). Nothing was changed. Close it and try again.";
        for (then, failed, wants) in [(Then::Game, None, "The game starts by itself"), (Then::Launcher, None, "This takes a moment"), (Then::Game, Some(long), "Play"), (Then::Launcher, Some("the download is damaged"), "Open the launcher")] {
            let (tx, rx) = channel();
            tx.send(Msg::Step(0.4, "Downloading John Unchained 0.9.0".into())).unwrap();
            let mut a = App { game: PathBuf::new(), then, rx, at: (0.0, String::new()), failed: failed.map(String::from) };
            let ctx = egui::Context::default();
            let screen = egui::RawInput { screen_rect: Some(egui::Rect::from_min_size(egui::Pos2::ZERO, SIZE.into())), ..Default::default() };
            ctx.run_ui(screen.clone(), |ui| a.draw(ui)).textures_delta.clear();
            let mut out = ctx.run_ui(screen, |ui| a.draw(ui));
            out.textures_delta.clear();
            let mut texts = String::new();
            let end = out.shapes.iter().map(|s| low(&s.shape, &mut texts)).fold(0.0, f32::max);
            assert!(texts.contains("JOHN UNCHAINED") && texts.contains(wants) && failed.is_none_or(|f| texts.contains(f)), "{texts}");
            assert!(failed.is_some() || texts.contains("Downloading John Unchained 0.9.0"), "{texts}");
            assert!(end > 60.0 && end <= SIZE[1] - 4.0, "ends at {end}: {texts}");
        }
    }
    #[test]
    #[ignore]
    fn damaged_or_missing_download() {
        let url = "https://raw.githubusercontent.com/RCPrevidi/John-Unchained/HEAD/LICENSE".to_string();
        let mut r = Release { version: "0.0.1".into(), url, sha: "0".repeat(64), size: 1000 };
        let file = folder().join("John-Unchained-0.0.1-Setup.exe");
        assert_eq!(download(&r, &mut |_| ()), Err("the download is damaged".into()));
        assert!(!file.exists());
        r.url.push_str(".none");
        assert_eq!(download(&r, &mut |_| ()), Err("the download did not come through".into()));
        assert!(!file.exists());
    }
}

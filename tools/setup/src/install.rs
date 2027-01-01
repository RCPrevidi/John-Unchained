
use crate::extras::{self, Extras, Smoke};
use crate::rpf::{self, Archive, Edit, Key, Res, State, Target};
use crate::text;
use serde::{Deserialize, Serialize};
use std::collections::BTreeMap;
use std::fs::{self, File, OpenOptions};
use std::io::{Cursor, Read, Seek, SeekFrom, Write};
use std::os::windows::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::Command;

pub const REDHOOK_URL: &str = "https://www.nexusmods.com/reddeadredemption/mods/192?tab=files";
const REDHOOK_ZIP: &str = "https://github.com/K3rhos/RedHookSDK/releases/download/v0.8/RedHook.v0.8.zip";
const REDHOOK_SHA: &str = "0e6b2a49ee27c8ff074747e045281082881477257d071f35e88dd5812cf4674f";
pub const UNINSTALLER: &str = "John_Unchained_Uninstall.exe";
const MANIFEST: &str = "RDRVR_install.json";
const SHIPPED_INI: &str = r"RDRVR_Launcher\RDRVR.shipped.ini";
const MARK: &[u8; 8] = b"JUSETUP1";
const NO_WINDOW: u32 = 0x0800_0000;
const LEFTOVERS: &[&str] = &["RDRVR_xr_runtime.txt", "RDRVR_Launcher.exe", "RDRVR_uninstall.ps1"];
const RUNTIME: &[&str] = &[
    "RDRVR.log", "RDRVR_status.json", "RDRVR_status.json.tmp", "RDRVR_cmd.txt", "RDRVR_cmd.txt.tmp", "RDRVR_text_dump.bin",
    "RDRVR_hud.rde", "RedHook.log", "RDRVR_framegraph_0.txt", "RDRVR_framegraph_1.txt", "RDRVR_framegraph_2.txt",
    "RDRVR_framegraph_3.txt", "RDRVR_xr_runtime.txt", "RDRVR_build_report.txt", "RDRVR_watch.bin",
    "RDRVR_map.bin",
];

pub enum Say {
    Line(String),
    Warn(String),
    Progress(f32, String),
}
pub type Out<'a> = &'a mut dyn FnMut(Say);

macro_rules! say { ($o:expr, $($a:tt)*) => { $o(Say::Line(format!($($a)*))) } }
macro_rules! warn { ($o:expr, $($a:tt)*) => { $o(Say::Warn(format!($($a)*))) } }

pub fn io(p: &Path) -> impl Fn(std::io::Error) -> String + '_ {
    move |e| {
        if e.raw_os_error() == Some(32) {
            format!("{} is in use by another program. Close it (or restart the PC) and try again.", p.display())
        } else {
            format!("{}: {e}", p.display())
        }
    }
}


pub struct Package {
    pub version: String,
    files: BTreeMap<String, Vec<u8>>,
}

fn split_exe() -> Res<(u64, u64)> {
    let me = std::env::current_exe().map_err(|e| e.to_string())?;
    let mut f = File::open(&me).map_err(io(&me))?;
    let size = f.metadata().map_err(io(&me))?.len();
    let mut tail = [0u8; 16];
    f.seek(SeekFrom::End(-16)).and_then(|_| f.read_exact(&mut tail)).map_err(io(&me))?;
    if &tail[8..] != MARK {
        return Ok((size, 0));
    }
    let n = u64::from_le_bytes(tail[..8].try_into().unwrap());
    if n + 16 > size {
        return Err("This setup file is damaged: download it again.".into());
    }
    Ok((size - 16 - n, n))
}

pub fn has_package() -> bool {
    matches!(split_exe(), Ok((_, n)) if n > 0)
}

impl Package {
    pub fn load() -> Res<Package> {
        let (at, n) = split_exe()?;
        if n == 0 {
            return Err("This copy of the setup holds no mod files: use the one you downloaded.".into());
        }
        let me = std::env::current_exe().map_err(|e| e.to_string())?;
        let mut f = File::open(&me).map_err(io(&me))?;
        let mut b = vec![0u8; n as usize];
        f.seek(SeekFrom::Start(at)).and_then(|_| f.read_exact(&mut b)).map_err(io(&me))?;
        Package::from_zip(b)
    }
    pub fn from_zip(b: Vec<u8>) -> Res<Package> {
        let bad = |e: &dyn std::fmt::Display| format!("This setup file is damaged ({e}): download it again.");
        let mut z = zip::ZipArchive::new(Cursor::new(b)).map_err(|e| bad(&e))?;
        let mut files = BTreeMap::new();
        for i in 0..z.len() {
            let mut e = z.by_index(i).map_err(|e| bad(&e))?;
            if e.is_dir() {
                continue;
            }
            let name = e.name().map_err(|e| bad(&e))?.replace('\\', "/");
            if name.split('/').any(|p| p.is_empty() || p == ".." || p.contains(':')) {
                return Err(bad(&name));
            }
            let mut v = vec![];
            e.read_to_end(&mut v).map_err(|e| bad(&e))?;
            files.insert(name, v);
        }
        let version = files.get("version.txt").map(|v| String::from_utf8_lossy(v).trim().to_string()).ok_or_else(|| bad(&"no version"))?;
        Ok(Package { version, files })
    }
    fn under<'a>(&'a self, dir: &'a str) -> impl Iterator<Item = (&'a str, &'a Vec<u8>)> + 'a {
        self.files.iter().filter_map(move |(k, v)| k.strip_prefix(dir).map(|k| (k, v)))
    }
    fn models(&self) -> Vec<Edit> {
        self.under("models/").filter(|(k, _)| k.ends_with(".wft")).map(|(k, v)| Edit { path: format!("fragments/{k}"), data: v.clone() }).collect()
    }
}


fn steam_libraries() -> Vec<PathBuf> {
    use winreg::{enums::*, RegKey};
    let mut out = vec![];
    for (hive, key, val) in [
        (HKEY_CURRENT_USER, r"Software\Valve\Steam", "SteamPath"),
        (HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam", "InstallPath"),
    ] {
        let Ok(root) = RegKey::predef(hive).open_subkey(key).and_then(|k| k.get_value::<String, _>(val)) else { continue };
        let root = PathBuf::from(root.replace('/', "\\"));
        if let Ok(s) = fs::read_to_string(root.join(r"steamapps\libraryfolders.vdf")) {
            for l in s.lines() {
                let q: Vec<&str> = l.split('"').collect();
                if q.len() >= 5 && q[1] == "path" {
                    out.push(PathBuf::from(q[3].replace("\\\\", "\\")));
                }
            }
        }
        out.push(root);
    }
    out
}

pub fn is_game(d: &Path) -> bool {
    d.join("RDR.exe").is_file()
}

pub fn find_game() -> Option<PathBuf> {
    use winreg::{enums::*, RegKey};
    let mut c = vec![];
    if let Some(d) = std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf)) {
        c.push(d);
    }
    c.extend(steam_libraries().into_iter().map(|l| l.join(r"steamapps\common\Red Dead Redemption")));
    for k in [r"SOFTWARE\WOW6432Node\Rockstar Games\Red Dead Redemption", r"SOFTWARE\Rockstar Games\Red Dead Redemption"] {
        if let Ok(p) = RegKey::predef(HKEY_LOCAL_MACHINE).open_subkey(k).and_then(|k| k.get_value::<String, _>("InstallFolder")) {
            c.push(p.into());
        }
    }
    for v in ["ProgramFiles", "ProgramFiles(x86)"] {
        if let Some(p) = std::env::var_os(v).map(PathBuf::from) {
            c.push(p.join(r"Rockstar Games\Red Dead Redemption"));
            c.push(p.join(r"Epic Games\RedDeadRedemption"));
        }
    }
    c.push(r"C:\Games\Red Dead Redemption".into());
    c.into_iter().find(|d| is_game(d))
}


#[derive(Default, Clone)]
pub struct Look {
    pub build: Option<&'static str>,
    pub redhook: bool,
    pub redhook_download: Option<PathBuf>,
    pub reality: bool,
    pub reality_download: Option<PathBuf>,
    pub hook: bool,
    pub hook_download: Option<PathBuf>,
    pub smoke: bool,
    pub smoke_download: Option<PathBuf>,
    pub loader: Option<String>,
    pub installed: Option<String>,
    pub headset: Option<String>,
}

fn build_of(exe: &Path) -> Option<&'static str> {
    let mut b = vec![0u8; 4096];
    let n = File::open(exe).ok()?.read(&mut b).ok()?;
    b.truncate(n);
    let u = |o: usize| b.get(o..o + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()));
    match u(u(60)? as usize + 8)? {
        0x6711_591d => Some("1.0.40"),
        BUILD_42 => Some("1.0.42"),
        _ => None,
    }
}
const BUILD_42: u32 = 0x673783f3;

fn is_loader(p: &Path) -> bool {
    let Ok(m) = fs::metadata(p) else { return false };
    if m.len() > 64 << 20 {
        return false;
    }
    let Ok(b) = fs::read(p) else { return false };
    ["Ultimate-ASI-Loader", "Ultimate ASI Loader"].iter().any(|s| {
        let w: Vec<u8> = s.encode_utf16().flat_map(u16::to_le_bytes).collect();
        b.windows(w.len()).any(|x| x == w)
    })
}
pub fn find_loader(game: &Path) -> Option<String> {
    ["version.dll", "dinput8.dll", "winhttp.dll", "wininet.dll", "dsound.dll", "xinput1_4.dll", "xinput1_3.dll", "d3d12.dll", "dxgi.dll", "bink2w64.dll"]
        .iter()
        .find(|n| is_loader(&game.join(n)))
        .map(|n| n.to_string())
}

pub fn downloads() -> Vec<PathBuf> {
    use winreg::{enums::*, RegKey};
    let mut v: Vec<PathBuf> = vec![];
    if let Ok(p) = RegKey::predef(HKEY_CURRENT_USER)
        .open_subkey(r"Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders")
        .and_then(|k| k.get_value::<String, _>("{374DE290-123F-4565-9164-39C4925E467B}"))
    {
        v.push(p.into());
    }
    if let Some(h) = std::env::var_os("USERPROFILE") {
        v.push(Path::new(&h).join("Downloads"));
    }
    if let Some(d) = std::env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf)) {
        v.push(d);
    }
    v.dedup();
    v
}

pub fn find_redhook(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["redhook"], &|d| redhook_in(d, 3).is_some())
}
pub fn find_named(dirs: &[PathBuf], names: &[&str], holds: &dyn Fn(&Path) -> bool) -> Option<PathBuf> {
    find_all(dirs, names, holds).pop()
}
pub fn find_all(dirs: &[PathBuf], names: &[&str], holds: &dyn Fn(&Path) -> bool) -> Vec<PathBuf> {
    let mut hits = vec![];
    for e in dirs.iter().filter_map(|d| fs::read_dir(d).ok()).flatten().flatten() {
        let p = e.path();
        let name = e.file_name().to_string_lossy().to_lowercase();
        if !names.iter().any(|n| name.contains(n)) || name.contains("sdk") {
            continue;
        }
        let archive = [".zip", ".7z", ".rar"].iter().any(|x| name.ends_with(x));
        if archive || (p.is_dir() && holds(&p)) {
            hits.push((e.metadata().and_then(|m| m.modified()).ok(), p));
        }
    }
    hits.sort();
    hits.into_iter().map(|h| h.1).collect()
}
fn redhook_in(d: &Path, depth: u32) -> Option<PathBuf> {
    if d.join("RedHook.dll").is_file() && d.join("winmm.dll").is_file() {
        return Some(d.into());
    }
    if depth == 0 {
        return None;
    }
    fs::read_dir(d).ok()?.flatten().filter(|e| e.path().is_dir()).find_map(|e| redhook_in(&e.path(), depth - 1))
}

pub fn look(game: &Path) -> Look {
    use winreg::{enums::*, RegKey};
    let redhook = game.join("RedHook.dll").is_file() && game.join("winmm.dll").is_file();
    let loader = find_loader(game);
    let dl = downloads();
    Look {
        reality: extras::has_reality(game),
        reality_download: extras::find_reality(&dl),
        hook: game.join(extras::HOOK_DLL).is_file(),
        hook_download: extras::find_hook(&dl),
        smoke: rpf::state(&targets(game, loader.is_some())[2].archive) == Ok(State::Ours),
        smoke_download: extras::find_smoke(&dl),
        build: build_of(&game.join("RDR.exe")),
        redhook,
        redhook_download: if redhook { None } else { find_redhook(&dl) },
        loader,
        installed: load_manifest(game).map(|m| m.version),
        headset: RegKey::predef(HKEY_LOCAL_MACHINE)
            .open_subkey(r"SOFTWARE\Khronos\OpenXR\1")
            .and_then(|k| k.get_value::<String, _>("ActiveRuntime"))
            .ok()
            .filter(|s| !s.is_empty()),
    }
}


#[derive(Serialize, Deserialize, Clone)]
struct Filed {
    file: String,
    sha256: String,
}
fn list<'de, D: serde::Deserializer<'de>, T: serde::de::DeserializeOwned>(d: D) -> Result<Vec<T>, D::Error> {
    use serde::de::Error;
    match serde_json::Value::deserialize(d)? {
        serde_json::Value::Null => Ok(vec![]),
        serde_json::Value::Array(a) => a.into_iter().map(|v| serde_json::from_value(v).map_err(D::Error::custom)).collect(),
        v => Ok(vec![serde_json::from_value(v).map_err(D::Error::custom)?]),
    }
}
#[derive(Serialize, Deserialize, Clone)]
struct Backup {
    dir: String,
    #[serde(deserialize_with = "list")]
    files: Vec<String>,
}
#[derive(Serialize, Deserialize, Clone, Default)]
struct Manifest {
    version: String,
    #[serde(rename = "installedAt", default)]
    installed_at: String,
    #[serde(default, deserialize_with = "list")]
    files: Vec<Filed>,
    #[serde(default, deserialize_with = "list")]
    backups: Vec<Backup>,
}
fn load_manifest(game: &Path) -> Option<Manifest> {
    let s = fs::read_to_string(game.join(MANIFEST)).ok()?;
    serde_json::from_str(s.trim_start_matches('\u{feff}')).ok()
}


fn stamp() -> (String, String) {
    let o = Command::new("powershell").args(["-NoProfile", "-Command", "Get-Date -Format 'yyyyMMdd-HHmmss yyyy-MM-ddTHH:mm:ss'"]).creation_flags(NO_WINDOW).output();
    let s = o.ok().map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string()).unwrap_or_default();
    match s.split_once(' ') {
        Some((a, b)) if a.len() == 15 => (a.into(), b.into()),
        _ => {
            let n = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
            (n.to_string(), n.to_string())
        }
    }
}

pub fn can_write(game: &Path) -> bool {
    let p = game.join(format!("RDRVR_write_test_{}.tmp", std::process::id()));
    let ok = fs::write(&p, b"x").is_ok();
    let _ = fs::remove_file(&p);
    ok
}

fn in_use(p: &Path) -> bool {
    p.is_file() && matches!(OpenOptions::new().write(true).open(p), Err(e) if e.raw_os_error() == Some(32))
}
pub fn check_closed(game: &Path) -> Res<()> {
    if in_use(&game.join("RDR.exe")) {
        return Err("Red Dead Redemption is running. Quit the game and try again.".into());
    }
    if in_use(&game.join("crashpad_handler.exe")) {
        return Err("The game's crash reporter is still running. Wait a minute and try again.".into());
    }
    Ok(())
}

pub fn check_free(game: &Path) -> Res<()> {
    check_closed(game)?;
    if in_use(&game.join(r"RDRVR_Launcher\RDRVR_Launcher.exe")) || in_use(&game.join("dinput8.dll")) {
        return Err("The launcher or the game is still open. Close it and try again.".into());
    }
    Ok(())
}
pub fn installed_version(game: &Path) -> Option<String> {
    load_manifest(game).map(|m| m.version)
}

fn targets(game: &Path, loader: bool) -> [Target; 3] {
    ["fragments.rpf", "strings_d11generic.rpf", "tune_d11generic.rpf"].map(|n| {
        let stock = game.join("game").join(n);
        Target { archive: if loader { game.join(r"update\game").join(n) } else { stock.clone() }, stock }
    })
}

pub fn free_space(d: &Path) -> u64 {
    use std::os::windows::ffi::OsStrExt;
    let w: Vec<u16> = d.as_os_str().encode_wide().chain([0]).collect();
    let mut free = 0u64;
    let ok = unsafe { windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW(w.as_ptr(), &mut free, std::ptr::null_mut(), std::ptr::null_mut()) };
    if ok == 0 { u64::MAX } else { free }
}

fn set_redhook_ini(game: &Path) -> Res<bool> {
    let p = game.join("RedHook.ini");
    let old = if p.exists() { String::from_utf8_lossy(&fs::read(&p).map_err(io(&p))?).into_owned() } else { String::new() };
    let new = ini_set(&old, "DirectXHook", "Disabled", "true");
    if new == old {
        return Ok(false);
    }
    fs::write(&p, new).map_err(io(&p))?;
    Ok(true)
}
fn ini_keys(s: &str) -> Vec<(String, String, String)> {
    let mut sec = String::new();
    let mut v = vec![];
    for l in s.trim_start_matches('\u{feff}').lines().map(str::trim) {
        if let Some(n) = l.strip_prefix('[').and_then(|l| l.split(']').next()) {
            sec = n.trim().to_string();
        } else if let (false, Some((k, x))) = (l.starts_with([';', '#']), l.split_once('=')) {
            let x = x.split(" ;").next().unwrap_or("").split("\t;").next().unwrap_or("").trim();
            v.push((sec.clone(), k.trim().to_string(), x.to_string()));
        }
    }
    v
}
fn carry_ini(ours: &str, theirs: &str, new: &str) -> Option<(String, usize)> {
    let same = |a: &(String, String, String), b: &(String, String, String)| a.0.eq_ignore_ascii_case(&b.0) && a.1.eq_ignore_ascii_case(&b.1);
    let (o, n) = (ini_keys(ours), ini_keys(new));
    let (mut s, mut c) = (new.to_string(), 0);
    for t in ini_keys(theirs) {
        let changed = o.iter().find(|x| same(x, &t)).is_some_and(|x| x.2 != t.2);
        if changed && n.iter().any(|x| same(x, &t) && x.2 != t.2) {
            s = ini_set(&s, &t.0, &t.1, &t.2);
            c += 1;
        }
    }
    (c > 0).then_some((s, c))
}
fn ini_set(old: &str, section: &str, key: &str, value: &str) -> String {
    let nl = if old.contains("\r\n") || old.is_empty() { "\r\n" } else { "\n" };
    let head = format!("[{section}]");
    let mut out: Vec<String> = vec![];
    let (mut inside, mut set) = (false, false);
    for l in old.lines() {
        let t = l.trim();
        if t.starts_with('[') {
            if inside && !set {
                out.push(format!("{key}={value}"));
                set = true;
            }
            inside = t.eq_ignore_ascii_case(&head);
        } else if inside && !set && t.split_once('=').is_some_and(|(k, _)| k.trim().eq_ignore_ascii_case(key)) {
            set = true;
            if t.split_once('=').unwrap().1.trim().eq_ignore_ascii_case(value) {
                out.push(l.into());
            } else {
                out.push(format!("{key}={value}"));
            }
            continue;
        }
        out.push(l.into());
    }
    if !set {
        if !inside {
            out.push(head);
        }
        out.push(format!("{key}={value}"));
    }
    let mut s = out.join(nl);
    if old.is_empty() || old.ends_with('\n') || !set {
        s.push_str(nl);
    }
    s
}

struct Gone(PathBuf);
impl Drop for Gone {
    fn drop(&mut self) {
        let _ = fs::remove_file(&self.0);
    }
}

pub fn unpack(from: &Path, to: &Path) -> Res<()> {
    fs::create_dir_all(to).map_err(io(to))?;
    let tar = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join(r"System32\tar.exe");
    match Command::new(tar).arg("-xf").arg(from).arg("-C").arg(to).creation_flags(NO_WINDOW).status() {
        Ok(s) if s.success() => Ok(()),
        _ => Err(format!("{} could not be unpacked. Unpack it yourself (right-click it), then choose the unpacked folder here.", from.display())),
    }
}

pub fn names_in(from: &Path) -> Vec<String> {
    let tar = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join(r"System32\tar.exe");
    let out = Command::new(tar).arg("-tf").arg(from).creation_flags(NO_WINDOW).output();
    out.map(|o| String::from_utf8_lossy(&o.stdout).lines().map(|l| l.trim_end().to_string()).collect()).unwrap_or_default()
}

fn fetch(url: &str, sha: &str, to: &Path) -> Res<()> {
    let curl = PathBuf::from(std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join(r"System32\curl.exe");
    let _ = fs::remove_file(to);
    let ok = Command::new(curl)
        .args(["-sSfL", "--proto", "=https", "--connect-timeout", "15", "--max-time", "120", "--max-filesize", "50000000", "-o"])
        .arg(to)
        .arg(url)
        .creation_flags(NO_WINDOW)
        .status()
        .is_ok_and(|s| s.success());
    if !ok {
        return Err("GitHub could not be reached".into());
    }
    if rpf::sha(&fs::read(to).map_err(io(to))?) != sha {
        let _ = fs::remove_file(to);
        return Err("the file on GitHub is not the one expected".into());
    }
    Ok(())
}

fn install_redhook(game: &Path, from: &Path, o: Out) -> Res<()> {
    let tmp = std::env::temp_dir().join(format!("ju_redhook_{}_{}", std::process::id(), rpf::joaat(&game.display().to_string())));
    let _ = fs::remove_dir_all(&tmp);
    let dir = if from.is_dir() {
        redhook_in(from, 3)
    } else {
        unpack(from, &tmp)?;
        redhook_in(&tmp, 3)
    };
    let r = (|| {
        let dir = dir.ok_or_else(|| {
            format!("RedHook.dll and winmm.dll are not in {}", from.display())
        })?;
        for e in fs::read_dir(&dir).map_err(io(&dir))?.flatten().filter(|e| e.path().is_file()) {
            let to = game.join(e.file_name());
            if to.exists() {
                continue;
            }
            fs::copy(e.path(), &to).map_err(io(&to))?;
            say!(o, "RedHook: {}", e.file_name().to_string_lossy());
        }
        Ok(())
    })();
    let _ = fs::remove_dir_all(&tmp);
    r
}

fn put_file(to: &Path, data: &[u8]) -> Res<()> {
    if let Some(d) = to.parent() {
        fs::create_dir_all(d).map_err(io(d))?;
    }
    let mut n = 0;
    loop {
        match fs::write(to, data) {
            Ok(()) => break,
            Err(e) if e.raw_os_error() == Some(32) && n < 5 => {
                n += 1;
                std::thread::sleep(std::time::Duration::from_secs(1));
            }
            Err(e) => return Err(io(to)(e)),
        }
    }
    if fs::read(to).map_err(io(to))? != data {
        return Err(format!("{} was not written correctly", to.display()));
    }
    Ok(())
}

fn archives_back(game: &Path, o: Out) -> Res<bool> {
    let mut any = false;
    for t in targets(game, true).into_iter().chain(targets(game, false)) {
        match rpf::undo(&t.archive)? {
            State::Clean => {}
            State::ChangedSince => warn!(o, "{} was changed by something else after John Unchained: left as it is.", t.archive.display()),
            _ => {
                any = true;
                say!(o, "{} is as it was before", t.archive.display());
            }
        }
        if t.archive.ends_with("strings_d11generic.rpf") && old_text_undo(&t.archive)? {
            any = true;
            say!(o, "{}: the older version's text taken out", t.archive.display());
        }
    }
    Ok(any)
}

pub fn install(game: &Path, pkg: &Package, ex: &Extras, o: Out) -> Res<()> {
    if !is_game(game) {
        return Err(format!("There is no RDR.exe in {}", game.display()));
    }
    let game = &fs::canonicalize(game).map(|p| PathBuf::from(p.to_string_lossy().trim_start_matches(r"\\?\"))).map_err(io(game))?;
    check_closed(game)?;
    let mut l = look(game);
    say!(o, "John Unchained {} -> {}", pkg.version, game.display());
    match l.build {
        Some(b) => say!(o, "Game version {b}"),
        None => warn!(o, "This game version is not one the mod knows (1.0.40 or 1.0.42): it will show the game on a flat screen."),
    }

    static RUNS: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(0);
    let nth = RUNS.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let web = std::env::temp_dir().join(format!("ju_redhook_{}_{nth}.zip", std::process::id()));
    let _gone = Gone(web.clone());
    let mut redhook = ex.redhook.clone().filter(|p| !l.redhook && p.exists());
    if !l.redhook && redhook.is_none() {
        o(Say::Progress(0.01, "Downloading RedHook".into()));
        match fetch(REDHOOK_ZIP, REDHOOK_SHA, &web) {
            Ok(()) => {
                say!(o, "RedHook 0.8 by K3rhos: downloaded from its GitHub page");
                redhook = Some(web);
            }
            Err(e) => {
                redhook = l.redhook_download.clone().filter(|p| p.exists());
                if redhook.is_none() {
                    return Err(format!("RedHook could not be downloaded ({e}). Try again, or get it from its page (the button above) and choose the file."));
                }
                say!(o, "RedHook: from your Downloads folder ({e})");
            }
        }
    }
    let smoke = match &ex.smoke {
        Smoke::From(p) => Some(extras::read_smoke(p)?),
        _ => None,
    };
    if let Some(from) = &ex.reality {
        let hook = ex.hook.clone().or(l.hook_download.clone()).filter(|p| p.exists());
        if !l.hook && hook.is_none() {
            return Err("ScriptHookRDR is missing, and Reality Redemption's installer does not go on without it: download it first, or untick Reality Redemption.".into());
        }
        extras::check_reality(game, from)?;
        archives_back(game, o)?;
        if let (false, Some(h)) = (l.hook, &hook) {
            extras::install_hook(game, h, o)?;
        }
        extras::install_reality(game, from, o)?;
        l = look(game);
    }
    let mut payload: Vec<(String, &Vec<u8>)> = pkg.under("payload/").map(|(k, v)| (k.replace('/', "\\"), v)).collect();
    let ini = pkg.files.get("payload/RDRVR.ini");
    if let Some(i) = ini {
        payload.push((SHIPPED_INI.into(), i));
    }
    let read = |p: &str| fs::read(game.join(p)).ok().and_then(|b| String::from_utf8(b).ok());
    let mut merged = ini.and_then(|i| carry_ini(&read(SHIPPED_INI)?, &read("RDRVR.ini")?, std::str::from_utf8(i).ok()?));
    if let Some((_, n)) = &merged {
        say!(o, "RDRVR.ini: your {n} own change{} carried over", if *n == 1 { "" } else { "s" });
    }
    let merged = merged.take().map(|(s, _)| s.into_bytes());
    let loader = l.loader.as_deref();
    let second = loader == Some("version.dll") && is_loader(&game.join("dinput8.dll"));
    let move_loader = loader == Some("dinput8.dll");
    if move_loader && game.join("version.dll").exists() {
        return Err("The Ultimate ASI Loader sits in dinput8.dll, John Unchained's own file name, and version.dll is taken too. Rename the loader to winhttp.dll and try again.".into());
    }
    for (f, _) in &payload {
        if in_use(&game.join(f)) {
            return Err(format!("{f} is in use by another program (the launcher, or a virus scan). Nothing was changed. Close it and try again."));
        }
    }
    let [mt, tt, st] = targets(game, loader.is_some());
    for t in [&mt, &tt, &st] {
        if rpf::state(&t.archive)? == State::Interrupted {
            rpf::undo(&t.archive)?;
            say!(o, "Put {} back after a run that was cut off", t.archive.display());
        }
        if !t.base().is_file() && (t.archive != st.archive || smoke.is_some()) {
            return Err(format!("{} is missing: let Steam or the Rockstar launcher verify the game's files.", t.base().display()));
        }
    }
    let models = pkg.models();
    let mut need = models.iter().map(|e| e.data.len() as u64 + 2048).sum::<u64>() + (64 << 20);
    for t in [&mt, &tt] {
        if !t.archive.exists() {
            need += fs::metadata(&t.stock).map_err(io(&t.stock))?.len();
        }
    }
    if free_space(game) < need {
        return Err(format!("Not enough free space on the game's drive: {:.1} GB needed.", need as f64 / 1e9));
    }
    o(Say::Progress(0.02, "Reading the game's archives".into()));
    let exe = fs::read(game.join("RDR.exe")).map_err(io(&game.join("RDR.exe")))?;
    let key = [&mt, &tt]
        .iter()
        .find_map(|t| rpf::first_block(t.base()).ok().flatten())
        .map_or_else(|| Some(Key::new(&[0; 32])), |b| Key::find(&exe, &b))
        .ok_or("The key to the game's archives was not found in RDR.exe.")?;
    drop(exe);
    Archive::open(mt.base(), &key)?.missing(&models)?;
    let tsv = pkg.files.get("text/text_changes.tsv").map(|v| String::from_utf8_lossy(v).into_owned()).unwrap_or_default();
    let texts = Archive::open(tt.base(), &key).and_then(|a| text::edits(&a, &tsv));

    if loader.is_some() {
        say!(o, "Ultimate ASI Loader found: the models go into update\\game, the game's own files stay untouched");
    } else {
        say!(o, "No Ultimate ASI Loader: the models are added to the game's own archive (the uninstall takes them out again)");
    }
    let n = rpf::apply(&mt, &key, &models, &mut |p| o(Say::Progress(0.05 + 0.70 * p, "Putting the models into the game".into())))?;
    match n {
        0 => say!(o, "Models: all {} are in already", models.len()),
        n => say!(o, "Models: {n} of {} put in and checked", models.len()),
    }
    match texts.and_then(|e| rpf::apply(&tt, &key, &e, &mut |p| o(Say::Progress(0.75 + 0.10 * p, "Writing the game text".into())))) {
        Ok(0) => say!(o, "Game text: in already"),
        Ok(_) => say!(o, "Game text: written"),
        Err(e) => warn!(o, "The game text was not changed ({e}). The mod works without it."),
    }

    match (smoke, &ex.smoke) {
        (Some(files), _) => {
            let put = Archive::open(st.base(), &key).and_then(|a| extras::smoke_edits(&a, files)).and_then(|e| rpf::apply(&st, &key, &e, &mut |_| {}));
            match put {
                Ok(0) => say!(o, "Gun Barrel Smoke: in already"),
                Ok(_) => say!(o, "Gun Barrel Smoke: in (smoke at the barrel, no bullet trails)"),
                Err(e) => warn!(o, "Gun Barrel Smoke was not put in ({e}). Everything else works."),
            }
        }
        (_, Smoke::Remove) if rpf::undo(&st.archive)? == State::Ours => say!(o, "Gun Barrel Smoke: taken out"),
        _ => {}
    }

    if let Some(d) = &redhook {
        install_redhook(game, d, o)?;
    }
    if set_redhook_ini(game)? {
        say!(o, "RedHook.ini: [DirectXHook] Disabled=true (the mod draws the picture itself)");
    }
    if second {
        fs::remove_file(game.join("dinput8.dll")).map_err(io(&game.join("dinput8.dll")))?;
    }
    if move_loader {
        fs::rename(game.join("dinput8.dll"), game.join("version.dll")).map_err(io(&game.join("dinput8.dll")))?;
        say!(o, "Renamed the Ultimate ASI Loader from dinput8.dll to version.dll (dinput8.dll is the mod's name)");
    }

    let (stamp, iso) = stamp();
    let prev = load_manifest(game).unwrap_or_default();
    let mut m = Manifest { version: pkg.version.clone(), installed_at: iso, files: vec![], backups: prev.backups.clone() };
    let dir = (1..).map(|n| if n == 1 { format!("RDRVR_backup\\{stamp}") } else { format!("RDRVR_backup\\{stamp}-{n}") }).find(|d| !game.join(d).exists()).unwrap();
    let mut kept = vec![];
    for (n, (f, data)) in payload.iter().enumerate() {
        let to = game.join(f);
        o(Say::Progress(0.85 + 0.10 * n as f32 / payload.len() as f32, "Copying the mod".into()));
        let want = rpf::sha(data);
        let data = merged.as_ref().filter(|_| f == "RDRVR.ini").unwrap_or(data);
        if let Ok(old) = fs::read(&to) {
            let h = rpf::sha(&old);
            if h != want && old != *data && !prev.files.iter().any(|x| x.file.eq_ignore_ascii_case(f) && x.sha256 == h) {
                put_file(&game.join(&dir).join(f), &old)?;
                kept.push(f.clone());
                say!(o, "Kept your {f} in {dir}");
            }
        }
        if !kept.is_empty() && m.backups.last().map_or(true, |b| b.dir != dir) {
            m.backups.push(Backup { dir: dir.clone(), files: vec![] });
        }
        if let Some(b) = m.backups.last_mut().filter(|b| b.dir == dir) {
            b.files = kept.clone();
        }
        m.files.push(Filed { file: f.clone(), sha256: want });
        if n == 0 || kept.last() == Some(f) {
            save_manifest(game, &m, &prev)?;
        }
        put_file(&to, data)?;
    }
    for f in LEFTOVERS {
        let _ = fs::remove_file(game.join(f));
    }
    let me = std::env::current_exe().map_err(|e| e.to_string())?;
    let (own, _) = split_exe()?;
    let mut b = vec![0u8; own as usize];
    File::open(&me).and_then(|mut f| f.read_exact(&mut b)).map_err(io(&me))?;
    if me.parent() != Some(game) || me.file_name() != Some(UNINSTALLER.as_ref()) {
        put_file(&game.join(UNINSTALLER), &b)?;
        put_file(&game.join("RDRVR_Uninstall.cmd"), format!("@start \"\" \"%~dp0{UNINSTALLER}\"\r\n").as_bytes())?;
    }
    m.files.push(Filed { file: "RDRVR_Uninstall.cmd".into(), sha256: String::new() });
    save_manifest(game, &m, &Manifest::default())?;
    say!(o, "Mod files: {} copied and checked", payload.len());

    o(Say::Progress(0.97, "Making the pocket watch's dial and the map board's map".into()));
    let dial = game.join(r"RDRVR_Converter\rdrvr_watch_dial.exe");
    if dial.is_file() {
        match Command::new(&dial).arg(game).creation_flags(NO_WINDOW).output() {
            Ok(r) if r.status.success() => say!(o, "Pocket watch: dial made from your own game files"),
            _ => warn!(o, "The pocket watch's dial was not made; the watch shows none. Everything else works."),
        }
        if game.join("RDRVR_map.bin").is_file() {
            say!(o, "Map board: map made from your own game files");
        } else {
            warn!(o, "The map board's map was not made, so there is no map board. Everything else works.");
        }
    }
    if l.headset.is_none() {
        warn!(o, "No VR headset software is set on this PC. Install yours (SteamVR, Meta Quest Link, Virtual Desktop...) before you play.");
    }
    o(Say::Progress(1.0, "Done".into()));
    say!(o, "John Unchained {} is installed.", pkg.version);
    Ok(())
}

fn save_manifest(game: &Path, m: &Manifest, also: &Manifest) -> Res<()> {
    let mut m = m.clone();
    for f in &also.files {
        if !m.files.iter().any(|x| x.file.eq_ignore_ascii_case(&f.file)) {
            m.files.push(f.clone());
        }
    }
    let p = game.join(MANIFEST);
    let tmp = game.join("RDRVR_install.json.tmp");
    let mut f = File::create(&tmp).map_err(io(&tmp))?;
    f.write_all(serde_json::to_string_pretty(&m).unwrap().as_bytes()).and_then(|_| f.sync_all()).map_err(io(&tmp))?;
    drop(f);
    fs::rename(&tmp, &p).map_err(io(&p))
}

fn inside(game: &Path, f: &str) -> Option<PathBuf> {
    let ok = !f.is_empty() && !f.contains(':') && !f.starts_with(['\\', '/']) && !f.split(['\\', '/']).any(|p| p == "..");
    ok.then(|| game.join(f))
}

pub fn uninstall(game: &Path, o: Out) -> Res<()> {
    check_closed(game)?;
    let m = load_manifest(game);
    let mut any = m.is_some();
    o(Say::Progress(0.1, "Taking the models and the text out".into()));
    any |= archives_back(game, o)?;
    let Some(m) = m else {
        return if any { Ok(()) } else { Err(format!("John Unchained is not installed in {}", game.display())) };
    };
    o(Say::Progress(0.6, "Removing the mod's files".into()));
    let mut dirs = vec![];
    for f in m.files.iter().map(|f| f.file.as_str()).chain(RUNTIME.iter().copied()) {
        let Some(p) = inside(game, f) else { continue };
        if p.is_file() {
            fs::remove_file(&p).map_err(io(&p))?;
        }
        if let Some(d) = p.parent().filter(|d| *d != game) {
            dirs.push(d.to_path_buf());
        }
    }
    dirs.sort();
    dirs.dedup();
    for d in dirs {
        let _ = fs::remove_dir(d);
    }
    say!(o, "Removed the mod's files");
    let mut back = std::collections::HashSet::new();
    for b in &m.backups {
        for f in &b.files {
            let (Some(from), Some(to)) = (inside(game, &format!("{}\\{f}", b.dir)), inside(game, f)) else { continue };
            if back.contains(f) || !from.is_file() {
                continue;
            }
            put_file(&to, &fs::read(&from).map_err(io(&from))?)?;
            back.insert(f.clone());
            say!(o, "Put your {f} back");
        }
    }
    for b in &m.backups {
        for f in &b.files {
            let (Some(from), Some(to)) = (inside(game, &format!("{}\\{f}", b.dir)), inside(game, f)) else { continue };
            if from.is_file() && to.is_file() {
                let _ = fs::remove_file(from);
            }
        }
        if let Some(d) = inside(game, &b.dir) {
            for f in &b.files {
                let _ = Path::new(f).parent().map(|s| fs::remove_dir(d.join(s)));
            }
            let _ = fs::remove_dir(&d);
        }
    }
    let _ = fs::remove_dir(game.join("RDRVR_backup"));
    fs::remove_file(game.join(MANIFEST)).map_err(io(&game.join(MANIFEST)))?;
    if let Some(l) = std::env::var_os("LOCALAPPDATA") {
        say!(o, "Your settings are kept in {}", Path::new(&l).join("RDRVR").display());
    }
    say!(o, "RedHook was left in place{}.", if extras::has_reality(game) { ", and so was Reality Redemption" } else { "" });
    o(Say::Progress(1.0, "Done".into()));
    say!(o, "John Unchained is removed.");
    Ok(())
}

fn old_text_undo(archive: &Path) -> Res<bool> {
    let with = |x: &str| PathBuf::from(format!("{}{x}", archive.display()));
    let (mark, bak) = (with(".ju-text"), with(".before-ju-text.bak"));
    let Ok(s) = fs::read_to_string(&mark) else { return Ok(false) };
    let want = s.lines().find_map(|l| l.strip_prefix("sha256=")).unwrap_or("").trim().to_string();
    let in_game = archive.parent().and_then(Path::parent).is_some_and(|p| !p.ends_with("update"));
    if !archive.is_file() || rpf::sha(&fs::read(archive).map_err(io(archive))?) != want || (in_game && !bak.is_file()) {
        return Ok(false);
    }
    if bak.is_file() {
        fs::rename(&bak, archive).map_err(io(archive))?;
    } else {
        fs::remove_file(archive).map_err(io(archive))?;
    }
    fs::remove_file(&mark).map_err(io(&mark))?;
    Ok(true)
}

pub fn remove_self() {
    let Ok(me) = std::env::current_exe() else { return };
    if me.file_name() == Some(UNINSTALLER.as_ref()) {
        let _ = Command::new("cmd").raw_arg(format!("/c ping -n 3 127.0.0.1 >nul & del \"{}\"", me.display())).creation_flags(NO_WINDOW).spawn();
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::rpf::tests::{key_bytes, make, res};
    use crate::text::tests::table;

    fn tree(d: &Path) -> BTreeMap<String, String> {
        fn go(r: &Path, d: &Path, m: &mut BTreeMap<String, String>) {
            for e in fs::read_dir(d).unwrap().flatten() {
                if e.path().is_dir() {
                    go(r, &e.path(), m)
                } else {
                    m.insert(e.path().strip_prefix(r).unwrap().display().to_string(), rpf::sha(&fs::read(e.path()).unwrap()));
                }
            }
        }
        let mut m = BTreeMap::new();
        go(d, d, &mut m);
        m
    }
    fn fake_game(name: &str) -> PathBuf {
        let g = std::env::temp_dir().join("ju_setup_tests").join(name).join("Red Dead Redemption");
        let _ = fs::remove_dir_all(&g);
        fs::create_dir_all(g.join("game")).unwrap();
        let mut exe = vec![0u8; 300_000];
        exe[60] = 128;
        exe[136..140].copy_from_slice(&0x6711_591du32.to_le_bytes());
        exe[200_000..200_032].copy_from_slice(&key_bytes());
        fs::write(g.join("RDR.exe"), exe).unwrap();
        make(&g.join(r"game\fragments.rpf"), "fragments", &[("a.wft", res(138, 1, 5000), true), ("b.wft", res(138, 2, 300), true)], true);
        make(&g.join(r"game\strings_d11generic.rpf"), "strings", &[("t.strtbl", table(&[&[("K", "game text")]]), false)], true);
        make(&g.join(r"game\tune_d11generic.rpf"), "tune", &[("other.fx", vec![1; 300], false)], true);
        fs::write(g.join("RedHook.dll"), "rh").unwrap();
        fs::write(g.join("winmm.dll"), "rh").unwrap();
        fs::write(g.join("RedHook.ini"), "[Scripts]\r\nA=1\r\n[DirectXHook]\r\n; note\r\nDisabled=true\r\n").unwrap();
        fs::write(g.join("RDRVR.ini"), "the player's own").unwrap();
        g
    }
    fn pkg(v: &str, model: u8) -> Package {
        let mut files = BTreeMap::new();
        for (k, d) in [
            ("payload/dinput8.dll", v.as_bytes().to_vec()),
            ("payload/RDRVR.ini", format!("ini {v}").into_bytes()),
            ("payload/RDRVR_Launcher/RDRVR_Launcher.exe", v.as_bytes().to_vec()),
            ("models/a.wft", res(138, model, 7000)),
            ("text/text_changes.tsv", b"# note\nstrings/t.strtbl\t0\tK\tour text\n".to_vec()),
        ] {
            files.insert(k.to_string(), d);
        }
        Package { version: v.into(), files }
    }
    fn quiet() -> impl FnMut(Say) {
        |s| {
            if let Say::Line(l) | Say::Warn(l) = s {
                println!("{l}")
            }
        }
    }

    #[test]
    fn install_upgrade_uninstall_gives_the_folder_back() {
        for loader in [false, true] {
            let g = fake_game(&format!("full{loader}"));
            if loader {
                let w: Vec<u8> = "Ultimate-ASI-Loader-x64".encode_utf16().flat_map(u16::to_le_bytes).collect();
                fs::write(g.join("dinput8.dll"), w).unwrap();
            }
            let mut before = tree(&g);
            install(&g, &pkg("1", 9), &Extras::default(), &mut quiet()).unwrap();
            assert_eq!(fs::read(g.join("dinput8.dll")).unwrap(), b"1");
            let ar = g.join(if loader { r"update\game\fragments.rpf" } else { r"game\fragments.rpf" });
            assert_eq!(Archive::open(&ar, &Key::new(&key_bytes())).unwrap().read("fragments/a.wft", false).unwrap(), res(138, 9, 7000));
            let once = tree(&g);
            install(&g, &pkg("1", 9), &Extras::default(), &mut quiet()).unwrap();
            let mut twice = tree(&g);
            twice.insert(MANIFEST.into(), once[MANIFEST].clone());
            assert_eq!(once, twice, "installing again changes nothing");
            install(&g, &pkg("2", 8), &Extras::default(), &mut quiet()).unwrap();
            uninstall(&g, &mut quiet()).unwrap();
            fs::remove_file(g.join(UNINSTALLER)).unwrap();
            if loader {
                let l = before.remove("dinput8.dll").unwrap();
                before.insert("version.dll".into(), l);
            }
            assert_eq!(tree(&g), before);
            assert!(!g.join("RDRVR_Launcher").exists() && !g.join("RDRVR_backup").exists());
        }
    }
    #[test]
    fn a_second_loader_goes() {
        let g = fake_game("second");
        let w: Vec<u8> = "Ultimate-ASI-Loader-x64".encode_utf16().flat_map(u16::to_le_bytes).collect();
        fs::write(g.join("version.dll"), &w).unwrap();
        fs::write(g.join("dinput8.dll"), &w).unwrap();
        install(&g, &pkg("1", 9), &Extras::default(), &mut quiet()).unwrap();
        assert_eq!(fs::read(g.join("dinput8.dll")).unwrap(), b"1");
        uninstall(&g, &mut quiet()).unwrap();
        assert!(!g.join("dinput8.dll").exists() && g.join("version.dll").exists());
    }
    #[test]
    fn refused_before_anything_changes() {
        let g = fake_game("refused");
        let mut p = pkg("1", 9);
        p.files.insert("models/unknown.wft".into(), res(138, 1, 10));
        let before = tree(&g);
        assert!(install(&g, &p, &Extras::default(), &mut quiet()).is_err());
        assert_eq!(tree(&g), before);
        use std::os::windows::fs::OpenOptionsExt;
        let hold = OpenOptions::new().read(true).share_mode(1).open(g.join("RDR.exe")).unwrap();
        assert!(install(&g, &pkg("1", 9), &Extras::default(), &mut quiet()).unwrap_err().contains("running"));
        drop(hold);
        assert_eq!(tree(&g), before);
    }
    #[test]
    fn redhook_from_the_web() {
        let g = fake_game("redhook_web");
        for f in ["RedHook.dll", "winmm.dll", "RedHook.ini"] {
            fs::remove_file(g.join(f)).unwrap();
        }
        let to = g.parent().unwrap().join("r.zip");
        assert!(fetch(REDHOOK_ZIP, &"0".repeat(64), &to).is_err() && !to.exists(), "another file is refused");
        assert!(fetch("https://github.com/K3rhos/RedHookSDK/releases/download/v0.8/none.zip", REDHOOK_SHA, &to).is_err());
        assert!(fetch(&REDHOOK_ZIP.replace("https", "http"), REDHOOK_SHA, &to).is_err(), "https only");
        install(&g, &pkg("1", 9), &Extras::default(), &mut quiet()).unwrap();
        assert!(rpf::sha(&fs::read(g.join("RedHook.dll")).unwrap()).starts_with("8d6cacac1a8a9f56") && g.join("winmm.dll").is_file());
        assert!(!set_redhook_ini(&g).unwrap(), "its DirectX hook is off");
    }
    #[test]
    fn redhook_from_a_download() {
        let g = fake_game("redhook");
        for f in ["RedHook.dll", "winmm.dll", "RedHook.ini"] {
            fs::remove_file(g.join(f)).unwrap();
        }
        let dl = g.parent().unwrap().join("dl");
        let _ = fs::remove_dir_all(&dl);
        fs::create_dir_all(dl.join("x")).unwrap();
        fs::write(dl.join(r"x\RedHook.dll"), "new").unwrap();
        fs::write(dl.join(r"x\winmm.dll"), "new").unwrap();
        let tar = r"C:\Windows\System32\tar.exe";
        let z = dl.join("RedHook-192-0-8.zip");
        assert!(Command::new(tar).args(["-a", "-cf"]).arg(&z).arg("-C").arg(&dl).arg("x").status().unwrap().success());
        assert_eq!(find_redhook(&[dl]).unwrap(), z);
        install_redhook(&g, &z, &mut quiet()).unwrap();
        assert_eq!(fs::read(g.join("RedHook.dll")).unwrap(), b"new");
        assert!(set_redhook_ini(&g).unwrap() && !set_redhook_ini(&g).unwrap());
    }
    #[test]
    fn the_old_installers_record_is_read() {
        let one = "\u{feff}{\"version\":\"0.6\",\"installedAt\":\"x\",\"files\":{\"file\":\"a\",\"sha256\":\"b\"},\"backups\":[{\"dir\":\"d\",\"files\":\"f\"}]}";
        let m: Manifest = serde_json::from_str(one.trim_start_matches('\u{feff}')).unwrap();
        assert_eq!((m.files.len(), m.backups[0].files.len()), (1, 1));
        assert!(inside(Path::new("C:\\g"), "..\\x").is_none() && inside(Path::new("C:\\g"), "C:\\x").is_none());
    }
    #[test]
    fn an_update_keeps_the_players_own_ini_changes() {
        let ours = "[A]\r\nx=1 ; note\r\ny=2\r\n[B]\r\nx=5\r\n; y=9\r\n";
        let new = "; v2\r\n[A]\r\nx=1\r\ny=3\r\nz=7\r\n[B]\r\nx=6\r\n";
        assert_eq!(carry_ini(ours, ours, new), None, "untouched: the new one as it is");
        let theirs = "[A]\r\nx = 1\r\ny=2\r\nmine=1\r\n[b]\r\nX=0.5 ; mine\r\n";
        let (s, n) = carry_ini(ours, theirs, new).unwrap();
        assert_eq!((s.as_str(), n), ("; v2\r\n[A]\r\nx=1\r\ny=3\r\nz=7\r\n[b]\r\nX=0.5\r\n".replace("[b]\r\nX=", "[B]\r\nX=").as_str(), 1));
        assert_eq!(carry_ini("", theirs, new), None, "nothing to compare with");
        let g = fake_game("carry");
        let mut p = pkg("1", 9);
        p.files.insert("payload/RDRVR.ini".into(), ours.as_bytes().to_vec());
        install(&g, &p, &Extras::default(), &mut |_| {}).unwrap();
        fs::write(g.join("RDRVR.ini"), theirs).unwrap();
        for v in ["2", "3"] {
            p.version = v.into();
            p.files.insert("payload/RDRVR.ini".into(), new.replace("v2", v).into_bytes());
            install(&g, &p, &Extras::default(), &mut |_| {}).unwrap();
            let s = fs::read_to_string(g.join("RDRVR.ini")).unwrap();
            assert!(s.contains(&format!("; {v}")) && s.contains("[B]\r\nX=0.5") && s.contains("y=3"), "{s}");
            assert_eq!(installed_version(&g).as_deref(), Some(v));
        }
        uninstall(&g, &mut |_| {}).unwrap();
        assert!(!g.join(SHIPPED_INI).exists());
    }
    #[test]
    fn ini_keeps_the_rest() {
        assert_eq!(ini_set("[A]\r\nx=1\r\n[DirectXHook]\r\nDisabled = false\r\ny=2\r\n", "DirectXHook", "Disabled", "true"), "[A]\r\nx=1\r\n[DirectXHook]\r\nDisabled=true\r\ny=2\r\n");
        assert_eq!(ini_set("[DirectXHook]\r\nUseVMT=false\r\n[Misc]\r\n", "DirectXHook", "Disabled", "true"), "[DirectXHook]\r\nUseVMT=false\r\nDisabled=true\r\n[Misc]\r\n");
        assert_eq!(ini_set("", "DirectXHook", "Disabled", "true"), "[DirectXHook]\r\nDisabled=true\r\n");
    }
}

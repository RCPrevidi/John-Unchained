//! Other people's mods the setup can put in on request. Their makers do not allow the files to be passed on, so the player
//! downloads them (page, field and Browse in the window) and the setup does the rest.
//!   Reality Redemption   goes in FIRST, by its own installer, its two paths filled in; the player presses its buttons.
//!                        That installer goes on only with ScriptHookRDR.dll in the game folder: the setup puts it there
//!   Gun Barrel Smoke     goes in LAST, over whatever else is there: two small text files in tune_d11generic.rpf. Reality
//!                        Redemption's own barrel smoke does not show in VR; this one does, and it takes the bullet trails away

use crate::install::{check_closed, find_loader, find_named, free_space, io, unpack, Out, Say};
use crate::rpf::{Archive, Edit, Res};
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, SystemTime};

pub const REALITY_URL: &str = "https://www.nexusmods.com/reddeadredemption/mods/219?tab=files";
pub const HOOK_URL: &str = "https://www.nexusmods.com/reddeadredemption/mods/164?tab=files";
pub const HOOK_DLL: &str = "ScriptHookRDR.dll";
pub const SMOKE_URL: &str = "https://www.nexusmods.com/reddeadredemption/mods/430?tab=files";
const REALITY_EXE: &str = "Reality Redemption Installer.exe";
const SMOKE: [(&str, &str, &str); 2] = [
    ("rdr2.fx", "tune/settings/rdr2.fx", "RMPTFX"),
    ("base_shotgun.weap", "tune/settings/weapons/base_shotgun.weap", "MuzzleFlashFx"),
];

#[derive(Default, Clone, Debug, PartialEq)]
pub enum Smoke {
    /// as it is: in stays in, out stays out
    #[default]
    Keep,
    Remove,
    From(PathBuf),
}
/// What the player ticked and where the downloads are.
#[derive(Default, Clone, Debug, PartialEq)]
pub struct Extras {
    pub reality: Option<PathBuf>,
    /// ScriptHookRDR, which Reality Redemption's installer asks for
    pub hook: Option<PathBuf>,
    pub smoke: Smoke,
    pub redhook: Option<PathBuf>,
}

impl Extras {
    /// For the same program started again (as administrator).
    pub fn to_args(&self) -> Vec<String> {
        let mut v = vec![];
        let mut p = |k: &str, p: &Path| v.extend([k.to_string(), p.display().to_string()]);
        if let Some(r) = &self.reality {
            p("--reality", r);
        }
        if let Some(r) = &self.hook {
            p("--scripthook", r);
        }
        if let Some(r) = &self.redhook {
            p("--redhook", r);
        }
        match &self.smoke {
            Smoke::Keep => {}
            Smoke::Remove => v.push("--no-smoke".into()),
            Smoke::From(s) => p("--smoke", s),
        }
        v
    }
    pub fn from_args(a: &[String]) -> Extras {
        let after = |k: &str| a.iter().position(|x| x == k).and_then(|i| a.get(i + 1)).map(PathBuf::from);
        Extras {
            reality: after("--reality"),
            hook: after("--scripthook"),
            redhook: after("--redhook"),
            smoke: match after("--smoke") {
                Some(p) => Smoke::From(p),
                None if a.iter().any(|x| x == "--no-smoke") => Smoke::Remove,
                None => Smoke::Keep,
            },
        }
    }
}

/// The folder in `d` (or up to `depth` below it) that has the file `name`.
fn folder_with(d: &Path, name: &str, depth: u32) -> Option<PathBuf> {
    if d.join(name).is_file() {
        return Some(d.into());
    }
    if depth == 0 {
        return None;
    }
    fs::read_dir(d).ok()?.flatten().filter(|e| e.path().is_dir()).find_map(|e| folder_with(&e.path(), name, depth - 1))
}

pub fn find_reality(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["reality redemption", "reality_redemption", "realityredemption"], &|d| folder_with(d, REALITY_EXE, 2).is_some())
}
pub fn find_hook(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["scripthookrdr", "scripthook rdr"], &|d| folder_with(d, HOOK_DLL, 2).is_some())
}
pub fn find_smoke(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["gun barrel smoke", "gun_barrel_smoke"], &|d| folder_with(d, SMOKE[0].0, 2).is_some())
}

// ---- Gun Barrel Smoke

/// The two files out of the download, checked; nothing of the game is touched.
pub fn read_smoke(from: &Path) -> Res<Vec<Edit>> {
    let tmp = std::env::temp_dir().join(format!("ju_smoke_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    let r = (|| {
        let root = if from.is_dir() {
            from.to_path_buf()
        } else {
            unpack(from, &tmp)?;
            tmp.clone()
        };
        SMOKE
            .iter()
            .map(|(name, path, word)| {
                let d = folder_with(&root, name, 4).ok_or_else(|| format!("Gun Barrel Smoke: there is no {name} in {}", from.display()))?;
                let p = d.join(name);
                let data = fs::read(&p).map_err(io(&p))?;
                if data.len() > 200_000 || !data.windows(word.len()).any(|w| w == word.as_bytes()) {
                    return Err(format!("Gun Barrel Smoke: {name} in {} is not the file it should be", from.display()));
                }
                Ok(Edit { path: path.to_string(), data })
            })
            .collect()
    })();
    let _ = fs::remove_dir_all(&tmp);
    r
}
/// As this archive stores them (most are compressed in it).
pub fn smoke_edits(a: &Archive, files: Vec<Edit>) -> Res<Vec<Edit>> {
    files.into_iter().map(|e| a.packed(e)).collect()
}

// ---- Reality Redemption

/// Its archives and the loader that makes the game read them.
pub fn has_reality(game: &Path) -> bool {
    ["mapres.rpf", "grassres.rpf", "vfx.rpf"].iter().all(|n| game.join(r"update\game").join(n).is_file()) && find_loader(game).is_some()
}
/// ScriptHookRDR.dll alone: its own loader is not needed beside the Ultimate ASI Loader, and has the mod's file name.
pub fn install_hook(game: &Path, from: &Path, o: Out) -> Res<()> {
    let tmp = std::env::temp_dir().join(format!("ju_hook_{}", std::process::id()));
    let _ = fs::remove_dir_all(&tmp);
    let r = (|| {
        let root = if from.is_dir() {
            from.to_path_buf()
        } else {
            unpack(from, &tmp)?;
            tmp.clone()
        };
        let d = folder_with(&root, HOOK_DLL, 3).ok_or_else(|| format!("{HOOK_DLL} is not in {}", from.display()))?;
        let to = game.join(HOOK_DLL);
        fs::copy(d.join(HOOK_DLL), &to).map_err(io(&to))?;
        o(Say::Line("ScriptHookRDR.dll is in (Reality Redemption asks for it)".into()));
        Ok(())
    })();
    let _ = fs::remove_dir_all(&tmp);
    r
}
fn update_files(game: &Path) -> BTreeMap<PathBuf, (u64, Option<SystemTime>)> {
    let d = fs::read_dir(game.join(r"update\game")).into_iter().flatten().flatten();
    d.filter_map(|e| e.metadata().ok().filter(|m| m.is_file()).map(|m| (e.path(), (m.len(), m.modified().ok())))).collect()
}
/// What its installer reads at its start.
fn settings(game: &Path, rr: &Path) -> String {
    format!("game_path = {}\r\nmod_path = {}\r\n", game.display(), rr.display())
}
/// (its Installer folder, its .rr file)
fn parts(root: &Path) -> Option<(PathBuf, PathBuf)> {
    let inst = folder_with(root, REALITY_EXE, 3)?;
    let rr = [inst.parent()?, &inst].iter().find_map(|d| {
        fs::read_dir(d).ok()?.flatten().map(|e| e.path()).find(|p| p.extension().is_some_and(|x| x.eq_ignore_ascii_case("rr")))
    })?;
    Some((inst, rr))
}
/// Before anything is changed: is there something to install, and room for it?
pub fn check_reality(game: &Path, from: &Path) -> Res<()> {
    if from.is_dir() {
        parts(from).ok_or_else(|| format!("Reality Redemption's installer and .rr file are not in {}", from.display()))?;
    } else {
        let n = fs::metadata(from).map_err(io(from))?.len();
        let at = from.parent().unwrap_or(from);
        if free_space(at) < n + n / 4 {
            return Err(format!("Not enough free space beside {} to unpack it: {:.0} GB needed.", from.display(), (n + n / 4) as f64 / 1e9 + 1.0));
        }
    }
    if free_space(game) < 15 << 30 {
        return Err("Not enough free space on the game's drive for Reality Redemption: 15 GB needed.".into());
    }
    Ok(())
}

pub fn install_reality(game: &Path, from: &Path, o: Out) -> Res<()> {
    let tmp = from.parent().unwrap_or(from).join(format!("Reality Redemption (unpacked by John Unchained's setup {})", std::process::id()));
    let r = (|| {
        let root = if from.is_dir() {
            from.to_path_buf()
        } else {
            o(Say::Line("Unpacking Reality Redemption: this takes a few minutes".into()));
            let total = fs::metadata(from).map_err(io(from))?.len() as f32 * 1.12;
            fs::create_dir(&tmp).map_err(io(&tmp))?;
            let done = std::sync::atomic::AtomicBool::new(false);
            std::thread::scope(|s| {
                let w = s.spawn(|| {
                    let r = unpack(from, &tmp);
                    done.store(true, std::sync::atomic::Ordering::Release);
                    r
                });
                while !done.load(std::sync::atomic::Ordering::Acquire) {
                    o(Say::Progress((size_of_tree(&tmp) as f32 / total).min(0.99), "Unpacking Reality Redemption".into()));
                    std::thread::sleep(Duration::from_millis(400));
                }
                w.join().unwrap_or_else(|_| Err("unpacking failed".into()))
            })?;
            tmp.clone()
        };
        let (inst, rr) = parts(&root).ok_or("Reality Redemption's installer and .rr file are not in the download. Download it again.")?;
        let ini = inst.join("rr_installer.txt");
        fs::write(&ini, settings(game, &rr)).map_err(io(&ini))?;
        let before = update_files(game);
        o(Say::Warn("Reality Redemption's own installer is open now. Click through it: Next, Next, choose what you want, Install. That takes a while. Close it when it says it is done; this setup then goes on by itself.".into()));
        o(Say::Progress(0.99, "Waiting for Reality Redemption's installer".into()));
        let exe = inst.join(REALITY_EXE);
        Command::new(&exe).current_dir(&inst).status().map_err(io(&exe))?;
        check_closed(game)?;
        if update_files(game) == before || !has_reality(game) {
            return Err("Reality Redemption's installer was closed before it installed the mod. Click Install to try again, or untick Reality Redemption.".to_string());
        }
        o(Say::Line("Reality Redemption is in".into()));
        Ok(())
    })();
    if tmp.is_dir() {
        let _ = fs::remove_dir_all(&tmp); // (made above, by us)
    }
    r
}
fn size_of_tree(d: &Path) -> u64 {
    let f = |e: fs::DirEntry| e.metadata().map_or(0, |m| if m.is_dir() { size_of_tree(&e.path()) } else { m.len() });
    fs::read_dir(d).into_iter().flatten().flatten().map(f).sum()
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn hook_dll_alone() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("hook");
        let _ = fs::remove_dir_all(&d);
        let (dl, game) = (d.join("ScriptHookRDR-164"), d.join("game"));
        fs::create_dir_all(dl.join("ScriptHookRDR")).unwrap();
        fs::create_dir_all(&game).unwrap();
        fs::write(dl.join("ScriptHookRDR/dinput8.dll"), "its loader").unwrap();
        assert_eq!(find_hook(&[d.clone()]), None);
        assert!(install_hook(&game, &dl, &mut |_| {}).is_err());
        fs::write(dl.join("ScriptHookRDR").join(HOOK_DLL), "x").unwrap();
        assert_eq!(find_hook(&[d.clone()]), Some(dl.clone()));
        install_hook(&game, &dl, &mut |_| {}).unwrap();
        assert!(game.join(HOOK_DLL).is_file() && !game.join("dinput8.dll").exists());
    }
    #[test]
    fn args_there_and_back() {
        for smoke in [Smoke::Keep, Smoke::Remove, Smoke::From(r"C:\a b\s.7z".into())] {
            let e = Extras { reality: Some(r"D:\x y\Reality Redemption.rar".into()), hook: Some(r"D:\x y\h.zip".into()), smoke, redhook: Some("r".into()) };
            assert_eq!(Extras::from_args(&e.to_args()), e);
        }
        assert_eq!(Extras::from_args(&[]), Extras::default());
    }
    #[test]
    fn reality_found_and_told_where() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("reality");
        let _ = fs::remove_dir_all(&d);
        let r = d.join(r"Reality Redemption 4.2 219\Reality Redemption 4.2");
        fs::create_dir_all(r.join("Installer")).unwrap();
        fs::write(r.join("Installer").join(REALITY_EXE), "x").unwrap();
        assert!(check_reality(&d, &d).is_err(), "no .rr yet");
        fs::write(r.join("RealityRedemption-v4.2.rr"), "x").unwrap();
        let from = find_reality(&[d.clone()]).unwrap();
        let (i, rr) = parts(&from).unwrap();
        assert_eq!((i, rr.clone()), (r.join("Installer"), r.join("RealityRedemption-v4.2.rr")));
        assert_eq!(settings(Path::new(r"C:\G"), &rr), format!("game_path = C:\\G\r\nmod_path = {}\r\n", rr.display()));
    }
    #[test]
    fn a_wrong_smoke_file_is_refused() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("smoke_bad");
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        assert!(read_smoke(&d).is_err());
        fs::write(d.join("rdr2.fx"), "RMPTFX").unwrap();
        fs::write(d.join("base_shotgun.weap"), "something else").unwrap();
        assert!(read_smoke(&d).is_err());
        fs::write(d.join("base_shotgun.weap"), "MuzzleFlashFx").unwrap();
        assert_eq!(read_smoke(&d).unwrap().len(), 2);
    }
}

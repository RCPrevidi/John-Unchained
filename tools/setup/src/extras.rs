
use crate::install::{check_closed, find_all, find_loader, find_named, free_space, io, names_in, unpack, Out, Say};
use crate::rpf::{Archive, Edit, Res};
use std::collections::BTreeMap;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, SystemTime};

pub const REALITY_URL: &str = "https://www.nexusmods.com/reddeadredemption/mods/219?tab=files&file_id=1684";
pub const REALITY_MAX: Version = (4, 2);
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
    #[default]
    Keep,
    Remove,
    From(PathBuf),
}
#[derive(Default, Clone, Debug, PartialEq)]
pub struct Extras {
    pub reality: Option<PathBuf>,
    pub hook: Option<PathBuf>,
    pub smoke: Smoke,
    pub redhook: Option<PathBuf>,
}

impl Extras {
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
    let mut v = find_all(dirs, &["reality redemption", "reality_redemption", "realityredemption"], &|d| folder_with(d, REALITY_EXE, 2).is_some());
    v.retain(|p| !name_of(p).to_lowercase().contains("hotfix"));
    let good = v.iter().rposition(|p| !too_new(version_in(&name_of(p))));
    good.or(v.len().checked_sub(1)).map(|i| v.swap_remove(i))
}
pub fn find_hook(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["scripthookrdr", "scripthook rdr"], &|d| folder_with(d, HOOK_DLL, 2).is_some())
}
pub fn find_smoke(dirs: &[PathBuf]) -> Option<PathBuf> {
    find_named(dirs, &["gun barrel smoke", "gun_barrel_smoke"], &|d| folder_with(d, SMOKE[0].0, 2).is_some())
}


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
pub fn smoke_edits(a: &Archive, files: Vec<Edit>) -> Res<Vec<Edit>> {
    files.into_iter().map(|e| a.packed(e)).collect()
}


pub type Version = (u32, u32);

fn name_of(p: &Path) -> String {
    p.file_name().unwrap_or_default().to_string_lossy().into_owned()
}
fn version_in(name: &str) -> Option<Version> {
    let l = name.to_lowercase();
    let b = l[l.find("redemption")? + "redemption".len()..].as_bytes();
    let digits = |i: usize| b[i..].iter().take_while(|c| c.is_ascii_digit()).count();
    let num = |i: usize, n: usize| std::str::from_utf8(&b[i..i + n]).ok()?.parse().ok();
    let mut i = 0;
    while i < b.len() {
        let n = digits(i);
        if n > 0 && b.get(i + n) == Some(&b'.') {
            let m = digits(i + n + 1);
            if m > 0 {
                return Some((num(i, n)?, num(i + n + 1, m)?));
            }
        }
        i += n.max(1);
    }
    None
}
pub fn too_new(v: Option<Version>) -> bool {
    v.is_some_and(|v| v > REALITY_MAX)
}
pub fn reality_version(from: &Path) -> Option<Version> {
    let rr = if from.is_dir() {
        parts(from).map(|p| p.1.display().to_string())
    } else {
        names_in(from).into_iter().find(|l| l.to_lowercase().ends_with(".rr"))
    };
    let inside = rr.and_then(|p| p.rsplit(['/', '\\']).find_map(version_in));
    inside.or_else(|| version_in(&name_of(from)))
}
pub fn too_new_says(v: Version) -> String {
    format!(
        "This is Reality Redemption {}.{}. From 4.3 on its clouds and grass show in one eye only in VR: use {}.{} instead (on its page under Old files; the button opens it).",
        v.0, v.1, REALITY_MAX.0, REALITY_MAX.1
    )
}

pub fn has_reality(game: &Path) -> bool {
    ["mapres.rpf", "grassres.rpf", "vfx.rpf", "shaders.rpf"].iter().any(|n| game.join(r"update\game").join(n).is_file()) && find_loader(game).is_some()
}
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
type Files = BTreeMap<PathBuf, (u64, Option<SystemTime>)>;
fn update_files(game: &Path) -> Files {
    fn add(d: &Path, v: &mut Files) {
        for e in fs::read_dir(d).into_iter().flatten().flatten() {
            let (p, Ok(m)) = (e.path(), e.metadata()) else { continue };
            if m.is_dir() {
                add(&p, v);
            } else if p.extension().is_some_and(|x| x.eq_ignore_ascii_case("rpf")) {
                v.insert(p, (m.len(), m.modified().ok()));
            }
        }
    }
    let mut v = Files::new();
    add(&game.join("update"), &mut v);
    v
}
fn went_in(game: &Path, before: &Files) -> bool {
    has_reality(game) || (find_loader(game).is_some() && update_files(game).iter().any(|(p, m)| before.get(p) != Some(m)))
}
fn settings(game: &Path, rr: &Path) -> String {
    format!("game_path = {}\r\nmod_path = {}\r\n", game.display(), rr.display())
}
fn parts(root: &Path) -> Option<(PathBuf, PathBuf)> {
    let inst = folder_with(root, REALITY_EXE, 3)?;
    let rr = [inst.parent()?, &inst].iter().find_map(|d| {
        fs::read_dir(d).ok()?.flatten().map(|e| e.path()).find(|p| p.extension().is_some_and(|x| x.eq_ignore_ascii_case("rr")))
    })?;
    Some((inst, rr))
}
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
    if let Some(v) = reality_version(from).filter(|v| too_new(Some(*v))) {
        return Err(format!("{} Nothing was changed.", too_new_says(v)));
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
        o(Say::Warn("Reality Redemption's own installer is open now. Click through it: Next, Next, choose what you want, Install. Leave its Volumetric Clouds out: they are not made for VR. That takes a while. Close it when it says it is done; this setup then goes on by itself.".into()));
        o(Say::Progress(0.99, "Waiting for Reality Redemption's installer".into()));
        let exe = inst.join(REALITY_EXE);
        Command::new(&exe).current_dir(&inst).status().map_err(io(&exe))?;
        check_closed(game)?;
        if !went_in(game, &before) {
            return Err("Reality Redemption's installer was closed before it installed the mod. Click Install to try again, or untick Reality Redemption.".to_string());
        }
        o(Say::Line("Reality Redemption is in".into()));
        Ok(())
    })();
    if tmp.is_dir() {
        let _ = fs::remove_dir_all(&tmp);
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
    fn version_read_from_its_names() {
        for (name, v) in [
            ("Reality Redemption 4.2 219 4.2 2026-07-25T22-24Z g3MmMtWwJ.rar", Some((4, 2))),
            ("Reality Redemption 4.3 219 4.3 2026-12-18T16-56Z abcdefghi.rar", Some((4, 3))),
            ("Reality Redemption 4.3-219-4-3-1797595000.rar", Some((4, 3))),
            ("Reality Redemption BETA 3.0 PC-219-beta-3-0-0-1733638500.7z", Some((3, 0))),
            ("RealityRedemption-v4.2.rr", Some((4, 2))),
            ("REALITY_REDEMPTION v4.10.1 (1).zip", Some((4, 10))),
            ("Reality Redemption.rar", None),
            ("Reality Redemption 4.", None),
            ("Reality Redemption 219 .rar", None),
            ("Reality Redemption 99999999999.1", None),
            ("Something 4.3.rar", None),
            ("Réality Redemption é4.3", Some((4, 3))),
            ("", None),
        ] {
            assert_eq!(version_in(name), v, "{name}");
        }
        assert!(too_new(Some((4, 3))) && too_new(Some((4, 10))) && too_new(Some((5, 0))));
        assert!(!too_new(Some((4, 2))) && !too_new(Some((3, 0))) && !too_new(None));
    }
    #[test]
    fn reality_43_is_refused_and_42_taken_first() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("reality_versions");
        let _ = fs::remove_dir_all(&d);
        let folder = |name: &str, rr: &str| {
            let r = d.join(name);
            fs::create_dir_all(r.join("Installer")).unwrap();
            fs::write(r.join("Installer").join(REALITY_EXE), "x").unwrap();
            fs::write(r.join(rr), "x").unwrap();
            r
        };
        let new = folder("Reality Redemption", "RealityRedemption-v4.3.rr");
        assert_eq!(reality_version(&new), Some((4, 3)));
        assert!(check_reality(&d, &new).unwrap_err().contains("Reality Redemption 4.3"));
        fs::remove_dir_all(&new).unwrap();
        let old = folder("Reality Redemption 4.2", "RealityRedemption.rr");
        assert_eq!(reality_version(&old), Some((4, 2)));
        std::thread::sleep(Duration::from_millis(30));
        let new = folder("Reality Redemption 4.3", "RealityRedemption-v4.3.rr");
        fs::write(d.join("Reality Redemption 4.2 Volumetric Cloud Hotfix.zip"), "x").unwrap();
        assert_eq!(find_reality(&[d.clone()]), Some(old.clone()));
        fs::remove_dir_all(&old).unwrap();
        assert_eq!(find_reality(&[d.clone()]), Some(new.clone()));
        fs::remove_dir_all(&new).unwrap();
        assert_eq!(find_reality(&[d.clone()]), None, "the hotfix alone is nothing to install");
    }
    #[test]
    fn version_read_inside_an_archive() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("reality_zip");
        let _ = fs::remove_dir_all(&d);
        fs::create_dir_all(&d).unwrap();
        let p = d.join("Reality Redemption.zip");
        let mut z = zip::ZipWriter::new(fs::File::create(&p).unwrap());
        z.start_file("Reality Redemption 4.3/RealityRedemption-v4.3.rr", zip::write::SimpleFileOptions::default()).unwrap();
        z.finish().unwrap();
        assert_eq!(reality_version(&p), Some((4, 3)));
        assert!(check_reality(&d, &p).is_err());
        let bad = d.join("Reality Redemption 4.2.rar");
        fs::write(&bad, "half a download").unwrap();
        assert_eq!(reality_version(&bad), Some((4, 2)));
    }
    #[test]
    fn in_with_parts_left_unticked() {
        let d = std::env::temp_dir().join("ju_setup_tests").join("reality_unticked");
        let _ = fs::remove_dir_all(&d);
        let up = d.join(r"update\game");
        fs::create_dir_all(&up).unwrap();
        fs::write(up.join("fragments.rpf"), "ours").unwrap();
        let before = update_files(&d);
        let loader: Vec<u8> = "Ultimate-ASI-Loader".encode_utf16().flat_map(u16::to_le_bytes).collect();
        fs::write(up.join("mapres.rpf"), "x").unwrap();
        assert!(!went_in(&d, &before), "no loader: the game would not read it");
        fs::remove_file(up.join("mapres.rpf")).unwrap();
        fs::write(d.join("dinput8.dll"), &loader).unwrap();
        assert!(!went_in(&d, &before), "closed before it installed anything");
        fs::write(up.join("mapres.rpf"), "x").unwrap();
        assert!(went_in(&d, &before) && has_reality(&d));
        assert!(went_in(&d, &update_files(&d)));
        fs::remove_file(up.join("mapres.rpf")).unwrap();
        fs::create_dir_all(up.join(r"redemption\territory_swall")).unwrap();
        fs::write(up.join(r"redemption\territory_swall\armadillo.rpf"), "x").unwrap();
        assert!(went_in(&d, &before));
        fs::remove_dir_all(up.join("redemption")).unwrap();
        assert!(!went_in(&d, &before));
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

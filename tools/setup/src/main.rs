//! John Unchained's one-click setup. One file, one button: the mod, RedHook's settings, the models (what MagicRDR was
//! needed for) and the game text; the same program, left in the game folder, takes it all out again.
//!   john_unchained_setup.exe                                  the window
//!   ... --install | --uninstall [--game <folder>] --quiet     no window; the text goes to %TEMP%\John_Unchained_setup.log,
//!                                                             the exit code is 0 when it worked
//!   ... --redhook <file> --smoke <file> | --no-smoke --reality <file> --scripthook <file>   the downloads of other mods to put in (extras.rs)
#![cfg_attr(not(test), windows_subsystem = "windows")]

mod extras;
mod install;
mod rpf;
mod text;
mod window;

use extras::Extras;
use install::{Package, Say};
use std::io::Write;
use std::path::{Path, PathBuf};

#[derive(Clone, Copy, PartialEq)]
pub enum Job {
    Install,
    Uninstall,
}

pub fn log_path() -> PathBuf {
    std::env::temp_dir().join("John_Unchained_setup.log")
}

pub fn run(job: Job, game: &Path, extras: &Extras, out: &mut dyn FnMut(Say)) -> Result<(), String> {
    let mut log = std::fs::OpenOptions::new().create(true).append(true).open(log_path()).ok();
    let mut note = |s: &str| {
        if let Some(f) = &mut log {
            let _ = writeln!(f, "{s}");
        }
    };
    note(&format!("---- {} {}", if job == Job::Install { "install" } else { "uninstall" }, game.display()));
    let r = {
        let mut o = |s: Say| {
            match &s {
                Say::Line(l) => note(l),
                Say::Warn(l) => note(&format!("NOTE: {l}")),
                _ => {}
            }
            out(s)
        };
        // a bug of ours must end as a message, never as a window that vanishes
        std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| match job {
            Job::Install => Package::load().and_then(|p| install::install(game, &p, extras, &mut o)),
            Job::Uninstall => install::uninstall(game, &mut o),
        }))
        .unwrap_or_else(|_| Err("The setup hit an internal error.".into()))
    };
    note(&match &r {
        Ok(()) => "ok".to_string(),
        Err(e) => format!("STOPPED: {e}"),
    });
    r
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let has = |a: &str| args.iter().any(|x| x == a);
    let game = args.iter().position(|a| a == "--game").and_then(|i| args.get(i + 1)).map(PathBuf::from).or_else(install::find_game);
    let job = if has("--install") {
        Some(Job::Install)
    } else if has("--uninstall") {
        Some(Job::Uninstall)
    } else {
        None
    };
    if has("--quiet") {
        let ok = match (job, &game) {
            (Some(j), Some(g)) => run(j, g, &Extras::from_args(&args), &mut |_| {}).is_ok(),
            _ => false,
        };
        if ok && job == Some(Job::Uninstall) {
            install::remove_self();
        }
        std::process::exit(!ok as i32);
    }
    window::show(game, job, Extras::from_args(&args));
}

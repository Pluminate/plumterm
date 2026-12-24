//! Open a path in external apps (Pluminate, Finder).
//! Results are JSON like the Electron IPC replies: `{"installed":bool,"opened":bool}`.

use crate::proc::run;
use crate::store::{cstr, to_c};
use serde_json::json;
use std::ffi::c_char;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::Duration;

const T: Duration = Duration::from_secs(10);

fn open_app(app: &str, path: &str) -> bool {
    run("open", &["-a", app, path], None, T).map(|o| o.ok).unwrap_or(false)
}

/// Where Pluminate is installed, if it is (see Pluminate's install-local.sh).
fn find_pluminate() -> Option<PathBuf> {
    let home = std::env::var_os("HOME").map(PathBuf::from).unwrap_or_default();
    let candidates: Vec<PathBuf> = if cfg!(target_os = "macos") {
        ["Pluminate.app", "Pluminate (Lite).app"].iter()
            .flat_map(|app| [Path::new("/Applications").join(app), home.join("Applications").join(app)])
            .collect()
    } else if cfg!(windows) {
        std::env::var_os("LOCALAPPDATA").into_iter()
            .map(|d| PathBuf::from(d).join("Pluminate").join("pluminate.exe"))
            .collect()
    } else {
        // PATH first, then the per-user install, which a desktop launcher's PATH may not include.
        std::env::var_os("PATH").iter()
            .flat_map(std::env::split_paths)
            .chain([home.join(".local/bin")])
            .map(|d| d.join("pluminate"))
            .collect()
    };
    candidates.into_iter().find(|p| p.exists())
}

fn launch(app: &Path, path: &Path) -> bool {
    if cfg!(target_os = "macos") {
        open_app(&app.to_string_lossy(), &path.to_string_lossy())
    } else {
        // The editor keeps running, so don't wait for it (the thread only reaps the process).
        Command::new(app).arg(path).stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null())
            .spawn()
            .map(|mut child| { std::thread::spawn(move || { let _ = child.wait(); }); })
            .is_ok()
    }
}

fn pluminate(path: &str) -> serde_json::Value {
    let Some(app) = find_pluminate() else { return json!({"installed": false, "opened": false}) };
    let opened = Path::new(path).is_dir() && launch(&app, Path::new(path));
    json!({"installed": true, "opened": opened})
}

/// Opens the repo containing `path` in Pluminate with its changes diff shown. Pluminate reads
/// `<repo>/.git` as that request (see its MainWindow::openExternal).
fn pluminate_changes(path: &str) -> serde_json::Value {
    let Some(git) = Path::new(path).ancestors().map(|d| d.join(".git")).find(|g| g.exists()) else {
        return json!({"installed": find_pluminate().is_some(), "opened": false});
    };
    // Lite has no git, so it can't show changes.
    let Some(app) = find_pluminate().filter(|a| !a.to_string_lossy().contains("(Lite)")) else {
        return json!({"installed": false, "opened": false});
    };
    json!({"installed": true, "opened": launch(&app, &git)})
}

fn finder(path: &str) -> serde_json::Value {
    let tool = if cfg!(target_os = "macos") { "open" } else { "xdg-open" };
    json!({"opened": run(tool, &[path], None, T).map(|o| o.ok).unwrap_or(false)})
}

/// `kind`: pluminate | pluminate-changes | finder.
pub fn open_in(kind: &str, path: &str) -> serde_json::Value {
    match kind {
        "pluminate" => pluminate(path),
        "pluminate-changes" => pluminate_changes(path),
        "finder" => finder(path),
        _ => json!({"installed": false, "opened": false, "error": "unknown kind"}),
    }
}

/// Returns JSON (free with `tp_string_free`).
#[no_mangle]
pub extern "C" fn tp_open_in(kind: *const c_char, path: *const c_char) -> *mut c_char {
    to_c(open_in(&cstr(kind), &cstr(path)).to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn unknown_kind_reports_error() {
        let v = open_in("nope", "/tmp");
        assert_eq!(v["opened"], false);
        assert_eq!(v["error"], "unknown kind");
    }

    #[test]
    fn missing_app_means_not_installed_or_not_opened() {
        // Never launches anything: a nonexistent path makes every opener fail or report not installed.
        let v = open_in("pluminate", "/definitely/not/here");
        assert!(v["installed"] == false || v["opened"] == false);
    }
}

// YW4 Recomp launcher (decision 0050): the screens are plain HTML/CSS/JS in launcher/ui, shown in Windows' own
// WebView2; this side does what a web page can't (files, processes, starting the game).

// No console window behind the launcher in release builds.
#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod buildrun;
mod check;
mod options;
mod platform;
mod ready;
mod saves;
mod slashfix;
mod themes;
mod update;

/// The launcher's own number (launcher/VERSION, decisions 0047 and 0054): apart from the game's, so a launcher fix
/// never asks for a rebuild. Shown in the status bar next to the game's.
#[tauri::command]
fn launcher_version() -> String {
    update::LAUNCHER.trim().to_string()
}

/// The project's GitHub page in the player's browser. Only this one address: the screens can't open others.
#[tauri::command]
fn open_project_page() -> Result<(), String> {
    platform::open("https://github.com/ILFforever/YW4Recomp")
}

/// The launcher's links, a fixed set: the project page and its issues (Help, Report a problem) and Settings'
/// Buy me a coffee. Nothing else can be opened.
#[tauri::command]
fn open_link(which: String) -> Result<(), String> {
    let url = match which.as_str() {
        "project" => "https://github.com/ILFforever/YW4Recomp",
        "issues" => "https://github.com/ILFforever/YW4Recomp/issues",
        "coffee" => "https://buymeacoffee.com/ilfforever",
        _ => return Err("unknown link".into()),
    };
    platform::open(url)
}

/// Help: the licence texts that ship with the launcher (builder\licenses, from launcher/package.py), if any.
#[tauri::command]
fn licences_folder(app: tauri::AppHandle, open: bool) -> bool {
    use tauri::Manager;
    let Some(dir) = app.path().resource_dir().ok().map(|d| d.join("builder").join("licenses")).filter(|d| d.is_dir())
        else { return false };
    if open { let _ = platform::open(&dir); }
    true
}

/// For testing and screenshots: YW4_LAUNCHER_SCREEN=<screen> opens straight on that screen, without the
/// welcome popup. None for players.
#[tauri::command]
fn start_screen() -> Option<String> {
    std::env::var("YW4_LAUNCHER_SCREEN").ok().filter(|s| !s.is_empty())
}

/// For tests: YW4_LAUNCHER_PATHS = "mode;id=path;id=path…" fills screen 1 (with YW4_LAUNCHER_SCREEN=check).
#[tauri::command]
fn test_paths() -> Option<String> {
    std::env::var("YW4_LAUNCHER_PATHS").ok().filter(|s| !s.is_empty())
}

/// No Windows error boxes from what the launcher starts ("SDL3.dll was not found" from a broken install's
/// yw4.exe): the error mode is inherited by child processes, and the launcher reports such failures itself.
pub fn quiet_errors() {
    #[cfg(windows)]
    unsafe {
        use windows_sys::Win32::System::Diagnostics::Debug::{SetErrorMode, SEM_FAILCRITICALERRORS, SEM_NOOPENFILEERRORBOX};
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
    }
}

/// The system the screens show (app.js LINUX): the one this launcher was built for. `YW4_LAUNCHER_OS=linux` or
/// `=windows` overrides it, as a way out should a system ever be taken wrongly, and for testing the other system's
/// screens. Only the screens follow it: the Rust side keeps its own system (folder rules, shortcuts, builds).
fn screens_os() -> &'static str {
    match std::env::var("YW4_LAUNCHER_OS").as_deref() {
        Ok("linux") => "linux",
        Ok("windows") => "windows",
        _ => std::env::consts::OS,
    }
}

fn main() {
    quiet_errors();
    tauri::Builder::default()
        .plugin(tauri_plugin_dialog::init())  // the file and folder pickers (Browse…)
        // The screens' LINUX (app.js) is the system this launcher was built for, set before any of their code runs.
        // It used to be read from the user agent, which on a Steam Deck had no "Linux" in it (issue #22).
        .plugin(tauri::plugin::Builder::<tauri::Wry>::new("yw4-os")
            .js_init_script(format!("window.__YW4_OS = '{}';", screens_os()))
            .build())
        .manage(std::sync::Arc::new(buildrun::Running::default()))  // the build in progress (screen 4)
        // The launcher never fills the screen (owner, 2026-11-05). tauri.conf.json makes it a fixed size, maximising off;
        // Windows can still maximise a window itself (Win+Up, dragging it to the top edge): undo that.
        .on_window_event(|window, event| {
            if let tauri::WindowEvent::Resized(size) = event {
                if window.is_maximized().unwrap_or(false) {
                    let _ = window.unmaximize();
                    return;
                }
                // snap layouts and other programs can size it past the cap too: back inside 1600 x 1000
                let scale = window.scale_factor().unwrap_or(1.0);
                let (w, h) = (size.width as f64 / scale, size.height as f64 / scale);
                if w > 1600.5 || h > 1000.5 {
                    let _ = window.set_size(tauri::LogicalSize::new(w.min(1600.0), h.min(1000.0)));
                }
            }
        })
        // the window starts hidden (tauri.conf.json): shown at once, unless Settings' "Open straight into the game" is
        // on, when the screens start the game and the window shows when it closes (or when it can't start: app.js)
        .setup(|app| {
            use tauri::Manager;
            if !ready::straight_to_game() {
                if let Some(w) = app.get_webview_window("main") { let _ = w.show(); }
            }
            Ok(())
        })
        .invoke_handler(tauri::generate_handler![launcher_version, open_project_page, open_link, licences_folder, start_screen, test_paths, check::check_game, check::extracted_files,
            themes::list_themes, themes::read_theme, options::gpu_names, options::disk_space, buildrun::start_build, buildrun::cancel_build, buildrun::builder_bundled, update::check_updates, update::download_game_update, update::install_game_file, update::game_news, update::open_release_page,
            update::download_launcher_update, update::run_launcher_update,
            ready::load_state, ready::save_state, ready::install_info, ready::set_dlc_keys, ready::set_mod_enabled, ready::play, ready::open_folder, ready::open_shot,
            ready::free_space, ready::originals, ready::delete_originals, ready::make_shortcuts, ready::move_saves, ready::game_full_screen, ready::set_game_full_screen, ready::game_cheats, ready::set_game_cheat, ready::uninstall_info, ready::uninstall, ready::save_report, ready::open_report_github, ready::show_report,
            saves::saves_list, saves::saves_choose, saves::saves_inspect, saves::saves_cleanup, saves::saves_find_emulators, saves::saves_import, saves::saves_export, saves::saves_delete,
            ready::locate_installed_game, slashfix::install_slash_fix, slashfix::move_install_folder])
        .run(tauri::generate_context!())
        .expect("the launcher window could not start");
}

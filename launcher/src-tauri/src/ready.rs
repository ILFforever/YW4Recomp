// Screen 5, Ready: what the launcher remembers about the install, starting the game, the mods and DLC there,
// freeing space, deleting the player's originals (once offered, never the keys) and shortcuts (decision 0050).

use serde::{Deserialize, Serialize};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use crate::platform::{self, GAME_EXE};

/// The launcher's own bookkeeping, in %AppData%\YW4 Recomp\launcher.json: which install it built and with what.
/// Not the game's saves or settings (those go where the player chose, game.ini says where).
#[derive(Serialize, Deserialize, Clone)]
pub struct State {
    install: String,
    mode: String,
    paths: HashMap<String, String>,
    saves: String,
    fsr: bool,
    dlss: bool,
    /// Intel XeSS (decision 0089, Windows); installs made before the switch were built with it
    #[serde(default = "yes")]
    xess: bool,
    #[serde(rename = "freeUp")]
    free_up: bool,
    desktop: bool,
    #[serde(rename = "startMenu")]
    start_menu: bool,
    #[serde(rename = "originalsOffered", default)]
    originals_offered: bool,
    /// Settings: what the launcher does on Play ("hide" until the game closes, "minimise", "keep", "close")
    #[serde(rename = "onPlay", default = "default_on_play")]
    on_play: String,
    /// Settings: start the game with the mods folder (false: none, e.g. Japanese without the English patch)
    #[serde(default = "yes")]
    mods: bool,
    /// Settings: show the game's console window with its log while playing (off by default)
    #[serde(rename = "showLog", default)]
    show_log: bool,
    /// Settings: the game's corner card at each start that says how to see the controls (on by default)
    #[serde(rename = "controlsHint", default = "yes")]
    controls_hint: bool,
    /// Settings: the game's Cheats page (on by default; off starts the game with YW4_CHEATS=0)
    #[serde(default = "yes")]
    cheats: bool,
    /// Settings: the desktop shortcut opens straight into the game; the launcher's window stays hidden until the game
    /// closes (owner, 2026-11-18; main.rs, app.js straightToGame)
    #[serde(rename = "straightToGame", default)]
    straight_to_game: bool,
    /// Settings: look for a new game or launcher on GitHub by itself (on by default); off, only Check now asks
    /// (owner, 2026-11-24; app.js autoUpdates)
    #[serde(rename = "checkUpdates", default = "yes")]
    check_updates: bool,
    /// Disabled mods by name: skipped during LayeredFS overlay
    #[serde(rename = "disabledMods", default)]
    pub disabled_mods: Vec<String>,
    /// Cached icon path so the launcher can display the game icon instantly on start
    #[serde(default)]
    pub icon: Option<String>,
}

fn default_on_play() -> String { "hide".into() }
fn yes() -> bool { true }

/// The same defaults as a launcher.json without the field (the serde defaults above). A derived Default made every
/// bool false, so Find my game on a launcher with no state saved Mods, the Cheats page, the Controls hint, XeSS and
/// Check for updates as off (found 2026-11-24).
impl Default for State {
    fn default() -> Self {
        State {
            install: String::new(), mode: String::new(), paths: HashMap::new(), saves: String::new(),
            fsr: false, dlss: false, xess: yes(), free_up: false, desktop: false, start_menu: false,
            originals_offered: false, on_play: default_on_play(), mods: yes(), show_log: false, controls_hint: yes(),
            cheats: yes(), straight_to_game: false, check_updates: yes(), disabled_mods: Vec::new(), icon: None,
        }
    }
}

pub(crate) fn state_path() -> PathBuf {
    if let Ok(p) = std::env::var("YW4_LAUNCHER_STATE") {  // tests: keep their state out of the player's AppData
        return PathBuf::from(p);
    }
    platform::data_dir().join("launcher.json")
}

fn read_state() -> Option<State> {
    serde_json::from_str(&std::fs::read_to_string(state_path()).ok()?).ok()
}

/// Settings' "Open straight into the game" is on and there is a game to start: the window starts hidden (main.rs).
pub fn straight_to_game() -> bool {
    read_state().map_or(false, |s| s.straight_to_game && exe(&s.install).is_file())
}

#[tauri::command]
pub fn load_state(app: tauri::AppHandle) -> Option<State> {
    // at the launcher's start, before anything reads the install: a game an update left set aside goes back first
    if let Some(s) = read_state() {
        if !exe(&s.install).is_file() && !crate::buildrun::building(&app) { put_back_previous(Path::new(&s.install)); }
    }
    current_state()
}

/// The saved state, if its install is still there (with its icon made when it has none yet).
pub fn current_state() -> Option<State> {
    let mut s = read_state().filter(|s| exe(&s.install).is_file())?;
    if s.icon.is_none() {
        let dir = Path::new(&s.install).join("work").join("icon");
        s.icon = ensure_icon_image(&dir).map(|p| p.display().to_string());
    }
    Some(s)
}

/// An update sets the installed game aside in work\previous\ while it builds and puts it back if the build fails;
/// a launcher closed mid-build left it there, and the next start showed Setup as if nothing were installed
/// (2026-11-11). The same as tools/yw4/build_install.py's Previous.put_back: build\* and shaders\glsl back.
fn put_back_previous(inst: &Path) {
    let work = inst.join("work");
    let prev = work.join("previous");
    if !prev.join("build").join(GAME_EXE).is_file() { return; }
    let mut kept: Vec<PathBuf> = std::fs::read_dir(prev.join("build")).into_iter().flatten().flatten().map(|e| e.path()).collect();
    if prev.join("shaders").join("glsl").exists() { kept.push(prev.join("shaders").join("glsl")); }
    for src in kept {
        let Ok(rel) = src.strip_prefix(&prev) else { continue };
        let dst = work.join(rel);
        let _ = if dst.is_dir() { std::fs::remove_dir_all(&dst) } else { std::fs::remove_file(&dst) };
        if let Some(d) = dst.parent() { let _ = std::fs::create_dir_all(d); }
        let _ = std::fs::rename(&src, &dst);
    }
    if exe(&inst.to_string_lossy()).is_file() { let _ = std::fs::remove_dir_all(&prev); }
}

#[tauri::command]
pub fn save_state(state: State) -> Result<(), String> {
    let p = state_path();
    if let Some(d) = p.parent() { std::fs::create_dir_all(d).map_err(|e| e.to_string())?; }
    let json = serde_json::to_string_pretty(&state).map_err(|e| e.to_string())?;
    std::fs::write(&p, json).map_err(|e| e.to_string())
}

fn exe(install: &str) -> PathBuf {
    let p = Path::new(install);
    let wb = p.join("work").join("build").join(GAME_EXE);
    if wb.is_file() {
        return wb;
    }
    let gm = p.join("game").join(GAME_EXE);
    if gm.is_file() {
        return gm;
    }
    let rt = p.join(GAME_EXE);
    if rt.is_file() {
        return rt;
    }
    wb
}

fn normalize_path(p: PathBuf) -> PathBuf {
    let s = p.to_string_lossy();
    if let Some(stripped) = s.strip_prefix(r"\\?\") {
        PathBuf::from(stripped)
    } else {
        p
    }
}

pub fn resolve_install_dir(path: &Path) -> Option<PathBuf> {
    let p = if path.is_file() {
        if path.file_name().map_or(false, |n| n.eq_ignore_ascii_case(GAME_EXE)) {
            let parent = path.parent()?;
            if parent.file_name().map_or(false, |n| n.eq_ignore_ascii_case("build"))
                && parent.parent().and_then(|gp| gp.file_name()).map_or(false, |n| n.eq_ignore_ascii_case("work"))
            {
                if let Some(root) = parent.parent().and_then(|gp| gp.parent()) {
                    return Some(root.to_path_buf());
                }
            }
            if parent.file_name().map_or(false, |n| n.eq_ignore_ascii_case("game")) {
                if let Some(root) = parent.parent() {
                    return Some(root.to_path_buf());
                }
            }
            return Some(parent.to_path_buf());
        }
        path.parent()?
    } else {
        path
    };

    // 1. Root folder containing work/build/yw4.exe or game/yw4.exe
    if p.join("work").join("build").join(GAME_EXE).is_file() || p.join("game").join(GAME_EXE).is_file() {
        return Some(p.to_path_buf());
    }

    // 2. Subfolder work/build
    if p.file_name().map_or(false, |n| n.eq_ignore_ascii_case("build"))
        && p.parent().and_then(|gp| gp.file_name()).map_or(false, |n| n.eq_ignore_ascii_case("work"))
    {
        if let Some(root) = p.parent().and_then(|gp| gp.parent()) {
            if root.join("work").join("build").join(GAME_EXE).is_file() {
                return Some(root.to_path_buf());
            }
        }
    }

    // 3. Subfolder game
    if p.file_name().map_or(false, |n| n.eq_ignore_ascii_case("game")) {
        if let Some(root) = p.parent() {
            if root.join("game").join(GAME_EXE).is_file()
                || root.join("work").join("build").join(GAME_EXE).is_file()
            {
                return Some(root.to_path_buf());
            }
        }
    }

    // 4. Flat root folder containing yw4.exe directly
    if p.join(GAME_EXE).is_file() {
        return Some(p.to_path_buf());
    }

    // 5. Subfolder data
    if p.file_name().map_or(false, |n| n.eq_ignore_ascii_case("data")) {
        if let Some(root) = p.parent() {
            if root.join("work").join("build").join(GAME_EXE).is_file()
                || root.join("game").join(GAME_EXE).is_file()
                || root.join(GAME_EXE).is_file()
            {
                return Some(root.to_path_buf());
            }
        }
    }

    // 6. Generic child directory of the root
    if let Some(root) = p.parent() {
        if root.join("work").join("build").join(GAME_EXE).is_file()
            || root.join("game").join(GAME_EXE).is_file()
            || root.join(GAME_EXE).is_file()
        {
            return Some(root.to_path_buf());
        }
    }

    None
}

use platform::hidden;

fn dir_size(p: &Path) -> u64 {
    if p.is_file() { return p.metadata().map(|m| m.len()).unwrap_or(0); }
    crate::check::folder_size(p).0
}

/// One file in data\dlc, or one left out of the chosen DLC folder. The add-ons hold no name we can read, so a checked one is its index and title ID.
#[derive(Serialize)]
pub struct DlcItem {
    index: Option<u32>,       // None: the file isn't a known add-on (the game will leave it out)
    id: Option<String>,       // title ID
    file: String,
    #[serde(rename = "needsKeys")]
    needs_keys: bool,         // true when index 100 (4++ Upgrade Pack) hasn't been unpacked to data\dlc-romfs\100 yet
    reason: Option<String>,   // why the game leaves it out (index None)
}

#[derive(Serialize)]
pub struct Info {
    version: String,          // yw4 --version
    dlc: usize,               // checked add-ons in data\dlc
    #[serde(rename = "dlcList")]
    dlc_list: Vec<DlcItem>,   // every NSP there: the checked ones by index, then the others
    mods: Vec<String>,        // mod folders in mods\ (Atmosphère's layout or plain)
    #[serde(rename = "disabledMods")]
    disabled_mods: Vec<String>, // disabled mod names from state
    #[serde(rename = "modOverlaps")]
    mod_overlaps: Vec<ModOverlap>, // mods that replace the same file (the Mods tab's clash warning)
    icon: Option<String>,     // the game's icon, from the player's own files (the build makes it)
    shots: Vec<String>,       // screenshots, newest first (at most SHOTS)
    #[serde(rename = "shotCount")]
    shot_count: usize,        // all of them
    reclaimable: u64,         // what Free up space would delete
    used: u64,                // the whole install folder now (shown when there is nothing left to free)
    #[serde(rename = "lastPlayed")]
    last_played: Option<u64>, // Unix seconds of the last start from the launcher
    #[serde(rename = "playSecs")]
    play_secs: u64,           // time played, started from the launcher
}

const SHOTS: usize = 48;

/// Play time, kept apart from launcher.json: the screens rewrite that file from their own copy, which would undo
/// what the game's exit adds here. Only starts from the launcher count (a shortcut to yw4.exe isn't seen).
#[derive(Serialize, Deserialize, Default)]
struct Played {
    install: String,
    #[serde(rename = "lastPlayed")]
    last_played: Option<u64>,
    seconds: u64,
}

fn played_path() -> PathBuf {
    state_path().with_file_name("play.json")
}

fn load_played(install: &str) -> Played {
    std::fs::read_to_string(played_path()).ok()
        .and_then(|t| serde_json::from_str::<Played>(&t).ok())
        .filter(|p| p.install == install)  // another install starts from zero
        .unwrap_or(Played { install: install.to_string(), ..Default::default() })
}

fn save_played(p: &Played) {
    let path = played_path();
    if let Some(d) = path.parent() { let _ = std::fs::create_dir_all(d); }
    if let Ok(json) = serde_json::to_string_pretty(p) { let _ = std::fs::write(path, json); }
}

fn now() -> u64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0)
}

/// Folders the build only needs again for a rebuild: generated C, objects, downloads, shader assembly, unpacked NCAs,
/// and the compiler (decision 0052; the next build downloads it again, checked against the same hash).
fn reclaim_dirs(install: &Path) -> Vec<PathBuf> {
    let w = install.join("work");
    vec![w.join("recomp"), w.join("build").join("obj"), w.join("deps"), w.join("shaders").join("asm"), w.join("nca"),
         install.join("builder").join("toolchain")]
}

/// Every mod in mods\ as (name, the folder laid over the game's files), found the way the game's romfs.c finds
/// them (`check_add_mod`), so the launcher lists what the game will load.
fn mod_roots(mods: &Path) -> Vec<(String, PathBuf)> {
    fn read_dirs(d: &Path) -> Vec<std::fs::DirEntry> {
        std::fs::read_dir(d).into_iter().flatten().flatten()
            .filter(|e| e.path().is_dir() && !e.file_name().to_string_lossy().starts_with('.')).collect()
    }
    // romfs/ inside, or data/ directly (a mod shared as a romfs folder's contents), as the game's romfs.c reads them
    fn add(out: &mut Vec<(String, PathBuf)>, name: String, p: &Path) -> bool {
        let r = p.join("romfs");
        let root = if r.is_dir() { r } else if p.join("data").is_dir() { p.to_path_buf() } else { return false };
        out.push((name, root));
        true
    }
    // the mods inside `dir`; a folder that isn't one is looked into `depth` more levels (romfs.c scan_submods):
    // downloads often wrap the mod in a folder of their own (free_tag_battles/Tags/romfs)
    fn submods(out: &mut Vec<(String, PathBuf)>, dir: &Path, depth: u32) {
        for e in read_dirs(dir) {
            let name = e.file_name().to_string_lossy().into_owned();
            if name.eq_ignore_ascii_case("romfs") { continue; }
            if !add(out, name, &e.path()) && depth > 0 { submods(out, &e.path(), depth - 1); }
        }
    }
    let mut out: Vec<(String, PathBuf)> = Vec::new();
    add(&mut out, "romfs".into(), mods);
    for entry in read_dirs(mods) {
        let name = entry.file_name().to_string_lossy().into_owned();
        let path = entry.path();
        if name.eq_ignore_ascii_case("romfs") { continue; }
        if name.eq_ignore_ascii_case("contents") {
            for sub in read_dirs(&path) {
                add(&mut out, sub.file_name().to_string_lossy().into_owned(), &sub.path());
                submods(&mut out, &sub.path(), 1);
            }
        } else {
            add(&mut out, name, &path);
            submods(&mut out, &path, 1);
        }
    }
    out.sort();
    out.dedup_by(|a, b| a.0 == b.0);  // one row per name: the on/off switch goes by name
    out
}

/// Mods that replace the same file: the game lays them over each other in name order, so only the last one's copy
/// is used and the others' change does nothing. The Mods tab warns about these.
#[derive(Serialize, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct ModOverlap {
    mods: Vec<String>,  // every mod with the file, on or off (the screen knows which are on)
    ok: Vec<String>,    // of those, a set known to work together: no warning while only these are on
}

/// Files two mods may share without harm, as (file, a word in each of the two folder names). Keep it short:
/// only pairs someone checked.
/// - item_text: Crank-a-kai Overhaul's item text is the English translation's with its own changes, and it loads
///   after the translation, so nothing of either is lost.
const HARMLESS_OVERLAPS: &[(&str, [&str; 2])] = &[
    ("data/common/text/ja/item_text.cfg.bin", ["overhaul", "translation"]),
];

/// The game merges the mods' copies of this one (decision 0067), so sharing it is no clash.
const MERGED_FILE: &str = "data/cpk_list.cfg.bin";

/// A mod's files as paths from its root, with `/`. Names only: nothing is opened (the translation has ~3,000
/// files). Dot names are skipped and the depth is capped, as the game's overlay does.
fn mod_files(dir: &Path, rel: &str, depth: u32, out: &mut Vec<String>) {
    if depth >= 32 { return; }
    for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if name.starts_with('.') { continue; }
        let path = if rel.is_empty() { name } else { format!("{rel}/{name}") };
        let p = e.path();
        if p.is_dir() { mod_files(&p, &path, depth + 1, out); } else { out.push(path); }
    }
}

/// For each file two or more mods have (names compared exactly, as the game does), the mods that have it; the same
/// set of mods is listed once. Only the sets go to the screen, never file lists or names.
fn mod_overlaps(roots: &[(String, PathBuf)]) -> Vec<ModOverlap> {
    let mut by_file: HashMap<String, Vec<String>> = HashMap::new();
    for (name, root) in roots {
        let mut files = Vec::new();
        mod_files(root, "", 0, &mut files);
        for f in files {
            if f != MERGED_FILE { by_file.entry(f).or_default().push(name.clone()); }
        }
    }
    overlaps_of(by_file.into_iter().filter(|(_, mods)| mods.len() > 1).collect())
}

/// The known-harmless set among a file's mods (HARMLESS_OVERLAPS), if any. It counts only when it is clear which
/// two mods are meant: one folder per word.
fn harmless(file: &str, mods: &[String]) -> Vec<String> {
    HARMLESS_OVERLAPS.iter().find(|(f, _)| *f == file).and_then(|(_, words)| {
        let hits: Vec<Vec<&String>> = words.iter()
            .map(|w| mods.iter().filter(|m| m.to_lowercase().contains(w)).collect()).collect();
        hits.iter().all(|h| h.len() == 1).then(|| hits.into_iter().flatten().cloned().collect::<Vec<_>>())
    }).unwrap_or_default()
}

/// file -> its mods, as the screen's list: the same set of mods once.
fn overlaps_of(by_file: HashMap<String, Vec<String>>) -> Vec<ModOverlap> {
    let mut out: Vec<ModOverlap> = by_file.into_iter().map(|(file, mods)| {
        let ok = harmless(&file, &mods);
        ModOverlap { mods, ok }
    }).collect();
    out.sort();
    out.dedup();
    out
}

/// What the game answers to a flag that starts no game; None if it fails or takes 20 s.
fn ask_game(exe: &Path, flag: &str) -> Option<String> {
    let mut child = hidden(crate::platform::command(exe).arg(flag)).current_dir(exe.parent()?)
        .stdout(std::process::Stdio::piped()).stderr(std::process::Stdio::null()).spawn().ok()?;
    let mut stdout = child.stdout.take()?;
    // read on another thread: a long answer would fill the pipe while this one waits for the exit
    let reader = std::thread::spawn(move || { use std::io::Read; let mut s = String::new(); let _ = stdout.read_to_string(&mut s); s });
    let started = std::time::Instant::now();
    let ok = loop {
        match child.try_wait() {
            Ok(Some(status)) => break status.success(),
            Ok(None) if started.elapsed() < std::time::Duration::from_secs(20) => std::thread::sleep(std::time::Duration::from_millis(50)),
            _ => { let _ = child.kill(); let _ = child.wait(); break false; }
        }
    };
    let out = reader.join().ok()?;
    ok.then_some(out)
}

/// The game's own answer (`yw4 --mod-clashes`, decision 0068): which mods really clash once the game has merged the
/// data files it can. A file only counts with the mods in a pair that can't be merged: mods that change different
/// items of one list are no clash. None if the game can't answer (it predates 1.1.1, or doesn't answer in 20 s):
/// then the file names decide (mod_overlaps). Game folders and mods come from game.ini, as for a start.
fn game_clashes(exe: &Path, version: &str) -> Option<Vec<ModOverlap>> {
    // an older yw4 takes the flag for a start: it writes a log before giving up, which would push the last real
    // log (the one a bug report sends) aside
    if crate::update::built_version(version)? <= (1, 1, 0) { return None; }
    Some(clashes_from(&ask_game(exe, "--mod-clashes")?))
}

/// `yw4 --mod-clashes`' lines ("clash\t<file>\t<mod>\t<mod>") as the screen's list.
fn clashes_from(out: &str) -> Vec<ModOverlap> {
    let mut by_file: HashMap<String, Vec<String>> = HashMap::new();
    for line in out.lines() {
        let f: Vec<&str> = line.split('\t').collect();
        if f.len() != 4 || f[0] != "clash" { continue; }
        let mods = by_file.entry(f[1].to_string()).or_default();
        for m in &f[2..] { if !mods.iter().any(|x| x == m) { mods.push(m.to_string()); } }
    }
    for mods in by_file.values_mut() { mods.sort(); }
    overlaps_of(by_file)
}

/// The game's picture for the launcher. An existing icon.jpg or icon.png is preferred; if only yw4.ico
/// exists, extracts the 256x256 PNG packed inside it so WebView2 displays it reliably.
fn ensure_icon_image(dir: &Path) -> Option<PathBuf> {
    for name in ["icon.jpg", "icon.png"] {
        let p = dir.join(name);
        if p.is_file() { return Some(p); }
    }
    let ico = dir.join("yw4.ico");
    if ico.is_file() {
        let png = dir.join("icon.png");
        if let Ok(bytes) = std::fs::read(&ico) {
            if bytes.len() >= 22 {
                let count = u16::from_le_bytes([bytes[4], bytes[5]]) as usize;
                for i in 0..count {
                    let entry = 6 + i * 16;
                    if entry + 16 <= bytes.len() {
                        let size = u32::from_le_bytes([bytes[entry + 8], bytes[entry + 9], bytes[entry + 10], bytes[entry + 11]]) as usize;
                        let offset = u32::from_le_bytes([bytes[entry + 12], bytes[entry + 13], bytes[entry + 14], bytes[entry + 15]]) as usize;
                        if offset + size <= bytes.len() && bytes[offset..].starts_with(b"\x89PNG\r\n\x1a\n") {
                            let _ = std::fs::write(&png, &bytes[offset..offset + size]);
                            return Some(png);
                        }
                    }
                }
            }
        }
        return Some(ico);
    }
    None
}

#[tauri::command]
pub async fn install_info(app: tauri::AppHandle, install: String) -> Result<Info, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let inst = PathBuf::from(&install);
        crate::buildrun::ensure_dlc_extracted(&app, &inst);
        let version = game_version(&exe(&install));
        let has_100 = inst.join("data").join("dlc-romfs").join("100").is_dir();
        // Every file in data\dlc (copied by the build or by hand), then the files of the DLC folder chosen for the
        // build that weren't copied because they failed the check: each left-out file says why.
        let item = |p: &Path| {
            let check = crate::check::dlc_check(p);
            let index = check.ok();
            DlcItem { index, id: index.map(crate::check::dlc_title_id),
                      file: p.file_name().unwrap_or_default().to_string_lossy().into_owned(),
                      needs_keys: index == Some(100) && !has_100, reason: check.err().map(str::to_string) }
        };
        let listed = |dir: &Path| -> Vec<PathBuf> {
            std::fs::read_dir(dir).into_iter().flatten().flatten().map(|e| e.path())
                .filter(|p| p.file_name().map_or(false, |n| {
                    let n = n.to_string_lossy().to_lowercase();
                    !n.starts_with('.') && n != "desktop.ini" && n != "thumbs.db"
                }))
                .collect()
        };
        let data_dlc = inst.join("data").join("dlc");
        let mut dlc_list: Vec<DlcItem> = listed(&data_dlc).iter().map(|p| item(p)).collect();
        let source = current_state().filter(|s| Path::new(&s.install) == inst.as_path())
            .and_then(|s| s.paths.get("dlc").cloned()).filter(|d| !d.is_empty()).map(PathBuf::from)
            .filter(|d| d.is_dir() && std::fs::canonicalize(d).ok() != std::fs::canonicalize(&data_dlc).ok());
        if let Some(src) = source {
            for p in listed(&src) {
                if !data_dlc.join(p.file_name().unwrap_or_default()).exists() {
                    let it = item(&p);
                    if it.index.is_none() { dlc_list.push(it); }
                }
            }
        }
        dlc_list.sort_by(|a, b| (a.index.is_none(), a.index, &a.file).cmp(&(b.index.is_none(), b.index, &b.file)));
        let dlc = dlc_list.iter().filter(|d| d.index.is_some()).count();
        let mut shots: Vec<(std::time::SystemTime, PathBuf)> = std::fs::read_dir(inst.join("screenshots")).into_iter().flatten().flatten()
            .filter(|e| e.path().extension().map_or(false, |x| x.eq_ignore_ascii_case("bmp") || x.eq_ignore_ascii_case("png")))
            .map(|e| (e.metadata().and_then(|m| m.modified()).unwrap_or(std::time::UNIX_EPOCH), e.path()))
            .collect();
        shots.sort_by(|a, b| b.0.cmp(&a.0));
        let shot_count = shots.len();
        let shots = shots.into_iter().take(SHOTS).map(|(_, p)| p.display().to_string()).collect();
        // icon.jpg / icon.png is the game's own picture; installs with only yw4.ico get icon.png extracted from it
        let dir = inst.join("work").join("icon");
        let icon = ensure_icon_image(&dir).map(|p| p.display().to_string());
        let reclaimable = reclaim_dirs(&inst).iter().map(|d| dir_size(d)).sum();
        let used = dir_size(&inst);
        let played = load_played(&install);
        let disabled_mods = current_state().map(|s| s.disabled_mods).unwrap_or_default();
        let roots = mod_roots(&inst.join("mods"));
        let mod_overlaps = game_clashes(&exe(&install), &version).unwrap_or_else(|| mod_overlaps(&roots));
        Info { version, dlc, dlc_list, mods: roots.into_iter().map(|(name, _)| name).collect(), disabled_mods, mod_overlaps,
               icon, shots, shot_count, reclaimable, used,
               last_played: played.last_played, play_secs: played.seconds }
    })
    .await
    .map_err(|e| e.to_string())
}

/// Supplies prod.keys on the DLC tab when the 4++ Upgrade Pack was added after a build that had no keys_dir.
#[tauri::command]
pub async fn set_dlc_keys(app: tauri::AppHandle, install: String, path: String) -> Result<Info, String> {
    let inst = PathBuf::from(&install);
    let p = PathBuf::from(&path);
    let dir = if p.is_file() { p.parent().unwrap_or(&p).to_path_buf() } else { p };
    if !dir.join("prod.keys").is_file() {
        return Err("No prod.keys found in that folder.".into());
    }
    crate::buildrun::save_keys_dir(&inst, &dir).map_err(|e| e.to_string())?;
    let app2 = app.clone();
    let inst2 = inst.clone();
    tauri::async_runtime::spawn_blocking(move || crate::buildrun::ensure_dlc_extracted(&app2, &inst2))
        .await.map_err(|e| e.to_string())?;
    if !inst.join("data").join("dlc-romfs").join("100").is_dir() {
        return Err("Couldn't unpack the 4++ Upgrade Pack with that prod.keys file.".into());
    }
    install_info(app, install).await
}

/// Enables or disables an individual mod by name; updates and saves the launcher's state.
#[tauri::command]
pub fn set_mod_enabled(mod_name: String, enabled: bool) -> Result<Vec<String>, String> {
    let mut state = read_state().unwrap_or_default();
    if enabled {
        state.disabled_mods.retain(|m| !m.eq_ignore_ascii_case(&mod_name));
    } else if !state.disabled_mods.iter().any(|m| m.eq_ignore_ascii_case(&mod_name)) {
        state.disabled_mods.push(mod_name);
    }
    save_state(state.clone())?;
    Ok(state.disabled_mods)
}

/// Starts the game: yw4.exe with no arguments reads game.ini next to it. Notes the start, and when the game
/// exits adds the time played and tells the screens ("played"), so the Ready screen's numbers update.
/// Settings (Play): with `mods` off the game starts with none (YW4_MODS=none: an environment variable wins over
/// game.ini's line); `on_play` says what the launcher's window does meanwhile, and "hide" brings it back afterwards.
#[tauri::command]
pub fn play(app: tauri::AppHandle, install: String, mods: Option<bool>, on_play: Option<String>, theme: Option<String>, dark: Option<bool>, show_log: Option<bool>, disabled_mods: Option<Vec<String>>, controls_hint: Option<bool>, cheats: Option<bool>, update_notice: Option<String>) -> Result<(), String> {
    use tauri::{Emitter, Manager};
    crate::buildrun::ensure_dlc_extracted(&app, Path::new(&install));
    let e = exe(&install);
    let mut cmd = crate::platform::command(&e);
    if let Some(d) = e.parent() { cmd.current_dir(d); }
    // the game is a console program: its window shows the log live. Off unless Settings asks for it (the log file is written either way)
    if show_log != Some(true) { crate::platform::hidden(&mut cmd); }
    if mods == Some(false) {
        cmd.env("YW4_MODS", "none");
    } else {
        let disabled = disabled_mods.or_else(|| read_state().map(|s| s.disabled_mods));
        if let Some(d) = disabled.filter(|d| !d.is_empty()) {
            cmd.env("YW4_MODS_DISABLED", d.join(";"));
        }
    }
    // Settings' "Controls hint" off: no corner card at the start (YW4_KEYS_NOTICE; on is the game's default)
    if controls_hint == Some(false) { cmd.env("YW4_KEYS_NOTICE", "0"); }
    // Settings' "Cheats" off: the game's Cheats page hidden and every cheat off (YW4_CHEATS; on is the game's default)
    if cheats == Some(false) { cmd.env("YW4_CHEATS", "0"); }
    // started straight from the shortcut with an update out: the game's corner card says so ("Game 1.7.0 and launcher
    // 1.4.0"); it is taken in the launcher when the game closes
    if let Some(n) = update_notice.as_deref().filter(|n| !n.is_empty()) { cmd.env("YW4_UPDATE_NOTICE", n); }
    // the game reads the launcher's theme files (decision 0055): its folder, so an installed game finds them
    if let Some(dir) = crate::themes::themes_dir(&app) { cmd.env("YW4_THEMES_DIR", dir); }
    // the theme goes both ways: the game opens in the launcher's theme, and a theme chosen in the game comes back
    // to the launcher when the game closes (the 'game-theme' event)
    if let Some(t) = theme.as_deref().filter(|t| !t.is_empty()) { cmd.env("YW4_THEME", t); }
    // dark mode goes both ways like the theme (the game's Look > Dark mode, its settings.ini line YW4_DARK)
    if let Some(d) = dark { cmd.env("YW4_DARK", if d { "1" } else { "0" }); }
    let started = std::time::SystemTime::now();
    let mut child = cmd.spawn().map_err(|e| format!("couldn't start the game ({e})"))?;
    let start = now();
    let mut p = load_played(&install);
    p.last_played = Some(start);
    save_played(&p);
    let on_play = on_play.unwrap_or_else(default_on_play);
    let win = app.get_webview_window("main");
    match (on_play.as_str(), &win) {
        ("hide", Some(w)) => { let _ = w.hide(); }
        ("minimise", Some(w)) => { let _ = w.minimize(); }
        ("close", _) => { app.exit(0); return Ok(()); }  // nothing stays to count the play time
        _ => {}
    }
    std::thread::spawn(move || {
        let status = child.wait();
        let mut p = load_played(&install);
        p.seconds += now().saturating_sub(start);
        save_played(&p);
        if on_play == "hide" {
            if let Some(w) = app.get_webview_window("main") { let _ = w.show(); let _ = w.unminimize(); let _ = w.set_focus(); }
        }
        if let Some(id) = game_theme(&install, started) { let _ = app.emit("game-theme", id); }
        if let Some(d) = game_setting(&install, started, "YW4_DARK=") { let _ = app.emit("game-dark", d == "1"); }
        let _ = app.emit("played", ());
        // the game ends with 0 when the player quits (or closes the window); anything else is a crash or a stop
        // (3: the recompiled code stopped, kernel.c): offer to report it, with this play's log (the Report a bug form, save_report)
        if let Ok(s) = status {
            if !s.success() {
                let code = s.code().unwrap_or(-1);
                let log = newest_log(&install, started).map(|p| p.to_string_lossy().into_owned()).unwrap_or_default();
                let _ = app.emit("game-crashed", serde_json::json!({ "code": code, "log": log }));
            }
        }
    });
    Ok(())
}

/// The folder that holds game.ini: the game's own folder (work\build, game, or the install itself). The game reads
/// relative paths in it from there (game_ini.c), so the launcher must too.
pub(crate) fn game_ini_dir(install: &str) -> PathBuf {
    exe(install).parent().map(Path::to_path_buf).unwrap_or_else(|| PathBuf::from(install))
}

/// A path from game.ini (`key`, relative to game.ini's folder or absolute), if game.ini has it.
pub(crate) fn game_ini_path(install: &str, key: &str) -> Option<PathBuf> {
    let dir = game_ini_dir(install);
    let ini = std::fs::read_to_string(dir.join("game.ini")).ok()?;
    let rel = ini.lines().find_map(|l| l.strip_prefix(key).and_then(|r| r.strip_prefix('=')))?.trim().to_string();
    Some(if Path::new(&rel).is_absolute() { PathBuf::from(&rel) } else { dir.join(&rel) })
}

/// The log the game wrote during the play that started at `since` (the newest yw4_*.log in its log folder).
fn newest_log(install: &str, since: std::time::SystemTime) -> Option<PathBuf> {
    let dir = game_ini_path(install, "YW4_LOG_DIR").unwrap_or_else(|| PathBuf::from(install).join("logs"));
    std::fs::read_dir(dir).ok()?
        .filter_map(|e| e.ok())
        .filter(|e| e.file_name().to_string_lossy().starts_with("yw4_"))
        .filter_map(|e| Some((e.metadata().ok()?.modified().ok()?, e.path())))
        .filter(|(t, _)| *t >= since)
        .max_by_key(|(t, _)| *t)
        .map(|(_, p)| p)
}

/// A zip that stores its files (no compression): a report is a few text files and a small save.
pub(crate) fn stored_zip(files: &[(String, Vec<u8>)]) -> Vec<u8> {
    fn crc32(d: &[u8]) -> u32 {
        let mut c = 0xFFFF_FFFFu32;
        for &b in d {
            c ^= b as u32;
            for _ in 0..8 { c = if c & 1 != 0 { 0xEDB8_8320 ^ (c >> 1) } else { c >> 1 }; }
        }
        !c
    }
    let (mut out, mut central) = (Vec::new(), Vec::new());
    let le16 = |v: &mut Vec<u8>, x: u16| v.extend_from_slice(&x.to_le_bytes());
    let le32 = |v: &mut Vec<u8>, x: u32| v.extend_from_slice(&x.to_le_bytes());
    for (name, data) in files {
        let (crc, size, at) = (crc32(data), data.len() as u32, out.len() as u32);
        le32(&mut out, 0x0403_4b50); le16(&mut out, 20); le16(&mut out, 0x0800); le16(&mut out, 0);
        le16(&mut out, 0); le16(&mut out, 0x21);  // time, date: 1980-01-01 (not needed)
        le32(&mut out, crc); le32(&mut out, size); le32(&mut out, size);
        le16(&mut out, name.len() as u16); le16(&mut out, 0);
        out.extend_from_slice(name.as_bytes()); out.extend_from_slice(data);
        le32(&mut central, 0x0201_4b50); le16(&mut central, 20); le16(&mut central, 20); le16(&mut central, 0x0800);
        le16(&mut central, 0); le16(&mut central, 0); le16(&mut central, 0x21);
        le32(&mut central, crc); le32(&mut central, size); le32(&mut central, size);
        le16(&mut central, name.len() as u16); for _ in 0..4 { le16(&mut central, 0); }
        le32(&mut central, 0); le32(&mut central, at);
        central.extend_from_slice(name.as_bytes());
    }
    let start = out.len() as u32;
    out.extend_from_slice(&central);
    le32(&mut out, 0x0605_4b50); le16(&mut out, 0); le16(&mut out, 0);
    le16(&mut out, files.len() as u16); le16(&mut out, files.len() as u16);
    le32(&mut out, central.len() as u32); le32(&mut out, start); le16(&mut out, 0);
    out
}

/// Percent-encoding for a link's value.
fn url_value(s: &str) -> String {
    s.bytes().map(|b| if b.is_ascii_alphanumeric() || b"-_.~".contains(&b) { (b as char).to_string() } else { format!("%{b:02X}") }).collect()
}

/// The launcher's Report a bug form (the game overlay's two pages, decision 0053): what's wrong, what happened, how
/// often, and what to attach. After a crash the form comes with that play's log and exit code.
#[derive(Deserialize)]
pub struct ReportForm {
    kind: String,
    often: String,
    text: String,
    /// attach: the game's log (the crash's, else the newest) and settings.ini; the save; the last build's log
    log: bool,
    save: bool,
    #[serde(rename = "buildLog")]
    build_log: bool,
    #[serde(rename = "crashLog", default)]
    crash_log: Option<String>,
    #[serde(rename = "crashCode", default)]
    crash_code: Option<i32>,
}

/// The game log a report means: the crash's, else the newest yw4_*.log.
fn report_log(install: &str, form: &ReportForm) -> Option<PathBuf> {
    form.crash_log.as_deref().filter(|l| !l.is_empty()).map(PathBuf::from)
        .or_else(|| newest_log(install, std::time::UNIX_EPOCH))
}

/// The game's version and GPU, from its log's start lines ("unknown" and "" without a log).
fn version_gpu(log: &str) -> (String, String) {
    let find = |prefix: &str| log.lines().find_map(|l| l.strip_prefix(prefix)).map(|s| s.trim().to_string());
    let version = find("yw4: YW4 Recomp ").unwrap_or_else(|| "unknown".into());
    let gpu = find("yw4: window: Vulkan on ").map(|g| g.split(" (API").next().unwrap_or("").to_string()).unwrap_or_default();
    (version, gpu)
}

/// GitHub's bug form (.github/ISSUE_TEMPLATE/bug.yml) with the answers filled in, as the game's (bugreport.c).
fn report_url(form: &ReportForm, version: &str, gpu: &str) -> String {
    let kind = if form.kind.is_empty() { "Bug" } else { form.kind.as_str() };
    let mut what = form.text.clone();
    if let Some(code) = form.crash_code {
        what = format!("The game closed unexpectedly (exit code {code}).{}{what}", if what.is_empty() { "" } else { "\n\n" });
    }
    let start: String = form.text.chars().take(80).collect();
    let title = if start.is_empty() { kind.to_string() } else { format!("{kind}: {start}") };
    let what: String = what.chars().take(4000).collect();
    format!("https://github.com/ILFforever/YW4Recomp/issues/new?template=bug.yml&title={}&what={}&often={}&version={}&pc={}",
        url_value(&title), url_value(&what), url_value(&form.often), url_value(version), url_value(gpu))
}

/// `secs` (Unix time) as UTC "2026-11-10 14:35:12" and, for file names, "2026-11-10_143512" (the game's names are
/// the same shape, in local time).
fn utc_stamp(secs: u64) -> (String, String) {
    let (days, rest) = ((secs / 86400) as i64, secs % 86400);
    let (h, m, s) = (rest / 3600, rest % 3600 / 60, rest % 60);
    // days since 1970-01-01 to a date (Howard Hinnant's civil_from_days)
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let mo = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if mo <= 2 { 1 } else { 0 };
    (format!("{y:04}-{mo:02}-{d:02} {h:02}:{m:02}:{s:02}"), format!("{y:04}-{mo:02}-{d:02}_{h:02}{m:02}{s:02}"))
}

fn open_url(url: &str) {
    if std::env::var("YW4_REPORT_OPEN").as_deref() != Ok("0") { let _ = platform::open(url); }
}

/// Every file under `dir`, named `prefix/<path inside>` (the save folder, a few files).
fn dir_files(dir: &Path, prefix: &str, out: &mut Vec<(String, Vec<u8>)>) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let name = format!("{prefix}/{}", e.file_name().to_string_lossy());
        let p = e.path();
        if p.is_dir() { dir_files(&p, &name, out); } else if let Ok(d) = std::fs::read(&p) { out.push((name, d)); }
    }
}

/// Report a bug (Save only, Send to GitHub): a zip in the install's reports folder with report.txt (the answers,
/// version, GPU, launcher version) and what the player ticked; with `send`, GitHub's bug form opened with the
/// answers filled in. Nothing is uploaded: the player drags the zip in. Returns the zip's path.
#[tauri::command]
pub fn save_report(install: String, saves: String, form: ReportForm, send: bool) -> Result<String, String> {
    let log_path = report_log(&install, &form);
    let log_bytes = log_path.as_ref().and_then(|p| std::fs::read(p).ok()).unwrap_or_default();
    let log_text = String::from_utf8_lossy(&log_bytes);
    let (version, gpu) = version_gpu(&log_text);
    let dash = |s: &str| if s.is_empty() { "-".to_string() } else { s.to_string() };
    let mut report = format!("YW4 Recomp bug report (from the launcher)\r\n\r\nWhat's wrong: {}\r\nHow often: {}\r\nWhat happened:\r\n{}\r\n\r\n",
        dash(&form.kind), dash(&form.often), form.text.replace('\n', "\r\n"));
    let (when, stamp) = utc_stamp(now());
    report += &format!("Version: {version}\r\nGPU: {}\r\nLauncher: {}\r\nTime: {when} UTC\r\n", dash(&gpu), env!("CARGO_PKG_VERSION"));
    let mut files: Vec<(String, Vec<u8>)> = Vec::new();
    let mut attached = Vec::new();
    if form.log && !log_bytes.is_empty() {
        files.push(("log.txt".into(), log_bytes.clone()));
        attached.push("log");
        let settings = game_ini_path(&install, "YW4_SETTINGS_FILE").filter(|p| p.is_file())
            .unwrap_or_else(|| saves_place(Path::new(&install), &saves).1);
        if let Ok(s) = std::fs::read(settings) { files.push(("settings.ini".into(), s)); attached.push("settings"); }
    }
    if form.save {
        let n = files.len();
        let save = game_ini_path(&install, "YW4_SAVE").filter(|p| p.is_dir())
            .unwrap_or_else(|| saves_place(Path::new(&install), &saves).0);
        dir_files(&save, "save", &mut files);
        if files.len() > n { attached.push("save"); }
    }
    if form.build_log {
        if let Ok(b) = std::fs::read(Path::new(&install).join("logs").join("build_last.log")) {
            files.push(("build_log.txt".into(), b));
            attached.push("build log");
        }
    }
    report += &format!("Attached: {}\r\n", if attached.is_empty() { "-".to_string() } else { attached.join(", ") });
    if let Some(code) = form.crash_code {
        let last: Vec<&str> = log_text.lines().rev().take(12).collect::<Vec<_>>().into_iter().rev().collect();
        report += &format!("\r\nThe game closed unexpectedly (exit code {code}). The log's last lines:\r\n{}\r\n", last.join("\r\n"));
    }
    files.insert(0, ("report.txt".into(), report.into_bytes()));
    let dir = PathBuf::from(&install).join("reports");
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let zip = dir.join(format!("yw4_report_{stamp}.zip"));
    std::fs::write(&zip, stored_zip(&files)).map_err(|e| format!("couldn't save the report ({e})"))?;
    if send { open_url(&report_url(&form, &version, &gpu)); }
    Ok(zip.to_string_lossy().into_owned())
}

/// The saved page's Open GitHub (again): the same filled-in form.
#[tauri::command]
pub fn open_report_github(install: String, form: ReportForm) {
    let log = report_log(&install, &form).and_then(|p| std::fs::read(p).ok()).unwrap_or_default();
    let (version, gpu) = version_gpu(&String::from_utf8_lossy(&log));
    open_url(&report_url(&form, &version, &gpu));
}

/// The saved page's Show the zip: Explorer with the zip selected (only a zip in the install's reports folder).
#[tauri::command]
pub fn show_report(install: String, zip: String) -> Result<(), String> {
    let p = PathBuf::from(&zip);
    if p.parent() != Some(Path::new(&install).join("reports").as_path()) || !p.is_file() {
        return Err("not a report".into());
    }
    platform::reveal(&p)
}

/// The theme the game saved (its settings.ini line YW4_THEME=<id>), if the game's settings file can be found: the
/// game.ini next to it says where (YW4_SETTINGS_FILE, relative to work\build or absolute in AppData).
/// Only a file written since `since` counts: the game writes settings.ini only when a setting changes, so after a
/// play with no change its line is still an older play's theme, and taking it would undo the launcher's choice.
fn game_theme(install: &str, since: std::time::SystemTime) -> Option<String> {
    let path = game_ini_path(install, "YW4_SETTINGS_FILE")?;
    if std::fs::metadata(&path).ok()?.modified().ok()? < since { return None; }
    let settings = std::fs::read_to_string(path).ok()?;
    let id = settings.lines().find_map(|l| l.trim().strip_prefix("YW4_THEME="))?.trim().to_string();
    (!id.is_empty() && id.chars().all(|c| c.is_ascii_lowercase() || c.is_ascii_digit() || c == '-')).then_some(id)
}

/// One line of the game's settings.ini (`key` with its '='), on the same terms as game_theme: only a file written since
/// `since` counts.
fn game_setting(install: &str, since: std::time::SystemTime, key: &str) -> Option<String> {
    let path = game_ini_path(install, "YW4_SETTINGS_FILE")?;
    if std::fs::metadata(&path).ok()?.modified().ok()? < since { return None; }
    let settings = std::fs::read_to_string(path).ok()?;
    settings.lines().find_map(|l| l.trim().strip_prefix(key)).map(|v| v.trim().to_string())
}

/// Opens one of the install's folders in Explorer (a fixed set: nothing else can be named).
#[tauri::command]
pub fn open_folder(install: String, which: String, saves: String) -> Result<(), String> {
    let inst = PathBuf::from(&install);
    let dir = match which.as_str() {
        "mods" => {
            let m = inst.join("mods");
            let _ = std::fs::create_dir_all(m.join("contents"));
            m
        }
        "screenshots" | "logs" | "reports" => inst.join(&which),
        "install" => inst.clone(),
        "dlc" => inst.join("data").join("dlc"),
        "save" if saves == "appdata" => platform::data_dir().join("save"),
        "save" => inst.join("save"),
        _ => return Err("unknown folder".into()),
    };
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    platform::open(&dir)
}

/// Opens one screenshot in the player's picture viewer: only a file directly in the install's screenshots folder.
#[tauri::command]
pub fn open_shot(install: String, path: String) -> Result<(), String> {
    let p = PathBuf::from(&path);
    let dir = Path::new(&install).join("screenshots");
    // only the pictures install_info lists: open() runs whatever it is given, so a program dropped in the folder must
    // not start
    let picture = p.extension().map_or(false, |x| x.eq_ignore_ascii_case("bmp") || x.eq_ignore_ascii_case("png"));
    if p.parent() != Some(dir.as_path()) || !p.is_file() || !picture {
        return Err("not a screenshot".into());
    }
    platform::open(&p)
}

/// Deletes what only a rebuild needs; returns the bytes freed. The game keeps working.
#[tauri::command]
pub async fn free_space(install: String) -> u64 {
    tauri::async_runtime::spawn_blocking(move || {
        let mut freed = 0;
        for d in reclaim_dirs(Path::new(&install)) {
            let n = dir_size(&d);
            if std::fs::remove_dir_all(&d).is_ok() { freed += n; }
        }
        freed
    })
    .await
    .unwrap_or(0)
}

#[derive(Serialize)]
pub struct Original { path: String, size: u64 }

/// An ExeFS folder's own files: only these are deleted from it, never the folder with whatever else the player
/// keeps there (keys, NSPs; the check only asks for main and sdk in it).
const EXEFS_FILES: [&str; 14] = ["main", "main.npdm", "rtld", "sdk", "subsdk0", "subsdk1", "subsdk2", "subsdk3",
                                 "subsdk4", "subsdk5", "subsdk6", "subsdk7", "subsdk8", "subsdk9"];

/// Is `p` somewhere an original can't be: the install folder or inside it (its own data\exefs, data\romfs and
/// data\dlc copies, which the game runs from), a folder that holds the install, or a drive or file-system root.
fn never_an_original(p: &Path, install: &Path) -> bool {
    let full = |x: &Path| x.canonicalize().unwrap_or_else(|_| x.to_path_buf());
    let (p, inst) = (full(p), full(install));
    p.parent().is_none() || (!install.as_os_str().is_empty() && (p.starts_with(&inst) || inst.starts_with(&p)))
}

/// The player's own files the install no longer needs: the NSP/XCI (or the ExeFS files and the RomFS folder) and
/// the add-on NSPs that were checked and copied. Never the keys, never anything else in those folders, and never
/// anything of the install itself (review 2026-11-19: Locate fills the paths from config.toml, which names the
/// install's own copies).
fn originals_of(s: &State) -> Vec<PathBuf> {
    let install = Path::new(&s.install);
    let mut out = Vec::new();
    let get = |k: &str| s.paths.get(k).filter(|p| !p.is_empty()).map(PathBuf::from);
    if s.mode == "folders" {
        if let Some(exefs) = get("exefs").filter(|p| p.is_dir()) {
            out.extend(EXEFS_FILES.iter().map(|f| exefs.join(f)).filter(|p| p.is_file()));
        }
        out.extend(get("romfs").filter(|p| p.is_dir()));
    } else {
        out.extend(["base", "update"].iter().filter_map(|k| get(k)).filter(|p| p.is_file()));
    }
    if let Some(dlc) = get("dlc") {
        for p in std::fs::read_dir(dlc).into_iter().flatten().flatten().map(|e| e.path()) {
            if p.extension().map_or(false, |x| x.eq_ignore_ascii_case("nsp")) && crate::check::dlc_index_of(&p).is_some() {
                out.push(p);
            }
        }
    }
    out.retain(|p| !never_an_original(p, install));
    out
}

#[tauri::command]
pub async fn originals(state: State) -> Vec<Original> {
    tauri::async_runtime::spawn_blocking(move || {
        originals_of(&state).into_iter().map(|p| Original { size: dir_size(&p), path: p.display().to_string() }).collect()
    })
    .await
    .unwrap_or_default()
}

#[tauri::command]
pub async fn delete_originals(state: State) -> Result<u64, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let mut freed = 0;
        for p in originals_of(&state) {
            let n = dir_size(&p);
            let r = if p.is_dir() { std::fs::remove_dir_all(&p) } else { std::fs::remove_file(&p) };
            r.map_err(|e| format!("couldn't delete {} ({e})", p.display()))?;
            freed += n;
        }
        // the ExeFS folder itself only when nothing else was in it (remove_dir refuses a folder that isn't empty)
        if state.mode == "folders" {
            if let Some(exefs) = state.paths.get("exefs").filter(|p| !p.is_empty()) {
                if !never_an_original(Path::new(exefs), Path::new(&state.install)) {
                    let _ = std::fs::remove_dir(exefs);
                }
            }
        }
        Ok(freed)
    })
    .await
    .map_err(|e| e.to_string())?
}

/// Desktop and Start menu shortcuts to the launcher, with the game's icon when the build made one.
#[tauri::command]
pub fn make_shortcuts(state: State) -> Result<(), String> {
    let target = std::env::current_exe().map_err(|e| e.to_string())?;
    let icons = Path::new(&state.install).join("work").join("icon");
    // Windows takes the .ico; a Linux .desktop file a PNG (ensure_icon_image takes it out of the .ico)
    let icon = if cfg!(windows) { Some(icons.join("yw4.ico")).filter(|p| p.is_file()) } else { ensure_icon_image(&icons) };
    let icon = icon.unwrap_or_else(|| target.clone());
    // the ones switched off go first (Settings): only our own shortcut's name, nothing else in those folders
    let wanted = [(true, state.desktop), (false, state.start_menu)];
    for (desktop, on) in wanted {
        if !on { platform::shortcut(desktop, false, &target, &icon)?; }
    }
    for (desktop, on) in wanted {
        if on { platform::shortcut(desktop, true, &target, &icon)?; }
    }
    Ok(())
}

/// Where the saves and settings.ini live for `saves` ("install" or "appdata").
pub(crate) fn saves_place(install: &Path, saves: &str) -> (PathBuf, PathBuf) {
    if saves == "appdata" {
        let base = platform::data_dir();
        (base.join("save"), base.join("settings.ini"))
    } else {
        (install.join("save"), install.join("settings.ini"))
    }
}

fn copy_dir(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(to)?;
    for e in std::fs::read_dir(from)?.flatten() {
        let (s, d) = (e.path(), to.join(e.file_name()));
        if e.file_type()?.is_dir() { copy_dir(&s, &d)?; } else { std::fs::copy(&s, &d)?; }
    }
    Ok(())
}

fn game_running() -> bool {
    platform::game_running()
}

/// This install's own game is running: Windows won't open a running program for writing (5 or 32), and a build
/// would fail at its very end when it can't replace it. By file, not by name: another copy of the game elsewhere
/// is no reason to refuse. Opening it this way changes nothing in the file.
pub fn exe_in_use(install: &str) -> bool {
    match std::fs::OpenOptions::new().write(true).open(exe(install)) {
        Ok(_) => false,
        Err(e) => platform::busy_error(e.raw_os_error()),
    }
}

/// Settings: moves the saves and settings.ini to the other place and points game.ini there. Refuses while the
/// game runs, and when the other place already holds saves (nothing is ever overwritten). Copy first, then delete,
/// so a failure leaves the saves where they were.
#[tauri::command]
pub fn move_saves(install: String, to: String) -> Result<(), String> {
    if to != "install" && to != "appdata" { return Err("unknown place".into()); }
    if game_running() { return Err("Close the game first.".into()); }
    let inst = PathBuf::from(&install);
    let from = if to == "appdata" { "install" } else { "appdata" };
    let ((src_save, src_ini), (dst_save, dst_ini)) = (saves_place(&inst, from), saves_place(&inst, &to));
    let has_files = |d: &Path| std::fs::read_dir(d).map(|mut r| r.next().is_some()).unwrap_or(false);
    if has_files(&dst_save) || dst_ini.is_file() {
        return Err(format!("There are already saves in {}. Move or delete them first.", dst_save.parent().unwrap_or(&dst_save).display()));
    }
    // game.ini: the two lines that say where (decision 0050); relative inside the install, absolute in AppData.
    // It sits in the game's own folder (work\build, game, or the install itself) and the game reads relative paths
    // from there. Read it before copying anything: without it the game would not find the moved saves, so the old
    // ones must not be deleted.
    let ini_dir = game_ini_dir(&install);
    let ini_path = ini_dir.join("game.ini");
    let ini = std::fs::read_to_string(&ini_path).map_err(|e| format!("game.ini ({}): {e}", ini_path.display()))?;
    let (save_v, set_v) = if to == "appdata" {
        (dst_save.display().to_string(), dst_ini.display().to_string())
    } else {
        // "../" once per folder between the install and game.ini's folder
        let depth = ini_dir.strip_prefix(&inst).map(|r| r.components().count()).unwrap_or(2);
        let up = "../".repeat(depth);
        (format!("{up}save"), format!("{up}settings.ini"))
    };
    if src_save.is_dir() { copy_dir(&src_save, &dst_save).map_err(|e| format!("copying the saves: {e}"))?; }
    else { std::fs::create_dir_all(&dst_save).map_err(|e| e.to_string())?; }
    if src_ini.is_file() { std::fs::copy(&src_ini, &dst_ini).map_err(|e| format!("copying settings.ini: {e}"))?; }
    let (mut saw_save, mut saw_set) = (false, false);
    let mut out: Vec<String> = ini.lines().map(|l| {
        if l.starts_with("YW4_SAVE=") { saw_save = true; format!("YW4_SAVE={save_v}") }
        else if l.starts_with("YW4_SETTINGS_FILE=") { saw_set = true; format!("YW4_SETTINGS_FILE={set_v}") }
        else { l.to_string() }
    }).collect();
    // a game.ini without the lines: add them, or the game would keep using its default place
    if !saw_save { out.push(format!("YW4_SAVE={save_v}")); }
    if !saw_set { out.push(format!("YW4_SETTINGS_FILE={set_v}")); }
    std::fs::write(&ini_path, out.join("\n") + "\n").map_err(|e| format!("game.ini: {e}"))?;
    let _ = std::fs::remove_dir_all(&src_save);
    let _ = std::fs::remove_file(&src_ini);
    Ok(())
}

/// Settings: the game's own "full screen at start" (YW4_WINDOW in its settings.ini, the same line F11 and the
/// WINDOW MODE row save), read and written here so the two never disagree.
#[tauri::command]
pub fn game_full_screen(install: String, saves: String) -> bool {
    let (_, ini) = saves_place(Path::new(&install), &saves);
    std::fs::read_to_string(ini).map(|s| s.lines().any(|l| l.trim() == "YW4_WINDOW=fullscreen")).unwrap_or(false)
}

#[tauri::command]
pub fn set_game_full_screen(install: String, saves: String, full: bool) -> Result<(), String> {
    if game_running() { return Err("Close the game first.".into()); }
    let (_, ini) = saves_place(Path::new(&install), &saves);
    let line = format!("YW4_WINDOW={}", if full { "fullscreen" } else { "windowed" });
    let old = std::fs::read_to_string(&ini).unwrap_or_default();
    let mut lines: Vec<String> = old.lines().filter(|l| !l.starts_with("YW4_WINDOW=")).map(String::from).collect();
    lines.push(line);
    if let Some(dir) = ini.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
    std::fs::write(&ini, lines.join("\n") + "\n").map_err(|e| e.to_string())
}

/// Settings › Cheats › Manage: the cheats of the game that is installed, read from and written to its settings.ini
/// (the lines its Cheats page saves, decision 0074), so the launcher and the game never disagree: the last change
/// wins. The game says which it has (`yw4 --cheats`, from 2.7.0), so a game update can bring one without a new launcher,
/// and none shows that the game can't do. Only the lines and values it names may be written here.
#[derive(Serialize, serde::Deserialize, Clone, Debug, PartialEq)]
pub struct Cheat {
    key: String,
    name: String,
    #[serde(default)] text: String,
    #[serde(default)] note: String,              // a second, smaller line
    #[serde(default)] kind: String,              // "": one of `values`; "slider": a number; others this launcher doesn't know
    #[serde(default)] picture: String,           // beside it (cheat_picture)
    #[serde(default)] values: Vec<Vec<String>>,  // what settings.ini takes, its name, its picture if it has one; the first is off
    // a slider: its ends and step, the value it starts at (off), and what stands before and after the number ("x", "%");
    // `values` may give single numbers a name ("Off")
    #[serde(default)] from: f64,
    #[serde(default)] to: f64,
    #[serde(default)] step: f64,
    #[serde(default)] off: f64,
    #[serde(default)] before: String,
    #[serde(default)] after: String,
    #[serde(default, skip_deserializing)] value: String,
    #[serde(default, skip_deserializing)] known: bool,  // false: the page says that it needs a newer launcher
}

impl Cheat {
    /// May settings.ini take this for it?
    fn takes(&self, v: &str) -> bool {
        if self.kind.is_empty() { return self.values.iter().any(|x| x[0] == v); }
        let plain = !v.is_empty() && v.len() < 16 && v.chars().all(|c| c.is_ascii_digit() || c == '.' || c == '-');
        plain && v.parse::<f64>().map_or(false, |n| n >= self.from && n <= self.to && {
            let steps = (n - self.from) / self.step;
            (steps - steps.round()).abs() < 1e-6
        })
    }
}

#[derive(Serialize, Clone, Debug, Default, PartialEq)]
pub struct CheatBox { title: String, text: String, picture: String, cheats: Vec<Cheat> }

#[derive(Serialize, Clone, Debug, Default, PartialEq)]
pub struct CheatList { text: String, boxes: Vec<CheatBox>, newer: bool }  // newer: the whole list needs a newer launcher

#[derive(Serialize)]
pub struct GameCheats { running: bool, list: CheatList }

/// What games before 2.7.0 have, as they would say it.
const OLD_CHEATS: &str = r#"{"format": 1, "boxes": [
 {"title": "Toggleable in game", "cheats": [
  {"key": "YW4_CHEAT_CRANK", "name": "Unlimited Crank-a-kai", "text": "Cranks never run out, so crank away!", "values": [["0", "Off"], ["1", "On"]]},
  {"key": "YW4_CHEAT_COINS", "name": "Unlimited coins", "text": "Cranking never uses up a coin.", "values": [["0", "Off"], ["1", "On"]]}
 ]},
 {"title": "Launcher only (needs game restart)", "cheats": [
  {"key": "YW4_CHEAT_PRIZES", "name": "Post-game prizes", "text": "The Crank-a-kai's after-story Yo-kai, souls and items, from the start.", "values": [["0", "Off"], ["1", "On"]]}
 ]}
]}"#;

/// A picture in the list: it comes in it ("data:image/png;base64,..."), never an address to fetch. "" for anything else.
fn cheat_picture(s: &str) -> String {
    let ok = ["png", "jpeg", "webp"].iter().filter_map(|t| s.strip_prefix(&format!("data:image/{t};base64,")))
        .any(|b| !b.is_empty() && b.len() <= 4 << 20 && b.chars().all(|c| c.is_ascii_alphanumeric() || "+/=".contains(c)));
    if ok { s.into() } else { String::new() }
}

/// `yw4 --cheats`' JSON (runtime/src/cheats.c cheats_print says what is in it). A newer game may say more than this
/// launcher knows: fields it doesn't know are passed over, and an entry that can't be read takes no other with it.
fn cheats_from(out: &str) -> Option<CheatList> {
    let word = |s: &str, ok: fn(char) -> bool| !s.is_empty() && s.chars().all(ok);
    let text = |v: &serde_json::Value| v.as_str().unwrap_or("").to_string();
    let j: serde_json::Value = serde_json::from_str(out.trim()).ok()?;
    if j["format"].as_u64()? != 1 { return Some(CheatList { newer: true, ..Default::default() }); }
    let boxes = j["boxes"].as_array()?.iter().map(|b| CheatBox {
        title: text(&b["title"]), text: text(&b["text"]), picture: cheat_picture(&text(&b["picture"])),
        cheats: b["cheats"].as_array().into_iter().flatten().filter_map(|c| {
            let mut c: Cheat = match c["kind"].as_str() {
                None | Some("") | Some("slider") => serde_json::from_value(c.clone()).ok()?,
                // not ours to read: its name and what it does are enough
                Some(k) => serde_json::from_value(serde_json::json!({ "key": text(&c["key"]), "name": text(&c["name"]), "text": text(&c["text"]), "kind": k })).ok()?,
            };
            if c.name.is_empty() || c.values.iter().any(|v| v.len() < 2) { return None; }
            c.picture = cheat_picture(&c.picture);
            for v in &mut c.values { if v.len() > 2 { v[2] = cheat_picture(&v[2]); } }
            if c.kind.is_empty() || c.kind == "slider" {
                // a line of settings.ini: nothing that could end it or be another setting
                let key = c.key.strip_prefix("YW4_CHEAT_")?;
                if !word(key, |c| c.is_ascii_uppercase() || c.is_ascii_digit() || c == '_') { return None; }
                if c.kind.is_empty() {
                    if c.values.len() < 2 || !c.values.iter().all(|v| word(&v[0], |c| c.is_ascii_alphanumeric() || "._-".contains(c))) { return None; }
                    c.value = c.values[0][0].clone();
                } else {
                    c.value = c.off.to_string();
                    if !(c.step > 0.0 && c.from < c.to && (c.to - c.from) / c.step <= 1000.0 && c.takes(&c.value)) { return None; }
                }
                c.known = true;
            }
            Some(c)
        }).collect(),
    }).filter(|b: &CheatBox| !b.cheats.is_empty()).collect();
    Some(CheatList { text: text(&j["text"]), boxes, newer: false })
}

/// The installed game's cheats; asked once for each yw4 (the page looks every 2 s).
fn cheats_of(exe: &Path) -> CheatList {
    static KNOWN: std::sync::Mutex<Option<(PathBuf, Option<std::time::SystemTime>, CheatList)>> = std::sync::Mutex::new(None);
    let made = exe.metadata().and_then(|m| m.modified()).ok();
    let mut known = KNOWN.lock().unwrap_or_else(|e| e.into_inner());
    if let Some((e, m, c)) = &*known { if e == exe && *m == made { return c.clone(); } }
    // an older yw4 takes an unknown flag for a start: its version first
    let new = ask_game(exe, "--version").and_then(|v| crate::update::built_version(&v)).map_or(false, |v| v >= (2, 7, 0));
    let list = Some(new).filter(|n| *n).and_then(|_| ask_game(exe, "--cheats")).and_then(|o| cheats_from(&o))
        .or_else(|| cheats_from(OLD_CHEATS)).unwrap_or_default();
    *known = Some((exe.to_path_buf(), made, list.clone()));
    list
}

fn with_values(mut list: CheatList, ini: &str) -> CheatList {
    for c in list.boxes.iter_mut().flat_map(|b| &mut b.cheats) {
        let prefix = format!("{}=", c.key);
        let set = ini.lines().rev().find_map(|l| l.trim().strip_prefix(&prefix));
        if let Some(v) = set.filter(|v| c.known && c.takes(v)) { c.value = v.to_string(); }
    }
    list
}

/// Whether the game is running (the page locks its switches then: the game rewrites the file as it plays), and its
/// cheats with what its settings.ini has chosen.
#[tauri::command]
pub async fn game_cheats(install: String, saves: String) -> Result<GameCheats, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let (_, ini) = saves_place(Path::new(&install), &saves);
        let text = std::fs::read_to_string(ini).unwrap_or_default();
        GameCheats { running: game_running(), list: with_values(cheats_of(&exe(&install)), &text) }
    }).await.map_err(|e| e.to_string())
}

#[tauri::command]
pub async fn set_game_cheat(install: String, saves: String, key: String, value: String) -> Result<(), String> {
    tauri::async_runtime::spawn_blocking(move || {
        if !cheats_of(&exe(&install)).boxes.iter().flat_map(|b| &b.cheats).any(|c| c.known && c.key == key && c.takes(&value)) {
            return Err(format!("{key}={value} is not a cheat of this game"));
        }
        if game_running() { return Err("Close the game first.".into()); }
        let (_, ini) = saves_place(Path::new(&install), &saves);
        // one at a time: two quick changes would each write the file without the other's
        static WRITING: std::sync::Mutex<()> = std::sync::Mutex::new(());
        let _turn = WRITING.lock().unwrap_or_else(|e| e.into_inner());
        let old = std::fs::read_to_string(&ini).unwrap_or_default();
        let prefix = format!("{key}=");
        let mut lines: Vec<String> = old.lines().filter(|l| !l.starts_with(&prefix)).map(String::from).collect();
        lines.push(format!("{key}={value}"));
        if let Some(dir) = ini.parent() { std::fs::create_dir_all(dir).map_err(|e| e.to_string())?; }
        std::fs::write(&ini, lines.join("\n") + "\n").map_err(|e| e.to_string())
    }).await.map_err(|e| e.to_string())?
}

// ---- Uninstall (Settings). Only the launcher's own parts of the install folder are deleted, by name, and only in
// a folder whose config.toml the launcher wrote; the folder itself goes only if nothing else is left in it.

const BUILT_PARTS: [&str; 5] = ["data", "work", "builder", "logs", "config.toml"];

fn ours(inst: &Path) -> bool {
    std::fs::read_to_string(inst.join("config.toml"))
        .map(|s| s.starts_with("# Written by the YW4 Recomp launcher")).unwrap_or(false)
}

pub(crate) fn uninstaller() -> Option<PathBuf> {
    std::env::current_exe().ok()?.parent().map(|d| d.join("uninstall.exe")).filter(|p| p.is_file())
}

#[derive(Serialize)]
pub struct UninstallInfo { game: u64, saves: u64, shots: u64, mods: u64, launcher: bool }

/// What Uninstall would delete, for its popup: sizes of the game files and build, the saves (+ settings.ini),
/// screenshots and mods; whether this launcher has a Windows uninstaller (the installer's; the portable zip's not).
#[tauri::command]
pub async fn uninstall_info(install: String, saves: String) -> UninstallInfo {
    tauri::async_runtime::spawn_blocking(move || {
        let inst = PathBuf::from(&install);
        let (save, ini) = saves_place(&inst, &saves);
        UninstallInfo {
            game: BUILT_PARTS.iter().map(|p| dir_size(&inst.join(p))).sum(),
            saves: dir_size(&save) + dir_size(&ini),
            shots: dir_size(&inst.join("screenshots")),
            mods: dir_size(&inst.join("mods")),
            launcher: uninstaller().is_some(),
        }
    }).await.unwrap_or(UninstallInfo { game: 0, saves: 0, shots: 0, mods: 0, launcher: false })
}

fn remove(p: &Path) {
    let _ = if p.is_dir() { std::fs::remove_dir_all(p) } else { std::fs::remove_file(p) };
}

/// Deletes the install (what the popup listed, keeping what the player ticked), the shortcuts and the launcher's
/// own records; with `launcher`, then runs its Windows uninstaller and closes.
#[tauri::command]
pub async fn uninstall(app: tauri::AppHandle, install: String, saves: String, keep_saves: bool, keep_shots: bool,
                       keep_mods: bool, launcher: bool) -> Result<(), String> {
    if game_running() { return Err("Close the game first.".into()); }
    let inst = PathBuf::from(&install);
    if !ours(&inst) { return Err(format!("{} doesn't look like a game folder this launcher made.", inst.display())); }
    tauri::async_runtime::spawn_blocking(move || {
        for p in BUILT_PARTS { remove(&inst.join(p)); }
        if !keep_shots { remove(&inst.join("screenshots")); }
        if !keep_mods { remove(&inst.join("mods")); }
        if !keep_saves {
            let (save, ini) = saves_place(&inst, &saves);
            remove(&save);
            remove(&ini);
        }
        let _ = std::fs::remove_dir(&inst);  // only if empty: what was kept, or anything else, stays
        make_shortcuts(State { desktop: false, start_menu: false, install: install.clone(), ..Default::default() })
    }).await.map_err(|e| e.to_string())??;
    // the launcher's own records: its state, play time, update cache; its AppData folder if that leaves it empty
    let state = state_path();
    remove(&state);
    remove(&played_path());
    let appdata = platform::data_dir();
    remove(&appdata.join("releases.json"));
    let _ = std::fs::remove_dir(&appdata);
    if launcher {
        if let Some(u) = uninstaller() {
            // after we close: it removes this program's files and its entry in Windows' installed apps
            hidden(crate::platform::command(u).arg("/S")).spawn().map_err(|e| e.to_string())?;
            app.exit(0);
        }
    }
    Ok(())
}

/// `yw4.exe --version`'s line, or "" if it doesn't answer within 5 s. A broken install (a DLL missing, a half
/// copied file) must never hang the screen; Windows' own error box for it is turned off in main.rs.
fn game_version(exe: &Path) -> String {
    crate::quiet_errors();  // set again here: the window's start-up resets it (seen 2026-11-05)
    let Ok(mut child) = hidden(crate::platform::command(exe).arg("--version")).stdout(std::process::Stdio::piped())
        .stderr(std::process::Stdio::null()).spawn() else { return String::new() };
    let started = std::time::Instant::now();
    loop {
        match child.try_wait() {
            Ok(Some(_)) => break,
            Ok(None) if started.elapsed() < std::time::Duration::from_secs(5) => std::thread::sleep(std::time::Duration::from_millis(50)),
            _ => { let _ = child.kill(); let _ = child.wait(); return String::new(); }
        }
    }
    let mut out = String::new();
    if let Some(mut s) = child.stdout.take() { use std::io::Read; let _ = s.read_to_string(&mut out); }
    out.trim().to_string()
}

/// Resolves a user-picked folder or executable to its install root and checks `yw4 --version`.
fn resolve_and_verify_install(raw_path: PathBuf) -> Result<(PathBuf, String, PathBuf), String> {
    let norm_path = if let Ok(c) = raw_path.canonicalize() {
        normalize_path(c)
    } else {
        raw_path.clone()
    };

    let Some(install_dir) = resolve_install_dir(&norm_path).or_else(|| resolve_install_dir(&raw_path)) else {
        return Err(format!("No Yo-kai Watch 4 game found in '{}'.", raw_path.display()));
    };

    let install_str = install_dir.display().to_string();
    let exe_file = exe(&install_str);
    if !exe_file.is_file() {
        return Err(format!("No {GAME_EXE} found in '{}'.", install_str));
    }

    let ver = game_version(&exe_file);
    if !ver.is_empty() && !ver.to_lowercase().contains("yw4") && !ver.to_lowercase().contains("recomp") {
        return Err(format!("'{}' is not Yo-kai Watch 4 Recomp.", exe_file.display()));
    }
    Ok((install_dir, install_str, exe_file))
}

/// Populates `state.paths` and `state.mode` from `config.toml` (if present) and the install's `data/` folders.
fn populate_located_paths(install_dir: &Path, state: &mut State) {
    // Read config.toml if present
    let cfg_path = install_dir.join("config.toml");
    if let Ok(content) = std::fs::read_to_string(&cfg_path) {
        if let Ok(t) = content.parse::<toml::Value>() {
            if let Some(input) = t.get("input").and_then(|i| i.as_table()) {
                if let Some(b) = input.get("base_nsp").and_then(|v| v.as_str()) {
                    state.paths.insert("base".into(), b.into());
                    state.mode = "files".into();
                }
                if let Some(u) = input.get("update_nsp").and_then(|v| v.as_str()) {
                    state.paths.insert("update".into(), u.into());
                }
                if let Some(d) = input.get("dlc_dir").and_then(|v| v.as_str()) {
                    state.paths.insert("dlc".into(), d.into());
                }
                if let Some(e) = input.get("exefs_dir").and_then(|v| v.as_str()) {
                    state.paths.insert("exefs".into(), e.into());
                }
                if let Some(r) = input.get("romfs_dir").and_then(|v| v.as_str()) {
                    state.paths.insert("romfs".into(), r.into());
                }
            }
            // keys_dir is a [tools] key (write_config, save_keys_dir; tools/yw4/config.py reads it there). Read from
            // [input] only, Locate lost it, and the Upgrade Pack showed "needs prod.keys" (review 2026-11-19).
            let keys = ["tools", "input"].iter()
                .find_map(|s| t.get(*s).and_then(|v| v.get("keys_dir")).and_then(|v| v.as_str()));
            if let Some(k) = keys {
                state.paths.insert("keys".into(), k.into());
            }
        }
    }

    if state.mode.is_empty() {
        state.mode = "folders".into();
    }
    if !state.paths.contains_key("exefs") && install_dir.join("data").join("exefs").is_dir() {
        state.paths.insert("exefs".into(), install_dir.join("data").join("exefs").display().to_string());
    }
    if !state.paths.contains_key("romfs") && install_dir.join("data").join("romfs").is_dir() {
        state.paths.insert("romfs".into(), install_dir.join("data").join("romfs").display().to_string());
    }
    if !state.paths.contains_key("dlc") && install_dir.join("data").join("dlc").is_dir() {
        state.paths.insert("dlc".into(), install_dir.join("data").join("dlc").display().to_string());
    }
}

/// Detects the saves location (install vs appdata), upscaler flags, and the game icon for a located install.
fn detect_install_features(install_dir: &Path, install_str: &str, state: &mut State) {
    // Determine saves place
    if state.saves.is_empty() {
        state.saves = "install".into();
        if let Some(ini_save) = game_ini_path(install_str, "YW4_SAVE") {
            let s = ini_save.to_string_lossy();
            if s.contains("APPDATA") || s.contains("AppData") || (ini_save.is_absolute() && !ini_save.starts_with(install_dir)) {
                state.saves = "appdata".into();
            }
        }
    }

    state.fsr = true;
    state.dlss = install_dir.join("work").join("build").join("nvngx_dlss.dll").is_file()
        || install_dir.join("game").join("nvngx_dlss.dll").is_file()
        || install_dir.join("nvngx_dlss.dll").is_file();
    state.xess = true;  // like FSR: an install from before XeSS has no libxess.dll, which says nothing of a choice

    let dir = install_dir.join("work").join("icon");
    state.icon = ensure_icon_image(&dir)
        .or_else(|| ensure_icon_image(&install_dir.join("icon")))
        .map(|p| p.display().to_string());
}

/// Creates missing install subdirectories and writes a default `game.ini` next to the executable if absent.
fn ensure_install_layout(install_dir: &Path, exe_file: &Path, state: &State) {
    // Ensure common folders exist
    let _ = std::fs::create_dir_all(install_dir.join("mods").join("contents"));
    let _ = std::fs::create_dir_all(install_dir.join("screenshots"));
    let _ = std::fs::create_dir_all(install_dir.join("logs"));
    let _ = std::fs::create_dir_all(install_dir.join("data").join("dlc"));

    // Ensure game.ini exists next to yw4.exe
    if let Some(parent) = exe_file.parent() {
        let ini_path = parent.join("game.ini");
        if !ini_path.is_file() {
            // the real folder: game.ini expands no %APPDATA% (runtime/src/game_ini.c), a value like that was read
            // as a folder named %APPDATA% under work/build
            let (save, settings) = if state.saves == "appdata" {
                let base = platform::data_dir();
                (base.join("save").display().to_string(), base.join("settings.ini").display().to_string())
            } else {
                ("../../save".to_string(), "../../settings.ini".to_string())
            };
            let text = format!(
                "# Written by the YW4 Recomp launcher: how yw4.exe runs on its own (decision 0050).\n\
                 YW4_EXEFS=../exefs\nYW4_ROMFS=../../data/romfs\nYW4_SAVE={save}\nYW4_SETTINGS_FILE={settings}\n\
                 YW4_MOUSE=1\nYW4_AUDIO=1\nYW4_RUMBLE=1\nYW4_RECORD=0\n"
            );
            let _ = std::fs::write(&ini_path, text);
        }
    }
}

/// Verifies an install folder, writes launcher.json, and returns the resulting state.
pub fn locate_installed_game_path(raw_path: PathBuf) -> Result<State, String> {
    let (install_dir, install_str, exe_file) = resolve_and_verify_install(raw_path)?;

    // Build or update state
    let mut state = read_state().unwrap_or_default();
    let prev_install = std::mem::replace(&mut state.install, install_str.clone());

    if prev_install != install_str {
        state.install = install_str.clone();
        state.originals_offered = true;
        state.free_up = false;
        state.desktop = false;
        state.start_menu = false;
        state.paths.clear();
        state.disabled_mods.clear();
    }

    populate_located_paths(&install_dir, &mut state);
    detect_install_features(&install_dir, &install_str, &mut state);
    ensure_install_layout(&install_dir, &exe_file, &state);

    save_state(state.clone())?;
    Ok(state)
}

fn locate_game_sync(app: &tauri::AppHandle, target: Option<String>) -> Result<State, String> {
    let chosen_path = match target {
        Some(p) if !p.trim().is_empty() => Some(PathBuf::from(p.trim())),
        _ => {
            use tauri_plugin_dialog::DialogExt;
            app.dialog()
                .file()
                .set_title("Locate installed game")
                .blocking_pick_folder()
                .and_then(|fp| fp.as_path().map(|p| p.to_path_buf()))
        }
    };
    let Some(raw_path) = chosen_path else {
        return Err("No folder chosen.".into());
    };
    locate_installed_game_path(raw_path)
}

async fn locate_game_impl(app: tauri::AppHandle, target: Option<String>) -> Result<State, String> {
    tauri::async_runtime::spawn_blocking(move || {
        locate_game_sync(&app, target)
    })
    .await
    .map_err(|e| e.to_string())?
}

/// Locates an already installed game on disk, verifies it, saves it to launcher.json, and returns the state.
/// If `path` is omitted (or empty), prompts the user to select the game folder via a folder picker dialog.
#[tauri::command]
pub async fn locate_installed_game(
    app: tauri::AppHandle,
    path: Option<String>,
    install: Option<String>,
) -> Result<State, String> {
    locate_game_impl(app, path.or(install)).await
}

#[cfg(test)]
mod tests {
    use super::*;

    /// The same folder, however each side spells it: GitHub's Windows machines give the temp folder by its short
    /// name (C:\Users\RUNNER~1\...) where the launcher answers with the long one (C:\Users\runneradmin\...).
    fn same_folder(a: &str, b: &Path) -> bool {
        match (std::fs::canonicalize(a), std::fs::canonicalize(b)) {
            (Ok(a), Ok(b)) => a == b,
            _ => false,
        }
    }

    static TEST_LOCK: std::sync::Mutex<()> = std::sync::Mutex::new(());

    #[test]
    fn test_mod_names_variations() {
        let temp = std::env::temp_dir().join("yw4_test_mods_variations");
        let _ = std::fs::remove_dir_all(&temp);

        std::fs::create_dir_all(temp.join("contents").join("010086c00af7c000").join("ModA").join("romfs")).unwrap();
        std::fs::create_dir_all(temp.join("contents").join("ModB").join("romfs")).unwrap();
        std::fs::create_dir_all(temp.join("contents").join("010086c00af7c000").join("romfs")).unwrap();
        std::fs::create_dir_all(temp.join("ModC").join("romfs")).unwrap();
        // downloads dropped in whole: the mod one folder inside the download's own (free_tag_battles/Tags/romfs),
        // in the Atmosphère layout and at the top; one more level is not looked into
        let tid = temp.join("contents").join("010086c00af7c000");
        std::fs::create_dir_all(tid.join("free_tag_battles").join("Tags").join("romfs")).unwrap();
        std::fs::create_dir_all(temp.join("wrapper").join("ModD").join("data")).unwrap();
        std::fs::create_dir_all(temp.join("a").join("b").join("c").join("TooDeep").join("romfs")).unwrap();

        let mods: Vec<String> = mod_roots(&temp).into_iter().map(|(name, _)| name).collect();
        assert_eq!(mods, vec!["010086c00af7c000", "ModA", "ModB", "ModC", "ModD", "Tags"]);

        let _ = std::fs::remove_dir_all(&temp);
    }

    #[test]
    fn test_mod_overlaps() {
        let temp = std::env::temp_dir().join("yw4_test_mod_overlaps");
        let _ = std::fs::remove_dir_all(&temp);
        let file = |m: &str, f: &str| {
            let p = temp.join(m).join(f);
            std::fs::create_dir_all(p.parent().unwrap()).unwrap();
            std::fs::write(p, b"").unwrap();
        };
        let item_text = "data/common/text/ja/item_text.cfg.bin";
        // A and B: two shared files (listed once); the merged list never counts; C has data/ directly
        for m in ["A/romfs", "B/romfs", "C"] { file(m, "data/cpk_list.cfg.bin"); }
        for m in ["A/romfs", "B/romfs"] { file(m, "data/x/one.bin"); file(m, "data/x/two.bin"); }
        file("B/romfs", "data/y.bin");
        file("C", "data/y.bin");
        file("C", "data/only_c.bin");
        // the known-harmless pair, then the same file with a third mod in it
        file("EN Translation/romfs", item_text);
        file("my_overhaul_1a2b3", item_text);
        let s = |v: &[&str]| v.iter().map(|x| x.to_string()).collect::<Vec<_>>();
        let ok = s(&["my_overhaul_1a2b3", "EN Translation"]);
        assert_eq!(mod_overlaps(&mod_roots(&temp)), vec![
            ModOverlap { mods: s(&["A", "B"]), ok: vec![] },
            ModOverlap { mods: s(&["B", "C"]), ok: vec![] },
            ModOverlap { mods: s(&["EN Translation", "my_overhaul_1a2b3"]), ok: ok.clone() },
        ]);
        file("C", item_text);
        assert!(mod_overlaps(&mod_roots(&temp))
            .contains(&ModOverlap { mods: s(&["C", "EN Translation", "my_overhaul_1a2b3"]), ok }));
        let _ = std::fs::remove_dir_all(&temp);
    }

    #[test]
    fn test_cheats_from() {
        // what a later game might say: fields, a kind and an entry this launcher doesn't know
        let l = cheats_from(r#"{"format": 1, "later": [1], "text": "All of it", "boxes": [{"title": "A", "picture": "x", "cheats": [
            {"key": "YW4_CHEAT_ARKS", "name": "Arks", "values": [["0", "Off"], ["daily", "Daily", "data:image/png;base64,AAAA", "later"], ["1.5", "All", "https://x/y.png"]], "picture": "file:///c:/x", "colour": "red"},
            {"key": "PATH", "name": "Bad", "values": [["0", "Off"], ["1", "On"]]},
            {"key": "YW4_CHEAT_X", "name": "Bad", "values": [["0", "Off"], ["1\\nYW4_MODS=x", "On"]]},
            {"key": "YW4_CHEAT_Y", "name": "Bad", "values": 7},
            {"key": "YW4_CHEAT_EXP", "name": "EXP", "kind": "wheel", "values": {"from": 1}},
            {"key": "YW4_CHEAT_SPEED", "name": "Speed", "kind": "slider", "from": 0.5, "to": 4, "step": 0.1, "off": 1, "before": "x", "values": [["1", "Off"]]},
            {"key": "YW4_CHEAT_Z", "name": "Bad", "kind": "slider", "from": 1, "to": 0, "step": 1}]},
            {"title": "Empty", "cheats": []}]}"#).unwrap();
        assert!(!l.newer && l.text == "All of it" && l.boxes.len() == 1);
        let c = &l.boxes[0].cheats;
        assert_eq!(c.iter().map(|c| (c.name.as_str(), c.known, c.value.as_str())).collect::<Vec<_>>(), [("Arks", true, "0"), ("EXP", false, ""), ("Speed", true, "1")]);
        assert!(c[2].takes("2.3") && c[2].takes("4") && !c[2].takes("4.1") && !c[2].takes("2.35") && !c[2].takes("1\nX=1") && !c[2].takes("NaN"));
        assert_eq!((c[0].picture.as_str(), c[0].values[1][2].as_str(), c[0].values[2][2].as_str()), ("", "data:image/png;base64,AAAA", ""));
        assert!(cheat_picture("data:image/svg+xml;base64,AAAA").is_empty() && cheat_picture("data:image/png;base64,A\"A").is_empty());
        let value = |ini: &str| with_values(l.clone(), ini).boxes[0].cheats[0].value.clone();
        assert_eq!((value("YW4_CHEAT_ARKS=daily\n").as_str(), value("YW4_CHEAT_ARKS=other\n").as_str()), ("daily", "0"));
        assert!(cheats_from(r#"{"format": 2, "pages": []}"#).unwrap().newer);
        assert!(cheats_from("not json").is_none() && cheats_from("{}").is_none());
        let old = cheats_from(OLD_CHEATS).unwrap();
        assert_eq!(old.boxes.iter().map(|b| b.cheats.iter().filter(|c| c.known).count()).collect::<Vec<_>>(), [2, 1]);
    }

    #[test]
    fn test_clashes_from() {
        // the game's answer for the owner's six mods (2026-11-14): the item list merges, so it isn't there
        let out = "clash\tdata/common/gamedata/capsule/capsule_config.cfg.bin\tcrank-a-kai_overhaul_15d50\tunrestricted_crank_ff38b\n\
                   clash\tdata/common/text/ja/item_text.cfg.bin\tYW4 EN Translation\tcrank-a-kai_overhaul_15d50\n\
                   something else\n";
        let s = |v: &[&str]| v.iter().map(|x| x.to_string()).collect::<Vec<_>>();
        let pair = s(&["YW4 EN Translation", "crank-a-kai_overhaul_15d50"]);
        assert_eq!(clashes_from(out), vec![
            ModOverlap { mods: pair.clone(), ok: s(&["crank-a-kai_overhaul_15d50", "YW4 EN Translation"]) },
            ModOverlap { mods: s(&["crank-a-kai_overhaul_15d50", "unrestricted_crank_ff38b"]), ok: vec![] },
        ]);
    }

    #[test]
    fn test_utc_stamp() {
        assert_eq!(utc_stamp(0).0, "1970-01-01 00:00:00");
        assert_eq!(utc_stamp(951782400).0, "2000-02-29 00:00:00");  // a leap day
        assert_eq!(utc_stamp(1794261793), ("2026-11-09 22:03:13".into(), "2026-11-09_220313".into()));
    }

    #[test]
    fn test_set_mod_enabled() {
        let _guard = TEST_LOCK.lock().unwrap();
        let temp_state = std::env::temp_dir().join("yw4_test_state_mod_enabled.json");
        let _ = std::fs::remove_file(&temp_state);
        std::env::set_var("YW4_LAUNCHER_STATE", &temp_state);

        let res = set_mod_enabled("Spanish Patch".into(), false).unwrap();
        assert_eq!(res, vec!["Spanish Patch"]);

        let res = set_mod_enabled("English Patch".into(), false).unwrap();
        assert_eq!(res, vec!["Spanish Patch", "English Patch"]);

        let res = set_mod_enabled("spanish patch".into(), true).unwrap();
        assert_eq!(res, vec!["English Patch"]);

        let _ = std::fs::remove_file(&temp_state);
        std::env::remove_var("YW4_LAUNCHER_STATE");
    }

    #[test]
    fn test_resolve_install_dir_work_build() {
        let temp = std::env::temp_dir().join("yw4_test_resolve_wb");
        let _ = std::fs::remove_dir_all(&temp);

        let wb = temp.join("work").join("build");
        std::fs::create_dir_all(&wb).unwrap();
        std::fs::create_dir_all(temp.join("data")).unwrap();
        std::fs::write(wb.join(GAME_EXE), b"").unwrap();

        assert_eq!(resolve_install_dir(&temp), Some(temp.clone()));
        assert_eq!(resolve_install_dir(&wb), Some(temp.clone()));
        assert_eq!(resolve_install_dir(&wb.join(GAME_EXE)), Some(temp.clone()));
        assert_eq!(resolve_install_dir(&temp.join("data")), Some(temp.clone()));
        assert_eq!(exe(&temp.display().to_string()), wb.join(GAME_EXE));

        let _ = std::fs::remove_dir_all(&temp);
    }

    #[test]
    fn test_resolve_install_dir_game_folder() {
        let temp = std::env::temp_dir().join("yw4_test_resolve_game");
        let _ = std::fs::remove_dir_all(&temp);

        let gm = temp.join("game");
        std::fs::create_dir_all(&gm).unwrap();
        std::fs::write(gm.join(GAME_EXE), b"").unwrap();

        assert_eq!(resolve_install_dir(&temp), Some(temp.clone()));
        assert_eq!(resolve_install_dir(&gm), Some(temp.clone()));
        assert_eq!(resolve_install_dir(&gm.join(GAME_EXE)), Some(temp.clone()));
        assert_eq!(exe(&temp.display().to_string()), gm.join(GAME_EXE));

        let _ = std::fs::remove_dir_all(&temp);
    }

    #[test]
    fn test_locate_installed_game_path_success_and_fail() {
        let _guard = TEST_LOCK.lock().unwrap();
        let temp = std::env::temp_dir().join("yw4_test_locate_game");
        let _ = std::fs::remove_dir_all(&temp);

        let temp_state = std::env::temp_dir().join("yw4_test_locate_state.json");
        let _ = std::fs::remove_file(&temp_state);
        std::env::set_var("YW4_LAUNCHER_STATE", &temp_state);

        // 1. Empty folder fails
        std::fs::create_dir_all(&temp).unwrap();
        let fail = locate_installed_game_path(temp.clone());
        assert!(fail.is_err());

        // 2. Mock valid install
        let wb = temp.join("work").join("build");
        std::fs::create_dir_all(&wb).unwrap();
        std::fs::write(wb.join(GAME_EXE), b"").unwrap();
        std::fs::create_dir_all(temp.join("data").join("exefs")).unwrap();
        std::fs::create_dir_all(temp.join("data").join("romfs")).unwrap();
        std::fs::write(temp.join("config.toml"), "[input]\nbase_nsp = \"C:\\\\dump\\\\base.nsp\"\n").unwrap();

        let res = locate_installed_game_path(temp.clone()).unwrap();
        assert!(same_folder(&res.install, &temp), "{} is not {}", res.install, temp.display());
        assert_eq!(res.mode, "files");
        assert_eq!(res.paths.get("base").map(|s| s.as_str()), Some("C:\\dump\\base.nsp"));
        assert!(res.originals_offered);

        // State was saved and can be loaded
        let loaded = current_state().expect("state should be loadable");
        assert!(same_folder(&loaded.install, &temp), "{} is not {}", loaded.install, temp.display());

        // game.ini was created next to yw4.exe
        assert!(wb.join("game.ini").is_file());

        // Locating from subfolder work/build also works
        let res_sub = locate_installed_game_path(wb).unwrap();
        assert!(same_folder(&res_sub.install, &temp), "{} is not {}", res_sub.install, temp.display());

        // Locating by selecting yw4.exe file directly also works
        let res_exe = locate_installed_game_path(temp.join("work").join("build").join(GAME_EXE)).unwrap();
        assert!(same_folder(&res_exe.install, &temp), "{} is not {}", res_exe.install, temp.display());

        let _ = std::fs::remove_dir_all(&temp);
        let _ = std::fs::remove_file(&temp_state);
        std::env::remove_var("YW4_LAUNCHER_STATE");
    }

    #[test]
    fn test_locate_installed_game_current_repo() {
        if !Path::new("work").join("build").join(GAME_EXE).is_file() {
            return;
        }
        let _guard = TEST_LOCK.lock().unwrap();
        let temp_state = std::env::temp_dir().join("yw4_test_locate_state_repo.json");
        let _ = std::fs::remove_file(&temp_state);
        std::env::set_var("YW4_LAUNCHER_STATE", &temp_state);

        let res = locate_installed_game_path(PathBuf::from(".")).unwrap();
        let cur_dir = std::env::current_dir().unwrap();
        assert_eq!(res.install, cur_dir.display().to_string());
        assert_eq!(res.saves, "install");

        let _ = std::fs::remove_file(&temp_state);
        std::env::remove_var("YW4_LAUNCHER_STATE");
    }

    #[test]
    fn test_locate_installed_game_flat_and_appdata() {
        let _guard = TEST_LOCK.lock().unwrap();
        let temp = std::env::temp_dir().join("yw4_test_locate_flat");
        let _ = std::fs::remove_dir_all(&temp);

        let temp_state = std::env::temp_dir().join("yw4_test_locate_state_flat.json");
        let _ = std::fs::remove_file(&temp_state);
        std::env::set_var("YW4_LAUNCHER_STATE", &temp_state);

        std::fs::create_dir_all(&temp).unwrap();
        std::fs::write(temp.join(GAME_EXE), b"").unwrap();
        std::fs::write(temp.join("game.ini"), "YW4_SAVE=%APPDATA%/YW4 Recomp/save\nYW4_SETTINGS_FILE=%APPDATA%/YW4 Recomp/settings.ini\n").unwrap();

        let res = locate_installed_game_path(temp.clone()).unwrap();
        assert!(same_folder(&res.install, &temp), "{} is not {}", res.install, temp.display());
        assert_eq!(res.saves, "appdata");
        assert_eq!(res.mode, "folders");

        let _ = std::fs::remove_dir_all(&temp);
        let _ = std::fs::remove_file(&temp_state);
        std::env::remove_var("YW4_LAUNCHER_STATE");
    }

    #[test]
    fn originals_never_the_install_and_only_exefs_files() {
        let temp = std::env::temp_dir().join("yw4_test_originals");
        let _ = std::fs::remove_dir_all(&temp);
        let (install, dump) = (temp.join("YW4 Recomp"), temp.join("dump"));
        for d in [install.join("data/exefs"), install.join("data/romfs"), dump.join("romfs")] {
            std::fs::create_dir_all(&d).unwrap();
        }
        for f in ["data/exefs/main", "data/exefs/sdk", "data/romfs/a.cpk"] {
            std::fs::write(install.join(f), b"x").unwrap();
        }
        for f in ["main", "main.npdm", "sdk", "prod.keys", "base.nsp", "romfs/a.cpk"] {
            std::fs::write(dump.join(f), b"x").unwrap();
        }
        let mut s = State { install: install.display().to_string(), mode: "folders".into(), ..Default::default() };

        // Locate's paths: the install's own copies (config.toml's exefs_dir, romfs_dir) are never offered
        s.paths.insert("exefs".into(), install.join("data/exefs").display().to_string());
        s.paths.insert("romfs".into(), install.join("data/romfs").display().to_string());
        assert!(originals_of(&s).is_empty());
        // nor a folder that holds the install
        s.paths.insert("romfs".into(), temp.display().to_string());
        assert!(originals_of(&s).is_empty());

        // the player's ExeFS folder with other files in it: only the ExeFS files go, keys and NSPs stay
        s.paths.insert("exefs".into(), dump.display().to_string());
        s.paths.insert("romfs".into(), dump.join("romfs").display().to_string());
        let mut got: Vec<String> = originals_of(&s).iter()
            .map(|p| p.strip_prefix(&dump).unwrap().display().to_string().replace('\\', "/")).collect();
        got.sort();
        assert_eq!(got, ["main", "main.npdm", "romfs", "sdk"]);

        let _ = std::fs::remove_dir_all(&temp);
    }
}

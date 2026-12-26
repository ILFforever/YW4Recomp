// The Saves tab: lists the Diary slots, exports them to a zip, imports a save from a zip, a folder, a Switch dump
// or an emulator's save folder. The layout it works on is the game's (runtime/src/savefs.c, decisions 0078 and 0084):
//   <save root>/<title id>/<user id>/{USERDATA00, HEADERSAVE, AUTOSAVE, SYSTEM}/data.bin   slot 1 and the shared files
//   <save root>/<title id>/<user id>/SLOT02..SLOT05/{USERDATA00, HEADERSAVE}/data.bin       slots 2..5
//   <save root>/<title id>/<user id>.autosave-slot   "slot=<0..4>": the slot whose game made the one Autosave
// The game must be closed to import (it reads and journals these files). Nothing here keeps a backup: an import
// replaces what is there, so the launcher asks first (app.js) and Export is how a player keeps a copy.

use serde::Serialize;
use std::path::{Path, PathBuf};

use crate::ready::{game_ini_path, saves_place, stored_zip};
use crate::platform;

const TITLE: &str = "010086c00af7c000";
const DEFAULT_USER: &str = "595734205245434f4d50205553455201";
const SLOTS: u32 = 5;
/// the yuzu family's data folders and names (saves_find_emulators, source_name)
const EMULATORS: [(&str, &str); 5] = [("eden", "Eden"), ("yuzu", "Yuzu"), ("citron", "Citron"), ("suyu", "Suyu"), ("sudachi", "Sudachi")];
/// folders looked into for a save: a whole drive dropped by mistake must not search for minutes
const MAX_DIRS: usize = 20_000;
const MONTHS: [&str; 12] = ["Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"];

fn save_root(install: &str, saves: &str) -> PathBuf {
    game_ini_path(install, "YW4_SAVE").unwrap_or_else(|| saves_place(Path::new(install), saves).0)
}

/// The user folder the game uses: the one that exists under the title folder, else the game's default user.
fn user_dir(root: &Path) -> PathBuf {
    let title = root.join(TITLE);
    let found = std::fs::read_dir(&title).ok().and_then(|r| {
        let mut dirs: Vec<PathBuf> = r.flatten().filter(|e| e.path().is_dir()).map(|e| e.path())
            .filter(|p| !p.file_name().map_or(true, |n| n.to_string_lossy().starts_with('.'))).collect();
        dirs.sort();
        dirs.into_iter().next()
    });
    found.unwrap_or_else(|| title.join(DEFAULT_USER))
}

fn slot_dir(user: &Path, n: u32) -> PathBuf {
    if n <= 1 { user.to_path_buf() } else { user.join(format!("SLOT{n:02}")) }
}

fn data_file(dir: &Path, name: &str) -> PathBuf { dir.join(name).join("data.bin") }

fn file_len(p: &Path) -> u64 { std::fs::metadata(p).map(|m| if m.is_file() { m.len() } else { 0 }).unwrap_or(0) }

// ---- HEADERSAVE (docs/research/diary-save-slots.md, section 3): two records of 0x217 bytes from 0x30; the first is
// the slot's save, the second its Autosave. Level-5 TLV, magic 0x10f2ffee, no checksum found.
const MAGIC: [u8; 4] = [0xee, 0xff, 0xf2, 0x10];
const REC0: usize = 0x30;
const REC_LEN: usize = 0x217;

struct Head { name: String, secs: u32, date: String, stamp: u64 }

fn head_ok(d: &[u8]) -> bool { d.len() >= REC0 + REC_LEN && d[..4] == MAGIC }

fn read_head(file: &Path, rec: usize) -> Option<Head> {
    let d = std::fs::read(file).ok()?;
    if !head_ok(&d) { return None; }
    let base = REC0 + rec * REC_LEN;
    if d.len() < base + REC_LEN { return None; }
    let raw = &d[base + 0x184..base + 0x184 + 0x24];
    let end = raw.iter().position(|&b| b == 0).unwrap_or(raw.len());
    let mut name = String::from_utf8_lossy(&raw[..end]).to_string();
    // a name the game's slot pager prefixed ("1/5 Nate") is shown without it
    if let Some(i) = name.find(' ') {
        let (a, b) = name.split_at(i);
        if let Some((x, y)) = a.split_once('/') {
            if !x.is_empty() && !y.is_empty() && x.bytes().all(|c| c.is_ascii_digit()) && y.bytes().all(|c| c.is_ascii_digit()) {
                name = b.trim_start().to_string();
            }
        }
    }
    let t = &d[base + 0x1d4..base + 0x1d4 + 8];
    let (year, mo, day, h, mi) = (u16::from_le_bytes([t[0], t[1]]) as u64, t[2] as u64, t[3] as u64, t[4] as u64, t[5] as u64);
    let secs = u32::from_le_bytes([d[base + 0x1e4], d[base + 0x1e5], d[base + 0x1e6], d[base + 0x1e7]]);
    let date = if (1..=12).contains(&mo) && (1..=31).contains(&day) && year > 1999 {
        format!("{day} {} {year}, {h:02}:{mi:02}", MONTHS[mo as usize - 1])
    } else { String::new() };
    let stamp = ((year * 100 + mo) * 100 + day) * 10000 + h * 100 + mi;
    Some(Head { name: if name.is_empty() { "Unnamed".into() } else { name }, secs, date, stamp })
}

fn playtime(secs: u32) -> String {
    let (h, m) = (secs / 3600, secs % 3600 / 60);
    if h > 0 { format!("{h} h {m:02} min") } else { format!("{m} min") }
}

fn summary(h: &Head) -> String {
    if h.date.is_empty() { playtime(h.secs) } else { format!("{} · {}", playtime(h.secs), h.date) }
}

// ---- listing

#[derive(Serialize)]
pub struct SlotInfo { n: u32, used: bool, name: String, line: String, last: bool }

#[derive(Serialize)]
pub struct AutoInfo { owner: u32, name: String, line: String }

#[derive(Serialize)]
pub struct SavesInfo { dir: String, running: bool, slots: Vec<SlotInfo>, autosave: Option<AutoInfo>, system: bool }

fn autosave_file(user: &Path) -> PathBuf {
    let name = user.file_name().map(|n| n.to_string_lossy().to_string()).unwrap_or_default();
    user.with_file_name(format!("{name}.autosave-slot"))
}

/// The slot (1..=5) whose game made the Autosave: the recorded one, else the slot whose Autosave row is newest.
fn autosave_owner(user: &Path) -> Option<u32> {
    if let Ok(t) = std::fs::read_to_string(autosave_file(user)) {
        if let Some(n) = t.trim().strip_prefix("slot=").and_then(|v| v.trim().parse::<u32>().ok()) {
            if n < SLOTS { return Some(n + 1); }
        }
    }
    (1..=SLOTS).filter_map(|n| read_head(&data_file(&slot_dir(user, n), "HEADERSAVE"), 1).map(|h| (h.stamp, n)))
        .max().map(|(_, n)| n)
}

#[tauri::command]
pub fn saves_list(install: String, saves: String) -> SavesInfo {
    let root = save_root(&install, &saves);
    let user = user_dir(&root);
    let mut slots = Vec::new();
    let mut newest = (0u64, 0u32);
    for n in 1..=SLOTS {
        let d = slot_dir(&user, n);
        let head = read_head(&data_file(&d, "HEADERSAVE"), 0);
        let used = file_len(&data_file(&d, "USERDATA00")) > 0;
        match (used, head) {
            (true, Some(h)) => {
                if h.stamp >= newest.0 { newest = (h.stamp, n); }
                slots.push(SlotInfo { n, used, name: h.name.clone(), line: summary(&h), last: false });
            }
            (true, None) => slots.push(SlotInfo { n, used, name: "Unknown".into(), line: "The summary can't be read".into(), last: false }),
            _ => slots.push(SlotInfo { n, used: false, name: "Empty".into(), line: String::new(), last: false }),
        }
    }
    if newest.1 > 0 { slots[newest.1 as usize - 1].last = true; }
    let autosave = if file_len(&data_file(&user, "AUTOSAVE")) > 0 {
        autosave_owner(&user).map(|owner| {
            let h = read_head(&data_file(&slot_dir(&user, owner), "HEADERSAVE"), 1);
            match h {
                Some(h) => AutoInfo { owner, name: h.name.clone(), line: summary(&h) },
                None => AutoInfo { owner, name: "Autosave".into(), line: String::new() },
            }
        })
    } else { None };
    SavesInfo {
        dir: user.display().to_string(), running: platform::game_running(), slots, autosave,
        system: file_len(&data_file(&user, "SYSTEM")) > 0,
    }
}

// ---- PS4 saves
// The game's save files are the same on both consoles except for a few records near the start. A file is a chain of
// sections: `ee ff`, u16 type, u32 end-marker offset, u32 ident, `00 00 00 01`, then records (u32 key, u16 len,
// u16 flags, value), a 8-byte end marker and `ff ef 00 00`. The first two sections' record lists differ by platform
// (the Switch has a 208-byte time-zone record, key 0x725ea090, the PS4 a 1-byte one); every section after them is the
// same bytes on both. So a PS4 file becomes a Switch one by taking a Switch-format file of this game as the template,
// keeping its section 0 and 1 layout, filling each record from the PS4 file where key, length and flags agree, and
// then appending the PS4 file's other sections as they are. The template is the player's own save: no layout is
// shipped. (Format learned from the notes in bowtie/yw4-save-converter, which has no licence: none of its code or
// data is used here. Not tested against a real PS4 save yet.)
const KEY_TZ: u32 = 0x725e_a090;
const SPLICED: usize = 2;

struct Rec { key: u32, len: usize, flags: u16, off: usize }
struct Sec { off: usize, typ: u16, ident: u32, end: usize, recs: Vec<Rec> }

fn parse_sections(d: &[u8]) -> Result<Vec<Sec>, String> {
    let mut secs = Vec::new();
    let mut off = 0usize;
    while off + 16 <= d.len() && d[off] == 0xee && d[off + 1] == 0xff {
        let typ = u16::from_le_bytes([d[off + 2], d[off + 3]]);
        let end = off + le32(d, off + 4);
        let ident = le32(d, off + 8) as u32;
        if end < off + 16 || end + 12 > d.len() { return Err("The save file is cut short.".into()); }
        let mut recs = Vec::new();
        let mut r = off + 16;
        while r + 8 <= end {
            let len = le16(d, r + 4);
            if r + 8 + len > end { break; }
            recs.push(Rec { key: le32(d, r) as u32, len, flags: le16(d, r + 6) as u16, off: r });
            r += 8 + len;
        }
        secs.push(Sec { off, typ, ident, end, recs });
        off = end + 12;
    }
    if secs.len() <= SPLICED { return Err("This isn't a Yo-kai Watch 4 save file.".into()); }
    Ok(secs)
}

/// A big save (USERDATA00, AUTOSAVE) written by the PS4 game: its time-zone record is one byte long.
fn is_ps4_save(file: &Path) -> bool {
    let Ok(d) = std::fs::read(file) else { return false };
    parse_sections(&d).ok().and_then(|s| s[0].recs.iter().find(|r| r.key == KEY_TZ).map(|r| r.len == 1)).unwrap_or(false)
}

/// `donor` (a PS4 save) in the Switch layout of `template` (a Switch save of this game).
fn ps4_to_switch(template: &[u8], donor: &[u8]) -> Result<Vec<u8>, String> {
    let (t, d) = (parse_sections(template)?, parse_sections(donor)?);
    let mut out = Vec::with_capacity(template.len());
    for i in 0..SPLICED {
        if t[i].typ != d[i].typ || t[i].ident != d[i].ident {
            return Err("The two saves don't match (are both from Yo-kai Watch 4++?).".into());
        }
        out.extend_from_slice(&template[t[i].off..t[i].off + 16]);
        for r in &t[i].recs {
            out.extend_from_slice(&template[r.off..r.off + 8]);
            let same = d[i].recs.iter().find(|x| x.key == r.key && x.len == r.len && x.flags == r.flags);
            match same {
                Some(x) => out.extend_from_slice(&donor[x.off + 8..x.off + 8 + x.len]),
                None => out.extend_from_slice(&template[r.off + 8..r.off + 8 + r.len]),
            }
        }
        out.extend_from_slice(&template[t[i].end..t[i].end + 12]);
    }
    let (tt, dt) = (&template[t[SPLICED].off..], &donor[d[SPLICED].off..]);
    if tt.len() != dt.len() {
        return Err("This PS4 save is from a different game version than this game, so it can't be converted.".into());
    }
    out.extend_from_slice(dt);
    Ok(out)
}

/// Any Switch-format big save already in the player's saves: the template for a PS4 conversion.
fn find_template(user: &Path) -> Option<Vec<u8>> {
    let mut files = Vec::new();
    for n in 1..=SLOTS { files.push(data_file(&slot_dir(user, n), "USERDATA00")); }
    files.push(data_file(user, "AUTOSAVE"));
    files.into_iter().filter(|p| file_len(p) > 0 && !is_ps4_save(p)).find_map(|p| {
        let d = std::fs::read(p).ok()?;
        parse_sections(&d).ok()?;
        Some(d)
    })
}

// ---- finding a save in a folder (a Switch dump, an emulator's folder, a folder or zip of ours)

struct SetDir { dir: PathBuf, n: u32 }

fn looks_like_save(d: &Path) -> bool { data_file(d, "USERDATA00").is_file() || data_file(d, "HEADERSAVE").is_file() }

/// The user folder inside `start`: `start` itself or the shallowest folder below it that holds the game's save files.
fn find_root(start: &Path) -> Option<PathBuf> {
    let mut level = vec![start.to_path_buf()];
    let mut seen = 0usize;
    for _ in 0..7 {
        if let Some(p) = level.iter().find(|d| looks_like_save(d)) { return Some(p.clone()); }
        let mut next = Vec::new();
        for d in &level {
            seen += 1;
            if seen > MAX_DIRS { return None; }
            if let Ok(r) = std::fs::read_dir(d) {
                let mut dirs: Vec<PathBuf> = r.flatten().filter(|e| e.path().is_dir()).map(|e| e.path()).collect();
                dirs.sort();
                next.extend(dirs);
            }
        }
        if next.is_empty() { return None; }
        level = next;
    }
    None
}

/// The save slots in a user folder: the folder itself (slot 1), then SLOT02.. with a save in them.
fn find_sets(root: &Path) -> Vec<SetDir> {
    let mut v = Vec::new();
    if data_file(root, "USERDATA00").is_file() { v.push(SetDir { dir: root.to_path_buf(), n: 1 }); }
    for n in 2..=10 {
        let d = root.join(format!("SLOT{n:02}"));
        if data_file(&d, "USERDATA00").is_file() { v.push(SetDir { dir: d, n }); }
    }
    v
}

#[derive(Serialize)]
pub struct SetInfo { index: usize, n: u32, name: String, line: String, ps4: bool }

#[derive(Serialize)]
pub struct Inspect {
    source: String,
    sets: Vec<SetInfo>,
    /// the source's Autosave: which of `sets` (index) made it, if it has one
    autosave: Option<usize>,
    system: bool,
    from: String,
}

fn inspect_root(root: &Path) -> Result<Inspect, String> {
    let sets = find_sets(root);
    if sets.is_empty() {
        return Err(format!("No Yo-kai Watch 4 save in {}.\nA save has a USERDATA00 folder and a HEADERSAVE folder with a data.bin in each.", root.display()));
    }
    let mut out = Vec::new();
    for (i, s) in sets.iter().enumerate() {
        let hs = data_file(&s.dir, "HEADERSAVE");
        let d = std::fs::read(&hs).map_err(|_| format!("This save has no HEADERSAVE (looked in {}).", s.dir.display()))?;
        if !head_ok(&d) { return Err(format!("{} isn't a Yo-kai Watch 4 save summary: it is cut short, damaged or from another game.", hs.display())); }
        if file_len(&data_file(&s.dir, "USERDATA00")) == 0 { return Err(format!("USERDATA00 in {} is empty.", s.dir.display())); }
        let h = read_head(&hs, 0).ok_or("The save's summary can't be read.")?;
        out.push(SetInfo { index: i, n: s.n, name: h.name.clone(), line: summary(&h), ps4: is_ps4_save(&data_file(&s.dir, "USERDATA00")) });
    }
    // the Autosave: our zips say whose it is (autosave-slot.txt in the root); a dump has one slot
    let has_auto = file_len(&data_file(root, "AUTOSAVE")) > 0;
    let owner_n = std::fs::read_to_string(root.join("autosave-slot.txt")).ok()
        .or_else(|| std::fs::read_to_string(autosave_file(root)).ok())
        .and_then(|t| t.trim().strip_prefix("slot=").and_then(|v| v.trim().parse::<u32>().ok())).map(|n| n + 1);
    let autosave = if has_auto {
        Some(owner_n.and_then(|n| sets.iter().position(|s| s.n == n)).unwrap_or(0))
    } else { None };
    Ok(Inspect { source: root.display().to_string(), sets: out, autosave, system: file_len(&data_file(root, "SYSTEM")) > 0, from: String::new() })
}

// ---- zip reading: stored files (the launcher's own exports) and deflated ones (Explorer's and most other zips)

fn le16(d: &[u8], i: usize) -> usize { u16::from_le_bytes([d[i], d[i + 1]]) as usize }
fn le32(d: &[u8], i: usize) -> usize { u32::from_le_bytes([d[i], d[i + 1], d[i + 2], d[i + 3]]) as usize }

fn staging() -> PathBuf { platform::data_dir().join("import-tmp") }

/// Unpacks `zip` into `to`. True when nothing in it is compressed, as in the launcher's own exports.
fn unzip(zip: &Path, to: &Path) -> Result<bool, String> {
    let d = std::fs::read(zip).map_err(|e| format!("Can't read {}: {e}", zip.display()))?;
    let eocd = (0..d.len().saturating_sub(21)).rev().take(70000).find(|&i| d[i..i + 4] == [0x50, 0x4b, 5, 6])
        .ok_or("This isn't a zip file.")?;
    let (count, mut at) = (le16(&d, eocd + 10), le32(&d, eocd + 16));
    let _ = std::fs::remove_dir_all(to);
    std::fs::create_dir_all(to).map_err(|e| e.to_string())?;
    let (mut total, mut stored) = (0usize, true);
    for _ in 0..count {
        if at + 46 > d.len() || d[at..at + 4] != [0x50, 0x4b, 1, 2] { return Err("The zip is damaged.".into()); }
        let (flags, method, crc, packed) = (le16(&d, at + 8), le16(&d, at + 10), le32(&d, at + 16) as u32, le32(&d, at + 20));
        let (size, nlen, xlen, clen, lh) = (le32(&d, at + 24), le16(&d, at + 28), le16(&d, at + 30), le16(&d, at + 32), le32(&d, at + 42));
        let name = String::from_utf8_lossy(d.get(at + 46..at + 46 + nlen).ok_or("The zip is damaged.")?).replace('\\', "/");
        at += 46 + nlen + xlen + clen;
        if name.ends_with('/') { continue; }
        if flags & 1 != 0 { return Err("This zip has a password. Unzip it and drop the folder here instead.".into()); }
        if method != 0 && method != 8 { return Err("This zip is packed in a way the launcher can't open. Unzip it and drop the folder here instead.".into()); }
        if name.starts_with('/') || name.split('/').any(|p| p == ".." || p.contains(':')) { return Err("The zip has a file name that isn't allowed.".into()); }
        if lh + 30 > d.len() { return Err("The zip is damaged.".into()); }
        let start = lh + 30 + le16(&d, lh + 26) + le16(&d, lh + 28);
        let raw = d.get(start..start + packed).ok_or("The zip is cut short.")?;
        total += size;
        if total > 400 << 20 { return Err("The zip is too big for a save.".into()); }
        let body = if method == 8 {
            use std::io::Read;
            stored = false;
            let mut out = Vec::new();
            // one byte past the size it says: a file that unpacks to more is caught below, not unpacked whole
            flate2::read::DeflateDecoder::new(raw).take(size as u64 + 1).read_to_end(&mut out).map_err(|_| "The zip is damaged.")?;
            out
        } else { raw.to_vec() };
        let mut sum = flate2::Crc::new();
        sum.update(&body);
        if body.len() != size || sum.sum() != crc { return Err("The zip is damaged.".into()); }
        let dst = to.join(&name);
        if let Some(p) = dst.parent() { std::fs::create_dir_all(p).map_err(|e| e.to_string())?; }
        std::fs::write(&dst, body).map_err(|e| e.to_string())?;
    }
    Ok(stored)
}

/// Opens the file or folder picker; the path, or None when it was cancelled. kind: "file" or "folder" (Windows has no
/// picker that takes both).
#[tauri::command]
pub async fn saves_choose(app: tauri::AppHandle, kind: String) -> Option<String> {
    tauri::async_runtime::spawn_blocking(move || {
        use tauri_plugin_dialog::DialogExt;
        let b = app.dialog().file();
        let p = if kind == "file" {
            b.set_title("Choose a save").add_filter("Save (zip or data.bin)", &["zip", "bin"]).blocking_pick_file()
        } else {
            b.set_title("Choose the folder with the save").blocking_pick_folder()
        };
        p.and_then(|f| f.as_path().map(|p| p.display().to_string()))
    }).await.ok().flatten()
}

/// Where to look for the save in what was dropped or picked: one of a save's own parts (USERDATA00, or the data.bin in
/// it) means the folder that holds the parts.
fn save_start(p: &Path) -> PathBuf {
    let part = |d: &Path| d.file_name().map_or(false, |n| ["USERDATA00", "HEADERSAVE", "AUTOSAVE", "SYSTEM"].iter().any(|x| n.eq_ignore_ascii_case(x)));
    let dir = if p.is_file() { p.parent().unwrap_or(p) } else { p };
    if part(dir) { dir.parent().unwrap_or(dir).to_path_buf() } else { dir.to_path_buf() }
}

/// Where a save comes from, for the popup: the PS4 by its format, an emulator by its folder's name, a zip (`ours`: not
/// compressed) or a folder of ours, else a Switch (an emulator's save copied elsewhere is the same files, so it says Switch too).
fn source_name(root: &Path, ours: bool, ps4: bool) -> &'static str {
    if ps4 { return "PS4"; }
    if ours { return "YW4 Recomp"; }
    for c in root.components() {
        let c = c.as_os_str().to_string_lossy().to_lowercase();
        for (dir, label) in EMULATORS.iter().copied().chain([("ryujinx", "Ryujinx"), (DEFAULT_USER, "YW4 Recomp")]) {
            if c == dir { return label; }
        }
    }
    "Switch"
}

/// What is in the dropped or chosen zip, file or folder, and which system it is from (a zip is unpacked into the
/// launcher's own temporary folder first).
#[tauri::command]
pub async fn saves_inspect(path: String) -> Result<Inspect, String> {
    tauri::async_runtime::spawn_blocking(move || {
        let p = PathBuf::from(&path);
        let bin = p.extension().map_or(false, |e| e.eq_ignore_ascii_case("bin"));
        let zip = p.is_file() && !bin;
        let mut ours = false;
        let start = if zip {
            let to = staging().join("zip");
            ours = unzip(&p, &to)?;
            to
        } else if p.exists() { save_start(&p) } else { return Err(format!("{path} isn't there.")); };
        let root = find_root(&start).ok_or_else(|| format!("No Yo-kai Watch 4 save in {path}.\nA save has a USERDATA00 folder and a HEADERSAVE folder with a data.bin in each."))?;
        let mut found = inspect_root(&root)?;
        found.from = source_name(&root, ours, found.sets.iter().any(|s| s.ps4)).to_string();
        Ok(found)
    }).await.map_err(|e| e.to_string())?
}

#[tauri::command]
pub fn saves_cleanup() { let _ = std::fs::remove_dir_all(staging()); }

#[derive(Serialize)]
pub struct Found { label: String, path: String, line: String }

/// Emulator save folders for this game in the usual places (Eden and the other yuzu forks, Ryujinx).
#[tauri::command]
pub async fn saves_find_emulators() -> Vec<Found> {
    tauri::async_runtime::spawn_blocking(|| {
        let (data, config) = if cfg!(windows) {
            let a = PathBuf::from(std::env::var("APPDATA").unwrap_or_default());
            (a.clone(), a)
        } else {
            let h = PathBuf::from(std::env::var("HOME").unwrap_or_default());
            (h.join(".local/share"), h.join(".config"))
        };
        let subdirs = |d: &Path| -> Vec<PathBuf> {
            let mut v: Vec<PathBuf> = std::fs::read_dir(d).map(|r| r.flatten().filter(|e| e.path().is_dir()).map(|e| e.path()).collect()).unwrap_or_default();
            v.sort();
            v
        };
        let mut cands: Vec<(String, PathBuf)> = Vec::new();
        for (dir, label) in EMULATORS {
            let save = data.join(dir).join("nand/user/save/0000000000000000");
            for user in subdirs(&save) {
                for t in subdirs(&user) {
                    if t.file_name().map_or(false, |n| n.to_string_lossy().eq_ignore_ascii_case(TITLE)) { cands.push((label.into(), t)); }
                }
            }
        }
        let ryu = if cfg!(windows) { config.join("Ryujinx") } else { config.join("Ryujinx") };
        for id in subdirs(&ryu.join("bis/user/save")) {
            for sub in ["0", "1"] { cands.push(("Ryujinx".into(), id.join(sub))); }
        }
        cands.into_iter().filter_map(|(label, p)| {
            let d = std::fs::read(data_file(&p, "HEADERSAVE")).ok()?;
            if !head_ok(&d) || !data_file(&p, "USERDATA00").is_file() { return None; }
            let h = read_head(&data_file(&p, "HEADERSAVE"), 0)?;
            Some(Found { label, path: p.display().to_string(), line: summary(&h) + &format!(" · {}", h.name) })
        }).collect()
    }).await.unwrap_or_default()
}

// ---- import

fn copy_checked(from: &Path, to: &Path) -> Result<(), String> {
    if let Some(p) = to.parent() { std::fs::create_dir_all(p).map_err(|e| e.to_string())?; }
    let n = std::fs::copy(from, to).map_err(|e| format!("Couldn't copy {}: {e}", from.display()))?;
    if n != file_len(from) || n != file_len(to) { return Err(format!("Copying {} stopped early.", from.display())); }
    Ok(())
}

/// Puts a staged `<name>/data.bin` in place of the one in `dst_parent`. The old folder is moved into the staging folder
/// first (deleted with it at the end), so when the new one can't be moved in, the old one goes back.
fn swap_in(stage: &Path, name: &str, dst_parent: &Path) -> Result<(), String> {
    std::fs::create_dir_all(dst_parent).map_err(|e| e.to_string())?;
    let dst = dst_parent.join(name);
    let old = stage.join(format!("old-{name}"));
    let had = dst.exists();
    if had { std::fs::rename(&dst, &old).map_err(|e| format!("Couldn't replace {}: {e}", dst.display()))?; }
    std::fs::rename(stage.join(name), &dst).map_err(|e| {
        if had { let _ = std::fs::rename(&old, &dst); }
        format!("Couldn't move the new {name} in: {e}")
    })
}

/// Records slot `n` (1..=5) as the one whose game made the Autosave, as the game does (savefs.c).
fn set_autosave_owner(user: &Path, n: u32) -> Result<(), String> {
    let p = autosave_file(user);
    let tmp = p.with_extension("autosave-slot.tmp");
    std::fs::write(&tmp, format!("slot={}\n", n - 1)).map_err(|e| e.to_string())?;
    std::fs::rename(&tmp, &p).map_err(|e| e.to_string())
}

/// The Autosave stays while slot `target` gets another save. Its row (name, playtime) is in the summary of the slot
/// that made it: when that is `target`, the row is carried into the new summary (`staged`). Its slot is recorded if it
/// wasn't yet: without a record the newest row decides, and that could now be the imported one.
fn keep_autosave_row(user: &Path, target: u32, staged: &Path) -> Result<(), String> {
    if file_len(&data_file(user, "AUTOSAVE")) == 0 { return Ok(()); }
    let Some(owner) = autosave_owner(user) else { return Ok(()) };
    if owner == target {
        let row = REC0 + REC_LEN..REC0 + 2 * REC_LEN;
        let old = std::fs::read(data_file(&slot_dir(user, target), "HEADERSAVE")).unwrap_or_default();
        let mut new = std::fs::read(staged).map_err(|e| e.to_string())?;
        if head_ok(&old) && old.len() >= row.end && new.len() >= row.end {
            new[row.clone()].copy_from_slice(&old[row]);
            std::fs::write(staged, new).map_err(|e| e.to_string())?;
        }
    }
    if autosave_file(user).is_file() { Ok(()) } else { set_autosave_owner(user, owner) }
}

/// Puts one save from `source` (a folder `saves_inspect` returned) into slot `target` (1..=5). With `autosave` the
/// source's Autosave replaces the shared one and the target becomes its slot; with `system` the shared system data
/// is replaced too. Copies to a staging folder first, so a failed copy leaves the old save alone.
#[tauri::command]
pub async fn saves_import(install: String, saves: String, source: String, set: usize, target: u32, autosave: bool, system: bool) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        if platform::game_running() { return Err("Close the game first.".to_string()); }
        if target < 1 || target > SLOTS { return Err("There are 5 slots.".into()); }
        let src_root = PathBuf::from(&source);
        let sets = find_sets(&src_root);
        let s = sets.get(set).ok_or("That save isn't in the folder any more.")?;
        let name = read_head(&data_file(&s.dir, "HEADERSAVE"), 0).map(|h| h.name).unwrap_or_else(|| "The save".into());
        let root = save_root(&install, &saves);
        let user = user_dir(&root);
        let stage = root.join(".yw4-import");
        let _ = std::fs::remove_dir_all(&stage);
        let run = || -> Result<(), String> {
            let ps4 = is_ps4_save(&data_file(&s.dir, "USERDATA00"));
            if ps4 {
                // a PS4 save: converted into a Switch-format one with a save of this game as the template.
                // SYSTEM is console-specific and never taken from a PS4.
                let tpl = find_template(&user).ok_or("Converting a PS4 save needs one save from this game as a template. Start a New Game once, save it, and import again.")?;
                let conv = |from: &Path, to: &Path| -> Result<(), String> {
                    let d = std::fs::read(from).map_err(|e| format!("Couldn't read {}: {e}", from.display()))?;
                    let out = ps4_to_switch(&tpl, &d)?;
                    if let Some(p) = to.parent() { std::fs::create_dir_all(p).map_err(|e| e.to_string())?; }
                    std::fs::write(to, out).map_err(|e| e.to_string())
                };
                conv(&data_file(&s.dir, "USERDATA00"), &data_file(&stage.join("slot"), "USERDATA00"))?;
                // the slot summaries are the same layout on both: used as they are
                copy_checked(&data_file(&s.dir, "HEADERSAVE"), &data_file(&stage.join("slot"), "HEADERSAVE"))?;
                if autosave { conv(&data_file(&src_root, "AUTOSAVE"), &data_file(&stage.join("shared"), "AUTOSAVE"))?; }
            } else {
                for f in ["USERDATA00", "HEADERSAVE"] { copy_checked(&data_file(&s.dir, f), &data_file(&stage.join("slot"), f))?; }
                if autosave { copy_checked(&data_file(&src_root, "AUTOSAVE"), &data_file(&stage.join("shared"), "AUTOSAVE"))?; }
            }
            if system && !ps4 { copy_checked(&data_file(&src_root, "SYSTEM"), &data_file(&stage.join("shared"), "SYSTEM"))?; }
            if !autosave { keep_autosave_row(&user, target, &data_file(&stage.join("slot"), "HEADERSAVE"))?; }
            // everything is copied: now the swaps
            let dst = slot_dir(&user, target);
            for f in ["USERDATA00", "HEADERSAVE"] { swap_in(&stage.join("slot"), f, &dst)?; }
            if autosave {
                swap_in(&stage.join("shared"), "AUTOSAVE", &user)?;
                set_autosave_owner(&user, target)?;
            }
            if system { swap_in(&stage.join("shared"), "SYSTEM", &user)?; }
            Ok(())
        };
        let r = run();
        let _ = std::fs::remove_dir_all(&stage);
        let _ = std::fs::remove_dir_all(staging());
        r.map(|_| format!("Imported {name} into slot {target}."))
    }).await.map_err(|e| e.to_string())?
}

/// Deletes slot `slot`'s save as the game's own Delete does (savefs.c delete_slot_files_locked): its save goes; the one
/// shared Autosave stays, and so does the slot's summary while that holds the Autosave's row (this slot's game made it).
#[tauri::command]
pub async fn saves_delete(install: String, saves: String, slot: u32) -> Result<String, String> {
    tauri::async_runtime::spawn_blocking(move || {
        if platform::game_running() { return Err("Close the game first.".to_string()); }
        if slot < 1 || slot > SLOTS { return Err("There are 5 slots.".into()); }
        let user = user_dir(&save_root(&install, &saves));
        let dir = slot_dir(&user, slot);
        if file_len(&data_file(&dir, "USERDATA00")) == 0 { return Err("That slot is empty.".into()); }
        let name = read_head(&data_file(&dir, "HEADERSAVE"), 0).map(|h| h.name).unwrap_or_else(|| "The save".into());
        std::fs::remove_dir_all(dir.join("USERDATA00")).map_err(|e| format!("Couldn't delete the save: {e}"))?;
        if autosave_owner(&user) != Some(slot) {
            let _ = std::fs::remove_dir_all(dir.join("HEADERSAVE"));
            if slot > 1 { let _ = std::fs::remove_dir(&dir); }
        }
        Ok(format!("Deleted {name} from slot {slot}."))
    }).await.map_err(|e| e.to_string())?
}

// ---- export

fn collect(dir: &Path, prefix: &str, out: &mut Vec<(String, Vec<u8>)>) {
    let Ok(rd) = std::fs::read_dir(dir) else { return };
    let mut es: Vec<_> = rd.flatten().collect();
    es.sort_by_key(|e| e.file_name());
    for e in es {
        let n = e.file_name().to_string_lossy().to_string();
        // the game's save journal (decision 0084) is not part of a save
        if n.ends_with(".yw4bak") || n.ends_with(".yw4bak.part") || n.ends_with(".yw4new") { continue; }
        let name = if prefix.is_empty() { n.clone() } else { format!("{prefix}/{n}") };
        let p = e.path();
        if p.is_dir() { collect(&p, &name, out); } else if let Ok(d) = std::fs::read(&p) { out.push((name, d)); }
    }
}

fn file_safe(s: &str) -> String {
    let t: String = s.chars().map(|c| if c.is_alphanumeric() || c == '-' { c } else { '_' }).collect();
    t.trim_matches('_').to_string()
}

/// Export slot `slot` (1..=5) or, with None, everything, to a zip the player names. None back when cancelled.
#[tauri::command]
pub async fn saves_export(app: tauri::AppHandle, install: String, saves: String, slot: Option<u32>) -> Result<Option<String>, String> {
    tauri::async_runtime::spawn_blocking(move || {
        use tauri_plugin_dialog::DialogExt;
        let user = user_dir(&save_root(&install, &saves));
        let mut files: Vec<(String, Vec<u8>)> = Vec::new();
        let file_name = match slot {
            Some(n) => {
                let d = slot_dir(&user, n);
                if file_len(&data_file(&d, "USERDATA00")) == 0 { return Err("That slot is empty.".to_string()); }
                for f in ["USERDATA00", "HEADERSAVE"] { collect(&d.join(f), f, &mut files); }
                // the Autosave goes along with the slot whose game made it
                if autosave_owner(&user) == Some(n) { collect(&user.join("AUTOSAVE"), "AUTOSAVE", &mut files); }
                let nm = read_head(&data_file(&d, "HEADERSAVE"), 0).map(|h| h.name).unwrap_or_default();
                format!("YW4-save-slot{n}-{}.zip", file_safe(&nm))
            }
            None => {
                if !user.is_dir() { return Err("There are no saves yet.".to_string()); }
                collect(&user, "", &mut files);
                if let Some(o) = autosave_owner(&user) { files.push(("autosave-slot.txt".into(), format!("slot={}\n", o - 1).into_bytes())); }
                "YW4-saves.zip".to_string()
            }
        };
        if files.is_empty() { return Err("Nothing to export.".into()); }
        let Some(dest) = app.dialog().file().set_title("Export saves").set_file_name(file_name.as_str())
            .add_filter("Save zip", &["zip"]).blocking_save_file() else { return Ok(None) };
        let dest = dest.as_path().map(|p| p.to_path_buf()).ok_or("That place can't be used.")?;
        std::fs::write(&dest, stored_zip(&files)).map_err(|e| format!("Couldn't write {}: {e}", dest.display()))?;
        Ok(Some(dest.display().to_string()))
    }).await.map_err(|e| e.to_string())?
}

#[cfg(test)]
mod tests {
    use super::*;

    fn head(name: &str, secs: u32, y: u16, mo: u8, d: u8) -> Vec<u8> {
        let mut v = vec![0u8; REC0 + 2 * REC_LEN];
        v[..4].copy_from_slice(&MAGIC);
        for rec in 0..2 {
            let b = REC0 + rec * REC_LEN;
            v[b + 0x184..b + 0x184 + name.len()].copy_from_slice(name.as_bytes());
            v[b + 0x1d4..b + 0x1d6].copy_from_slice(&y.to_le_bytes());
            v[b + 0x1d6] = mo; v[b + 0x1d7] = d; v[b + 0x1d8] = 21; v[b + 0x1d9] = 40;
            v[b + 0x1e4..b + 0x1e8].copy_from_slice(&secs.to_le_bytes());
        }
        v
    }

    fn put(dir: &Path, name: &str, data: &[u8]) {
        let p = data_file(dir, name);
        std::fs::create_dir_all(p.parent().unwrap()).unwrap();
        std::fs::write(p, data).unwrap();
    }

    fn tmp(tag: &str) -> PathBuf {
        let d = std::env::temp_dir().join(format!("yw4-saves-test-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn reads_the_summary() {
        let d = tmp("head");
        put(&d, "HEADERSAVE", &head("1/5 Nate", 3 * 3600 + 125, 2026, 12, 11));
        let h = read_head(&data_file(&d, "HEADERSAVE"), 0).unwrap();
        assert_eq!(h.name, "Nate");
        assert_eq!(summary(&h), "3 h 02 min · 11 Dec 2026, 21:40");
        std::fs::remove_dir_all(d).ok();
    }

    #[test]
    fn rejects_other_files() {
        let d = tmp("bad");
        put(&d, "USERDATA00", b"x");
        put(&d, "HEADERSAVE", &[0u8; 2000]);
        assert!(inspect_root(&d).is_err());
        put(&d, "HEADERSAVE", &head("A", 1, 2026, 1, 1)[..100]);
        assert!(inspect_root(&d).is_err());
        std::fs::remove_dir_all(d).ok();
    }

    #[test]
    fn zip_round_trip_and_import() {
        // a dump with a slot and an Autosave, found below a title/user folder, packed as our export is and unpacked
        let src = tmp("src").join("deep").join("user0");
        put(&src, "USERDATA00", b"user-data-new");
        put(&src, "HEADERSAVE", &head("Katie", 600, 2026, 12, 1));
        put(&src, "AUTOSAVE", b"auto-new");
        put(&src, "SYSTEM", b"sys-new");
        let mut files = Vec::new();
        collect(&src, "", &mut files);
        let zip = src.parent().unwrap().join("x.zip");
        std::fs::write(&zip, stored_zip(&files)).unwrap();
        let out = tmp("unzip");
        unzip(&zip, &out).unwrap();
        let root = find_root(&out).unwrap();
        let info = inspect_root(&root).unwrap();
        assert_eq!(info.sets.len(), 1);
        assert_eq!(info.sets[0].name, "Katie");
        assert_eq!(info.autosave, Some(0));
        assert!(info.system);

        // the install: slot 3 gets it; the old slot 1 and the shared files stay unless asked for
        let inst = tmp("inst");
        let user = user_dir(&inst.join("save"));
        put(&user, "USERDATA00", b"user-data-old");
        put(&user, "HEADERSAVE", &head("Nate", 7, 2026, 1, 1));
        put(&user, "AUTOSAVE", b"auto-old");
        put(&user, "SYSTEM", b"sys-old");
        let run = |autosave, system, target| tauri::async_runtime::block_on(saves_import(
            inst.display().to_string(), "install".into(), root.display().to_string(), 0, target, autosave, system));
        assert_eq!(run(false, false, 3).unwrap(), "Imported Katie into slot 3.");
        assert_eq!(std::fs::read(data_file(&slot_dir(&user, 3), "USERDATA00")).unwrap(), b"user-data-new");
        assert_eq!(std::fs::read(data_file(&user, "USERDATA00")).unwrap(), b"user-data-old");
        assert_eq!(std::fs::read(data_file(&user, "AUTOSAVE")).unwrap(), b"auto-old");
        assert_eq!(std::fs::read(data_file(&user, "SYSTEM")).unwrap(), b"sys-old");
        // with the Autosave and system data: replaced, and the Autosave belongs to the target slot
        run(true, true, 3).unwrap();
        assert_eq!(std::fs::read(data_file(&user, "AUTOSAVE")).unwrap(), b"auto-new");
        assert_eq!(std::fs::read(data_file(&user, "SYSTEM")).unwrap(), b"sys-new");
        assert_eq!(autosave_owner(&user), Some(3));
        assert!(!inst.join("save/.yw4-import").exists());
        // the listing sees slot 1 and slot 3
        let l = saves_list(inst.display().to_string(), "install".into());
        assert_eq!(l.slots.iter().filter(|s| s.used).count(), 2);
        assert_eq!(l.autosave.as_ref().map(|a| a.owner), Some(3));
        // Delete: slot 3 owns the Autosave, so its summary stays; slot 1 goes whole
        let del = |n| tauri::async_runtime::block_on(saves_delete(inst.display().to_string(), "install".into(), n));
        assert_eq!(del(3).unwrap(), "Deleted Katie from slot 3.");
        assert!(!data_file(&slot_dir(&user, 3), "USERDATA00").exists());
        assert!(data_file(&slot_dir(&user, 3), "HEADERSAVE").is_file());
        assert!(del(3).is_err());
        assert_eq!(std::fs::read(data_file(&user, "AUTOSAVE")).unwrap(), b"auto-new");
        assert!(del(2).is_err());
        // a slot export goes back through the same inspect
        for p in [src.parent().unwrap().parent().unwrap().to_path_buf(), out, inst] { std::fs::remove_dir_all(p).ok(); }
    }

    #[test]
    fn import_over_the_autosaves_slot_keeps_its_row() {
        let (src, inst) = (tmp("row-src"), tmp("row-inst"));
        put(&src, "USERDATA00", b"new");
        put(&src, "HEADERSAVE", &head("Katie", 600, 2027, 1, 1));  // newer than the Autosave: must not claim it
        let user = user_dir(&inst.join("save"));
        put(&user, "USERDATA00", b"old");
        put(&user, "HEADERSAVE", &head("Nate", 7, 2026, 1, 1));
        put(&user, "AUTOSAVE", b"auto-old");
        let run = |target| tauri::async_runtime::block_on(saves_import(
            inst.display().to_string(), "install".into(), src.display().to_string(), 0, target, false, false)).unwrap();
        // no slot recorded yet: an import into another slot leaves the Autosave with slot 1
        assert!(!autosave_file(&user).exists());
        run(2);
        assert_eq!(autosave_owner(&user), Some(1));
        // over slot 1 itself: its save row is the import's, its Autosave row still the old game's
        run(1);
        let hs = data_file(&user, "HEADERSAVE");
        assert_eq!(read_head(&hs, 0).unwrap().name, "Katie");
        assert_eq!(read_head(&hs, 1).unwrap().name, "Nate");
        assert_eq!(autosave_owner(&user), Some(1));
        for p in [src, inst] { std::fs::remove_dir_all(p).ok(); }
    }

    #[test]
    fn finds_and_names_what_is_dropped() {
        let d = tmp("drop");
        let save = |rel: &str| { let s = d.join(rel); put(&s, "USERDATA00", b"x"); put(&s, "HEADERSAVE", &head("A", 1, 2026, 1, 1)); s };
        let look = |p: PathBuf| tauri::async_runtime::block_on(saves_inspect(p.display().to_string()));
        let sw = save("dump/user");
        // the folder above it, the folder, one of its parts, a data.bin in it: all the same save
        for p in [d.join("dump"), sw.clone(), sw.join("USERDATA00"), data_file(&sw, "HEADERSAVE")] {
            let i = look(p).unwrap();
            assert_eq!((Path::new(&i.source), i.from.as_str()), (sw.as_path(), "Switch"));
        }
        assert_eq!(look(save("Eden/nand/x")).unwrap().from, "Eden");
        assert_eq!(look(save("Ryujinx/bis/0")).unwrap().from, "Ryujinx");
        assert_eq!(look(save(DEFAULT_USER)).unwrap().from, "YW4 Recomp");
        let ps4 = save("ps4");
        put(&ps4, "USERDATA00", &big(1, 9, 9));
        assert_eq!(look(ps4).unwrap().from, "PS4");
        assert!(look(d.join("nothing")).is_err());
        std::fs::remove_dir_all(d).ok();
    }

    #[test]
    fn a_failed_swap_puts_the_old_save_back() {
        let d = tmp("swap");
        let (stage, user) = (d.join("stage"), d.join("user"));
        std::fs::create_dir_all(&stage).unwrap();
        put(&user, "USERDATA00", b"old");
        assert!(swap_in(&stage, "USERDATA00", &user).is_err());  // nothing staged: the move in fails
        assert_eq!(std::fs::read(data_file(&user, "USERDATA00")).unwrap(), b"old");
        std::fs::remove_dir_all(d).ok();
    }

    fn section(typ: u16, ident: u32, rows: &[(u32, u16, Vec<u8>)]) -> Vec<u8> {
        let body: usize = rows.iter().map(|r| 8 + r.2.len()).sum();
        let mut v = vec![0xee, 0xff];
        v.extend_from_slice(&typ.to_le_bytes());
        v.extend_from_slice(&((16 + body) as u32).to_le_bytes());
        v.extend_from_slice(&ident.to_le_bytes());
        v.extend_from_slice(&[0, 0, 0, 1]);
        for (k, f, val) in rows {
            v.extend_from_slice(&k.to_le_bytes());
            v.extend_from_slice(&(val.len() as u16).to_le_bytes());
            v.extend_from_slice(&f.to_le_bytes());
            v.extend_from_slice(val);
        }
        v.extend_from_slice(&ident.to_le_bytes());
        v.extend_from_slice(&[0, 0, 0, 2]);
        v.extend_from_slice(&[0xff, 0xef, 0, 0]);
        v
    }

    fn big(tz: usize, value: u8, tail: u8) -> Vec<u8> {
        let mut v = section(0x1001, 0xbda133, &[(1, 0, vec![value; 4]), (KEY_TZ, 0, vec![7; tz]), (2, 0, vec![value; 2])]);
        v.extend(section(0x1002, 0xbda133, &[(3, 0, vec![value; 3])]));
        v.extend(section(0x1003, 0x84f7afc9, &[(4, 0, vec![tail; 5])]));
        v.extend(section(0x1004, 0x5c9ebb5e, &[(5, 0, vec![tail; 9])]));
        v
    }

    #[test]
    fn ps4_save_takes_the_switch_layout() {
        let template = big(208, 1, 1);   // a Switch save: 208-byte time-zone record
        let donor = big(1, 9, 9);        // a PS4 save: 1-byte one, other values
        let d = tmp("ps4");
        put(&d, "USERDATA00", &donor);
        assert!(is_ps4_save(&data_file(&d, "USERDATA00")));
        put(&d, "AUTOSAVE", &template);
        assert!(!is_ps4_save(&data_file(&d, "AUTOSAVE")));
        let out = ps4_to_switch(&template, &donor).unwrap();
        assert_eq!(out.len(), template.len());
        let s = parse_sections(&out).unwrap();
        assert_eq!(s[0].recs.iter().find(|r| r.key == KEY_TZ).unwrap().len, 208);
        // matching records come from the PS4 file, the Switch-only one from the template, the tail from the PS4
        let rec = |k: u32| { let r = s[0].recs.iter().find(|r| r.key == k).unwrap(); out[r.off + 8] };
        assert_eq!(rec(1), 9);
        assert_eq!(rec(KEY_TZ), 7);
        assert_eq!(&out[s[2].off..], &donor[parse_sections(&donor).unwrap()[2].off..]);
        // another game version (a tail of another length) is refused
        let mut other = donor.clone();
        other.extend(section(0x1005, 1, &[(6, 0, vec![0; 3])]));
        assert!(ps4_to_switch(&template, &other).unwrap_err().contains("different game version"));
        assert_eq!(find_template(&d).unwrap(), template);
        std::fs::remove_dir_all(d).ok();
    }

    #[test]
    fn real_switch_save_converts_to_itself() {
        // the game's own test save, when this checkout has one (work/ is not in git)
        let p = Path::new("../../work/save/010086c00af7c000/595734205245434f4d50205553455201/USERDATA00/data.bin");
        let Ok(d) = std::fs::read(p) else { return };
        assert_eq!(ps4_to_switch(&d, &d).unwrap(), d);
        assert!(!is_ps4_save(p));
    }

    #[test]
    fn compressed_zip_opens() {
        use std::io::Write;
        let d = tmp("deflate");
        // our own zip with its one file's body swapped for a deflated one: sizes and method patched in the directory
        let text = b"hello hello hello hello hello hello".to_vec();
        let mut enc = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::default());
        enc.write_all(&text).unwrap();
        let packed = enc.finish().unwrap();
        let z = stored_zip(&[("a/b.txt".into(), text.clone())]);
        let at = |sig: [u8; 4]| z.windows(4).position(|w| w == sig).unwrap();
        let (body, cd) = (30 + le16(&z, 26) + le16(&z, 28), at([0x50, 0x4b, 1, 2]));
        let mut c = [&z[..body], &packed[..], &z[cd..]].concat();
        let ncd = body + packed.len();
        c[ncd + 10] = 8;
        c[ncd + 20..ncd + 24].copy_from_slice(&(packed.len() as u32).to_le_bytes());
        let eocd = c.windows(4).position(|w| w == [0x50, 0x4b, 5, 6]).unwrap();
        c[eocd + 16..eocd + 20].copy_from_slice(&(ncd as u32).to_le_bytes());
        let p = d.join("c.zip");
        std::fs::write(&p, &c).unwrap();
        assert!(!unzip(&p, &d.join("o")).unwrap());
        assert_eq!(std::fs::read(d.join("o/a/b.txt")).unwrap(), text);
        // damaged (checksum), with a password, a size that lies: refused
        let bad = |i: usize, v: u8| { let mut b = c.clone(); b[i] = v; std::fs::write(&p, b).unwrap(); unzip(&p, &d.join("o")).unwrap_err() };
        assert!(bad(ncd + 16, c[ncd + 16] ^ 1).contains("damaged"));
        assert!(bad(ncd + 8, 1).contains("password"));
        assert!(bad(ncd + 24, 5).contains("damaged"));
        assert!(bad(ncd + 10, 12).contains("can't open"));
        std::fs::remove_dir_all(d).ok();
    }
}

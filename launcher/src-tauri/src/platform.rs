// What differs between Windows and Linux (decision 0071), in one place: the rest of the launcher calls these and
// never names a Windows or Linux program itself. On Windows each one does exactly what the launcher did before.
//
//   data_dir      the launcher's own records and the "appdata" saves: %APPDATA%\YW4 Recomp on Windows,
//                 $XDG_DATA_HOME/YW4Recomp (~/.local/share/YW4Recomp) on Linux, the folder the game itself uses
//                 for its default saves (runtime/src/main.c default_save_dir)
//   open, reveal  a link, a folder or a file in the player's browser or file manager: explorer / xdg-open
//   tool          the system's curl and tar: Windows' own copies in System32 (never one earlier on the PATH),
//                 on Linux the ones on the PATH
//   kill_tree     a build step and every process it started: taskkill /T, or the step's own process group
//   python        the build's Python when the launcher runs from the repo: python / python3
//   command       every program the launcher starts: inside the AppImage, without the AppImage's environment

use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};
use std::process::Command;

/// The game's file name in its build folder (tools/yw4/build_install.py writes it under the same name).
pub const GAME_EXE: &str = if cfg!(windows) { "yw4.exe" } else { "yw4" };

/// A program to start: the build's Python, the game, curl, xdg-open... Use this, never `Command::new`.
///
/// The AppImage's AppRun (AppImageKit's, which Tauri bundles) sets up the environment for the launcher itself: PATH,
/// LD_LIBRARY_PATH, XDG_DATA_DIRS, the GTK and GStreamer module paths into the AppImage, and PYTHONHOME / PYTHONPATH
/// there too. A program the launcher starts inherits all of it. The system's Python then looked for its standard library
/// inside the AppImage and stopped at once ("No module named 'encodings'", issue #13), and the compilers or the game
/// could load the AppImage's libraries instead of the system's. So inside an AppImage (APPDIR set) every child gets the
/// environment without what points into it (`appimage_env_fixes`). The launcher keeps its own: its web view needs it.
pub fn command(program: impl AsRef<OsStr>) -> Command {
    #[allow(unused_mut)] // changed only on Linux
    let mut cmd = Command::new(program);
    #[cfg(target_os = "linux")]
    if let Some(appdir) = std::env::var_os("APPDIR").filter(|a| !a.is_empty()) {
        for (k, v) in appimage_env_fixes(Path::new(&appdir), std::env::vars_os()) {
            match v {
                Some(v) => { cmd.env(k, v); }
                None => { cmd.env_remove(k); }
            }
        }
    }
    cmd
}

/// What a child's environment changes to inside the AppImage mounted at `appdir`: each variable holding a place inside
/// it loses those entries from its `:`-separated list, and is removed when nothing else is left (Some: the new value;
/// None: removed). PYTHONDONTWRITEBYTECODE, which AppRun sets as well, is removed: it would keep the builder's Python
/// from caching its compiled files. Everything else stays as the player's session has it.
pub fn appimage_env_fixes(appdir: &Path, vars: impl Iterator<Item = (OsString, OsString)>)
                          -> Vec<(OsString, Option<OsString>)> {
    let root = appdir.to_string_lossy().trim_end_matches('/').to_string();
    let inside = |e: &str| !root.is_empty() && (e == root || e.starts_with(&format!("{root}/")));
    let mut out = Vec::new();
    for (k, v) in vars {
        if k == "PYTHONDONTWRITEBYTECODE" {
            out.push((k, None));
            continue;
        }
        let Some(s) = v.to_str() else { continue };
        if !s.split(':').any(inside) { continue; }
        let kept: Vec<&str> = s.split(':').filter(|e| !e.is_empty() && !inside(e)).collect();
        out.push((k, if kept.is_empty() { None } else { Some(OsString::from(kept.join(":"))) }));
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn fixes(vars: &[(&str, &str)]) -> Vec<(String, Option<String>)> {
        let it = vars.iter().map(|(k, v)| (OsString::from(k), OsString::from(v)));
        appimage_env_fixes(Path::new("/tmp/.mount_YW4-ReIJbDah"), it).into_iter()
            .map(|(k, v)| (k.into_string().unwrap(), v.map(|v| v.into_string().unwrap()))).collect()
    }

    #[test]
    fn appimage_environment_left_out() {
        // as AppRun set them in issue #13, with the player's own values around them
        let got = fixes(&[
            ("PYTHONHOME", "/tmp/.mount_YW4-ReIJbDah/usr/"),
            ("PYTHONPATH", "/tmp/.mount_YW4-ReIJbDah/usr/share/pyshared/:"),
            ("PYTHONDONTWRITEBYTECODE", "1"),
            ("PATH", "/tmp/.mount_YW4-ReIJbDah/usr/bin:/usr/local/bin:/usr/bin"),
            ("LD_LIBRARY_PATH", "/tmp/.mount_YW4-ReIJbDah/usr/lib/:/tmp/.mount_YW4-ReIJbDah/usr/lib64/"),
            ("XDG_DATA_DIRS", "/tmp/.mount_YW4-ReIJbDah/usr/share/:/usr/local/share:/usr/share"),
            ("APPDIR", "/tmp/.mount_YW4-ReIJbDah"),
            ("APPIMAGE", "/home/fang/YW4-Recomp-Launcher-1.1.0-x86_64.AppImage"),
            ("HOME", "/home/fang"),
            ("OTHER", "/tmp/.mount_YW4-ReIJbDahX/usr"),  // another mount, not inside this one
        ]);
        assert_eq!(got, vec![
            ("PYTHONHOME".into(), None),
            ("PYTHONPATH".into(), None),
            ("PYTHONDONTWRITEBYTECODE".into(), None),
            ("PATH".into(), Some("/usr/local/bin:/usr/bin".into())),
            ("LD_LIBRARY_PATH".into(), None),
            ("XDG_DATA_DIRS".into(), Some("/usr/local/share:/usr/share".into())),
            ("APPDIR".into(), None),
        ]);
    }
}

/// No console window flashing up for a tool the launcher starts (Windows); nothing to do on Linux.
pub fn hidden(cmd: &mut Command) -> &mut Command {
    #[cfg(windows)]
    { use std::os::windows::process::CommandExt; cmd.creation_flags(0x0800_0000); }
    cmd
}

/// The launcher's own folder for its records (launcher.json, play time, the update cache) and the "appdata" saves.
pub fn data_dir() -> PathBuf {
    #[cfg(windows)]
    { PathBuf::from(std::env::var("APPDATA").unwrap_or_default()).join("YW4 Recomp") }
    #[cfg(not(windows))]
    {
        // as the game: an XDG_DATA_HOME that isn't absolute is to be ignored (XDG Base Directory spec)
        match std::env::var("XDG_DATA_HOME") {
            Ok(x) if x.starts_with('/') => PathBuf::from(x).join("YW4Recomp"),
            _ => PathBuf::from(std::env::var("HOME").unwrap_or_default()).join(".local/share/YW4Recomp"),
        }
    }
}

/// Opens a link or a folder the way a double-click would. On Windows by ShellExecuteW, as the game's SDL_OpenURL does:
/// explorer.exe with the target as its argument opened Documents instead when it couldn't take it, which the bug
/// report's GitHub link (thousands of characters: the answers filled in) always did (owner, 2026-11-16).
pub fn open(target: impl AsRef<OsStr>) -> Result<(), String> {
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        use windows_sys::Win32::UI::Shell::ShellExecuteW;
        use windows_sys::Win32::UI::WindowsAndMessaging::SW_SHOWNORMAL;
        let wide = |s: &OsStr| s.encode_wide().chain(Some(0)).collect::<Vec<u16>>();
        let (verb, file) = (wide(OsStr::new("open")), wide(target.as_ref()));
        let r = unsafe {
            ShellExecuteW(std::ptr::null_mut(), verb.as_ptr(), file.as_ptr(), std::ptr::null(), std::ptr::null(), SW_SHOWNORMAL)
        };
        // above 32: done; else an error code (ShellExecuteW's return value)
        if r as isize > 32 { Ok(()) } else { Err(format!("Windows couldn't open it (ShellExecute {})", r as isize)) }
    }
    #[cfg(not(windows))]
    { command("xdg-open").arg(target).spawn().map(|_| ()).map_err(|e| e.to_string()) }
}

/// The file manager on the folder holding `file`, with the file selected where the system can do that (Windows).
pub fn reveal(file: &Path) -> Result<(), String> {
    #[cfg(windows)]
    {
        // explorer takes /select,"<path>" with the quotes round the path only: Rust's quoting of the whole argument
        // (the install's path had a space: "W:\YW4 Recomp") made it open Documents (owner, 2026-11-16)
        use std::os::windows::process::CommandExt;
        // a quote in the path would end the quoted argument early and let the rest run as explorer switches
        if file.to_string_lossy().contains('"') { return Err("path contains a quote".into()); }
        command("explorer").raw_arg(format!("/select,\"{}\"", file.display())).spawn().map(|_| ()).map_err(|e| e.to_string())
    }
    #[cfg(not(windows))]
    { open(file.parent().unwrap_or(file)) }
}

/// A system tool by its plain name ("curl", "tar").
pub fn tool(name: &str) -> PathBuf {
    #[cfg(windows)]
    {
        let root = std::env::var("SystemRoot").unwrap_or_else(|_| r"C:\Windows".into());
        PathBuf::from(root).join("System32").join(format!("{name}.exe"))
    }
    #[cfg(not(windows))]
    { PathBuf::from(name) }
}

/// The Python that runs the build from the repo (a launcher without a bundled builder).
pub fn python() -> PathBuf {
    PathBuf::from(if cfg!(windows) { "python" } else { "python3" })
}

/// Makes `cmd` easy to stop with everything it starts: on Linux it gets its own process group (kill_tree ends the
/// whole group); Windows' taskkill /T follows the process tree by itself.
pub fn own_group(cmd: &mut Command) -> &mut Command {
    #[cfg(unix)]
    { use std::os::unix::process::CommandExt; cmd.process_group(0); }
    cmd
}

/// Ends a process started with own_group and everything it started.
pub fn kill_tree(pid: u32) {
    #[cfg(windows)]
    { let _ = hidden(command("taskkill").args(["/T", "/F", "/PID", &pid.to_string()])).status(); }
    #[cfg(not(windows))]
    { let _ = command("kill").args(["-KILL", "--", &format!("-{pid}")]).status(); }
}

/// Is any copy of the game running?
pub fn game_running() -> bool {
    #[cfg(windows)]
    {
        // the process list straight from Windows: starting tasklist took ~0.8 s, and the Saves tab asks every time it
        // shows and every time the window gets the focus
        use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
        use windows_sys::Win32::System::Diagnostics::ToolHelp::{CreateToolhelp32Snapshot, Process32FirstW, Process32NextW, PROCESSENTRY32W, TH32CS_SNAPPROCESS};
        unsafe {
            let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            if snap == INVALID_HANDLE_VALUE { return false; }
            let mut e: PROCESSENTRY32W = std::mem::zeroed();
            e.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
            let mut found = false;
            let mut ok = Process32FirstW(snap, &mut e);
            while ok != 0 {
                let len = e.szExeFile.iter().position(|&c| c == 0).unwrap_or(e.szExeFile.len());
                if String::from_utf16_lossy(&e.szExeFile[..len]).eq_ignore_ascii_case(GAME_EXE) { found = true; break; }
                ok = Process32NextW(snap, &mut e);
            }
            CloseHandle(snap);
            found
        }
    }
    #[cfg(not(windows))]
    { command("pgrep").args(["-x", GAME_EXE]).output().map(|o| o.status.success()).unwrap_or(false) }
}

/// The error an open-for-writing of a running program gives: Windows 5 / 32 (access denied, sharing violation),
/// Linux ETXTBSY (26, "text file busy").
pub fn busy_error(code: Option<i32>) -> bool {
    if cfg!(windows) { matches!(code, Some(5) | Some(32)) } else { code == Some(26) }
}

/// Unpacks a zip into `dir`. Windows' own tar.exe (bsdtar) reads zips; GNU tar on Linux doesn't, so there Python's
/// zipfile does it (the build needs Python 3 anyway), which also refuses absolute paths and "..".
pub fn unzip(zip: &Path, dir: &Path) -> bool {
    #[cfg(windows)]
    { hidden(command(tool("tar")).arg("-xf").arg(zip).arg("-C").arg(dir)).status().map(|s| s.success()).unwrap_or(false) }
    #[cfg(not(windows))]
    {
        command(python()).args(["-c", "import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])"])
            .arg(zip).arg(dir).status().map(|s| s.success()).unwrap_or(false)
    }
}

/// Free bytes on the drive holding `p` (an existing path).
pub fn free_bytes(p: &Path) -> Option<u64> {
    #[cfg(windows)]
    {
        use std::os::windows::ffi::OsStrExt;
        let wide: Vec<u16> = p.as_os_str().encode_wide().chain(Some(0)).collect();
        let mut free: u64 = 0;
        // SAFETY: a NUL-terminated wide path and a valid out pointer; the other two outputs are optional
        let ok = unsafe {
            windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW(wide.as_ptr(), &mut free, std::ptr::null_mut(), std::ptr::null_mut())
        };
        (ok != 0).then_some(free)
    }
    #[cfg(not(windows))]
    {
        // coreutils' df (every desktop distribution has it): bytes available to this user
        let out = command("df").args(["-B1", "--output=avail"]).arg(p).output().ok()?;
        String::from_utf8_lossy(&out.stdout).lines().nth(1)?.trim().parse().ok()
    }
}

/// The graphics cards' names, for the Options screen (which offers DLSS only with an RTX card).
pub fn gpu_names() -> Vec<String> {
    #[cfg(windows)]
    let out = hidden(command("powershell").args(["-NoProfile", "-NonInteractive", "-Command",
        "Get-CimInstance Win32_VideoController | ForEach-Object { $_.Name }"])).output();
    // Linux: the Vulkan devices' names when vulkaninfo is there (the names the game's log shows), else lspci's
    // display controllers
    #[cfg(not(windows))]
    let out = command("sh").args(["-c",
        "vulkaninfo --summary 2>/dev/null | sed -n 's/^[[:space:]]*deviceName[[:space:]]*= //p' | grep -v llvmpipe \
         || lspci 2>/dev/null | sed -n 's/^[^ ]* \\(VGA compatible controller\\|3D controller\\|Display controller\\): //p'"]).output();
    out.ok()
        .map(|o| String::from_utf8_lossy(&o.stdout).lines().map(str::trim).filter(|l| !l.is_empty()).map(String::from).collect())
        .unwrap_or_default()
}

/// Desktop and app-menu shortcuts to the launcher: `.lnk` files on Windows (Desktop, Start menu), `.desktop` files
/// on Linux (the desktop folder, ~/.local/share/applications). `on` false removes our own shortcut there only.
pub fn shortcut(desktop: bool, on: bool, target: &Path, icon: &Path) -> Result<(), String> {
    #[cfg(windows)]
    {
        let place = if desktop { "[Environment]::GetFolderPath('Desktop')" } else { "[Environment]::GetFolderPath('Programs')" };
        if !on {
            let script = format!("Remove-Item -LiteralPath (Join-Path ({place}) 'Yo-kai Watch 4 Recomp.lnk') -ErrorAction SilentlyContinue");
            let _ = hidden(command("powershell").args(["-NoProfile", "-NonInteractive", "-Command", &script])).status();
            return Ok(());
        }
        // ({place}): a .NET call given straight to a command is read as text, not run (Join-Path then fails and no
        // shortcut was ever made: found 2026-11-04 in the first full Home -> Ready test)
        let script = format!(
            "$s=(New-Object -ComObject WScript.Shell).CreateShortcut((Join-Path ({place}) 'Yo-kai Watch 4 Recomp.lnk')); \
             $s.TargetPath=$env:YW4_LNK_TARGET; $s.WorkingDirectory=(Split-Path $env:YW4_LNK_TARGET); \
             $s.IconLocation=$env:YW4_LNK_ICON; $s.Save()");
        let ok = hidden(command("powershell").args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .env("YW4_LNK_TARGET", target).env("YW4_LNK_ICON", icon)).status().map(|s| s.success()).unwrap_or(false);
        if ok { Ok(()) } else { Err("couldn't make a shortcut".into()) }
    }
    #[cfg(not(windows))]
    {
        let home = PathBuf::from(std::env::var("HOME").unwrap_or_default());
        let dir = if desktop {
            // the desktop folder's name follows the system's language: xdg-user-dir knows it
            command("xdg-user-dir").arg("DESKTOP").output().ok()
                .map(|o| PathBuf::from(String::from_utf8_lossy(&o.stdout).trim()))
                .filter(|p| p.is_absolute())
                .unwrap_or_else(|| home.join("Desktop"))
        } else {
            match std::env::var("XDG_DATA_HOME") {
                Ok(x) if x.starts_with('/') => PathBuf::from(x).join("applications"),
                _ => home.join(".local/share/applications"),
            }
        };
        let file = dir.join("yw4-recomp.desktop");
        if !on {
            let _ = std::fs::remove_file(&file);
            return Ok(());
        }
        if desktop && !dir.is_dir() { return Ok(()); }  // no desktop folder (a desktop without icons): nothing to do
        // an AppImage runs from a temporary mount: the shortcut has to start the AppImage file itself
        let target = std::env::var_os("APPIMAGE").map(PathBuf::from).unwrap_or_else(|| target.to_path_buf());
        // Exec quoting (Desktop Entry spec): the whole path in double quotes, with \ " ` $ escaped
        let quoted: String = target.display().to_string().chars()
            .flat_map(|c| if matches!(c, '\\' | '"' | '`' | '$') { vec!['\\', c] } else { vec![c] }).collect();
        let text = format!(
            "[Desktop Entry]\nType=Application\nName=Yo-kai Watch 4 Recomp\nComment=Sets up, builds and starts YW4 Recomp\n\
             Exec=\"{quoted}\"\nIcon={}\nTerminal=false\nCategories=Game;\n", icon.display());
        std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
        std::fs::write(&file, text).map_err(|e| e.to_string())?;
        // GNOME starts a desktop-folder launcher only when it is executable
        use std::os::unix::fs::PermissionsExt;
        let _ = std::fs::set_permissions(&file, std::fs::Permissions::from_mode(0o755));
        Ok(())
    }
}

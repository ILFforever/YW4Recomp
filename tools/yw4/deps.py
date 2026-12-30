"""Fetch the build's binary dependencies into <work_dir>/deps/ (decision 0019).

    python -m tools.yw4.deps

SDL3 (zlib licence): on Windows the official MinGW development release, pinned by version
and SHA-256. Linux builds use the system's SDL3 (pkg-config sdl3) or the launcher's own copy instead.
On Linux, for a system without them (decision 0083): Zig (MIT; Clang with the C library's headers) and
Khronos' glslang release, fetched by tools/yw4/system.py into the build's deps/linux-tools/.
AMD FSR (decision 0039): the FSR SDK's source archive, pinned the same way; only the MIT
headers the runtime compiles against and the three signed Vulkan DLLs (loader, upscaler and
frame generation, MIT too, listed in its Kits/FidelityFX/docs/license.md) are taken out. Windows only.
NVIDIA DLSS (decision 0040): single files of NVIDIA's DLSS SDK repository at a pinned tag, each
checked against its SHA-256: the headers, the static NGX library and nvngx_dlss.dll. They are
under NVIDIA's own licence (LICENSE.txt, fetched with them), never committed. Windows only.
NVIDIA Streamline (DLSS frame generation, with Reflex): the SDK's release archive, pinned the same
way; the headers, the docs we follow and the release DLLs it needs are taken out. Streamline itself
is MIT (license.txt); nvngx_dlssg.dll and the Reflex DLL are under NVIDIA's RTX SDK licence like DLSS
(bin/x64/*.license.txt, fetched with them), so never committed. Windows only.
Intel XeSS (decision 0089): the SDK's release archive, pinned the same way; the Vulkan headers (MIT,
SPDX line in each), libxess.dll and its licence are taken out. The DLL is under Intel's Simplified Software
Licence (redistribution allowed unchanged, with LICENSE.txt), never committed. Windows only.
Nothing here is committed: each archive is checked against its pinned hash and unpacked
into its own folder.
"""

from __future__ import annotations

import hashlib
import shutil
import sys
import tarfile
import time
import zipfile
import urllib.request
from pathlib import Path

from . import config, progress

# Our own copies of the open-licence archives (the GitHub release "deps-mirror" of this repo, the official files
# unchanged): tried first, since they are the exact files the owner built with; the official address after. Either
# is used only if its SHA-256 is the pinned one, so the two sources can't differ.
MIRROR = "https://github.com/ILFforever/YW4Recomp/releases/download/deps-mirror/"


def size_text(n: float) -> str:
    return f"{n / 1e9:.1f} GB" if n >= 1e9 else f"{n / 1e6:.0f} MB" if n >= 1e6 else f"{n / 1e3:.0f} KB"


def fetch_pinned(urls: list[str], dst: Path, sha256: str, step: str = "download") -> None:
    """Downloads the first of `urls` whose file has the pinned SHA-256 into `dst`; raises if none does. `step`: the
    progress step name for its bytes (the file's name goes with it)."""
    errors = []
    for url in urls:
        print(f"downloading {url}", flush=True)
        t0 = time.time()
        digest = hashlib.sha256()
        try:
            with urllib.request.urlopen(url, timeout=60) as r, open(dst, "wb") as f:
                total, done = int(r.headers.get("Content-Length") or 0), 0
                while chunk := r.read(1 << 20):
                    f.write(chunk)
                    digest.update(chunk)
                    done += len(chunk)
                    progress.report(step, done, total or done, dst.name, every=0.25)
        except OSError as e:  # urllib's errors (HTTP, network, timeouts) are OSErrors
            errors.append(f"{url}: {e}")
            dst.unlink(missing_ok=True)
            continue
        if digest.hexdigest() == sha256:
            print(f"{dst.name}: {size_text(done)} in {time.time() - t0:.0f} s, checked", flush=True)
            return
        errors.append(f"{url}: SHA-256 {digest.hexdigest()}, expected {sha256}")
        dst.unlink()
    raise RuntimeError("A download failed. Check the internet connection and build again; if it keeps failing, update "
                       f"the launcher.\n({dst.name}: no source had the tested file:\n  " + "\n  ".join(errors) + ")")


SDL_VERSION = "3.4.18"
SDL_URL = f"https://github.com/libsdl-org/SDL/releases/download/release-{SDL_VERSION}/SDL3-devel-{SDL_VERSION}-mingw.tar.gz"
SDL_SHA256 = "049b9dd711e3fb3f8d84feb998dfec54a75e17cf539c4a80ff4d058d839771cf"


def sdl_dir(cfg: config.Config) -> Path:
    """The unpacked SDL3 for x86-64 MinGW: include/, lib/, bin/SDL3.dll."""
    return cfg.work_dir / "deps" / f"SDL3-{SDL_VERSION}" / "x86_64-w64-mingw32"


def fetch_sdl(cfg: config.Config) -> Path:
    out = sdl_dir(cfg)
    if (out / "bin" / "SDL3.dll").is_file():
        return out
    deps = cfg.work_dir / "deps"
    deps.mkdir(parents=True, exist_ok=True)
    archive = deps / Path(SDL_URL).name
    if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != SDL_SHA256:
        fetch_pinned([MIRROR + archive.name, SDL_URL], archive, SDL_SHA256)
    with tarfile.open(archive) as t:
        t.extractall(deps, filter="data")  # "data": no absolute paths, links or devices
    if not (out / "bin" / "SDL3.dll").is_file():
        raise RuntimeError(f"{archive.name} unpacked without {out / 'bin' / 'SDL3.dll'}")
    return out


FSR_VERSION = "2.4.0"
FSR_URL = f"https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/archive/refs/tags/v{FSR_VERSION}.zip"
FSR_SHA256 = "27120e3bbe0d0b30213825ad40f19077563f04f04572e252109a392d5fb522cb"
FSR_DLLS = ("amd_fidelityfx_loader_vk.dll", "amd_fidelityfx_upscaler_vk.dll", "amd_fidelityfx_framegeneration_vk.dll")
FSR_TAKE = ("Kits/FidelityFX/api/include/", "Kits/FidelityFX/upscalers/include/",
            "Kits/FidelityFX/framegeneration/include/", "Kits/FidelityFX/docs/license.md",
            *(f"Kits/FidelityFX/signedbin/{d}" for d in FSR_DLLS))


def fsr_dir(cfg: config.Config) -> Path:
    """The FSR files: Kits/FidelityFX/api/include, .../upscalers/include, .../framegeneration/include,
    .../signedbin/*.dll, the licence."""
    return cfg.work_dir / "deps" / f"fsr-{FSR_VERSION}"


def fetch_fsr(cfg: config.Config) -> Path:
    out = fsr_dir(cfg)
    dlls = [out / "Kits" / "FidelityFX" / "signedbin" / d for d in FSR_DLLS]
    if all(d.is_file() for d in dlls) and (out / "Kits" / "FidelityFX" / "api" / "include" / "ffx_api.h").is_file():
        return out
    deps = cfg.work_dir / "deps" / f"fsr-{FSR_VERSION}-dl"  # the archive alone in its own folder
    deps.mkdir(parents=True, exist_ok=True)
    archive = deps / f"FidelityFX-SDK-v{FSR_VERSION}.zip"
    if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != FSR_SHA256:
        fetch_pinned([MIRROR + archive.name, FSR_URL], archive, FSR_SHA256)  # ~250 MB
    with zipfile.ZipFile(archive) as z:
        for name in z.namelist():
            rel = name.split("/", 1)[1] if "/" in name else ""
            if name.endswith("/") or not any(rel.startswith(t) for t in FSR_TAKE) or ".." in rel:
                continue
            dst = out / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(z.read(name))
    if not all(d.is_file() for d in dlls):
        raise RuntimeError(f"{archive.name} unpacked without the FSR Vulkan DLLs")
    return out


DLSS_VERSION = "310.9.16"
DLSS_URL = f"https://raw.githubusercontent.com/NVIDIA/DLSS/v{DLSS_VERSION}/"
DLSS_FILES = {
    "LICENSE.txt": "d4216e39ebef5f9b50a6712ebb37beeb5379862a67733a9999c651f21592aaf0",
    "include/nvsdk_ngx.h": "dc38e7467cf415379c9d12ae1b6e4a494c453ed92720fb53e92aecb523e7b848",
    "include/nvsdk_ngx_defs.h": "ea23f33497cd274860d1c25a97644fce807dcb0037c594547203343103fad03e",
    "include/nvsdk_ngx_defs_vk.h": "0a24d0861ace7d6b9362a67b7f08bea1b33ea123c5ce730b19133de8a891d031",
    "include/nvsdk_ngx_params.h": "943bc8cc5cdae03b6303016fbad3183636f2335ae27a2d18776798c3b4efabbc",
    "include/nvsdk_ngx_helpers_vk.h": "c192bff72138f12f770db48e12c1d8f712dfc81ea0e8e055ebb27d8dd1b31623",
    "include/nvsdk_ngx_vk.h": "2d364ce7132881eb669e9498fd570d74cba563b1fbebc82c235f8e1ad2dd8b6d",
}
# per system: the static NGX library and NVIDIA's DLSS model library, loaded from the game's folder (decision 0073)
DLSS_FILES_WINDOWS = {
    "lib/Windows_x86_64/x64/nvsdk_ngx_d.lib": "bc43df9ec032004fde681d3e3afd01cde239e03a0125b822e88674c84287f99c",
    "lib/Windows_x86_64/rel/nvngx_dlss.dll": "d00b5b0ab29c3ca101b70c3a5ecb3a01b7ef33766a3383a28a18623083e6123e",
}
DLSS_SO = f"libnvidia-ngx-dlss.so.{DLSS_VERSION}"
DLSS_FILES_LINUX = {
    "lib/Linux_x86_64/libnvsdk_ngx.a": "d3c50bb0d9624fc35e502a8e929b8fc1e2b505017ebdb84c0d5b627e11a235df",
    f"lib/Linux_x86_64/rel/{DLSS_SO}": "30982c937afed85c96b8d313323de9a650a2eec6de1bb0f714b21750f4ce98f6",
}


def dlss_dir(cfg: config.Config) -> Path:
    """The DLSS files at their repository paths: include/, lib/Windows_x86_64/... or lib/Linux_x86_64/..., LICENSE.txt."""
    return cfg.work_dir / "deps" / f"dlss-{DLSS_VERSION}"


def fetch_dlss(cfg: config.Config) -> Path:
    out = dlss_dir(cfg)
    files = {**DLSS_FILES, **(DLSS_FILES_WINDOWS if sys.platform == "win32" else DLSS_FILES_LINUX)}
    for rel, want in files.items():
        dst = out / rel
        if dst.is_file() and hashlib.sha256(dst.read_bytes()).hexdigest() == want:
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        fetch_pinned([DLSS_URL + rel], dst, want)  # NVIDIA's own address only (its licence: never mirrored)
    return out


SL_VERSION = "2.14.16"
SL_URL = f"https://github.com/NVIDIA-RTX/Streamline/releases/download/v{SL_VERSION}/streamline-sdk-v{SL_VERSION}.zip"
SL_SHA256 = "32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b"
# DLSS frame generation through Streamline: the interposer and its common module, the frame generation
# plugin and NVIDIA's model, and Reflex (required with frame generation) with its latency markers (PCL)
SL_DLLS = ("sl.interposer.dll", "sl.common.dll", "sl.dlss_g.dll", "nvngx_dlssg.dll", "sl.reflex.dll", "sl.pcl.dll",
           "NvLowLatencyVk.dll")
SL_TAKE = ("include/", "license.txt", "bin/x64/nvngx_dlss.license.txt", "bin/x64/reflex.license.txt",
           "docs/ProgrammingGuide.md", "docs/ProgrammingGuideDLSS_G.md", "docs/ProgrammingGuideReflex.md",
           "docs/ProgrammingGuidePCL.md", "docs/ProgrammingGuideManualHooking.md",
           *(f"bin/x64/{d}" for d in SL_DLLS))


def streamline_dir(cfg: config.Config) -> Path:
    """The Streamline files at their archive paths: include/, bin/x64/*.dll, docs/, the licences."""
    return cfg.work_dir / "deps" / f"streamline-{SL_VERSION}"


def fetch_streamline(cfg: config.Config) -> Path:
    out = streamline_dir(cfg)
    dlls = [out / "bin" / "x64" / d for d in SL_DLLS]
    if all(d.is_file() for d in dlls) and (out / "include" / "sl.h").is_file():
        return out
    deps = cfg.work_dir / "deps" / f"streamline-{SL_VERSION}-dl"  # the archive alone in its own folder
    deps.mkdir(parents=True, exist_ok=True)
    archive = deps / Path(SL_URL).name
    if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != SL_SHA256:
        fetch_pinned([SL_URL], archive, SL_SHA256)  # ~280 MB, NVIDIA's own address only
    with zipfile.ZipFile(archive) as z:
        for name in z.namelist():
            if name.endswith("/") or not any(name.startswith(t) for t in SL_TAKE) or ".." in name:
                continue
            dst = out / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(z.read(name))
    if not all(d.is_file() for d in dlls):
        raise RuntimeError(f"{archive.name} unpacked without the Streamline DLLs")
    return out


XESS_VERSION = "3.0.2"
XESS_URL = f"https://github.com/intel/xess/releases/download/v{XESS_VERSION}/XeSS_SDK_{XESS_VERSION}.zip"
XESS_SHA256 = "88b8a373f30e33f3558a77a93e634f11b8132fc3047ea1a8edeead32b8471990"
# the upscaler only: XeSS frame generation (libxess_fg.dll) is Direct3D 12 only
XESS_TAKE = ("inc/xess/xess.h", "inc/xess/xess_vk.h", "bin/libxess.dll", "LICENSE.txt", "third-party-programs.txt")


def xess_dir(cfg: config.Config) -> Path:
    """The XeSS files at their archive paths: inc/xess/, bin/libxess.dll, LICENSE.txt."""
    return cfg.work_dir / "deps" / f"xess-{XESS_VERSION}"


def fetch_xess(cfg: config.Config) -> Path:
    out = xess_dir(cfg)
    if all((out / t).is_file() for t in XESS_TAKE):
        return out
    deps = cfg.work_dir / "deps" / f"xess-{XESS_VERSION}-dl"  # the archive alone in its own folder
    deps.mkdir(parents=True, exist_ok=True)
    archive = deps / Path(XESS_URL).name
    if not archive.is_file() or hashlib.sha256(archive.read_bytes()).hexdigest() != XESS_SHA256:
        fetch_pinned([XESS_URL], archive, XESS_SHA256)  # ~77 MB, Intel's own address only
    with zipfile.ZipFile(archive) as z:
        for name in XESS_TAKE:
            dst = out / name
            dst.parent.mkdir(parents=True, exist_ok=True)
            dst.write_bytes(z.read(name))
    return out


# The compiler for players' builds (decision 0052): llvm-mingw's official release, the version the owner tests with.
# Our copy first, the official address (which names the exact version) after; if neither has the pinned file the
# build stops with a message, and the fix is a launcher update with a new pin.
TOOLCHAIN_NAME = "llvm-mingw-20261006-ucrt-x86_64"
TOOLCHAIN_URL = f"https://github.com/mstorsjo/llvm-mingw/releases/download/20261006/{TOOLCHAIN_NAME}.zip"
TOOLCHAIN_SHA256 = "317492c456aa27ee607a5919f1d2d38dcdc1112516a24d0bf4b00d078f52d17a"


def fetch_toolchain(dest: Path) -> Path:
    """The compiler in <dest>/llvm-mingw (bin/clang.exe ...), downloaded and checked unless already there. The
    `.version` file is written last: a stopped unpack, or an older pin, starts over."""
    out = dest / "llvm-mingw"
    stamp = out / ".version"
    if stamp.is_file() and stamp.read_text().strip() == TOOLCHAIN_NAME:
        return out
    dest.mkdir(parents=True, exist_ok=True)
    archive = dest / f"{TOOLCHAIN_NAME}.zip"
    fetch_pinned([MIRROR + archive.name, TOOLCHAIN_URL], archive, TOOLCHAIN_SHA256, "compiler")
    shutil.rmtree(out, ignore_errors=True)
    with zipfile.ZipFile(archive) as z:
        members = [i for i in z.infolist() if not i.is_dir()]
        size = sum(i.file_size for i in members)
        done = 0
        for i in members:
            parts = Path(i.filename).parts
            if len(parts) < 2 or parts[0] != TOOLCHAIN_NAME or ".." in parts:
                raise RuntimeError(f"{archive.name}: unexpected path {i.filename}")
            dst = out.joinpath(*parts[1:])
            dst.parent.mkdir(parents=True, exist_ok=True)
            with z.open(i) as src, open(dst, "wb") as f:
                shutil.copyfileobj(src, f)
            done += i.file_size
            progress.report("compilerunpack", done, size, every=0.25)
    if not (out / "bin" / "clang.exe").is_file():
        raise RuntimeError(f"{archive.name} unpacked without bin/clang.exe")
    archive.unlink()
    stamp.write_text(TOOLCHAIN_NAME + "\n")
    return out


# Linux (decision 0083): the compiler and glslang for a system that has none of its own. Bazzite and SteamOS keep the
# system read-only, so the package-manager line of decision 0071 doesn't work there. Zig's release is one archive
# holding Clang and the C library's headers for every glibc version, so it builds on any distribution with nothing
# installed; two small scripts (bin/zig-clang, bin/zig-clang++) run `zig cc` / `zig c++` and look like any other Clang
# to the build. glslang: Khronos' Linux release of the version the Windows download ships (launcher/package.py).
ZIG_VERSION = "0.17.1"
ZIG_CLANG = "22.1.8"  # the Clang in it (recomp/build.py tells its objects by this)
ZIG_NAME = f"zig-x86_64-linux-{ZIG_VERSION}"
ZIG_URL = f"https://ziglang.org/download/{ZIG_VERSION}/{ZIG_NAME}.tar.xz"
ZIG_SHA256 = "3581863e3cbcfd0fce0efc682ce7e9e93da96668a977791d356a26d2a7e9b17a"
GLSLANG_VERSION = "16.6.0"
GLSLANG_NAME = f"glslang-{GLSLANG_VERSION}-linux-x86_64-release"
GLSLANG_URL = f"https://github.com/KhronosGroup/glslang/releases/download/{GLSLANG_VERSION}/{GLSLANG_NAME}.tar.gz"
GLSLANG_SHA256 = "2c34071f56ecf39d16233294d3739cf43f981fd39080f2fd9dccb782101191ce"
ZIG_WRAPPER = """#!/bin/sh
# Written by tools/yw4/deps.py (decision 0083): `zig {mode}` as a plain compiler. Its caches (the C library's stubs,
# LLVM's C++ runtime, built on first use) stay in this folder, which Free up space deletes.
d=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
# A backslash in the path stops zig: the dependency list it has Clang write for each file can't hold one ("failed to
# parse 'tmp/...o.d'", every file; issue #22: launchers before 1.5.0 named a folder chosen on Linux "...\\YW4 Recomp").
# The folder whose name has it (p) is reached through a link without one (l), made atomically (parallel jobs), and the
# arguments, the working folder, zig's own folder and its library folder (zig finds its C headers from its real
# path otherwise) all go through the link.
p= l=
case $d in *\\\\*)
  h=${{d%%\\\\*}} t=${{d#*\\\\}}
  p="$h\\\\${{t%%/*}}" l="${{XDG_RUNTIME_DIR:-/tmp}}/yw4-recomp-$(id -u)"
  [ "$(readlink "$l" 2>/dev/null)" = "$p" ] || {{ ln -s "$p" "$l.$$" && mv -Tf "$l.$$" "$l"; }}
  d="$l${{d#"$p"}}"
  export ZIG_LIB_DIR="$d/lib"
  case $PWD in "$p"*) cd "$l${{PWD#"$p"}}" ;; esac ;;
esac
export ZIG_GLOBAL_CACHE_DIR="$d/cache" ZIG_LOCAL_CACHE_DIR="$d/cache"
# Zig names CPUs with _ where Clang has - (x86-64-v3 is x86_64_v3): -march=x86-64 stopped every file otherwise
for a do
  shift
  case $a in -march=*) a="-march=$(printf %s "${{a#-march=}}" | tr - _)" ;; esac
  if [ -n "$p" ]; then case $a in *"$p"*) a="${{a%%"$p"*}}$l${{a#*"$p"}}" ;; esac; fi
  set -- "$@" "$a"
done
# -g0: zig adds debug info unless told not to, unlike gcc and clang (yw4 was 883 MB, compiling ~25% slower)
exec "$d/zig" {mode} -g0 "$@"
"""


def unpack_tar(archive: Path, out: Path, top: str, step: str, only: str = "") -> None:
    """`archive` into `out` without its top folder `top` (members under `only` alone, if given), with progress by the
    archive's bytes read. Read as a stream: an .xz can't seek back cheaply."""
    size = archive.stat().st_size
    with open(archive, "rb") as f, tarfile.open(fileobj=f, mode="r|*") as t:
        for m in t:
            parts = Path(m.name).parts
            if top:
                if not parts or parts[0] != top:
                    raise RuntimeError(f"{archive.name}: unexpected path {m.name}")
                parts = parts[1:]
            if not parts or ".." in parts or (only and parts[0] != only):
                continue
            m.name = str(Path(*parts))
            t.extract(m, out, filter="data")  # "data": no absolute paths, no links out of `out`, no devices
            progress.report(step, f.tell(), size, every=0.25)


def fetch_zig(dest: Path) -> Path:
    """The Linux compiler in <dest>/zig, downloaded and checked unless already there; returns bin/zig-clang. The
    `.version` file is written last: a stopped unpack, or an older pin, starts over."""
    out = dest / "zig"
    cc = out / "bin" / "zig-clang"
    stamp = out / ".version"
    if not (stamp.is_file() and stamp.read_text().strip() == ZIG_NAME):
        dest.mkdir(parents=True, exist_ok=True)
        archive = dest / f"{ZIG_NAME}.tar.xz"
        fetch_pinned([MIRROR + archive.name, ZIG_URL], archive, ZIG_SHA256, "compiler")  # ~57 MB, ~400 MB unpacked
        shutil.rmtree(out, ignore_errors=True)
        unpack_tar(archive, out, ZIG_NAME, "compilerunpack")
        if not (out / "zig").is_file():
            raise RuntimeError(f"{archive.name} unpacked without zig")
        archive.unlink()
        stamp.write_text(ZIG_NAME + "\n")
    # the scripts are this game code's, so written on every build: a game update's fix to them takes effect at once
    (out / "bin").mkdir(exist_ok=True)
    for name, mode in (("zig-clang", "cc"), ("zig-clang++", "c++")):
        text = ZIG_WRAPPER.format(mode=mode)
        if not (out / "bin" / name).is_file() or (out / "bin" / name).read_text() != text:
            (out / "bin" / name).write_text(text)
        (out / "bin" / name).chmod(0o755)
    return cc


def fetch_glslang_linux(dest: Path) -> Path:
    """glslang for Linux in <dest>/glslang/bin, downloaded and checked unless already there; returns glslangValidator."""
    out = dest / "glslang"
    exe = out / "bin" / "glslangValidator"
    stamp = out / ".version"
    if stamp.is_file() and stamp.read_text().strip() == GLSLANG_NAME and exe.is_file():
        return exe
    dest.mkdir(parents=True, exist_ok=True)
    archive = dest / f"{GLSLANG_NAME}.tar.gz"
    fetch_pinned([MIRROR + archive.name, GLSLANG_URL], archive, GLSLANG_SHA256, "glslang")  # ~30 MB
    shutil.rmtree(out, ignore_errors=True)
    unpack_tar(archive, out, "", "glslang", only="bin")
    if not exe.is_file():
        raise RuntimeError(f"{archive.name} unpacked without bin/glslangValidator")
    archive.unlink()
    stamp.write_text(GLSLANG_NAME + "\n")
    return exe


def main() -> int:
    try:
        if len(sys.argv) == 3 and sys.argv[1] == "--toolchain":  # needs no config: the launcher names the folder
            print(f"compiler: {fetch_toolchain(Path(sys.argv[2]))}")
            return 0
        cfg = config.load()
        if sys.platform != "win32":
            print("not Windows: use the system's SDL3 (pkg-config sdl3)")
            return 0
        print(f"SDL3 {SDL_VERSION}: {fetch_sdl(cfg)}")
        print(f"FSR SDK {FSR_VERSION}: {fetch_fsr(cfg)}")
        print(f"DLSS SDK {DLSS_VERSION}: {fetch_dlss(cfg)}")
        print(f"Streamline SDK {SL_VERSION}: {fetch_streamline(cfg)}")
    except (config.ConfigError, RuntimeError, OSError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())

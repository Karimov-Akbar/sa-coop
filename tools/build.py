#!/usr/bin/env python3
"""
SA:COOP build script (llvm-mingw, i686).

    python tools/build.py              build everything (release)
    python tools/build.py client       build only coop.dll
    python tools/build.py --debug      build with -O0
    python tools/build.py --clean      remove the build output (build/release, build/debug)
    python tools/build.py dist         build everything and assemble dist/ (ready-to-play package)
    python tools/build.py --with DIR   also compile the .cpp files of DIR into coop.dll (the test bot)

The toolchain is expected in toolchain/llvm-mingw (see tools/get-toolchain.ps1).
"""
import argparse
import concurrent.futures as futures
import json
import os
import re
from array import array
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TC = ROOT / "toolchain" / "llvm-mingw" / "bin"
BUILD = ROOT / "build"

# Each architecture the build knows: its compiler driver prefix and the flags that choose the machine. The
# x86 targets stay the ones the package ships for the original 1.0 US game; x64 is the sa_modern target.
TOOLCHAINS = {
    "x86": {"cc": "i686-w64-mingw32-clang.exe", "cxx": "i686-w64-mingw32-clang++.exe",
            "windres": "i686-w64-mingw32-windres.exe", "flags": ["-m32", "-march=i686", "-mfpmath=sse", "-msse2"]},
    "x64": {"cc": "x86_64-w64-mingw32-clang.exe", "cxx": "x86_64-w64-mingw32-clang++.exe",
            "windres": "x86_64-w64-mingw32-windres.exe", "flags": []},
}


def tool(arch, key):
    return TC / TOOLCHAINS[arch][key]
# The exes' imports come from System32 alone (DependentLoadFlags = LOAD_LIBRARY_SEARCH_SYSTEM32, Windows 10 1607 and newer):
# a version.dll put beside SA-COOP.exe in Downloads loaded into it (the security check of 09.12.2026). Not for coop.asi:
# mods put their own DLLs in the game's folder on purpose.
DLLS_FROM_SYSTEM32 = "-Wl,--dependent-load-flag=0x800"
# coop/steam_api.dll of the package (the Steam way, src/client/shared/lib/steam): Valve's file as Valve signed it
STEAMWORKS_NOTE = ("coop\\steam_api.dll is the Steam Client API of Valve Corporation (Steamworks SDK), as Valve ships and\n"
                   "signs it. It is not part of SA:COOP and not under its license. SA:COOP loads it to invite and join\n"
                   "friends through Steam (as Valve's test application Spacewar, AppID 480).\n")

COMMON_DEFS = ["-DWIN32_LEAN_AND_MEAN", "-DNOMINMAX", "-D_WIN32_WINNT=0x0601", "-D_CRT_SECURE_NO_WARNINGS"]
WARN = ["-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-missing-field-initializers",
        "-Wno-invalid-offsetof", "-Wno-unused-function"]


def lib(name, sources, includes=(), defines=(), cflags=()):
    return {"name": name, "kind": "objs", "arch": "x86", "sources": sources, "includes": list(includes),
            "defines": list(defines), "cflags": list(cflags)}


def glob(base, *patterns):
    out = []
    for p in patterns:
        out += sorted(str(x.relative_to(ROOT)).replace("\\", "/") for x in (ROOT / base).glob(p))
    return out


ENET = lib("enet", [f"third_party/enet/{f}.c" for f in
                    ("callbacks", "compress", "host", "list", "packet", "peer", "protocol", "win32")],
           includes=["third_party/enet/include"], cflags=["-w"])
MINHOOK = lib("minhook", ["third_party/minhook/src/buffer.c", "third_party/minhook/src/hook.c",
                          "third_party/minhook/src/trampoline.c", "third_party/minhook/src/hde/hde32.c",
                          "third_party/minhook/src/hde/hde64.c"],
              includes=["third_party/minhook/include"], cflags=["-w"])
# The core of ZeroTier One 1.16.2 (node/, MPL 2.0): the joiner's way to a host whose packets its network keeps out
# (common/api/nat-traversal/ZtLink.h). Changed here: osdep/Phy.hpp includes Metrics.hpp on Windows too, and
# prometheus' text_serializer.h includes <cmath>. No ZT_SDK (08.12): with it a peer counts as silent after 30 s
# (ZT_PEER_ACTIVITY_TIMEOUT) while the roots are pinged once a minute, so the node took every root for lost half the time
# ("lost the roots" in server.log) and picked its relay among them blind (Peer::relayQuality); without it 500 s, as the
# ZeroTier One service has. It changes nothing else here (Binder.hpp's use is for other systems).
ZT = "third_party/zerotier"
ZEROTIER = lib("zerotier", glob(f"{ZT}/node", "*.cpp") + [f"{ZT}/osdep/OSUtils.cpp"],
               includes=[f"{ZT}/ext/prometheus-cpp-lite-1.0/core/include", f"{ZT}/ext/prometheus-cpp-lite-1.0/simpleapi/include",
                         f"{ZT}/ext"],
               cflags=["-w"])

# src/common: code of all four binaries; the core's own headers for the protection of the game (common/lib/crypto)
COMMON_INC = ["src", "third_party/enet/include", f"{ZT}/include", ZT]


def targets(extra=()):
    common = lib("common", glob("src/common", "**/*.cpp"), includes=COMMON_INC)
    client = {
        "name": "client", "kind": "dll", "out": "coop.dll",
        "sources": glob("src/client", "**/*.cpp") + list(extra),
        "rc": glob("src/client", "*.rc"),
        "includes": COMMON_INC + ["src/client", "third_party/minhook/include"],
        "defines": ["-DCOOP_CLIENT"], "cflags": [],
        "deps": [common, ENET, MINHOOK, ZEROTIER],
        "libs": ["-lws2_32", "-lwinmm", "-lgdi32", "-luser32", "-lkernel32", "-lole32", "-loleaut32", "-lshell32", "-luuid",
                 "-ldbghelp", "-lwinhttp", "-liphlpapi", "-lbcrypt"],
    }
    # The 64-bit client for sa_modern's x86-64 build: the same sources, compiled as a 64-bit library. Its
    # dependencies are compiled again for x86-64 (compile_target puts each architecture's objects in its own folder).
    client64 = dict(client, name="client64", out="coop64.dll", arch="x64")
    # Test-only x64 client with the in-process test driver (test/testbot): never part of the release defaults.
    client64_test = dict(client64, name="client64_test", out="coop64_test.dll",
                         sources=client64["sources"] + glob("test/testbot", "**/*.cpp"),
                         defines=list(client64.get("defines", [])) + ["-DCOOP_TESTBOT"])
    # Test-only legacy 32-bit client with the same in-process driver, for 1.0 US regression.
    client_test = dict(client, name="client_test", out="coop_test.dll",
                       sources=client["sources"] + glob("test/testbot", "**/*.cpp"),
                       defines=list(client.get("defines", [])) + ["-DCOOP_TESTBOT"])
    # Test-only x64 client with compiler source-coverage instrumentation (clang profile runtime); run with
    # testrun.py --coverage and the cov DLL.
    client64_test_cov = dict(client64_test, name="client64_test_cov", out="coop64_test_cov.dll",
                             defines=list(client64_test.get("defines", [])) + ["-DCOOP_COVERAGE"],
                             cflags=list(client64_test.get("cflags", [])) + ["-fprofile-instr-generate", "-fcoverage-mapping"],
                             ldflags=list(client64_test.get("ldflags", [])) + ["-fprofile-instr-generate"])
    server = {
        "name": "server", "kind": "exe", "out": "coop-server.exe",
        "sources": glob("src/server", "**/*.cpp"),
        "rc": glob("src/server", "*.rc"),
        "includes": COMMON_INC + ["src/server"],
        "defines": ["-DCOOP_SERVER"], "cflags": [],
        "deps": [common, ENET, ZEROTIER],
        # oleaut32 and uuid: common/lib/firewall (every object of common is linked; the server never calls it)
        "libs": ["-lws2_32", "-lwinmm", "-lwinhttp", "-lbcrypt", "-liphlpapi", "-lshell32", "-lole32", "-loleaut32", "-luuid"],
        "ldflags": ["-municode", DLLS_FROM_SYSTEM32],
    }
    # vorbisFile.dll: ASI loader for a game that has none (installed by "install.bat" of the package)
    loader = {
        "name": "loader", "kind": "dll", "out": "vorbisFile.dll",
        "sources": glob("src/loader", "**/*.cpp"),
        "rc": glob("src/loader", "*.rc"),
        "includes": ["src"], "defines": [], "cflags": [], "deps": [],
        "libs": ["-lkernel32", "-luser32"],
        "ldflags": [str(ROOT / "src" / "loader" / "app" / "entry" / "vorbisFile.def")],
    }
    # SA-COOP-x64.exe: 64-bit injector/launcher for sa_modern's x86-64 build. Starts gta_sa.exe suspended, loads
    # coop64.dll and resumes it.
    injector64 = {
        "name": "injector64", "kind": "exe", "out": "SA-COOP-x64.exe", "arch": "x64",
        "sources": glob("src/injector64", "**/*.cpp"),
        "rc": [], "includes": [], "defines": [], "cflags": [], "deps": [],
        "libs": ["-lkernel32"], "ldflags": ["-municode"],
    }
    # SA-COOP.exe: the launcher (installs and updates the mod, starts the game). The network core as the server has it:
    # the connection check and the list of open games use common/api.
    launcher = {
        "name": "launcher", "kind": "exe", "out": "SA-COOP.exe", "gui": True,
        "sources": glob("src/launcher", "**/*.cpp"),
        "rc": glob("src/launcher", "*.rc"),
        "includes": COMMON_INC + ["src/launcher", f"{ZT}/ext"],
        "defines": ["-DCOOP_LAUNCHER"], "cflags": [],
        "deps": [common, ENET, ZEROTIER],
        "libs": ["-lgdiplus", "-lgdi32", "-luser32", "-lkernel32", "-lole32", "-loleaut32", "-lshell32", "-luuid",
                 "-lshlwapi", "-ldwmapi", "-lwinmm", "-lwinhttp", "-lws2_32", "-lbcrypt", "-liphlpapi", "-lversion",
                 "-lwevtapi"],
        "ldflags": ["-municode", DLLS_FROM_SYSTEM32],
    }
    return {"client": client, "client_test": client_test, "client64": client64, "client64_test": client64_test,
            "client64_test_cov": client64_test_cov, "server": server, "loader": loader, "launcher": launcher,
            "injector64": injector64}


def parse_depfile(text: str):
    """Parse a make-style dependency file. Handles 'E:/' drive colons and '\\ ' escaped spaces."""
    text = text.replace("\\\r\n", " ").replace("\\\n", " ")
    m = re.search(r":\s", text)  # the rule separator is a colon followed by whitespace
    if not m:
        return []
    body = text[m.end():]
    files, cur, i = [], "", 0
    while i < len(body):
        c = body[i]
        if c == "\\" and i + 1 < len(body) and body[i + 1] == " ":
            cur += " "
            i += 2
            continue
        if c.isspace():
            if cur:
                files.append(cur)
                cur = ""
        else:
            cur += c
        i += 1
    if cur:
        files.append(cur)
    return files


def needs_rebuild(obj: Path, dep: Path, src: Path, flags: list) -> bool:
    if not obj.exists() or not dep.exists():
        return True
    # the flags of its last compile: a changed define is a new object too (12.12: -DZT_SDK, dropped on 08.12, stayed in
    # the zerotier objects for 17 test builds, since neither their sources nor their headers changed)
    stamp = obj.with_suffix(".flags")
    if not stamp.exists() or stamp.read_text(encoding="utf-8") != " ".join(flags):
        return True
    t = obj.stat().st_mtime
    if src.stat().st_mtime > t:
        return True
    for f in parse_depfile(dep.read_text(errors="ignore")):
        fp = Path(f)
        if not fp.is_absolute():
            fp = ROOT / fp
        try:
            if fp.stat().st_mtime > t:
                return True
        except OSError:
            return True
    return False


def compile_one(src, obj, flags, compiler):
    obj.parent.mkdir(parents=True, exist_ok=True)
    dep = obj.with_suffix(".d")
    cmd = [str(compiler)] + flags + ["-MMD", "-MF", str(dep), "-c", str(ROOT / src), "-o", str(obj)]
    stamp = obj.with_suffix(".flags")
    stamp.unlink(missing_ok=True)
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode == 0:
        stamp.write_text(" ".join(flags), encoding="utf-8")
    return src, r.returncode, (r.stdout + r.stderr).strip(), cmd


def build_flags(t, debug):
    arch = t.get("arch", "x86")
    opt = ["-O0", "-g"] if debug else ["-O2", "-g"]
    inc = [f"-I{ROOT / i}" for i in t["includes"]]
    return opt + ["-gcodeview"] + TOOLCHAINS[arch]["flags"] + ["-fno-strict-aliasing", "-ffunction-sections",
                  "-fdata-sections"] + COMMON_DEFS + t.get("defines", []) + inc + t.get("cflags", [])


def compile_target(t, debug, pool, compdb):
    arch = t.get("arch", "x86")
    cc, cxx = tool(arch, "cc"), tool(arch, "cxx")
    flags_c = build_flags(t, debug) + ["-std=c11"] + (["-w"] if "-w" in t.get("cflags", []) else WARN)
    flags_cpp = build_flags(t, debug) + ["-std=c++20"] + ([] if "-w" in t.get("cflags", []) else WARN)
    objdir = BUILD / ("debug" if debug else "release") / "obj" / (t["name"] if arch == "x86" else t["name"] + "-" + arch)
    jobs, objs = [], []
    for src in t["sources"]:
        is_c = src.endswith(".c")
        obj = objdir / (re.sub(r"[\\/:\s]+", "_", src).rsplit(".", 1)[0] + ".o")
        objs.append(obj)
        flags = flags_c if is_c else flags_cpp
        compiler = cc if is_c else cxx
        compdb.append({"directory": str(ROOT), "file": str(ROOT / src),
                       "arguments": [str(compiler)] + flags + ["-c", str(ROOT / src)]})
        if needs_rebuild(obj, obj.with_suffix(".d"), ROOT / src, flags):
            jobs.append(pool.submit(compile_one, src, obj, flags, compiler))
    ok = True
    for j in jobs:
        src, rc, out, cmd = j.result()
        status = "ok" if rc == 0 else "FAILED"
        print(f"  [{t['name']}] {src} {status}")
        if out:
            print(out)
        if rc != 0:
            ok = False
    return ok, objs


def file_version():
    """COOP_VERSION_STR of Version.h as the four numbers of a version resource: "0.2.7" -> "0,2,7,0"."""
    text = (ROOT / "src" / "common" / "config" / "version" / "Version.h").read_text(encoding="utf-8")
    nums = re.search(r'#define\s+COOP_VERSION_STR\s+"([\d.]+)"', text).group(1).split(".")
    return ",".join((nums + ["0"] * 4)[:4])


def set_pe_checksum(path: Path):
    """The PE header's checksum, as MSVC's /RELEASE fills it in (lld leaves 0): antiviruses' learned models count an
    empty one, like debug sections named /4, among a threat's marks."""
    data = bytearray(path.read_bytes())
    off = int.from_bytes(data[0x3C:0x40], "little") + 24 + 64  # IMAGE_OPTIONAL_HEADER32::CheckSum
    data[off:off + 4] = bytes(4)
    total = sum(array("H", bytes(data) + bytes(len(data) % 2)))
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    data[off:off + 4] = ((total + len(data)) & 0xFFFFFFFF).to_bytes(4, "little")
    path.write_bytes(data)


def link_target(t, debug, objs, dep_objs):
    arch = t.get("arch", "x86")
    outdir = BUILD / ("debug" if debug else "release") / "bin"
    outdir.mkdir(parents=True, exist_ok=True)
    out = outdir / t["out"]
    res_objs = []
    for rc in t.get("rc", []):
        res = BUILD / ("debug" if debug else "release") / "obj" / (t["name"] if arch == "x86" else t["name"] + "-" + arch) / (Path(rc).stem + ".res.o")
        res.parent.mkdir(parents=True, exist_ok=True)
        r = subprocess.run([str(tool(arch, "windres")), "-I", str(ROOT / "src"), "-D", f"COOP_FILEVERSION={file_version()}",
                            str(ROOT / rc), "-O", "coff", "-o", str(res)], cwd=ROOT, capture_output=True, text=True)
        if r.returncode != 0:
            print(r.stdout + r.stderr)
            return False
        res_objs.append(res)
    all_objs = objs + dep_objs + res_objs
    newest = max((o.stat().st_mtime for o in all_objs), default=0)
    listing = out.with_name(out.name + ".objs")  # what it was linked from: a build --with and one without differ
    linked = "\n".join(sorted(str(o) for o in all_objs))
    if out.exists() and out.stat().st_mtime >= newest and listing.exists() and listing.read_text() == linked:
        return True
    pdb = out.with_suffix(".pdb")
    cmd = [str(tool(arch, "cxx"))] + TOOLCHAINS[arch]["flags"] + ["-static", "-g", "-gcodeview", f"-Wl,--pdb={pdb}",
           "-Wl,--gc-sections", "-o", str(out)] + t.get("ldflags", []) + [str(o) for o in all_objs] + t["libs"]
    if not debug:
        cmd.insert(1, "-Wl,--strip-debug")  # the DWARF sections (/4, /67...): the PDB holds what crash reports need
    if t["kind"] == "dll":
        cmd.insert(1, "-shared")
    if t.get("gui"):
        cmd.insert(1, "-mwindows")
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
    if r.returncode != 0:
        print(r.stdout + r.stderr)
        print(f"  [{t['name']}] link FAILED")
        return False
    if not debug:
        set_pe_checksum(out)
    listing.write_text(linked)
    print(f"  [{t['name']}] -> {out.relative_to(ROOT)}")
    return True


def assemble_dist(debug):
    """dist/SA-COOP mirrors the install layout (copied over the game folder) + a zip of it."""
    src = BUILD / ("debug" if debug else "release") / "bin"
    dist = ROOT / "dist" / "SA-COOP"
    shutil.rmtree(dist, ignore_errors=True)
    (dist / "coop").mkdir(parents=True)
    shutil.copy2(src / "coop.dll", dist / "coop.asi")  # any ASI loader picks up *.asi
    for name in ("coop.pdb", "coop-server.exe"):
        if (src / name).exists():
            shutil.copy2(src / name, dist / "coop" / name)
    (dist / "coop" / "loader").mkdir()
    shutil.copy2(src / "vorbisFile.dll", dist / "coop" / "loader" / "vorbisFile.dll")  # install.bat puts it in place
    # the launcher: in the archive it updates itself with the mod, beside it it is the first install's download
    shutil.copy2(src / "SA-COOP.exe", dist / "SA-COOP.exe")
    shutil.copy2(src / "SA-COOP.exe", ROOT / "dist" / "SA-COOP.exe")
    if (src / "coop64.dll").exists():
        shutil.copy2(src / "coop64.dll", dist / "coop64.dll")
        shutil.copy2(src / "coop64.pdb", dist / "coop" / "coop64.pdb") if (src / "coop64.pdb").exists() else None
    if (src / "SA-COOP-x64.exe").exists():
        shutil.copy2(src / "SA-COOP-x64.exe", dist / "SA-COOP-x64.exe")
    for f in (ROOT / "package").rglob("*"):
        if f.is_file():
            dst = dist / f.relative_to(ROOT / "package")
            dst.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f, dst)
    licenses = dist / "coop" / "licenses"  # the binaries carry ENet and MinHook: their notices go along
    licenses.mkdir()
    shutil.copy2(ROOT / "LICENSE", licenses / "SA-COOP.txt")
    shutil.copy2(ROOT / "third_party" / "enet" / "LICENSE", licenses / "ENet.txt")
    shutil.copy2(ROOT / "third_party" / "minhook" / "LICENSE.txt", licenses / "MinHook.txt")
    shutil.copy2(ROOT / "third_party" / "fontawesome" / "LICENSE.txt", licenses / "FontAwesome.txt")  # the microphone icon
    (licenses / "Steamworks.txt").write_text(STEAMWORKS_NOTE, encoding="utf-8")
    # MPL 2.0 asks to tell where the source of the binaries' ZeroTier is
    zt = ROOT / "third_party" / "zerotier"
    (licenses / "ZeroTier.txt").write_text(
        "coop.asi, coop-server.exe and SA-COOP.exe carry the core of ZeroTier One 1.16.2 (c) ZeroTier, Inc., under the Mozilla Public "
        "License 2.0. Its source: third_party/zerotier of https://github.com/Karimov-Akbar/sa-coop\n\n" +
        (zt / "LICENSE-MPL.txt").read_text(encoding="utf-8"), encoding="utf-8")
    shutil.copy2(zt / "ext" / "prometheus-cpp-lite-1.0" / "LICENSE", licenses / "prometheus-cpp-lite.txt")
    shutil.copy2(zt / "ext" / "nlohmann" / "LICENSE.MIT", licenses / "nlohmann-json.txt")
    archive = shutil.make_archive(str(ROOT / "dist" / "SA-COOP"), "zip", dist)
    print(f"dist assembled in {dist.relative_to(ROOT)} and {Path(archive).relative_to(ROOT)}")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("what", nargs="*", default=[])
    ap.add_argument("--debug", action="store_true")
    ap.add_argument("--clean", action="store_true")
    ap.add_argument("--with", dest="extra", action="append", default=[], metavar="DIR")
    args = ap.parse_args()
    if args.clean:
        for out in ("release", "debug"):  # only the output: build/ may hold other local folders
            shutil.rmtree(BUILD / out, ignore_errors=True)
        print("cleaned")
        return 0
    if not tool("x86", "cxx").exists():
        print(f"toolchain not found: {tool('x86', 'cxx')}\nrun: powershell -ExecutionPolicy Bypass -File tools/get-toolchain.ps1")
        return 1
    extra = [str(p.resolve()) for d in args.extra for p in sorted(Path(d).glob("**/*.cpp"))]
    all_t = targets(extra)
    defaults = [k for k in all_t.keys() if k not in ("client64_test", "client_test", "client64_test_cov")]
    want = [w for w in args.what if w != "dist"] or defaults
    compdb = []
    ok = True
    built_deps = {}
    with futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 4) as pool:
        for name in want:
            t = all_t[name]
            if not t["sources"]:
                print(f"  [{name}] no sources yet, skipped")
                continue
            dep_objs = []
            arch = t.get("arch", "x86")
            for d in t.get("deps", []):
                d = dict(d, arch=arch)
                key = (d["name"], arch)
                if key not in built_deps:
                    good, objs = compile_target(d, args.debug, pool, compdb)
                    ok &= good
                    built_deps[key] = objs
                dep_objs += built_deps[key]
            good, objs = compile_target(t, args.debug, pool, compdb)
            ok &= good
            if good and ok:
                ok &= link_target(t, args.debug, objs, dep_objs)
    (ROOT / "compile_commands.json").write_text(json.dumps(compdb, indent=1))
    if ok and "dist" in args.what:
        assemble_dist(args.debug)
    print("BUILD OK" if ok else "BUILD FAILED")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

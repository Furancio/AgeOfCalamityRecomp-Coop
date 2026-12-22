#!/usr/bin/env python3
"""Experimental local build: consumes the player's own Recomp files, never redistributes them."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
sys.path.insert(0, str(Path(__file__).resolve().parent))  # Recomp's embedded Python runs in isolated mode.
from apply_patch import apply

REPO = Path(__file__).resolve().parents[1]
EXPECTED = "0.6.0"
BUILD_ID = bytes.fromhex("C3CF52BF2B05D731")
RUNTIME_SOURCE = ("dispatch.c", "ov_input.c", "ui/menu.cpp",
                  "coop_net.c", "ui/coop_tab.cpp")
REPLACEMENTS = {"dispatch.o": "dispatch.c", "ov_input.o": "ov_input.c",
                "ui/menu.o": "ui/menu.cpp"}

def fail(message):
    raise RuntimeError(message)

def normalized_hash(path):
    return hashlib.sha256(path.read_bytes().replace(b"\r\n", b"\n")).hexdigest()

def run(command, cwd=None):
    print("[build]", Path(str(command[0])).name, flush=True)
    subprocess.run([str(x) for x in command], cwd=cwd, check=True)

def require_memory(min_gib):
    if os.name != "nt": return
    import ctypes
    class MemoryStatus(ctypes.Structure):
        _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [(n, ctypes.c_ulonglong) for n in
            ("total", "available", "page_total", "page_available", "virtual_total", "virtual_available", "extended")]
    status = MemoryStatus(); status.length = ctypes.sizeof(status)
    if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)) and status.available < min_gib * 1024**3:
        fail(f"Only {status.available / 1024**3:.1f} GiB RAM available; free memory and retry (recommended: {min_gib} GiB).")

def validate(root, manifest):
    if not (root / "VERSION").is_file() or (root / "VERSION").read_text().strip() != EXPECTED:
        fail("Recomp 0.6.0 source installation is required (select its root folder).")
    game = root / "dist/AgeOfCalamityRecomp"
    if not (game / "AgeOfCalamityRecomp.exe").is_file():
        fail("The original Recomp executable was not found in dist/AgeOfCalamityRecomp.")
    main = game / "exefs/main"
    with main.open("rb") as f:
        f.seek(0x40)
        if f.read(8) != BUILD_ID: fail("Unsupported game build; version 1.3.0 is required.")
    for rel, hashes in manifest["files"].items():
        path = root / rel
        if not path.is_file() or normalized_hash(path) != hashes["before_lf"]:
            fail(f"Clean Recomp source does not match the supported 0.6.0 build: {rel}")
    for rel in ("build/win/lib/libacr_guest.a", "build/win/host.ninja", "build/win/guest.ninja"):
        if not (root / rel).is_file():
            fail(f"Recomp build artifact missing: {rel}. Build the original Recomp first.")
    return game

def prepare(root, scratch, manifest):
    for rel in manifest["files"]:
        destination = scratch / rel
        destination.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(root / rel, destination)
    patch = REPO / "patches/edits.json"
    apply(patch, scratch, set(manifest["files"]))
    for rel, hashes in manifest["files"].items():
        if normalized_hash(scratch / rel) != hashes["after_lf"]:
            fail(f"Patch verification failed: {rel}")
    mod_runtime = REPO / "mod/runtime"
    for source in mod_runtime.rglob("*"):
        if source.is_file():
            dest = scratch / "runtime" / source.relative_to(mod_runtime)
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(source, dest)
    print(f"[build] Verified {len(manifest['files'])} source transformations.", flush=True)

def ninja_link_inputs(path):
    lines = path.read_text(encoding="utf-8").splitlines()
    entries = [line.split(": link ", 1)[1] for line in lines if line.startswith("build ") and ": link " in line]
    if len(entries) != 1: fail("Unexpected host.ninja link rule.")
    # Ninja escapes drive colons, spaces and literal dollar signs.
    return [x.replace("$ ", " ").replace("$:", ":").replace("$$", "$")
            for x in re.split(r"(?<!\$) ", entries[0]) if x]

def build(root, scratch, manifest, clang, ar, output):
    generated = sorted(x for x in manifest["files"] if x.startswith("build/win/generated/main/"))
    archive = scratch / "libacr_guest.a"
    shutil.copy2(root / "build/win/lib/libacr_guest.a", archive)
    inc = [f"-I{root / 'runtime'}", f"-I{root / 'build/win/generated'}"]
    ninja = (root / "build/win/guest.ninja").read_text(encoding="utf-8").splitlines()
    generated_objects = []
    for rel in generated:
        require_memory(4)
        source = scratch / rel
        obj = scratch / "generated-objects" / (source.stem + ".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        # A few very large translated functions need the original safe compiler options.
        matching = [i for i, line in enumerate(ninja) if line.startswith("build ") and f"/{obj.name}: cc " in line.replace("\\", "/")]
        if len(matching) != 1: fail(f"Cannot identify the original build rule for {obj.name}.")
        extra = []
        if matching[0] + 1 < len(ninja) and ninja[matching[0] + 1].strip() == "extra = $bigflags":
            extra = ["-mllvm", "-disable-machine-sink", "-mllvm", "-join-liveintervals=false", "-mllvm", "-rotation-max-header-size=0"]
        print(f"[build] Compiling {source.name}", flush=True)
        run([clang, "-O1", "-fno-strict-aliasing", "-Wno-return-type", "-Wno-unused-label",
             "-fvisibility=hidden", "-march=x86-64-v3", *inc, *extra, "-c", source, "-o", obj])
        generated_objects.append(obj)
    run([ar, "r", archive, *generated_objects])

    include = [scratch / "runtime", root / "runtime", root / "runtime/ui", root / "build/win/generated", root / "build/win/host",
               Path(clang).parent.parent / "include/vma", root / "runtime/third_party/imgui"]
    flags = ["-O2", "-g", "-Wall", "-fno-strict-aliasing", "-march=x86-64-v3", "-D_WIN32_WINNT=0x0A00",
             "-Wno-nullability-completeness", f"--embed-dir={root / 'runtime/ui'}", *[f"-I{x}" for x in include]]
    local_objects = {}
    for rel in RUNTIME_SOURCE:
        require_memory(4)
        obj = scratch / "runtime-objects" / (rel.replace("/", "_").rsplit(".", 1)[0] + ".o")
        obj.parent.mkdir(parents=True, exist_ok=True)
        run([clang, *flags, "-c", scratch / "runtime" / rel, "-o", obj])
        local_objects[rel] = obj
    original_obj = root / "build/win/host/obj"
    linker_inputs = []
    for raw in ninja_link_inputs(root / "build/win/host.ninja"):
        path = Path(raw)
        if path.name == "libacr_guest.a":
            linker_inputs.append(archive)
            continue
        try: relative = path.relative_to(original_obj).as_posix()
        except ValueError: fail(f"Unexpected link input: {path}")
        replacement = REPLACEMENTS.get(relative)
        chosen = local_objects[replacement] if replacement else path
        if not chosen.is_file(): fail(f"Recomp object file missing: {relative}")
        linker_inputs.append(chosen)
    linker_inputs.extend([local_objects["coop_net.c"], local_objects["ui/coop_tab.cpp"]])
    # Forward slashes are important: lld's response-file parser treats backslashes as escapes.
    response = scratch / "link.rsp"
    response.write_text("\n".join('"' + x.as_posix() + '"' for x in linker_inputs) + "\n", encoding="utf-8")
    libraries = ["-lpsapi", "-lbcrypt", root / "build/win/host/libvulkan-1-delay.a", "-Wl,-Xlink=-delayload:vulkan-1.dll", "-luser32", "-lgdi32", "-ldwmapi", "-limm32",
                 "-lwinmm", "-lole32", "-lshell32", "-luuid", "-lSDL3", "-lopus", "-l:libvpx.a",
                 "-l:libstdc++.a", "-l:libwinpthread.a", "-lws2_32"]
    built = scratch / "AgeOfCalamityRecomp-coop.exe"
    run([clang, "-fuse-ld=lld", "-Wl,--threads=1,--stack,16777216", "@" + str(response), *libraries, "-o", built])
    if not built.is_file() or built.stat().st_size < 1_000_000: fail("Linker did not produce the expected executable.")
    shutil.copy2(built, output)
    print("[build] Built:", output, flush=True)

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--recomp-root", required=True, type=Path)
    parser.add_argument("--output", type=Path, help="New output EXE; existing files are never overwritten")
    parser.add_argument("--prepare-only", action="store_true", help="Verify inputs and patches without compiling")
    parser.add_argument("--toolchain", type=Path, default=Path("C:/msys64/ucrt64/bin"))
    args = parser.parse_args()
    root = args.recomp_root.resolve(strict=True)
    manifest = json.loads((REPO / "patches/manifest.json").read_text(encoding="utf-8"))
    validate(root, manifest)
    if not args.prepare_only:
        if not args.output: fail("Specify a new output EXE with --output.")
        output = args.output.resolve()
        if output.exists(): fail("Output already exists; choose a new path.")
        if root == output or root in output.parents: fail("Output must be outside the original Recomp directory.")
        if not output.parent.is_dir(): fail("The output directory does not exist.")
        clang, ar = args.toolchain / "clang.exe", args.toolchain / "llvm-ar.exe"
        if not clang.is_file() or not ar.is_file(): fail("MSYS2 UCRT64 clang and llvm-ar are required.")
        require_memory(5)
        os.environ["PATH"] = str(args.toolchain) + os.pathsep + os.environ.get("PATH", "")
    with tempfile.TemporaryDirectory(prefix="aoc-coop-build-") as temp:
        scratch = Path(temp)
        prepare(root, scratch, manifest)
        if not args.prepare_only: build(root, scratch, manifest, clang, ar, output)
    return 0

if __name__ == "__main__":
    try: sys.exit(main())
    except (OSError, ValueError, RuntimeError, subprocess.CalledProcessError) as error:
        print(f"ERROR: {error}", file=sys.stderr, flush=True)
        sys.exit(1)

#!/usr/bin/env python3
"""Builds the WebAssembly + WebGPU version of a recompiled game on Windows into build/web-<game>."""

import gzip
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
    game = sys.argv[1] if len(sys.argv) > 1 else "gtasa"
    emsdk = Path(sys.argv[2] if len(sys.argv) > 2 else os.environ.get("EMSDK", str(ROOT / "tools" / "emsdk"))).resolve()
    out = ROOT / "build" / f"web-{game}"
    game_dir = ROOT / "games" / game
    gen_dir = ROOT / "generated" / game

    cnf = (game_dir / "disc" / "SYSTEM.CNF").read_text(errors="ignore")
    m = re.search(r"^BOOT2\s*=\s*(.+)$", cnf, re.MULTILINE)
    if not m:
        print("SYSTEM.CNF names no BOOT2 program", file=sys.stderr)
        return 1
    boot = m.group(1).strip()

    elf = None
    patched_dir = game_dir / "patched"
    if patched_dir.is_dir():
        patched_files = sorted(p for p in patched_dir.iterdir() if p.is_file())
        if patched_files:
            elf = patched_files[0]
    if elf is None and (game_dir / "core.elf").is_file():
        elf = game_dir / "core.elf"
    if elf is None:
        name = boot.split("\\")[-1].split(";")[0]
        elf = game_dir / "disc" / name

    out.mkdir(parents=True, exist_ok=True)
    boot_txt = out / "boot.txt"
    boot_txt.write_text(boot + "\n", encoding="utf-8", newline="\n")

    patches = game_dir / "patches.txt"
    patches_arg = f"-DPS2_WEB_PATCHES={patches}" if patches.is_file() else "-DPS2_WEB_PATCHES="

    toolchain = emsdk / "upstream" / "emscripten" / "cmake" / "Modules" / "Platform" / "Emscripten.cmake"
    if not toolchain.is_file():
        print(f"error: Emscripten.cmake not found at {toolchain}", file=sys.stderr)
        return 1

    env = os.environ.copy()
    extra_paths = [str(emsdk), str(emsdk / "upstream" / "emscripten")]
    for sub in ("node", "python"):
        d = emsdk / sub
        if d.is_dir():
            for child in sorted(d.iterdir()):
                if child.is_dir():
                    extra_paths.append(str(child))
                    if (child / "bin").is_dir():
                        extra_paths.append(str(child / "bin"))
                    if sub == "node" and (child / "bin" / "node.exe").is_file():
                        env["EMSDK_NODE"] = str(child / "bin" / "node.exe")
                    elif sub == "node" and (child / "node.exe").is_file():
                        env["EMSDK_NODE"] = str(child / "node.exe")
                    if sub == "python" and (child / "python.exe").is_file():
                        env["EMSDK_PYTHON"] = str(child / "python.exe")
    env["EMSDK"] = str(emsdk)
    env["PATH"] = os.pathsep.join(extra_paths) + os.pathsep + env.get("PATH", "")

    print(f"Building WebAssembly target in {out} ...")
    subprocess.run([
        "cmake",
        f"-DCMAKE_TOOLCHAIN_FILE={toolchain}",
        "-S", str(ROOT), "-B", str(out), "-G", "Ninja",
        "-DCMAKE_BUILD_TYPE=Release",
        f"-DPS2_GENERATED={gen_dir}",
        f"-DPS2_WEB_ELF={elf}",
        f"-DPS2_WEB_BOOT_FILE={boot_txt}",
        patches_arg,
    ], env=env, check=True)
    subprocess.run(["ninja", "-C", str(out), "ps2web"], env=env, check=True)

    for fname in ("ps2web.wasm", "ps2web.data", "ps2web.js"):
        src = out / fname
        if src.is_file():
            with open(src, "rb") as fin, gzip.open(str(src) + ".gz", "wb", compresslevel=6) as fout:
                shutil.copyfileobj(fin, fout)

    print(f'Built {out / "ps2web.html"}')
    print(f'Serve it with: python scripts/serve.py build/web-{game} "<path-to-disc.iso>" --game games/{game}')
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

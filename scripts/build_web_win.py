#!/usr/bin/env python3
"""Builds the WebAssembly + WebGPU version of a recompiled game on Windows into build/web-<game>.

usage: build_web_win.py [game] [emsdk dir] [--embed-elf]

The page reads the game's executable from the player's disc; --embed-elf puts it in the build instead.
"""

import gzip
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def main() -> int:
    embed = "--embed-elf" in sys.argv
    args = [a for a in sys.argv[1:] if a != "--embed-elf"]
    game = args[0] if args else "gtasa"
    emsdk = Path(args[1] if len(args) > 1 else os.environ.get("EMSDK", str(ROOT / "tools" / "emsdk"))).resolve()
    out = ROOT / "build" / f"web-{game}"
    game_dir = ROOT / "games" / game
    gen_dir = ROOT / "generated" / game

    cnf = (game_dir / "disc" / "SYSTEM.CNF").read_text(errors="ignore")
    m = re.search(r"^BOOT2\s*=\s*(.+)$", cnf, re.MULTILINE)
    if not m:
        print("SYSTEM.CNF names no BOOT2 program", file=sys.stderr)
        return 1
    boot = m.group(1).strip()

    out.mkdir(parents=True, exist_ok=True)
    # the page reads the executable from the player's disc unless it has to be embedded
    chosen = subprocess.run([sys.executable, "-I", str(ROOT / "scripts" / "web_elf.py"), str(game_dir), str(out)] + (["--embed-elf"] if embed else []),
                            capture_output=True, text=True)
    sys.stderr.write(chosen.stderr)
    elf_args = chosen.stdout.split("\n")[:2]
    if chosen.returncode != 0 or len(elf_args) != 2:
        return 1
    units = subprocess.run([sys.executable, "-I", str(ROOT / "scripts" / "web_units.py"), str(gen_dir)], capture_output=True, text=True)
    sys.stderr.write(units.stderr)
    if units.returncode != 0:
        return 1
    gen_dir = units.stdout.strip()
    boot_txt = out / "boot.txt"
    boot_txt.write_text(boot + "\n", encoding="utf-8", newline="\n")

    patches = game_dir / "patches.txt"
    patches_arg = f"-DPS2_WEB_PATCHES={patches}" if patches.is_file() else "-DPS2_WEB_PATCHES="
    hot = game_dir / "hot.txt"
    hot_arg = f"-DPS2_WEB_HOT={hot}" if hot.is_file() else "-DPS2_WEB_HOT="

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
        *elf_args,
        f"-DPS2_WEB_BOOT_FILE={boot_txt}",
        patches_arg,
        hot_arg,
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

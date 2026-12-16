#!/usr/bin/env python3
"""Windows-native port pipeline for ps2-web-recomp (equivalent to scripts/port.sh)."""

import argparse
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SCRIPTS = ROOT / "scripts"


def run(cmd, *, cwd=None, env=None, check=True, capture=False, log_path=None):
    if log_path is not None:
        with open(log_path, "wb") as lf:
            p = subprocess.run(cmd, cwd=cwd, env=env, stdout=lf, stderr=subprocess.STDOUT)
        if check and p.returncode != 0:
            raise subprocess.CalledProcessError(p.returncode, cmd)
        return p
    return subprocess.run(cmd, cwd=cwd, env=env, check=check, text=True, capture_output=capture)


def normalize_token(t: str) -> str:
    name, sep, at = t.rpartition(":")
    return (name + ":" if sep else "") + f"{int(at, 16):x}"


def merge_misses(entries_path: Path, misses_path: Path) -> int:
    known = set()
    if entries_path.exists():
        known = {normalize_token(t) for t in entries_path.read_text().split() if t.strip()}
    found = []
    if misses_path.exists():
        found = [normalize_token(t) for t in misses_path.read_text().split() if t.strip()]
    new = sorted({t for t in found if t not in known})
    if new:
        with open(entries_path, "a", encoding="utf-8") as out:
            for t in new:
                out.write(t + "\n")
    return len(new)


def prepare_disc(source: Path, target: Path):
    """The ISO to read: the source itself, or games/<name>/disc.iso made from an archive or a raw CD image."""
    suffix = source.suffix.lower()
    if suffix not in (".zip", ".gz", ".bin", ".cue", ".img", ".7z"):
        return source
    if target.is_file():
        print(f"already in place: {target}")
        return target
    if suffix == ".7z":
        seven = shutil.which("7z") or shutil.which("7za") or shutil.which("7zz")
        if not seven:
            print("error: unpacking a .7z needs 7-Zip on PATH (or unpack the .iso yourself)", file=sys.stderr)
            return None
        partial = target.with_name(target.name + ".part")
        with open(partial, "wb") as out:
            done = subprocess.run([seven, "e", "-so", "-r", str(source), "*.iso"], stdout=out)
        if done.returncode != 0 or partial.stat().st_size == 0:
            partial.unlink(missing_ok=True)
            print(f"error: no .iso could be unpacked from {source}", file=sys.stderr)
            return None
        partial.replace(target)
    else:
        print(f"unpacking {source.name} -> {target}")
        run([sys.executable, "-I", str(SCRIPTS / "disc.py"), "iso", str(source), str(target)])
    return target


def main() -> int:
    ap = argparse.ArgumentParser(description="Port a PS2 ISO on Windows (native + optional Web).")
    ap.add_argument("name", help="Short game name under games/<name>")
    ap.add_argument("iso", help="PS2 disc image: .iso, .bin/.cue, .img, or a .zip, .gz or .7z holding one")
    ap.add_argument("--frames", type=int, default=3600, help="Frames per exploring run (default 3600)")
    ap.add_argument("--rounds", type=int, default=8, help="Max exploring rounds (default 8)")
    ap.add_argument("--press", action="append", default=[], help="Input F:BUTTON (repeatable)")
    ap.add_argument("--no-explore", action="store_true", help="Skip headless exploration")
    ap.add_argument("--native-only", action="store_true", help="Skip WebAssembly build")
    ap.add_argument("--quick", action="store_true", help="Compile game code with -O1")
    ap.add_argument("--pnach", action="append", default=[], help="PCSX2 .pnach file (repeatable)")
    ap.add_argument("--pnach-section", action="append", default=[], help="PCSX2 .pnach section")
    args = ap.parse_args()

    iso = Path(args.iso).resolve()
    if not iso.is_file():
        print(f"error: ISO not found: {iso}", file=sys.stderr)
        return 1

    game = ROOT / "games" / args.name
    generated = ROOT / "generated" / args.name
    native = ROOT / "build" / f"native-{args.name}"
    tools = ROOT / "build" / "tools"
    eerecomp = tools / ("eerecomp.exe" if os.name == "nt" else "eerecomp")
    vurecomp = tools / ("vurecomp.exe" if os.name == "nt" else "vurecomp")
    ps2run = native / ("ps2run.exe" if os.name == "nt" else "ps2run")

    for d in [game / "disc", game / "vu1", game / "shots", generated]:
        d.mkdir(parents=True, exist_ok=True)

    presses = []
    if args.press:
        for p in args.press:
            presses += ["--press", p]
    else:
        presses += ["--press", "300:start"]
        for f in range(600, args.frames, 300):
            presses += ["--press", f"{f}:cross"]

    print("== [1/6] disc")
    iso = prepare_disc(iso, game / "disc.iso")
    if iso is None:
        return 1
    run([sys.executable, "-I", str(SCRIPTS / "disc.py"), "extract", str(iso), str(game / "disc"), "SYSTEM.CNF"], capture=True)
    cnf = (game / "disc" / "SYSTEM.CNF").read_text(errors="ignore")
    m = re.search(r"^BOOT2\s*=\s*(.+)$", cnf, re.MULTILINE)
    if not m:
        print("SYSTEM.CNF names no BOOT2 program", file=sys.stderr)
        return 1
    boot = m.group(1).strip()
    program = boot.split("\\")[-1].split(";")[0]
    run([sys.executable, "-I", str(SCRIPTS / "disc.py"), "extract", str(iso), str(game / "disc"), program], capture=True)
    crc = run([sys.executable, "-I", str(SCRIPTS / "pnach.py"), "crc", str(game / "disc" / program)], capture=True).stdout.strip()
    print(f"boots {boot}")
    print(f"PCSX2 patch files for it end in _{crc}.pnach")

    print("== [2/6] executable")
    elf = game / "disc" / program
    if (game / "core.elf").exists():
        elf = game / "core.elf"
    if args.pnach:
        patched = game / "patched"
        if patched.exists():
            shutil.rmtree(patched)
        patched.mkdir(parents=True, exist_ok=True)
        cmd = [sys.executable, "-I", str(SCRIPTS / "pnach.py"), "apply", str(elf), str(patched / elf.name), str(game / "patches.txt")]
        for s in args.pnach_section:
            cmd += ["--section", s]
        cmd += [str(Path(p).resolve()) for p in args.pnach]
        run(cmd)
        elf = patched / elf.name
    print(elf.relative_to(ROOT))

    overlays = []
    extra_windows = ["--extra", str(game / "windows.txt")] if (game / "windows.txt").exists() else []
    win_list = run([sys.executable, "-I", str(SCRIPTS / "windows.py"), "list", str(elf)] + extra_windows, capture=True).stdout.strip()
    if win_list:
        (game / "overlays").mkdir(parents=True, exist_ok=True)
        overlays = ["--overlays", str(game / "overlays")]
        print("code windows:", " ".join(win_list.splitlines()))
        run([sys.executable, "-I", str(SCRIPTS / "windows.py"), "disc", str(elf), str(iso), str(game / "overlays")])

    entries = game / "entries.txt"
    entries.touch(exist_ok=True)

    def translate():
        p = run([str(eerecomp), str(elf), "--entries", str(entries)] + overlays + ["--out", str(generated)], capture=True)
        lines = [l for l in p.stdout.splitlines() if l.strip()]
        if lines:
            print(lines[-1])

    game_flags = "-O1" if args.quick else ""

    def build_native():
        if not (native / "build.ninja").exists():
            run(["cmake", "-S", str(ROOT), "-B", str(native), "-G", "Ninja",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_CXX_COMPILER=clang++",
                 f"-DPS2_GENERATED={generated}", f"-DPS2_GAME_FLAGS={game_flags}"], capture=True)
        else:
            cache = (native / "CMakeCache.txt").read_text(errors="ignore")
            cur = re.search(r"^PS2_GAME_FLAGS:STRING=(.*)$", cache, re.MULTILINE)
            if (cur.group(1) if cur else "") != game_flags:
                run(["cmake", "-S", str(ROOT), "-B", str(native), f"-DPS2_GAME_FLAGS={game_flags}"], capture=True)
        p = run(["ninja", "-C", str(native), "ps2run"], check=False, log_path=native / "ninja.log")
        if p.returncode != 0:
            tail = (native / "ninja.log").read_text(errors="ignore").splitlines()[-30:]
            print("\n".join(tail), file=sys.stderr)
            raise SystemExit(1)

    print("== [3/6] machine code to C++")
    translate()

    print("== [4/6] exploring")
    if not args.no_explore:
        for rnd in range(1, args.rounds + 1):
            build_native()
            for tmp in [game / "misses.txt", game / "explore.ps2", game / "explore_ram.bin"]:
                if tmp.exists():
                    tmp.unlink()
            env = os.environ.copy()
            env["PS2_DUMP"] = str(game / "explore_ram.bin")
            env["PS2_GPU_LOW_POWER"] = "1"
            env["PS2_VU_RECORD"] = str(game / "vu1")
            cmd = [str(ps2run), str(elf), "--disc", str(iso),
                   "--misses", str(game / "misses.txt"),
                   "--memcard", str(game / "explore.ps2"),
                   "--frames", str(args.frames)] + presses + [
                   "--frames-dir", str(game / "shots"), "--frame-every", "300"]
            run(cmd, env=env, check=False, log_path=game / "explore.log")
            captured = 0
            if overlays and (game / "explore_ram.bin").exists():
                cap = run([sys.executable, "-I", str(SCRIPTS / "windows.py"), "capture",
                           str(elf), str(game / "explore_ram.bin")] + extra_windows + [
                           str(game / "overlays"), str(game / "misses.txt")], capture=True).stdout
                captured = sum(1 for l in cap.splitlines() if l.startswith("captured"))
                if captured > 0:
                    run([sys.executable, "-I", str(SCRIPTS / "seed_windows.py"), str(game / "overlays"), str(entries)], capture=True)
            log_text = (game / "explore.log").read_text(errors="ignore")
            rm = re.search(r"^\[ee\] halted: (.+)$", log_text, re.MULTILINE)
            reason = rm.group(1).strip() if rm else "ran to the end"
            added = merge_misses(entries, game / "misses.txt")
            print(f"round {rnd}: {reason}, {added} new entry points, {captured} new window images")
            if added == 0 and captured == 0:
                break
            translate()
        print(f"frames of the last run are in games/{args.name}/shots, its log in games/{args.name}/explore.log")
    else:
        print("skipped")

    print("== [5/6] vector unit programs")
    vu_bins = list((game / "vu1").glob("*.bin"))
    if vu_bins:
        p = run([str(vurecomp), str(game / "vu1"), str(generated)], capture=True)
        lines = [l for l in p.stdout.splitlines() if l.strip()]
        if lines:
            print(lines[-1])
    else:
        print("none recorded")

    print("== [6/6] builds")
    build_native()
    print(f"Play natively: {ps2run} {elf} --disc {iso} --window --memcard {game / (args.name + '.ps2')}")
    print(f"Build the page: python scripts/build_web_win.py {args.name}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

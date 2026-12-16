#!/usr/bin/env python3
"""Stage a private compiled web build with gzip-compressed WASM/data (<25 MiB) and deploy to Cloudflare Workers (no R2 needed).

Usage:
  python scripts/deploy_cloudflare_free.py [build/web-gtasa] [--name sagtarecomp-play] [--skip-deploy]

The player goes to its own Worker (sagtarecomp-play by default). The repository's git-connected
Cloudflare build redeploys the Worker named sagtarecomp from public/ on every push to main, which
would replace a player deployed under that name.

Builds made by build_web*.py read the game's executable from the player's disc, so the site needs
only their ISO. A build that embeds the executable (--embed-elf) is refused unless
--allow-embedded-elf is given.
"""

import argparse
import gzip
import json
import os
import re
import shutil
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DIST = os.path.join(ROOT, "dist-cf")


def gzip_file(src, dst):
    with open(src, "rb") as fin, gzip.open(dst, "wb", compresslevel=6) as fout:
        shutil.copyfileobj(fin, fout, 1024 * 1024)


def check_executable(build_dir, allow_embedded):
    """Refuses a build that carries the game's executable unless asked to deploy it anyway."""
    with open(os.path.join(build_dir, "ps2web.js"), encoding="utf-8", errors="replace") as f:
        js = f.read()
    # Emscripten writes the package list as JSON or, minified, as {filename:"/game/..."}
    preloads = lambda name: re.search(r'"?filename"?\s*:\s*"' + re.escape(name) + '"', js) is not None
    if preloads("/game/disc-elf.txt") and not preloads("/game/core.elf"):
        print("The build reads the game's executable from the player's disc, so it carries none of its own.")
        return
    if allow_embedded:
        print("Warning: this build carries the game's executable (/game/core.elf); anyone who can open the site can download it.")
        return
    print("ERROR: this build carries the game's executable (/game/core.elf), so anyone with the URL could download it.\n"
          "       Rebuild without --embed-elf so the page reads it from the player's disc instead:\n"
          "         python scripts/build_web_win.py <game>     or     scripts/build_web.sh <game>\n"
          "       Pass --allow-embedded-elf to deploy it anyway, for a site behind Cloudflare Access.", file=sys.stderr)
    sys.exit(1)


def main():
    parser = argparse.ArgumentParser(description="Stage gzipped build into dist-cf/ and deploy to Cloudflare Workers")
    parser.add_argument("build_dir", nargs="?", default="build/web-gtasa", help="Emscripten web build directory")
    parser.add_argument("--name", default="sagtarecomp-play", help="Worker name (default sagtarecomp-play; not sagtarecomp, which pushes to main redeploy)")
    parser.add_argument("--skip-deploy", action="store_true", help="Only stage dist-cf/ without running wrangler deploy")
    parser.add_argument("--allow-embedded-elf", action="store_true", help="Deploy a build that carries the game's executable")
    args = parser.parse_args()

    build_dir = os.path.abspath(os.path.join(ROOT, args.build_dir))
    for name in ("ps2web.html", "ps2web.js", "ps2web.wasm", "ps2web.data"):
        if not os.path.isfile(os.path.join(build_dir, name)):
            print(f"ERROR: Missing {name} in {build_dir}", file=sys.stderr)
            sys.exit(1)
    check_executable(build_dir, args.allow_embedded_elf)
    if args.name == "sagtarecomp":
        print("Warning: pushes to main redeploy the Worker named sagtarecomp from public/ and will replace this player.")

    # start from an empty folder so files left by an earlier build are never deployed with this one
    shutil.rmtree(DIST, ignore_errors=True)
    os.makedirs(DIST)
    shutil.copy2(os.path.join(build_dir, "ps2web.html"), os.path.join(DIST, "index.html"))
    shutil.copy2(os.path.join(build_dir, "ps2web.html"), os.path.join(DIST, "ps2web.html"))
    shutil.copy2(os.path.join(build_dir, "ps2web.js"), os.path.join(DIST, "ps2web.js"))
    shutil.copy2(os.path.join(ROOT, "public", "_headers"), os.path.join(DIST, "_headers"))

    for name in ("ps2web.wasm", "ps2web.data"):
        src = os.path.join(build_dir, name)
        gz_src = src + ".gz"
        dst = os.path.join(DIST, name + ".gz")
        if os.path.isfile(gz_src) and os.path.getmtime(gz_src) >= os.path.getmtime(src):
            shutil.copy2(gz_src, dst)
        else:
            print(f"Compressing {name} -> {name}.gz ...")
            gzip_file(src, dst)
        mb = os.path.getsize(dst) / (1024 * 1024)
        print(f"  staged {name}.gz: {mb:.2f} MB")
        if mb >= 25.0:
            print(f"ERROR: {name}.gz is {mb:.2f} MB (>= 25 MiB Cloudflare Static Assets limit)", file=sys.stderr)
            sys.exit(1)

    cfg = {
        "name": args.name,
        "main": "worker/index.js",
        "compatibility_date": "2026-01-01",
        "assets": {
            "directory": "./dist-cf",
            "binding": "ASSETS",
        },
    }
    cfg_path = os.path.join(ROOT, ".wrangler-free.jsonc")
    with open(cfg_path, "w", encoding="utf-8") as f:
        json.dump(cfg, f, indent=2)
    print(f"Staged private Cloudflare bundle in {DIST}")

    if not args.skip_deploy:
        print("Note: the deployed URL is public, and the build holds code translated from the game.\n"
              "      Players bring their own disc, but keep the link to yourself or put Cloudflare Access in front of it.")
        cmd = ["npx.cmd" if os.name == "nt" else "npx", "wrangler", "deploy", "-c", cfg_path]
        print("+", " ".join(cmd), flush=True)
        subprocess.run(cmd, cwd=ROOT, check=True)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Upload a locally compiled web build to Cloudflare R2 and deploy the Worker.

Usage:
  python scripts/deploy_cloudflare_r2.py [build/web-gtasa] [--bucket sagtarecomp-assets] [--with-state]

Requires Node.js + npx wrangler authenticated (`npx wrangler login`).
Your PS2 .iso is NOT uploaded — drop or browse it locally in the browser launcher. Builds made by
build_web*.py read the game's executable from that disc too; one that embeds it (--embed-elf) is
refused unless --allow-embedded-elf is given.

The Worker is deployed as sagtarecomp-play (wrangler.r2.jsonc), apart from the sagtarecomp Worker
that the repository's git-connected Cloudflare build redeploys from public/ on every push to main.
"""

import argparse
import os
import re
import subprocess
import sys
import tempfile

from web_version import stamped_page, version_of

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
MIME = {
    ".html": "text/html; charset=utf-8",
    ".js": "text/javascript; charset=utf-8",
    ".wasm": "application/wasm",
    ".data": "application/octet-stream",
    ".state": "application/octet-stream",
}


def run(cmd, check=True):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, shell=(os.name == "nt"), check=check)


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
    parser = argparse.ArgumentParser(description="Upload private web build to Cloudflare R2 and deploy Worker")
    parser.add_argument("build_dir", nargs="?", default="build/web-gtasa", help="Path to Emscripten web build directory")
    parser.add_argument("--bucket", default="sagtarecomp-assets", help="Cloudflare R2 bucket name")
    parser.add_argument("--with-state", action="store_true", help="Also upload los_santos.state if present in build_dir")
    parser.add_argument("--skip-deploy", action="store_true", help="Only upload R2 objects without running wrangler deploy")
    parser.add_argument("--allow-embedded-elf", action="store_true", help="Upload a build that carries the game's executable")
    args = parser.parse_args()

    build_dir = os.path.abspath(os.path.join(ROOT, args.build_dir))
    required = ["ps2web.html", "ps2web.js", "ps2web.wasm", "ps2web.data"]
    missing = [f for f in required if not os.path.isfile(os.path.join(build_dir, f))]
    if missing:
        print(f"ERROR: Missing build files in {build_dir}: {', '.join(missing)}", file=sys.stderr)
        print("Build first with: python scripts/build_web_win.py gtasa", file=sys.stderr)
        sys.exit(1)
    check_executable(build_dir, args.allow_embedded_elf)

    files = list(required)
    if args.with_state and os.path.isfile(os.path.join(build_dir, "los_santos.state")):
        files.append("los_santos.state")

    print(f"Ensuring R2 bucket '{args.bucket}' exists...")
    r = run(["npx", "wrangler", "r2", "bucket", "create", args.bucket], check=False)
    if r.returncode != 0:
        print("(Bucket may already exist — continuing with uploads)")

    # The version goes first, so that pages of the build before are not given a mix of both
    # (worker/index.js), and the page last, once everything it asks for is there
    files = ["version.txt"] + sorted(files, key=lambda name: name == "ps2web.html")
    version = version_of(build_dir)
    with tempfile.TemporaryDirectory() as made:
        contents = {"version.txt": version.encode(), "ps2web.html": stamped_page(build_dir, version)}
        for name, content in contents.items():
            with open(os.path.join(made, name), "wb") as f:
                f.write(content)
        for name in files:
            src = os.path.join(made if name in contents else build_dir, name)
            ext = os.path.splitext(name)[1]
            size_mb = os.path.getsize(src) / (1024 * 1024)
            print(f"Uploading {name} ({size_mb:.2f} MB) -> r2://{args.bucket}/{name}")
            run([
                "npx", "wrangler", "r2", "object", "put",
                f"{args.bucket}/{name}",
                "--file", src,
                "--content-type", MIME.get(ext, "application/octet-stream"),
                "--remote",
            ])

    if not args.skip_deploy:
        print("Deploying Cloudflare Worker with R2 binding (wrangler.r2.jsonc)...")
        run(["npx", "wrangler", "deploy", "-c", "wrangler.r2.jsonc"])
        print("\nDone! Open your workers.dev URL in Chrome, Edge, or ChromeOS and drop your GTA:SA disc (.iso, .bin or a .zip of one) to play.")
        print("Note: that URL is public, and the build holds code translated from the game.\n"
              "      Players bring their own disc, but keep the link to yourself or put Cloudflare Access in front of it.")


if __name__ == "__main__":
    main()

#!/bin/bash
# Builds the web version of a recompiled game into build/web-<game>.
# usage: scripts/build_web.sh <game folder under games/> [emsdk dir] [--embed-elf]
# The page reads the game's executable from the player's disc; --embed-elf puts it in the build instead.
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
positional=()
embed=()
for a in "$@"; do
    if [ "$a" = --embed-elf ]; then embed=(--embed-elf); else positional+=("$a"); fi
done
game=${positional[0]:-gt4}
emsdk=${positional[1]:-${EMSDK:-$here/tools/emsdk}}
out="$here/build/web-$game"
boot=$(sed -n 's/^BOOT2 *= *//p' "$here/games/$game/disc/SYSTEM.CNF" | tr -d '\r')
mkdir -p "$out"
mapfile -t elf_args < <(python3 -I "$here/scripts/web_elf.py" "$here/games/$game" "$out" "${embed[@]}")
[ ${#elf_args[@]} -eq 2 ] || exit 1
printf '%s\n' "$boot" > "$out/boot.txt"
units=$(python3 -I "$here/scripts/web_units.py" "$here/generated/$game")
source "$emsdk/emsdk_env.sh" > /dev/null 2>&1
emcmake cmake -S "$here" -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DPS2_GENERATED="$units" "${elf_args[@]}" -DPS2_WEB_BOOT_FILE="$out/boot.txt" \
    -DPS2_WEB_PATCHES="$([ -f "$here/games/$game/patches.txt" ] && echo "$here/games/$game/patches.txt")" \
    -DPS2_WEB_HOT="$([ -f "$here/games/$game/hot.txt" ] && echo "$here/games/$game/hot.txt")"
ninja -C "$out" ps2web
gzip -kf9 "$out/ps2web.wasm" "$out/ps2web.data" "$out/ps2web.js"
printf 'built %s/ps2web.html; serve it with scripts/serve.py %q %q\n' "$out" "build/web-$game" "games/$game/disc.iso"

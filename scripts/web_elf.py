#!/usr/bin/env python3
"""Chooses how a web build gets the game's executable and prints the CMake arguments for it.

usage: web_elf.py <games/name> <build dir> [--embed-elf]

By default the page reads the executable from the disc the player picks, so a
hosted build needs nothing from the game but the player's own ISO. The build
then carries only <build dir>/disc-elf.txt: the executable's path on the disc,
its size and SHA-256, so the page can tell a wrong disc or another release of
the game apart before it boots.

The executable is embedded instead (the old behaviour) with --embed-elf, or
when the build was translated from a file that is not on the disc as it is,
such as an unpacked core.elf. A copy patched from .pnach files still reads the
disc's own executable, because the runtime writes the same patches into memory
at boot from patches.txt.
"""

import hashlib
import os
import re
import sys


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    if len(args) != 2:
        sys.exit(__doc__.strip().split('\n\n')[0] + '\n' + __doc__.strip().split('\n\n')[1])
    game, out = args
    embed = '--embed-elf' in sys.argv

    cnf = open(os.path.join(game, 'disc', 'SYSTEM.CNF'), encoding='ascii', errors='replace').read()
    boot = re.search(r'^BOOT2\s*=\s*(.+?)\s*$', cnf, re.M)
    if not boot:
        sys.exit('SYSTEM.CNF names no BOOT2 program')
    boot = boot.group(1)
    version = re.search(r'^VER\s*=\s*(.+?)\s*$', cnf, re.M)
    disc_path = re.sub(r'^cdrom0?:', '', boot, flags=re.I).replace('\\', '/').strip('/').split(';')[0]
    program = disc_path.split('/')[-1]
    disc_exe = next((p for p in (os.path.join(game, 'disc', disc_path), os.path.join(game, 'disc', program)) if os.path.isfile(p)), None)

    patched_dir = os.path.join(game, 'patched')
    patched = sorted(os.path.join(patched_dir, n) for n in os.listdir(patched_dir)) if os.path.isdir(patched_dir) else []
    patched = [p for p in patched if os.path.isfile(p)]
    if patched:
        chosen = patched[0]
    elif os.path.isfile(os.path.join(game, 'core.elf')):
        chosen = os.path.join(game, 'core.elf')
    else:
        chosen = disc_exe

    def same_bytes(a, b):
        return os.path.getsize(a) == os.path.getsize(b) and open(a, 'rb').read() == open(b, 'rb').read()

    # a copy of the disc's executable (such as a core.elf copied out of it) is still read from the disc
    from_disc = disc_exe and not embed and (chosen == disc_exe or (patched and chosen == patched[0]
                                                                   and os.path.basename(chosen) == program
                                                                   and os.path.isfile(os.path.join(game, 'patches.txt')))
                                            or (chosen and same_bytes(chosen, disc_exe)))
    if not from_disc:
        if not chosen or not os.path.isfile(chosen):
            sys.exit('no executable to build from: extract the disc with scripts/port.sh or port_win.py first')
        reason = 'as asked' if embed else 'because it is not the executable on the disc'
        print('embedding %s in the build %s; players need it from the build, not only their disc' % (chosen, reason), file=sys.stderr)
        print('-DPS2_WEB_ELF=%s' % os.path.abspath(chosen))
        print('-DPS2_WEB_DISC_ELF=')
        return

    data = open(disc_exe, 'rb').read()
    os.makedirs(out, exist_ok=True)
    record = os.path.join(out, 'disc-elf.txt')
    with open(record, 'w', encoding='utf-8', newline='\n') as f:
        f.write('boot=%s\npath=%s\nsize=%d\nsha256=%s\n' % (boot, disc_path, len(data), hashlib.sha256(data).hexdigest()))
        if version:
            f.write('version=%s\n' % version.group(1))
    print('the page will read %s from the player\'s disc (%d bytes, sha256 %s...)' % (disc_path, len(data), hashlib.sha256(data).hexdigest()[:12]), file=sys.stderr)
    print('-DPS2_WEB_ELF=')
    print('-DPS2_WEB_DISC_ELF=%s' % os.path.abspath(record))


if __name__ == '__main__':
    main()

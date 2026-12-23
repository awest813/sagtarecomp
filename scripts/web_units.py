#!/usr/bin/env python3
"""Prints the folder of translated code a web build should compile, translating the game again when needed.

usage: web_units.py <generated/name>

eerecomp puts every 16 KiB of the game's code into one C++ function. Browsers
first run a function in a slow form and optimize it while the game plays, whole,
however little of it is in use. With 4 KiB functions there is far less to
optimize, and a first visit reaches full speed in about half the time. Native builds
gain nothing from it and would compile longer, so the page gets a translation of
its own in <generated/name>-web, made with the arguments eerecomp left in
translate.txt. Without that file the given folder is used as it is.
"""

import os
import shutil
import subprocess
import sys

UNIT_BITS = '12'
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def same_bytes(a, b):
    if not os.path.isfile(b) or os.path.getsize(a) != os.path.getsize(b):
        return False
    with open(a, 'rb') as x, open(b, 'rb') as y:
        return x.read() == y.read()


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__.strip().split('\n\n')[1])
    generated = os.path.abspath(sys.argv[1])
    record = os.path.join(generated, 'translate.txt')
    eerecomp = os.path.join(ROOT, 'build', 'tools', 'eerecomp.exe' if os.name == 'nt' else 'eerecomp')
    if not os.path.isfile(record) or not os.path.isfile(eerecomp):
        print('note: %s; the page keeps the larger functions of the native build and warms up more slowly'
              % ('no build/tools/eerecomp' if os.path.isfile(record) else 'no translate.txt in ' + generated + ', run eerecomp again to get one'), file=sys.stderr)
        print(generated)
        return
    with open(record, encoding='utf-8') as f:
        args = f.read().splitlines()
    if '--unit-bits' in args:
        # somebody chose a size
        print(generated)
        return
    out = generated + '-web'
    os.makedirs(out, exist_ok=True)
    done = subprocess.run([eerecomp, *args, '--unit-bits', UNIT_BITS, '--out', out], capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit((done.stdout + done.stderr).strip() or 'eerecomp failed')
    # vurecomp's programs are the same for both. Files that did not change keep their time, so they are not compiled again.
    programs = {name for name in os.listdir(generated) if name.startswith('vu1_')}
    for name in os.listdir(out):
        if name.startswith('vu1_') and name not in programs:
            os.unlink(os.path.join(out, name))
    for name in programs:
        if not same_bytes(os.path.join(generated, name), os.path.join(out, name)):
            shutil.copyfile(os.path.join(generated, name), os.path.join(out, name))
    print(done.stdout.strip().splitlines()[-1], file=sys.stderr)
    print(out)


if __name__ == '__main__':
    main()

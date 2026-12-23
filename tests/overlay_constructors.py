#!/usr/bin/env python3
"""Translate the static constructors an overlay keeps behind its data."""
from pathlib import Path
import argparse
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--recompiler", type=Path, default=root / "build/tools/eerecomp")
args = parser.parse_args()

MAIN, BASE = 0x100000, 0x200000
TEXT, DATA, CTORS, TABLE, SIZE = 0x40, 0x80, 0x300, 0x320, 0x400
RETURN = (0x03e00008, 0)


def executable():
    data = bytearray(0x110)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, MAIN, 52, 0, 0, 52, 32, 1, 40, 0, 0)
    struct.pack_into('<8I', data, 52, 1, 0x100, MAIN, 0, 16, 16, 7, 4)
    struct.pack_into('<4I', data, 0x100, *RETURN, 0, 0)
    return data


def overlay(targets):
    data = bytearray(SIZE)
    struct.pack_into('<4s7I', data, 0, b'MWo3', 1, BASE, DATA - TEXT, SIZE - DATA, 0, BASE + TABLE, BASE + TABLE + 4 * len(targets))
    struct.pack_into('<2I', data, TEXT, *RETURN)
    # data that decodes as code, which nothing may translate
    struct.pack_into('<2I', data, DATA, *RETURN)
    for at in (CTORS, CTORS + 0x10):
        struct.pack_into('<3I', data, at, 0x24020001, *RETURN)
    struct.pack_into('<%dI' % len(targets), data, TABLE, *targets)
    return data


with tempfile.TemporaryDirectory(prefix='ps2-overlay-ctor-test-') as temp:
    work = Path(temp)
    (work / 'input.elf').write_bytes(executable())
    # a pointer to the data and a seed there: neither makes it code
    (work / 'entries.txt').write_text('%08X_test:%x\n%08X_test:%x\n' % (BASE, TEXT, BASE, DATA))
    (work / 'overlays').mkdir()

    def check(targets, instructions, why):
        (work / 'overlays' / ('%08X_test.bin' % BASE)).write_bytes(overlay(targets))
        result = subprocess.run([str(args.recompiler.resolve()), str(work / 'input.elf'), '--entries', str(work / 'entries.txt'),
                                 '--overlays', str(work / 'overlays'), '--out', str(work / 'generated')], check=True, capture_output=True, text=True)
        assert f'captured, code {instructions} instructions' in result.stdout, (why, result.stdout)

    check([], 2, 'an overlay without constructors has only its code section')
    check([BASE + CTORS, BASE + CTORS + 0x10], 2 + 6, 'both constructors are translated, the data before them is not')
    check([BASE + CTORS, 0], 2 + 3, 'an empty slot of the table is skipped')
    check([BASE + CTORS, 0x12345678], 2, 'a table that points outside the overlay is left alone')
print('Overlay constructor regression passed')

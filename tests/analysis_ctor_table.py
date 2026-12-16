#!/usr/bin/env python3
"""Find the functions a constructor table lists past the end of the reachable code."""
from pathlib import Path
import argparse
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--recompiler", type=Path, default=root / "build/tools/eerecomp")
args = parser.parse_args()

BASE, TABLE, FUNCS, COUNT = 0x100000, 0x100200, 0x100100, 8
SIZE = TABLE - BASE + 4 * (COUNT + 1)


def image(count=COUNT, loaded=TABLE, broken=None, falling=False):
    """A stripped executable in one RWX segment, as GTA: San Andreas is: the entry loads the table's address and
    returns; the functions the table lists sit after it, where no call reaches them."""
    data = bytearray(0x100 + SIZE)
    data[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', data, 16, 2, 8, 1, BASE, 52, 0, 0, 52, 32, 1, 40, 0, 0)
    struct.pack_into('<8I', data, 52, 1, 0x100, BASE, 0, SIZE, SIZE, 7, 4)
    # lui a0,hi(loaded); addiu a0,a0,lo(loaded); jr ra; nop
    struct.pack_into('<4I', data, 0x100, 0x3c040000 | (loaded >> 16), 0x24840000 | (loaded & 0xFFFF), 0x03e00008, 0)
    for i in range(COUNT):
        # addiu v0,zero,i; jr ra; nop
        struct.pack_into('<3I', data, 0x100 + FUNCS - BASE + 16 * i, 0x24020000 | i, 0x03e00008, 0)
    if broken is not None:
        struct.pack_into('<I', data, 0x100 + FUNCS - BASE + 16 * broken, 1)
    order = list(range(count))
    if falling:
        order[2], order[3] = order[3], order[2]
    for slot, i in enumerate(order):
        struct.pack_into('<I', data, 0x100 + TABLE - BASE + 4 * slot, FUNCS + 16 * i)
    return data


with tempfile.TemporaryDirectory(prefix='ps2-ctor-table-test-') as temp:
    work = Path(temp)

    def check(data, instructions, tables, why):
        (work / 'input.elf').write_bytes(data)
        result = subprocess.run([str(args.recompiler.resolve()), str(work / 'input.elf'), '--out', str(work / 'generated')],
                                check=True, capture_output=True, text=True)
        expected = f'code {instructions} instructions'
        assert expected in result.stdout and f'pointer tables {tables}' in result.stdout, (why, result.stdout)

    check(image(), 4 + 3 * COUNT, 1, 'a loaded table of rising pointers is taken whole')
    check(image(count=COUNT - 1), 4, 0, 'seven pointers are too few to call a table')
    check(image(loaded=TABLE + 0x100), 4, 0, 'a table no code loads is left alone')
    check(image(broken=5), 4, 0, 'a table with a target that is not code is left alone')
    check(image(falling=True), 4, 0, 'pointers that do not rise are not a constructor table')
print('Constructor table discovery regression passed')

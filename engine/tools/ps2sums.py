#!/usr/bin/env python3
"""Write the sums of the PS2 program's code into its own table.

usage: ps2sums.py SONICADV.ELF

engine/ps2/report.c holds ps2_code_table in .data: two words of magic, the
code's first address and its end (etext), a count, and room for the sums.
This step finds the table by its magic in the stripped ELF, sums each whole
1 KB block from the first address to the end as the console does (each word
little-endian, the sum rotated left by 5 and xored with it), and writes the
count and the sums in place. The console compares its code with them at its
start, so a write over the code before main shows, and mends it from the
file (report.c's ps2_code_mend)."""
import struct
import sys
from pathlib import Path

MAGIC = struct.pack('<2I', 0x31415305, 0x6d757303)
BLOCK = 1024
MOST = 3072


def fail(why):
    sys.exit(f'ps2sums: {why}')


def main():
    if len(sys.argv) != 2:
        fail(__doc__.splitlines()[2])
    path = Path(sys.argv[1])
    elf = bytearray(path.read_bytes())
    if elf[:4] != b'\x7fELF' or elf[4] != 1 or elf[5] != 1:
        fail(f'{path} is no 32-bit little-endian ELF')
    phoff, = struct.unpack_from('<I', elf, 28)
    phentsize, phnum = struct.unpack_from('<2H', elf, 42)
    loads = []
    for p in range(phnum):
        kind, offset, vaddr, _, filesz = struct.unpack_from('<5I', elf, phoff + p * phentsize)
        if kind == 1:
            loads.append((vaddr, offset, filesz))

    def file_at(address, size):
        for vaddr, offset, filesz in loads:
            if vaddr <= address and address + size <= vaddr + filesz:
                return offset + (address - vaddr)
        fail(f'no loaded segment holds {address:#x}..{address + size:#x}')

    where = elf.find(MAGIC)
    if where < 0 or elf.find(MAGIC, where + 1) >= 0:
        fail(f'{path} holds {"no" if where < 0 else "more than one"} table of the code\'s sums')
    first, last, count = struct.unpack_from('<3I', elf, where + 8)
    blocks = (last - first) // BLOCK
    if blocks > MOST:
        fail(f'the code runs {blocks} blocks, past the table\'s {MOST}: raise CODE_MOST in report.c and MOST here')
    sums = []
    for b in range(blocks):
        at = file_at(first + b * BLOCK, BLOCK)
        s = 0
        for (word,) in struct.iter_unpack('<I', elf[at:at + BLOCK]):
            s = (((s << 5) | (s >> 27)) & 0xffffffff) ^ word
        sums.append(s)
    struct.pack_into(f'<I{blocks}I', elf, where + 16, blocks, *sums)
    path.write_bytes(elf)


if __name__ == '__main__':
    main()

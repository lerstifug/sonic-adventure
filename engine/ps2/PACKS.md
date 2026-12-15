# The PS2's packs

The PS2 reads most of its files from three packs, each a large file opened
once at the start and kept open:

| Pack          | Holds                                                        | Packed by LZ4 |
|---------------|--------------------------------------------------------------|---------------|
| `SA1DISC.PAK` | the disc's files, but its streams                            | no            |
| `SA1DATA.PAK` | the textures (`textures/`, `textures.bin`, `textures.pak`) and the sound banks (`sound/`) made for the PS2 | the TIM2s, where it saves an eighth or more |
| `SA1PROG.PAK` | the build's programs (`programs/`)                           | yes           |

The streams stay files of their own: the music and the voices (the disc's
`.ADX` and `.AFS`) and the movies (`movies/`). Each is one open and then reads
straight on to its end, which a pack would do no better.

## Why

Each of the places the PS2 boots from charges for each file and each read
more than for the bytes:

| Where              | What costs                                                     |
|--------------------|----------------------------------------------------------------|
| MMCE               | some 3 ms a call to the card, 30 ms an open, about 1.1 MB/s; 7 files open at most |
| USB, FAT32 or exFAT| the PS2's USB 1.1, about 1 MB/s; a FAT folder of 2,000 names is slow to search |
| MX4SIO             | each call's cost, a few MB/s                                   |
| HDD, exFAT         | little: LZ4 must keep up with it, and does                     |
| the network (PS2Link) | each call a round trip                                      |
| CD-R or DVD-R      | each seek, 100 to 200 ms: the bytes must lie in the order they're read |

So a pack opens once, finds each file in its table in memory, reads each file
at one call straight into its place, lays the files in the order the game
first reads them, and packs what packs well. From the MMCE, story section 4's
load to Station Square went from 51.4 s with loose files read 1 KB at a call
to 25.6 s with loose files read whole; the packs take the opens and the
packed bytes off that.

## The layout

`engine/native/pack.h` holds it. A pack is a head, a table of entries sorted
by id, and then each entry's bytes from the start of a sector of 2048 bytes,
as a disc lays them and as FILEXIO's DMA takes them whole.

An entry is a path, upper case, with `/`: `SONICADV/ADV00.PRS`,
`TEXTURES/ADVSS01.TM2`, `PROGRAMS/ADV00.BIN`. Its id is FNV-1a of the path, and
the tool stops where two paths share one. A folder is an entry too, so that
the game's change of folder finds it with no loose folder there.

An entry packed by LZ4 is its blocks' count, each block's size, and the
blocks, each of 64 KB of the file, each its own. A reader decodes a block at
a time into its place, with a buffer of 128 KB for the packed bytes: no
memory the size of the file but the file's own. A block that doesn't pack
lies as it is. The data's pack packs only the TIM2s: the rest the console
reads as streams, which a packed entry of 1 MB or less still serves, decoded
whole into memory first.

The game's thread and the sound's both read the data's pack, so each read's
seek and read go together under the pack's semaphore.

Each TIM2 has a second entry, `NAME.TM2.NOMIPS`, the TIM2 without its
pictures' mip levels as `compact_without_mips` (`engine/ps2/tim2.h`) lays it.
Where the heap is short, or the stage keeps it lean, the console reads that
entry alone.

## Building them

`engine/tools/pack.cpp` writes a pack:

    pack OUT [-z | -Z .EXT,...] [-m] [-x .EXT,...] [-n PART]... [-o ORDER]... DIR[=PREFIX]... FILE[=PATH]...

`make ps2` makes all three in `build/engine/ps2/game/`: the disc's from
`orig/`, which changes only with the disc, the data's where the textures or
the sound change, and the programs' with each program. Every packed block is
decoded again and compared as the tool writes it.

`engine/ps2/pack_order.txt` gives the order: the paths a run's trace read
first, as `trace 1`'s `file` lines name them, then the rest by path.

## Reading them

`engine/ps2/pack.c`. The disc's pack and the data's lie in the folder the
game runs in; the programs' lies where `native_program_folder` says, so that
a run PS2Link starts takes the build's own programs from the host.

* `gdfs.c`'s opens take the disc's pack first, then a loose file, as the
  streams are.
* The textures, their lists and index, and the sound banks take the data's
  pack first, then a loose file.
* A program comes from the programs' pack, decoded as it streams into its
  place, its names after it.

The settings' `loose 1` reads the loose files and leaves the packs shut,
which a run over the network uses to try a file without packing it.

# Building and running the PS2 port

This guide takes you from a fresh checkout to *Sonic Adventure* running on a
PlayStation 2 or in PCSX2. The PS2 port is a work in progress. It runs the
Japanese release's game code on the Emotion Engine, draws through the GS and
VU1, and plays sound through the SPU2.

## What you need

- **The Japanese disc, version 1.007 (`HDR-0001`).** The repository holds
  none of the game's files. The engine ports, the PS2 port among them, are
  built and tested from the Japanese release only.
- **Linux on x86-64, or Windows with WSL2.** The build was written and tested
  on Ubuntu under WSL2. On macOS, the steps below may work with ps2dev's macOS
  package, but nobody has tested them.
- **At least 10 GB of free disk space**, and about as much again under
  WSL, where the build script keeps a copy of the tree. The disc's files take
  2.3 GB, the build's objects and outputs 4 GB, and the finished game
  folder about 2 GB.
- **For a real console:** a way to launch an ELF, such as wLaunchELF started
  from FreeMcBoot, OpenTuna or PS2BBL, and one of the drives under
  [Running on a console](#running-on-a-console).

## 1. Install the host's tools

On Ubuntu or Debian:

```sh
sudo apt update
sudo apt install build-essential python3 git rsync curl
```

The build compiles its own host tools with `g++` (C++17) and runs its
scripts with `python3` (3.9 or later). `rsync` is only needed for the WSL
script in step 5.

## 2. Install ps2dev

The build uses [ps2dev](https://github.com/ps2dev/ps2dev): the EE's GCC
(`mips64r5900el-ps2-elf-gcc`), the IOP's GCC, the VU assembler (`dvp-as`),
ps2sdk and gsKit. The quickest way to get them is ps2dev's prebuilt package,
from its [`latest` release](https://github.com/ps2dev/ps2dev/releases/tag/latest):

```sh
cd ~
curl -LO https://github.com/ps2dev/ps2dev/releases/download/latest/ps2dev-ubuntu-latest.tar.gz
tar xzf ps2dev-ubuntu-latest.tar.gz      # makes ~/ps2dev
```

For ARM Linux, take `ps2dev-ubuntu-24.04-arm.tar.gz` instead. You can also
build ps2dev from source by following its own README. Either way, add this to
your `~/.bashrc` and open a new shell:

```sh
export PS2DEV=$HOME/ps2dev
export PS2SDK=$PS2DEV/ps2sdk
export GSKIT=$PS2DEV/gsKit
export PATH=$PATH:$PS2DEV/bin:$PS2DEV/ee/bin:$PS2DEV/iop/bin:$PS2DEV/dvp/bin:$PS2SDK/bin
```

The build looks for ps2dev at `PS2DEV`, or at `~/ps2dev` when that isn't
set. Check that it has everything the build uses:

```sh
mips64r5900el-ps2-elf-gcc --version                       # the EE's GCC
ls $PS2DEV/dvp/bin/dvp-as                                 # the VU assembler
ls $GSKIT/lib/libgskit.a $GSKIT/lib/libdmakit.a           # gsKit
ls $PS2SDK/iop/irx/{mmceman,mx4sio_bd,usbmass_bd,bdmfs_fatfs,audsrv}.irx
```

The port has been built with the EE's GCC 15.2. The IOP modules for the MMCE
and the MX4SIO only come with a recent ps2sdk, so an old ps2dev install won't
do.

## 3. Get the source

```sh
git clone https://github.com/lerstifug/sonic-adventure.git
cd sonic-adventure
git checkout psp
```

The PS2 port lives on the `psp` branch.

## 4. Put your disc in `orig/`

Put the disc's `.gdi` and its tracks in `orig/`. The first build extracts the
disc's files from them and checks each one against `config/jp/SHA256SUMS`.
You can also put the disc's files there already extracted, keeping their
paths: `orig/1ST_READ.BIN`, `orig/SONICADV/...`. The top-level
[README](../../README.md#build) says more about `orig/`.

## 5. Build

On Linux, from the checkout:

```sh
make -j$(nproc) ps2
```

On Windows, keep the checkout on a Windows drive and build from WSL with the
helper script. It copies the sources to WSL's own filesystem, which makes
the build much faster than building on `/mnt/`. The finished game still
lands in the Windows tree, where PCSX2 can reach it:

```sh
cd /mnt/c/path/to/sonic-adventure
sh engine/tools/ps2wsl.sh
```

The first build takes a while. It extracts the disc, generates sources from
it, compiles the game for the EE, converts every texture to TIM2, converts
the sound banks to VAG, splits the movies and writes the packs. Later builds
only redo what changed. The script's first run copies `orig/` to WSL once.
Run `sh engine/tools/ps2wsl.sh --full` to copy it again, for example after
you change the disc.

The game ends up in `build/engine/ps2/game/`:

| File or folder   | What it is |
|------------------|------------|
| `SONICADV.ELF`   | the program |
| `names.bin`      | the build's symbol names, for crash reports |
| `SA1DISC.PAK`    | the disc's files, without the streams ([PACKS.md](PACKS.md)) |
| `SA1DATA.PAK`    | the textures and sound banks converted for the PS2 |
| `SA1PROG.PAK`    | the game's stage and event programs |
| `movies/`        | the movies, as MPEG-1 video and ADX sound |
| `programs/`, `textures/`, `sound/`, `textures.bin`, `textures.pak` | loose copies of what the packs hold, used with the `loose 1` setting |

## 6. Add the music and voices

The music (`.ADX`) and the voices (`.AFS`) stream straight from their own
files, so they stay out of the packs, and the build doesn't copy them. Copy
them from the disc into `disc/SONICADV/` in the game folder:

```sh
mkdir -p build/engine/ps2/game/disc/SONICADV
cp orig/SONICADV/*.ADX orig/SONICADV/*.AFS build/engine/ps2/game/disc/SONICADV/
```

This is about 560 MB. Without it, the game has no music and no voices.

## 7. Settings

The game reads `settings.txt` from its folder, if one is there. It has one
setting per line, written as the name, a space and the value. To start with:

```
models 1
fps 30
```

| Setting       | Does |
|---------------|------|
| `models 1`    | draws the game's models by the PS2's own path, which is much faster. It is off by default while it comes in, stage by stage |
| `fps 30`      | holds the game at 30 frames a second, the pace the PS2 keeps up with |
| `video 480i`  | interlaced output, for a TV that can't show 480p. The default is 480p |
| `deflicker 0` | turns off 480i's flicker filter |
| `music 0`     | leaves out the music and voices |
| `sound 0`     | turns all sound off |
| `loose 1`     | reads the loose folders instead of the packs |
| `story C S`   | starts character C's story at section S: `story 0 4` starts Sonic's story at section 4 |
| `stage N`, `act N` | starts in a stage and act, once the opening ends |
| `trace 1`     | logs each file the game opens and each program it loads |
| `vsyncs N`    | ends the run after N vsyncs and writes a report |

The game writes `log.txt` and saves to `card.bin`, both in its folder. The
comment at the top of [main.c](main.c) lists every setting.

## Running in PCSX2

1. In PCSX2, open **Settings → Advanced** and turn on **Enable Host
   Filesystem**. The game reads its files through `host:`, from the folder
   that holds the ELF.
2. Set up a BIOS as usual.
3. Start `build/engine/ps2/game/SONICADV.ELF` with **System → Start File**,
   or from a command line:

   ```
   pcsx2-qt -fastboot -elf "C:\path\to\sonic-adventure\build\engine\ps2\game\SONICADV.ELF"
   ```

## Running on a console

The program finds its files beside itself, on the drive it was started from.
Copy these from `build/engine/ps2/game/` into a folder on the drive,
`SA1/` for example:

```
SA1/
  SONICADV.ELF
  names.bin
  SA1DISC.PAK
  SA1DATA.PAK
  SA1PROG.PAK
  movies/
  disc/SONICADV/   (the .ADX and .AFS files from step 6)
  settings.txt     (optional)
```

The packs are the whole game, so the loose `programs/`, `textures/` and
`sound/` folders aren't needed. Then start `SONICADV.ELF` from your launcher.
The program loads its own drivers for the drive its path names:

| Drive | Its path | Notes |
|-------|----------|-------|
| USB drive, FAT32 or exFAT | `mass0:/SA1/SONICADV.ELF` | the PS2's USB 1.1 reads about 1 MB/s |
| SD card on an MX4SIO adapter in a memory card slot, FAT32 or exFAT | `mass0:/SA1/SONICADV.ELF` | the program tries USB first, then the MX4SIO |
| SD card in a memory card emulator (SD2PSX, MemCard PRO 2) | `mmce0:/SA1/SONICADV.ELF` for slot 1, `mmce1:` for slot 2 | |
| PS2Link, over Ethernet | `host:SONICADV.ELF` | see below |

The internal HDD and burned CDs or DVDs aren't supported yet.

The folder takes about 1.7 GB. FAT32's 4 GB limit on a file is no problem:
the largest, `SA1DATA.PAK`, is about 620 MB.

### Over the network with PS2Link

With PS2Link running on the console and ps2client on the computer, serve the
game folder and start the program from it:

```sh
cd build/engine/ps2/game
ps2client -h CONSOLE_IP execee host:SONICADV.ELF
```

Everything then reads over the network, which is good for debugging but slow
to load. To read the game's files from a drive and only the program from the
computer, name the drive's copy as a second argument:

```sh
ps2client -h CONSOLE_IP execee host:SONICADV.ELF mmce0:/SA1/SONICADV.ELF
```

`settings.txt` and `log.txt` then stay on the computer. `ps2client -h
CONSOLE_IP reset` resets the console back to PS2Link.

## When something goes wrong

- **`no EE compiler there; PS2DEV, from the environment, names ps2dev's
  toolchain`**: `PS2DEV` doesn't point at ps2dev (step 2).
- **The build stops about `orig/`**: the disc's files are missing or don't
  match a supported release (step 4). The ports build only the Japanese
  release.
- **`no disc: the folder disc, beside the program, holds the disc's
  files`**: the game found neither `SA1DISC.PAK` nor a `disc/` folder beside
  it. In PCSX2, check that the host filesystem is on.
- **`the drive holding ... didn't mount`**: the launcher's path doesn't name
  a drive the program can reach. Start it from `mass` or `mmce`, as in the
  table above.
- **The game freezes or shows a crash report**: send `log.txt` from the
  game's folder with your report. The report names the crash's function,
  using `names.bin`.

[RENDERER.md](RENDERER.md), [TEXTURES.md](TEXTURES.md),
[SOUND.md](SOUND.md), [PACKS.md](PACKS.md) and [SPEED.md](SPEED.md) describe
how each part of the port works.

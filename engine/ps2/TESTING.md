# Testing on a console

Two builds of the same code, for a console's drive. Both come from `make
ps2`; the second sets `PS2_EXACT=1`.

| Folder | Build | What it's for |
|--------|-------|---------------|
| `SA1`  | normal floats | the speed: the EE's own add, subtract, multiply and divide |
| `SA1X` | exact floats  | the play: the game's float answers are the SH-4's, bit for bit |

After both builds, the two folders are made in `build/ps2-test/`: each
program's three files from its build's game folder, and the rest, the same
in both, linked from `build/engine/ps2/game/`, with the music's and voices'
streams alone from `disc/SONICADV/`.

Copy either folder to the drive whole, as in [BUILDING.md](BUILDING.md),
and start its `SONICADV.ELF` from `mass0:/SA1X/` or `mmce0:/SA1X/`. They
hold the same data packs, movies and music; the program, `names.bin` and
`SA1PROG.PAK` differ.

Each folder's `settings.txt` holds only `models 1` and `fps 30`. Add
`trace 1` for a `log.txt` worth sending back: it logs each picture's timing
every few seconds, and the player's place twice a second.

## What each should show

**The normal build plays like the Dreamcast only in PCSX2.** The EE's float
unit rounds differently from the SH-4 in about a quarter of its adds and
subtracts and nearly half its divides, and PCSX2 doesn't reproduce the
console's differences bit for bit. In PCSX2 the walks and the live pad steer
as the exact build does. On a console, on 2026-12-16:

- held up or down, the player veered to the right
- the collision jittered on smooth floors, and some ramps had none
- a scripted walk up Emerald Coast's beach left the PCSX2 path in its first
  second and stuck at a wall

**The exact build should play like the Dreamcast on both.** On 2026-12-15 it
played all twelve of the title's recorded demos through on a console, in
step with the Dreamcast's recordings, which needs the same steering and
collision. It costs EE time: its float routines took 42% of the EE in that
loop, and its pictures ran 85 to 150 ms where the normal build's run 35 to
45. So it's the one to judge the controls and collision by, not the speed.

If the exact build steers and collides right on the console where the normal
one doesn't, the next step is exact floats for the game's play alone, its
drawing keeping the EE's own: the same bits where they matter, most of the
speed kept.

## Known on the console

- **Textures warp near the camera**, as streaks across a floor polygon close
  to the view. PCSX2 doesn't show it, in either renderer. A change that moved
  each batch's u and v by whole repeats made it worse on the console and was
  taken back. See [RENDERER.md](RENDERER.md).
- **The 3D runs at about 22 pictures a second at 480p** in the Mystic Ruins
  event, against the 30 asked. See [SPEED.md](SPEED.md), "The console".
- **Movies play at full speed**: about 10 ms a picture of the EE's 33.

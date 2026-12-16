# The PS2 at 30 frames a second

A plan for drawing every stage and act at a steady 30 frames a second: a
picture in 33.3 ms or less of the EE. Each step is measured and checked
before the next one starts. 60 frames a second waits until every place holds
30.

The target is PCSX2 first, where the measurements are made. A console, whose
EE misses its caches as PCSX2's doesn't, comes after: each place's margin
under 33 ms then, and step 7, are what it takes.

The renderer it changes is in `RENDERER.md`, the textures and the heap's room
in `TEXTURES.md`.

## Where the time goes

Measured in PCSX2, with the sampling profiler (`sample 1`), the sweep of every
stage and act, and switches that leave the land out (`skip 1`) or every model
(`skip 2`), on the `ps2-newrender` branch.

| | A picture | Without the land | Without any model |
|---|---|---|---|
| Emerald Coast, act 1 | 45 ms | 21 to 25 ms | 17 to 20 ms |
| Sky Deck, act 3 | 73 to 78 ms | 37 to 41 ms | under 33 ms |
| Mystic Ruins, act 1 | 88 ms | 23 ms | |

- **The land is the most of it.** Leaving it out saves 22 ms of Emerald
  Coast's picture, 37 of Sky Deck's and 65 of Mystic Ruins's.
- **Most of that is the near plane.** A stage's land models are large, and
  their balls cross the near plane in front of the eye, so the model path
  tests every strip of theirs against the sides, and the EE cuts the
  triangles across and draws them itself, a state of the GS's for each run.
  Of the land's cost in Emerald Coast, the model path's own work is a
  quarter, the EE's cutting and drawing near a third, and the batches'
  heads and states an eighth.
- **The bookkeeping is the smaller part.** A replay of a land model's batches,
  which skips its materials and meshsets, saved 0 to 3%: few land models lie
  within every side.
- **VU1's clipping is the lever.** A prototype that lets VU1's CLIP leave out
  the triangles past a side, and sends the cache's batches across a side to
  VU1 whole, took Emerald Coast to 33 ms (the frame's), Sky Deck to 59 to
  65 ms and Mystic Ruins to 64 ms. It leaves out what it should cut, so the
  ground nearest the eye shows holes.
- **The floor is 8 to 28 ms.** The game's own logic, the sound and the
  pictures' other draws, with no model drawn: the EE's busy time a picture,
  its time less the wait the game paces by (the log's "paced"). 12 ms in
  Emerald Coast, 21 in Sky Deck's third act, 28 in Chaos 0.
- **The heap bounds the caches.** In Mystic Ruins the model cache refuses
  6,700 meshsets in 60 pictures for want of room, and they go by the strips'
  path each picture.

## Can every place reach 30?

The EE's busy time a picture, in ms, at 30 frames a second, by run of 1,500
vsyncs with no input: as it is, with no land (`skip 1`), with no model
(`skip 2`), and with the prototype's CLIP (`vuclip 1`). The land is the first
less the second; the objects, the second less the third. After step 1 is the
prototype's time; the steps after it are estimates: steps 2 and 3 take 35%
off the models' time (the batches' heads and states, and the EE's corners,
by the profile), and step 4 leaves the land 3 ms and a tenth of its time.

| | Now | Floor | Objects | Land | After 1 | After 1 to 3 | After 1 to 4 |
|---|---|---|---|---|---|---|---|
| Emerald Coast, act 1 | 44.5 | 11.8 | 13.5 | 19.2 | 32.5 | 25.3 | 24.3 |
| Emerald Coast, act 2 | 18.8 | 7.8 | 7.6 | 3.4 | 16.0 | 13.1 | 13.1 |
| Windy Valley, act 1 | 40.2 | 14.1 | 16.8 | 9.3 | 33.0 | 26.4 | 26.4 |
| Speed Highway, act 1 | 21.3 | 8.6 | 7.2 | 5.5 | 16.0 | 13.4 | 13.4 |
| Red Mountain, act 1 | 56.4 | 14.3 | 20.1 | 22.0 | 37.9 | 29.6 | 29.6 |
| Sky Deck, act 3 | 72.8 | 21.1 | 24.0 | 27.7 | 61.7 | 47.5 | 41.4 |
| Ice Cap, act 1 | 59.0 | 18.3 | 20.7 | 20.0 | 46.4 | 36.6 | 35.5 |
| Chaos 0 | 59.3 | 28.4 | 14.0 | 16.9 | 46.1 | 39.9 | 39.9 |
| Station Square, act 2 | 49.3 | 7.0* | 7.0 | 35.2 | 26.1 | 19.4 | 15.8 |
| Mystic Ruins, act 1 | 82.2 | 13.8* | 13.8 | 54.5 | 62.4 | 45.4 | 29.3 |

\* The adventure fields' floor doesn't measure (their pacing isn't the
stages'); half their time with no land stands in.

- **Steps 1 to 4 bring seven of the ten under 33 ms**, Red Mountain's first
  act at 30 the nearest. Mystic Ruins takes step 4: its land fills the cache's
  room, and the cache refuses most of it.
- **Three stay over: Sky Deck's third act, Ice Cap's first and Chaos 0.**
  Each needs its floor lower and its objects cheaper, steps 5 and 6.
- **VU1 keeps up.** Its program took 219 cycles a corner, 24 more to unpack
  a packed one: 40,000 corners in a picture at 30 a second. Scheduled (step
  7), 56 and 7: 150,000. Sky Deck's third act, the most, sends 23,000. The
  cut adds to that for the few triangles across a side.
- **What's in a floor.** Profiled with no model, Chaos 0's 28 ms are the
  game's own logic for 40%; the C library and software floats for 25%, of
  which the engine's motions in doubles (`pose_of`, `blend_transform`,
  `affine_inverse`, which slerp by `acos` and `sin`) near 9%; the raster's
  draws of what isn't a model (its scene's sort of blended triangles) 16%;
  the Dreamcast's FTRV in software (`sa_ftrv`) 8%; Ninja's matrix stack
  (`njPushMatrix`, `njRotateXYZ`, `njInvertMatrix`) near 8%; and the sound 5%.
  Sky Deck's 21 ms are the game's for 55%, `sa_ftrv` 11%.
- **PCSX2 isn't the PS2.** PCSX2 times the EE without its caches' misses; a
  console runs the same code slower, by an amount these measurements can't
  give. The plan aims at PCSX2 first. On a console each place needs a margin
  under 33 ms, which steps 5 to 7 are for.

## The steps

### 0. A baseline and its checks

- Ten places that stand for the rest, by the sweep's slowest and the stages'
  kinds: Emerald Coast's acts 1 and 2, Windy Valley's act 1, Speed Highway's
  act 1, Red Mountain's act 1, Sky Deck's act 3, Ice Cap's act 1, Chaos 0,
  Station Square's act 2, and Mystic Ruins's act 1.
- For each, a run of 1,500 vsyncs with no input, and with the recorded tape
  where one exists: its pictures' times, the EE's share by part (sampling),
  and a screenshot at a fixed vsync.
- A step passes where every place's screenshot matches the baseline's, the
  sweep of every stage and act runs as before, and its timing table is
  written beside the baseline's.

**The baseline**, taken on the `ps2-newrender` branch, which draws as `ps2`
does (its CLIP test leaves out nothing while `vuclip` is 0). Its runs, shots
and profiles are in `build/ps2-speed/baseline`, and the scripts that take a
step's in `build/ps2-speed/tools`: `baseline.ps1 -Tag NAME` runs the ten
places and the tape, `sweep.ps1` every stage and act. Busy is the EE's time a
picture less the pacing wait, averaged over the windows after the first; the
shares are of the profiled run's samples, idle among them.

| | Busy | Most | Walk | VU1's batches | Their triangles | Cached corners | EE's corners | EE's cut | Game | Raster | Model path | Libc | Sound | Idle |
|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|
| Emerald Coast, act 1 | 45.0 | 45.5 | 24.5 | 796 | 14,466 | 11,329 | 2,919 | 162 | 15% | 28% | 22% | 11% | 3% | 14% |
| Emerald Coast, act 2 | 20.3 | 20.3 | 9.0 | 392 | 7,072 | 4,974 | 1,534 | 48 | 14% | 13% | 10% | 8% | 3% | 46% |
| Windy Valley, act 1 | 41.8 | 41.9 | 19.7 | 897 | 14,965 | 12,230 | 2,533 | 94 | 21% | 24% | 19% | 11% | 3% | 15% |
| Speed Highway, act 1 | 21.9 | 21.9 | 9.9 | 356 | 5,317 | 3,085 | 1,638 | 87 | 14% | 16% | 11% | 7% | 3% | 43% |
| Red Mountain, act 1 | 57.0 | 57.4 | 34.2 | 814 | 12,768 | 9,560 | 3,049 | 317 | 13% | 28% | 19% | 16% | 5% | 15% |
| Sky Deck, act 3 | 75.2 | 78.0 | 42.4 | 2,275 | 26,289 | 16,433 | 5,676 | 181 | 17% | 29% | 24% | 13% | 3% | 9% |
| Ice Cap, act 1 | 59.6 | 59.7 | 26.2 | 1,367 | 12,499 | 2,642 | 5,130 | 135 | 16% | 31% | 25% | 9% | 4% | 11% |
| Chaos 0 | 59.5 | 64.1 | 21.5 | 1,488 | 5,374 | 2,702 | 1,041 | 199 | 18% | 29% | 14% | 15% | 4% | 16% |
| Station Square, act 2 | 51.5 | 51.5 | 35.0 | 842 | 6,799 | 5,914 | 836 | 452 | 13% | 36% | 18% | 11% | 3% | 14% |
| Mystic Ruins, act 1 | 83.5 | 83.8 | 66.7 | 1,056 | 15,280 | 8,347 | 6,630 | 722 | 11% | 31% | 28% | 12% | 3% | 11% |

Times are ms a picture; the counts, a picture's, from the raster's last
report. The sweep's 81 runs all ran to their end, but for stage 0, the
practice stage, whose files the disc lacks.

### 1. Clipping on VU1

The prototype's test, finished: VU1 cuts each triangle across a side and
draws the parts, where it now leaves the triangle out.

- **The test**, as the prototype has it: each corner's pixels before the
  divide, against the reach's sides (5 half-frames, inside the GS's 4,096
  pixels), and its depth against the near plane, by CLIP; a triangle any of
  whose three corners lies past one takes the ADC bit, as a culled one does.
- **The cut**: each such triangle not past one side whole is listed as the
  strip goes, its three corners' view-space points, u and v, and colors kept
  beside it; after the strip's XGKICK, each listed triangle is cut against
  the sides it crosses (Sutherland-Hodgman, in view space), its new corners
  projected, lit by their colors' mix, and fogged by their depths, and sent
  as a fan of its own.
- **Room**: a batch's buffer holds the head and 80 corners' three qwords, and
  96 qwords spare: the list and the fans go there, and a batch whose cut
  triangles pass that room is made smaller by the cache. 
- **The EE**: the cache's batches across a side go to VU1 whole, with no
  strip's box tested; the EE's own corners (the strips' path) go to VU1 by
  the same program.
- **Passes** where the ground nearest the eye shows no hole and no crack,
  and the places run near the prototype's times.

**Done.** `model.vsm`'s `model_clip`, as above, and the default (`vuclip 1`;
`vuclip 0` tests and cuts on the EE, as before). The head grows to 18 qwords:
qword 14's z holds the near plane's depth (1), 15 the CLIP's constants, 16 a
fan's GIF tag, which the clip fills in, and 17 the strip's, which the corners
follow. Past a buffer's 80 corners lie a tag of nothing, a ring of the last
three corners' view-space data, two polygons' room for the cut, and 36 qwords
of fans, which go to the GS as they fill and after the strip. Every shot of
the ten places and of the tape draws as the baseline's, the ground nearest
the eye whole, and the sweep's 81 runs all run to their end as before.

| | Baseline | Step 1 | | Walk | | EE's cut |
|---|---|---|---|---|---|---|
| Emerald Coast, act 1 | 45.0 | 32.6 | −12.4 | 24.5 | 13.8 | 162 to 0 |
| Emerald Coast, act 2 | 20.3 | 16.8 | −3.5 | 9.0 | 5.8 | 48 to 0 |
| Windy Valley, act 1 | 41.8 | 34.6 | −7.2 | 19.7 | 14.3 | 94 to 0 |
| Speed Highway, act 1 | 21.9 | 16.7 | −5.2 | 9.9 | 5.1 | 87 to 0 |
| Red Mountain, act 1 | 57.0 | 38.4 | −18.6 | 34.2 | 14.6 | 317 to 0 |
| Sky Deck, act 3 | 75.2 | 64.3 | −10.9 | 42.4 | 31.4 | 181 to 3 |
| Ice Cap, act 1 | 59.6 | 46.6 | −13.0 | 26.2 | 14.4 | 135 to 0 |
| Chaos 0 | 59.5 | 46.2 | −13.3 | 21.5 | 9.9 | 199 to 12 |
| Station Square, act 2 | 51.5 | 27.6 | −23.9 | 35.0 | 11.9 | 452 to 0 |
| Mystic Ruins, act 1 | 83.5 | 38.3 | −45.2 | 66.7 | 18.8 | 722 to 10 |

Mystic Ruins gains past the projection: with the cut on VU1, the cache's
batches across a side go whole, where before each picture's strips of them
went by the EE, and its corners on the EE fall from 6,630 to 892. Four of the
ten run under 33 ms; Emerald Coast's first act and Windy Valley's are a ms or
two over.

### 2. A model's terms once, on the EE

Each batch takes a head of 18 qwords: the matrix, the screen, the light, the
fog and the color's terms. The plan was to send a model's terms to VU1 once,
and each batch's material alone; but Sky Deck's third act draws 1,226 draws a
picture from 420 models, a batch or so a draw, and the sort moves the draws
apart, so no part of VU1's memory holds a model's terms for its draws. The EE
makes them once instead (done):

- `model_make` makes the words of the place, the screen and the fog again
  only where the place, the picture or the fog's density changed
  (`place_serial`).
- The shape's hash, each draw's test of a model's points for a motion that
  moved them, sums qwords by the MMI's `PADDW` where FNV-1a multiplied each
  word: 3% of Sky Deck's picture.
- `sceKernelGetSystemTimeLow`, which the walk calls twice a model, divided 64
  bits by libgcc's `__udivdi3`; it keeps microseconds and the cycles past
  them.
- The draws' sort compares one 64-bit key a record; `apply` and `room`
  return inline where nothing changes; `view_id` tests the view the last
  draw found first; `draw_of` keeps its last mip level; `models_ball` makes
  its planes once a screen; a cached meshset no batch of which crosses a side
  leaves its strips' marks alone; a deferred draw of the last's state joins
  its record.
- A meshset that changed three times went by the strips from then on; it
  comes back to the cache once it stands still for 60 draws. Ice Cap 26.5 ms
  to 25.1, Windy Valley 25.7 to 24.4.

Together, from the VU1 rewrite's baseline: Sky Deck 40.4 ms to 37.5, Chaos 0
31.6 to 30.6, Windy Valley 27.4 to 24.4, Ice Cap 27.5 to 24.9, Red Mountain
27.2 to 25.2, Mystic Ruins 25.0 to 23.2, Emerald Coast 23.2 to 21.3. Sky
Deck alone passes 33 ms: its floor (no model) is 17.7, its land 8.2 and its
objects 13.5 (`skip 1`, `skip 2`), the objects' all the walk's and the
raster's, a draw at a time, with no one part past 5% of the picture.

Then a part at a time, each exact: the tape's positions match, and play's
math keeps its bits (ENGINE.md#numbers).

- **The scene's blended triangles sorted by index.** `Scene::finish`'s stable
  sort moved the triangles themselves, a state and three corners each; it
  moves their indices now, by the same comparison. With `view_id`'s one
  test, below: 0.8 ms of Sky Deck's picture, 1.8 of Chaos 0's, 1.3 of Ice
  Cap's.
- **Answers kept by their argument's word.** FSRRA, FSQRT, `asinf` and
  `acosf` cost the EE hundreds of instructions each, FSRRA five of the
  console's multiplies, FSQRT 64-bit squares by the runtime's calls, `asinf`
  a software square root, and the game asks them of the same words picture
  after picture: a slot by the word's hash keeps each answer
  (`engine/numeric/fpu.c`, and the link's wraps of `asinf` and `acosf` in
  `engine/ps2/matrix.c`). 0.9 ms of Sky Deck's picture together.
- **The translation's C.** FCMP compares inline where every build agrees;
  `asm2c.py` knows FPSCR.SZ at each FMOV (`sz_flow`), so a move is its
  loads or stores alone, not a test of SZ; and the translation builds at
  -O2, as the rest of the host's C does, where it built at -O1.
- **Ninja's written-out matrices.** FIPR and FTRV summed inline;
  `njInvertMatrix` keeps the inverses it last made, by the words it
  inverted; a matrix moves by the EE's 128-bit loads and stores.
- **A draw's smaller work.** A color's channels round down without the C
  library's `floorf`; a REF past a REF opens no tag to close; the screen's
  corners build in place; a picture's blends sort by key; a meshset's terms
  are set member by member and the reach's slopes kept; a made texture is
  found inline; a blend run keeps its place, and an unchanged place is one
  test of its words; `view_id` tests a view's 18 words as one.
- **The sound and the clock.** A stream takes its next sample inline,
  decodes ADX a byte at a time, and mixes at the output's rate without its
  fraction; the clock keeps its count for its second, and the date for its
  count.
- **Tried and left out.** The translation's registers in C's locals, written
  back at each call and return: correct, and slower, as the float registers
  went by integer ones and `polygon_find_heights`, the most of the
  translation's time, spends it on its compares, not its registers. A
  shortcut of FSQRT's: its samples were another function's.

| | Before | After |
|---|---|---|
| Emerald Coast, act 1 | 21.3 | 18.3 |
| Emerald Coast, act 2 | 11.7 | 9.5 |
| Windy Valley, act 1 | 24.4 | 20.7 |
| Speed Highway, act 1 | 12.5 | 10.1 |
| Red Mountain, act 1 | 25.2 | 21.4 |
| Sky Deck, act 3 | 37.5 | 32.4 |
| Ice Cap, act 1 | 24.9 | 20.3 |
| Chaos 0 | 30.6 | 25.5 |
| Station Square, act 2 | 20.7 | 17.8 |
| Mystic Ruins, act 1 | 23.2 | 19.6 |

The EE's busy ms a picture, in PCSX2 (`build/ps2-speed/room` and
`build/ps2-speed/fsqrt`). Every place holds 30 frames a second there now,
Sky Deck's third act by 0.9 ms; a console, whose EE misses its caches,
needs more (step 7).

### 3. Every opaque meshset by the cache

With the cut on VU1, the EE makes no corner of an opaque model's.

- The meshsets with a highlight by their corners' own offsets, which the
  cache leaves out, and those an env map lights, go to VU1 too, the env
  map's u and v made there from the normal.
- The EE's strips' path stays for the blends' sort alone.
- **Passes** where `models_strip`, `models_corner` and the EE's draw
  (`send_draw`) fall to a few percent.

### 4. The land built ahead of time

The original idea, now worth its cost: each stage's land as the build makes
it, as its textures are.

- A tool reads each stage's land, its models and their materials, and writes
  a pack for VU1: each chunk's corners packed as the cache packs them, its
  strips joined by material, its ball, and its materials' states.
- The stage reads its packs as it reads its TIM2 files, and the land's draw
  becomes a ball's test and a REF a chunk. The land's moving parts, and any
  model the game changes, stay with the cache.
- The heap's room the cache took for the land goes back to it: Mystic Ruins
  and Sky Deck take the most.
- **Passes** where every stage's land draws as before, and the heavy places
  hold 33 ms.

### 5. The floor

For Chaos 0 and Sky Deck's third act, whose floors take most of a picture.

- **The engine's motions in floats.** `pose_of`, `blend_transform` and
  `affine_inverse` work in doubles, as the PC needs; the EE has no double, and
  its C library's take a hundred instructions an operation. In floats on the
  PS2, as the records already are (`engine/psp/single.h`): near 9% of Chaos
  0's floor. The Dreamcast's own motions were single.
- **The game's math on VU0.** `sa_ftrv` and `sa_fipr`, the Dreamcast's
  matrix and vector instructions, and Ninja's matrix stack, by VU0's macro
  instructions, where the EE's FPU does each sum: 8 to 16% of a floor.
- **The raster's other draws.** The scene's sort of blended triangles, a
  merge sort of records in Chaos 0, by the counting sort the blends already
  take.
- **Passes** where Chaos 0's floor falls under 20 ms, and Sky Deck's under 16.

### 6. The objects' blends on VU1

Ice Cap's and Sky Deck's objects take 20 to 24 ms, the most of it blended
meshsets the EE makes and sorts: the ice, the glass, the effects.

- A blended meshset's batches cached as an opaque one's are, and sorted as
  batches (the cache's `ps2_vu_batch_later`), for those with a highlight by
  offset too, whose offset adds by VU1's second pass.
- **Passes** where the objects' time halves in Ice Cap and Sky Deck.

Most of it came with steps 1 to 3: a blended meshset goes by
`ps2_vu_batch_later`, its batches the cache's, and the EE's strips go to VU1
too. Of Sky Deck's third act's 264 blends a picture, 169 go as the models'
batches and 86 as the EE's strips by VU1; the EE makes 566 corners. Its
picture, by the `skip` switches (`build/ps2-speed/skip1`, `skip2`): the
floor 13.9 ms, the land 7.1, the objects 11.4. Ice Cap's: 12.3, 2.0, 6.0.
The objects passed their halving; Sky Deck's floor is now the most of it.

- **Tried and left out**, each timed over every place, their pictures as
  before:
  - The model's materials as the last draw made them, where its materials'
    words, attrs, texlist and alpha matched and each texture looked up the
    same. Sky Deck kept 149 of its 420 models' a picture, and every place
    went 0.1 to 0.2 ms slower: the compares cost what `material_as_drawn`
    did, a miss both. Its samples were most of them the loop's around it.
  - The sound's thread, asking audsrv for its room every 4 ms, slept the
    time the ring takes to play out what it lacked: still 3.4 asks a piece,
    as the room comes in steps, and no place moved. The samples by the
    semaphores' calls (`DeleteSema`'s bucket, 1.3% of Sky Deck) aren't its.
- What's left of the EE's time is spread: in Sky Deck's profile no function
  of the raster's passes 2.6%, and a step's samples go to the start of the
  next (PCSX2 tests its interrupts at a block's end), so a small function's
  share is its callers'. A trim of 0.1 ms is within a run's noise.

### 7. And only where a place still passes 33 ms

- **VU1's program, scheduled** (done): `model.vsm` waited out each step's
  latency, at 219 cycles a corner. `engine/tools/model_vsm.py` now writes its
  loops, two corners at a time and their work interleaved: 105 cycles a
  pair, 115 an env map's, and 25 to unpack four packed corners. It does less
  work, too: the palette's entries come split (a channel a word, the color
  whole and the offset over 256), the highlight's and the offset pass's
  terms fold into the color's sum, the fog takes ERSQRT of the depth on the
  EFU, out of the divide's way, and the cull's area is OPMULA and OPMSUB.
  Its every output but the fog matches the program before; an unfogged
  draw's fog, which the GS doesn't take, now reads the table too.
  VU1 limits the picture once the EE is fast, and a console needs the
  margin.
- **Fewer batches**: a model's meshsets of one material joined, at the
  cache's making or the land's build, where SA1 draws 2,000 small ones a
  picture.

## What goes

- The land's replay and the `skip` switches leave with the prototype; the
  replay's gain is step 2's and step 4's.
- The prototype's CLIP test stays, as step 1's start.

## The risks

- **VU1's work is hard to see.** A fault there hangs VIF1 or draws garbage,
  and PCSX2 says little: the stall report (VIF1's last code and the chain's
  last words) and a screenshot a step are the tools.
- **The heap.** Step 4's packs sit beside the game's own models, which it
  reads for collision and motions. They're packed, and read with the stage.
- **The look.** The cut's colors are their corners' mix, where the walk's
  cut on the EE lights each new corner. A highlight or a fog step may show
  at a cut's edge.

## The console

The plan above was measured in PCSX2, whose EE misses no cache and whose GS
draws at once. On a console, over Ethernet (`ps2client`, every file from
the host), the same normal build is two to three times slower, and the
title's demos show where. The settings' `demo N` starts the title's demos
at the Nth, from 0, so one demo is timed alone, and the raster's report
gives a picture's end's waits.

### Where the time goes

The Mystic Ruins event (`demo 2`) at 480p, a picture's average:

| | |
|---|---|
| The picture | 45 ms |
| The EE making it | 28.5 ms |
| Its end's wait for VIF1 | 7.6 ms |
| Textures sent | 139, 1,466 KB |
| VIF1's waits on VU1 | 310 |
| Triangles | 11,700 |

- **The GS's side is the slower.** A picture's stream goes at its end, and
  the next waits for it: VIF1, VU1 and the GS take about 36 ms over the
  EE's 28.5. In the sampling profile `vif_wait` is 18% of the EE, the most.
- **VIF1 waits on VU1 310 times a picture**, at each DIRECT after VU1's
  work: the GS's registers between draws, and textures' texels. Each leaves
  VU1 idle while VIF1 brings the next batch. A FLUSHE there in place of
  FLUSH drew the same and was no faster: the waits are the cost.
- **The textures don't stay.** 480p takes 3.7 MB of the GS's 4 MB for two
  32-bit buffers and a 24-bit Z, so the texture ring has about 300 KB and
  wraps five times a picture: each texture a picture binds is sent again,
  at about 180 MB/s, some 8 ms of the GS's side.
- **The EE's side is spread.** The model path (`sa1_record_model` and what
  it inlines, 12%) has no hot spot over its 13 KB: its time is the
  console's misses of the cache, over many records.
- **The sound** takes about 5% of the EE's samples; its log's render time,
  13.5% of the run, counts its waits on the IOP too.

480i with fields, against 480p, in the same event:

| | 480p | 480i, fields |
|---|---|---|
| Textures sent | 160, 1,508 KB | 58, 645 KB |
| VIF1's wait at the end | 9.2 ms | 4.4 ms |
| The EE making it | 30.5 ms | 27.6 ms |
| The picture | 44.6 ms | 40.4 ms |

Fields halve the textures sent and the GS's wait, but the picture is still
past 33 ms: the GS's side needs its waits on VU1 gone as well.

### The movies

A movie's picture took 61 ms of the console's EE, against its 33: 44
decoding and 17 making its texture. Now about 10:

- **The stream reads ahead** on a thread of its own, into a ring of six
  64 KB blocks. Each read had waited inside the decode, 37 ms of the 44
  over the network. The decode now takes 8 to 11 ms, and waits only where
  the reads fall behind, as the network's can.
- **A picture goes to the GS as the IPU gives it**, a transfer a 16 by 16
  block, from two areas the decoder takes in turn. The EE no longer copies
  573 KB into rows a picture, nor reads every texel for its alphas.
- **A movie's load waits on no draw**, and the trace leaves out its two
  lines a picture, which took 10 ms each to a log over the network.

The texture takes 0.1 ms a picture. The decoder takes 2,158 KB of the
Dreamcast's 3 MB work area, which the game frees for its player.

### What's next, by what it saves

1. **No waits on VU1 between draws.** The GS's registers of a draw go in
   VU1's own packet, kicked ahead of its strip, where a DIRECT now waits for
   VU1. VU1's program and the stream change, so a fault hangs VIF1: the
   stall report and a screenshot a step check it. The most of the GS's
   36 ms. The waits are the registers' alone: the sorted draws' textures
   sent a run at a time ahead of them, under one wait where each had its
   own, drew the same and left the waits as they were, 400 a picture in
   PCSX2, as each draw's new texture binds by a DIRECT of its own anyway.
2. **The textures' room**, which is the look's to choose: 480i with fields
   (above), a 16-bit Z, or a 16-bit display buffer each give the ring a
   megabyte or more. A ring past a scene's textures sends each once.
3. **The EE's side.** The title's demos need the exact floats' bits or a
   baked demo: the exact floats take 42% of the EE, and a demo baked for
   the normal build's floats would keep the speed. Past that, the model
   path's records, laid for the cache, and the sound's 5%.

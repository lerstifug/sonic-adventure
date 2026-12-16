/* the PS2 slice's runner. it starts the game's main beside the program's own
 * file, SONICADV.ELF, and runs it until the game leaves or its count of
 * vsyncs ends. the folder holds what a run reads, as the PSP's does
 * (engine/psp/main.c):
 *
 *   SA1DISC.PAK  the disc's files but its streams, a pack (engine/ps2/PACKS.md)
 *   SA1DATA.PAK  the textures and the sound banks made for the PS2, a pack
 *   SA1PROG.PAK  the build's programs, a pack
 *   disc/        the disc's streams, or all its files, 1ST_READ.BIN among them
 *   programs/    the build's programs, which loads.c reads
 *   names.bin    the build's names, which symbols.c reads
 *   settings.txt the run's settings, where the player keeps any
 *   card.bin     the memory card's image, which card.c makes where none lies
 *   log.txt      what the run reports
 *
 * the settings are lines NAME VALUE: stage N and act N begin a run in that
 * act as the opening ends, vsyncs N ends the run after that many, with its
 * report, quit N quits the stage after that many vsyncs as the pause menu
 * does, keys FILE plays FILE's script of keys in the pad's place
 * (engine/native/pads.c), record FILE tapes the live pad's each change, and
 * replay FILE plays such a tape back, loose 1 reads the files from the
 * folders and not from the packs (engine/ps2/PACKS.md), trace 1 has the log name each file the game
 * opens and each program it loads, video 480p or 480i sets the screen's
 * mode, 480p by default, deflicker 0 turns 480i's flicker filter off,
 * fields 1 draws 480i a field's 224 lines at a time, and
 * dither 0 the dither of the 16-bit screen, vu 0 keeps every strip on the
 * EE, and models 1 draws the models by the PS2's own path, which comes in
 * stages (engine/ps2/sa1/models.h). catch 0 and watch 0 leave out the
 * report on the screen of an exception and of a stall (report.c), and
 * crash 1 or 2 takes an exception or freezes at vsync 300, to show it.
 *
 * the runner opens the engine, whose raster is the GS's (gs.cpp): the
 * adapter draws to it as the game calls. its window reads the pads
 * (window.cpp), and has no sound yet. the game reaches some memory by constant address: console_ram holds
 * those bytes (engine/psp/psp.h), and the link defines it
 * (engine/tools/ps2link.py) */
#include <ee_debug.h>
#include <kernel.h>
#include <malloc.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "draw.h"
#include "names.h"
#include "native.h"
#include "pack.h"
#include "psp.h"

#define DISC "disc"
#define SETTINGS "settings.txt"
#define CARD "card.bin"
#define LOG "log.txt"
/* the game's stack, and its threads' over it (engine/native/threads.c) */
#define GAME_STACK_SIZE 0x10000

const char *native_disc = DISC;
int native_target_stage = -1, native_target_act;
struct sa_engine *native_engine;
unsigned long native_vsyncs;
int native_trace;
void (*native_pace)(void);
static unsigned long last_vsync, quit_vsync;
static int crash_test, catching = 1, watching = 1;
/* the settings' demo N: the title's first demo is the Nth of the twelve,
 * from 0, to time or profile a later one without the ones before it */
static int first_demo = -1;
/* floattest 1: the EE's own div.s, mul.s and add.s on the edges, a
 * divisor of zero and operands past the largest, their bits in the log, so
 * an emulator's answers and a console's can be held side by side */
static int float_testing;

static uint32_t float_op(int op, uint32_t a, uint32_t b)
{
    uint32_t out;

    switch (op) {
    case 0:
        __asm__ volatile("mtc1 %1, $f0\n\tmtc1 %2, $f1\n\tdiv.s $f2, $f0, $f1\n\tmfc1 %0, $f2"
                         : "=r"(out) : "r"(a), "r"(b) : "$f0", "$f1", "$f2");
        break;
    case 1:
        __asm__ volatile("mtc1 %1, $f0\n\tmtc1 %2, $f1\n\tmul.s $f2, $f0, $f1\n\tmfc1 %0, $f2"
                         : "=r"(out) : "r"(a), "r"(b) : "$f0", "$f1", "$f2");
        break;
    default:
        __asm__ volatile("mtc1 %1, $f0\n\tmtc1 %2, $f1\n\tadd.s $f2, $f0, $f1\n\tmfc1 %0, $f2"
                         : "=r"(out) : "r"(a), "r"(b) : "$f0", "$f1", "$f2");
        break;
    }
    return out;
}

static void float_test(void)
{
    static const uint32_t values[] = {0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x00400000,
                                      0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fffffff,
                                      0xffffffff, 0x7fbfffff, 0x7f800001};
    static const char ops[] = "/*+";
    unsigned n = sizeof values / sizeof *values;

    for (int op = 0; op < 3; op++) {
        for (unsigned i = 0; i < n; i++) {
            for (unsigned j = 0; j < n; j++) {
                fprintf(stderr, "sa1: float %08x %c %08x = %08x\n", (unsigned)values[i], ops[op], (unsigned)values[j],
                        (unsigned)float_op(op, values[i], values[j]));
            }
        }
    }
}

/* zero 1: the heap's free memory cleared before the game starts, as an
 * emulator's RAM starts, where the console's holds what ran before: a test
 * of whether play reads memory it never wrote */
static int zeroing;

static void zero_free(void)
{
    static const size_t sizes[] = {1u << 20, 64u << 10, 4u << 10, 256};
    void *list = NULL;
    size_t cleared = 0;

    for (unsigned i = 0; i < sizeof sizes / sizeof *sizes; i++) {
        void *p;

        while ((p = malloc(sizes[i])) != NULL) {
            memset(p, 0, sizes[i]);
            *(void **)p = list;
            list = p;
            cleared += sizes[i];
        }
    }
    while (list) {
        void *next = *(void **)list;

        *(void **)list = NULL;
        free(list);
        list = next;
    }
    fprintf(stderr, "sa1: %u KB of the heap's free memory cleared\n", (unsigned)(cleared / 1024));
}
static uint32_t crash_at;
/* the program's path as its start named it, and as usb.cpp found it on its
 * drive, empty for one started elsewhere: a mend of its code reads it */
static const char *program_named;
extern char ps2_program_path[256];
void ps2_code_mend(const char *program);
static void (*vsync_function)(void);
static char game_stacks[GAME_STACK_SIZE + NATIVE_THREADS_BYTES]
    __attribute__((aligned(64)));

void stage_end(short end);
void sa1_player_trace(void);
void syBtExit(void) __attribute__((noreturn));
/* the screen's mode, which engine/ps2/gs.cpp opens: 480p by default, or
 * 480i, whose flicker filter is on unless the settings turn it off */
int ps2_interlaced = 0;
int ps2_deflicker = 1;
/* fields 1: 480i draws a picture of a field's 224 lines, which both fields
 * show, at half the GS's memory for the screen, which goes to textures
 * (engine/ps2/RENDERER.md's stage 5) */
int ps2_fields = 0;
/* dither 0 turns off the GS's dither of the 16-bit screen: gradients then
 * band, where the dither's pattern shows on a sharp display */
int ps2_dither = 1;
/* profile 1: the raster times its strips and binds, and the walk its
 * points' light, one by one */
int ps2_profile = 0;
/* vu 0 draws every strip on the EE, as before VU1 drew the opaque ones */
int ps2_vu = 1;
/* models 1 draws the game's models by the PS2's own path
 * (engine/ps2/sa1/models.h) in the walk's place, stage by stage */
int ps2_models = 0;
/* textures pak takes the textures from the pack, as before the TIM2 files
 * (engine/ps2/textures.cpp) */
int ps2_textures_pak = 0;
/* sort 0 draws each opaque draw as it comes, where by default a picture's
 * wait to go sorted by palette and texture (engine/ps2/RENDERER.md) */
int ps2_sort = 1;
/* music 0 leaves the streams, music and voices, out of the sound, so the
 * sound effects are heard alone (engine/pc/mixer.h) */
int ps2_music = 1;
/* TEMPORARY: skip 1 leaves the land's models out, skip 2 every model
 * (engine/sa1/records.c), to time what drawing them costs */
int ps2_skip;
/* vuclip 1, as it is, sends the model cache's batches across a side of the
 * reach to VU1 whole, whose model program cuts what crosses
 * (engine/ps2/model.vsm's model_clip); vuclip 0 tests and cuts their strips
 * on the EE, as before (engine/ps2/sa1/models.h) */
int ps2_vuclip = 1;
/* the sampling profiler's (engine/ps2/profile.c) */
static int sampling;
void ps2_profile_start(void);
/* the watch of a stall, which every run keeps unless the settings' watch 0
 * (report.c) */
void ps2_watch_start(void);
void ps2_watch_stop(void);
void ps2_code_watch_start(void);
/* the log, kept on a drive's card as it goes, and the report of an
 * exception on the screen (report.c) */
FILE *ps2_log_open(const char *path, int commits);
void ps2_log_commit(void);
void ps2_log_close(void);
void ps2_report_catch(void);
/* the heap's reserve (heap.cpp) */
void ps2_heap_reserve(void);
/* the USB drive's drivers, for a program started from one (usb.cpp) */
int ps2_usb_open(const char *program);
void ps2_profile_write(const char *path);
/* the profile's samples count from here on (profile.c) */
void ps2_profile_count(void);
extern unsigned long ps2_profile_from, ps2_profile_until;

/* the FPU's FCR31 for the game, as the PSP's runner sets it. the EE always
 * rounds toward zero and flushes a denormal, as the SH-4's FPSCR has the
 * game, so the word changes little there but the cause bits */
#define FCR31_TOWARD_ZERO 1U
#define FCR31_FLUSH (1U << 24)

static void set_fpu(void)
{
    native_fpu_game(FCR31_TOWARD_ZERO | FCR31_FLUSH);
}

/* the shim's heap for Shinobi maps its room, which the slice never asks
 * for (shim.c's syMalloc). the PS2 maps nothing */
void native_map(void *at, size_t size, const char *what)
{
    (void)size;
    fprintf(stderr, "sa1: the PS2 maps no memory for %s at %p\n", what, at);
    exit(2);
}

void native_report(const char *why)
{
    fprintf(stderr, "sa1: %s after %lu vsyncs: ", why, native_vsyncs);
    native_report_state(stderr);
    psp_frame_report();
    fflush(stderr);
    ps2_log_commit();
    if (sampling) {
        ps2_profile_count();
    }
}

/* the run's end: it reports where play got to, the hooks hear of the end,
 * and the program sleeps, as a PS2 program with no menu to go back to does */
static void end_run(const char *why) __attribute__((noreturn));
static void report_end(const char *why);

static void end_run(const char *why)
{
    report_end(why);
    for (;;) {
        SleepThread();
    }
}

/* the report on the screen, with the log's last lines (report.c) */
void ps2_report_show(const char *why, const EE_RegFrame *frame) __attribute__((noreturn));

/* a run that can't go on: its report, then the log's last lines on the
 * screen, which say why. a console's run from a drive that stood before the
 * engine opened left the launcher's last picture up, and a frozen run looked
 * like a hang */
static void end_shown(const char *why) __attribute__((noreturn));

static void end_shown(const char *why)
{
    report_end(why);
    ps2_report_show(why, NULL);
}

/* what plays, stopped (window.cpp) */
void ps2_play_stop(void);

/* OPL's in-game reset held (window.cpp): the run ends as at its last vsync,
 * what plays stops, the log is closed, as a PS2 program's file is written
 * whole only at its close, and the console's browser starts in the
 * program's place. the DMA to the GS ends first, so the browser's start
 * finds no transfer under way */
void ps2_leave(void) __attribute__((noreturn));

void ps2_leave(void)
{
    static char *browser[] = {"BootBrowser"};
    volatile uint32_t *vif1 = (volatile uint32_t *)0x10009000, *gif = (volatile uint32_t *)0x1000a000;
    long i;

    report_end("the pad's reset");
    ps2_play_stop();
    fprintf(stderr, "sa1: the program leaves for the browser\n");
    ps2_log_close();
    for (i = 0; i < 1000000 && ((*vif1 | *gif) & 0x100) != 0; i++) {
    }
    LoadExecPS2("rom0:OSDSYS", 1, browser);
    for (;;) {
        SleepThread();
    }
}

static void report_end(const char *why)
{
    ps2_watch_stop();
    native_fpu_host();
    if (sampling) {
        ps2_profile_write("profile.bin");
    }
    native_report(why);
    native_hook_run_end();
    if (native_play_close) {
        native_play_close();
    }
    /* what the drawer, the scene and the sound took, as the PSP's run
     * reports it */
    psp_draw_report();
    psp_scene_report();
    psp_sound_report();
    fprintf(stderr, "sa1: the run ends\n");
    fflush(stderr);
    ps2_log_commit();
}

void syBtExit(void)
{
    end_run("the game left");
}

/* the game's stop at a failure it can't go on from, as dreamcast.h's
 * port_stop says */
void port_stop(const char *what, const char *name, uint32_t number)
{
    native_fpu_host();
    fprintf(stderr, "sa1: the game stopped: %s %s 0x%x after %lu vsyncs\n",
            what, name ? name : "", (unsigned)number, native_vsyncs);
    end_shown("the game stopped");
}

/* frame.c's waits call it. native_vsyncs counts the calls, not the PS2's
 * time, so a run decides at the same steps each time */
void native_vsync(void)
{
    native_vsyncs++;
    if (native_pace) {
        native_pace();
    }
    /* the live pad, read once a vsync as the desktop's runner reads it: the
     * game's own scan then takes the vsync's read (engine/native/pads.c) */
    native_pads_vsync();
    if (vsync_function) {
        vsync_function();
    }
    if (native_vsyncs % 600 == 0) {
        native_report("at ten seconds");
    }
    /* the title's first look sets the next demo, past boot's own setting */
    if (first_demo >= 0) {
        extern int game_mode, demo_next;

        if (game_mode == 11) {
            demo_next = first_demo;
            first_demo = -1;
        }
    }
    /* each change of the game's mode or act, with the player's last place,
     * so a run's every demo and load lines up with another host's */
    {
        extern int game_mode;
        extern int16_t stage_current, act_current;
        static int last_mode = -1, last_stage = -1, last_act = -1;

        if (game_mode != last_mode || stage_current != last_stage || act_current != last_act) {
            uint32_t ps2_heap_room(void), ps2_texture_bytes(void);

            fprintf(stderr,
                    "sa1: at vsync %lu the game goes from mode %d stage %d act %d to mode %d stage %d act %d; "
                    "the heap holds %u KB, %u KB of them textures, with %u KB free\n",
                    native_vsyncs, last_mode, last_stage, last_act, game_mode, stage_current, act_current,
                    (unsigned)(mallinfo().uordblks / 1024), (unsigned)(ps2_texture_bytes() / 1024),
                    (unsigned)(ps2_heap_room() / 1024));
            sa1_player_trace();
            if (game_mode == 11) {
                void ps2_textures_list(void), ps2_heap_callers(void);
                uint32_t ps2_textures_held(void), sa1_walk_textures_held(void);

                fprintf(stderr, "sa1: the GS holds %u textures, the walk's slots %u\n", (unsigned)ps2_textures_held(),
                        (unsigned)sa1_walk_textures_held());
                ps2_textures_list();
                ps2_heap_callers();
            }
            last_mode = game_mode;
            last_stage = stage_current;
            last_act = act_current;
        }
    }
    if (native_trace && native_vsyncs % 120 == 0) {
        fprintf(stderr, "sa1: alive at vsync %lu, %lu ms from the start\n", native_vsyncs,
                (unsigned long)(clock() / (CLOCKS_PER_SEC / 1000)));
    }
    /* the player's path, twice a second, where the trace asks */
    if (native_trace && native_vsyncs % 30 == 0) {
        sa1_player_trace();
    }
    if (native_trace >= 2) {
        extern int game_mode;
        void sa1_player_bits(void);

        if (game_mode == 4 || game_mode == 5) {
            sa1_player_bits();
        }
    }
    /* the pause menu's quit, stage.h's STAGE_END_QUIT */
    if (quit_vsync && native_vsyncs == quit_vsync) {
        stage_end(6);
    }
    if (native_vsyncs == last_vsync) {
        end_run("done");
    }
    /* crash 3: a word of the program's code written over, as a USB run's
     * was, which the code's watch finds (report.c), then a trap. crash 4:
     * the same word, then the mend from the program's file, as the start's
     * (report.c), and no trap */
    if ((crash_test == 3 || crash_test == 4) && native_vsyncs == 300) {
        fprintf(stderr, "sa1: the settings' crash %d writes over the code at %08x\n", crash_test,
                (unsigned)(uintptr_t)syBtExit);
        *(volatile uint32_t *)((uintptr_t)syBtExit | 0x20000000) ^= 0xffffffffU;
        if (crash_test == 4) {
            ps2_code_mend(ps2_program_path[0] ? ps2_program_path : program_named);
        }
    }
    /* crash 5 and 6: a trap over the code at crash_at, as a launcher's
     * leftover wrote 00000001 over sonic_set_walk_action, which Sonic's first
     * event ran at its end: 5 mends it from the program's file, as the
     * start does, and 6 leaves it, so the trap shows where the code runs */
    if ((crash_test == 5 || crash_test == 6) && crash_at && native_vsyncs == 300) {
        fprintf(stderr, "sa1: the settings' crash %d writes a trap over the code at %08x\n", crash_test,
                (unsigned)crash_at);
        *(volatile uint32_t *)((crash_at & ~3U) | 0x20000000) = 0x00000034;
        FlushCache(2);
        if (crash_test == 5) {
            ps2_code_mend(ps2_program_path[0] ? ps2_program_path : program_named);
        }
    }
    if (crash_test == 3 && native_vsyncs == 1500) {
        __asm__ volatile("teq $0, $0");
    }
    if (crash_test && crash_test < 3 && native_vsyncs == 300) {
        fprintf(stderr, "sa1: the settings' crash %d comes now\n", crash_test);
        if (crash_test == 1) {
            /* a trap, which PCSX2 takes as the console does */
            __asm__ volatile("teq $0, $0");
        }
        for (;;) {
        }
    }
}

void njSetVSyncFunction(void (*function)(void))
{
    vsync_function = function;
}

/* the program's first step, ahead of every constructor's: the FPU takes the
 * host's word, under which no exception is enabled (native.h) */
static void __attribute__((constructor(101))) first_fpu(void)
{
    (void)native_fpu_host();
}

static int take_target(const char *name, const char *value)
{
    if (!strcmp(name, "stage")) {
        native_target_stage = atoi(value);
        return 1;
    }
    if (!strcmp(name, "story")) {
        if (sscanf(value, "%d %d", &native_target_story, &native_target_section) != 2) {
            native_target_story = -1;
        }
        return 1;
    }
    if (!strcmp(name, "act")) {
        native_target_act = atoi(value);
        return 1;
    }
    if (!strcmp(name, "vsyncs")) {
        last_vsync = strtoul(value, NULL, 10);
        return 1;
    }
    /* loose 1 reads the folders' files, not the packs (engine/ps2/pack.c) */
    if (!strcmp(name, "loose")) {
        ps2_packs_loose = atoi(value) != 0;
        return 1;
    }
    if (!strcmp(name, "quit")) {
        quit_vsync = strtoul(value, NULL, 10);
        return 1;
    }
    if (!strcmp(name, "keys")) {
        native_keys_open(value);
        return 1;
    }
    /* movies skip: the script's pad presses Start while a movie plays, so
     * a run of the title's demos loops without the movies' minutes
     * (engine/native/pads.c). it takes keys, a script of the pad */
    if (!strcmp(name, "movies")) {
        native_movies_skip = !strcmp(value, "skip");
        return 1;
    }
    /* record FILE tapes the live pad, and replay FILE plays a tape in its
     * place (engine/native/pads.c) */
    if (!strcmp(name, "record")) {
        native_pads_record(value);
        return 1;
    }
    if (!strcmp(name, "replay")) {
        native_pads_replay(value);
        return 1;
    }
    if (!strcmp(name, "floattest")) {
        float_testing = atoi(value);
        return 1;
    }
    if (!strcmp(name, "zero")) {
        zeroing = atoi(value);
        return 1;
    }
    if (!strcmp(name, "trace")) {
        native_trace = atoi(value);
        return 1;
    }
    /* video 480p or 480i, and deflicker 1 or 0 for 480i's flicker filter
     * (engine/ps2/gs.cpp) */
    if (!strcmp(name, "video")) {
        ps2_interlaced = !strcmp(value, "480i");
        return 1;
    }
    if (!strcmp(name, "deflicker")) {
        ps2_deflicker = atoi(value);
        return 1;
    }
    if (!strcmp(name, "fields")) {
        ps2_fields = atoi(value);
        return 1;
    }
    if (!strcmp(name, "dither")) {
        ps2_dither = atoi(value);
        return 1;
    }
    if (!strcmp(name, "profile")) {
        ps2_profile = atoi(value);
        return 1;
    }
    if (!strcmp(name, "vu")) {
        ps2_vu = atoi(value);
        return 1;
    }
    if (!strcmp(name, "models")) {
        ps2_models = atoi(value);
        return 1;
    }
    if (!strcmp(name, "textures")) {
        ps2_textures_pak = !strcmp(value, "pak");
        return 1;
    }
    if (!strcmp(name, "sort")) {
        ps2_sort = atoi(value);
        return 1;
    }
    if (!strcmp(name, "vuclip")) {
        ps2_vuclip = atoi(value);
        return 1;
    }
    if (!strcmp(name, "skip")) {
        ps2_skip = atoi(value);
        return 1;
    }
    if (!strcmp(name, "music")) {
        ps2_music = atoi(value);
        return 1;
    }
    /* crash 1 or 2: at vsync 300 the run takes an exception, or freezes, to
     * show report.c's screen. crash 5 or 6 ADDRESS: a trap over the code at
     * ADDRESS, in hex, mended or left */
    if (!strcmp(name, "crash")) {
        crash_test = atoi(value);
        crash_at = strchr(value, ' ') ? strtoul(strchr(value, ' ') + 1, NULL, 16) : 0;
        return 1;
    }
    if (!strcmp(name, "demo")) {
        first_demo = atoi(value);
        return 1;
    }
    if (!strcmp(name, "watch")) {
        watching = atoi(value);
        return 1;
    }
    if (!strcmp(name, "catch")) {
        catching = atoi(value);
        return 1;
    }
    /* sample 1: the sampling profiler (profile.c) */
    if (!strcmp(name, "sample")) {
        sampling = atoi(value);
        return 1;
    }
    if (!strcmp(name, "sample_from")) {
        ps2_profile_from = strtoul(value, NULL, 10);
        return 1;
    }
    if (!strcmp(name, "sample_until")) {
        ps2_profile_until = strtoul(value, NULL, 10);
        return 1;
    }
    return 0;
}

/* words that end the run before the game starts */
static void stand(const char *words) __attribute__((noreturn));

static void stand(const char *words)
{
    fprintf(stderr, "sa1: %s\n", words);
    end_shown("the run can't start");
}

/* the adapter finds some of the game's statics by name, in the names the
 * build wrote beside the program. a program without them starts no game */
static void find_statics(void)
{
    char words[160];
    const char *lacking;

    if (native_read_symbols()) {
        stand("can't read names.bin, the build's names, beside the program");
    }
    if ((lacking = sa1_statics_find())) {
        snprintf(words, sizeof words,
                 "names.bin holds no object named %s, a static of the game's "
                 "the program finds by name",
                 lacking);
        stand(words);
    }
}

extern const char *native_program_folder;

int main(int argc, char **argv)
{
    char *settings;
    FILE *first;
    FILE *log;

    (void)argc;
    (void)native_fpu_host();
    /* the code's sums and the stall's watch from the start: a boot that
     * stands, as an MMCE's did with nothing in its log, shows its last
     * lines after half a minute, and the settings' watch 0 stops it */
    ps2_code_watch_start();
    ps2_watch_start();
    /* a program started from a USB drive reaches its folder there first
     * (usb.cpp). one whose drive didn't mount has no log to write, and its
     * screen says so */
    if (!ps2_usb_open(argc > 0 ? argv[0] : NULL)) {
        fprintf(stderr, "sa1: the program runs from %s\n", argv[0]);
        stand("the drive the program runs from didn't mount");
    }
    /* the log beside the program, where the folder takes a file. the
     * console's own output keeps the run's words otherwise, as an
     * emulator's log shows them. on a drive's card it closes and opens
     * again at each report, so a run that freezes leaves it (report.c) */
    if ((log = ps2_log_open(LOG, argc > 0 && argv[0] &&
                                     (strncmp(argv[0], "mmce", 4) == 0 || strncmp(argv[0], "mass", 4) == 0)))) {
        stderr = log;
    }
    fprintf(stderr, "sa1: the program runs from %s\n", argc > 0 && argv[0] ? argv[0] : "(no path)");
    /* the code a launcher's leftovers wrote over before main, from the
     * program's own file (report.c) */
    program_named = argc > 0 ? argv[0] : NULL;
    ps2_code_mend(ps2_program_path[0] ? ps2_program_path : program_named);
    if ((settings = native_settings_read(SETTINGS))) {
        native_settings_take(settings, SETTINGS, take_target);
        if (native_play_settings) {
            native_play_settings(settings, SETTINGS);
        }
    }
    /* an exception in the game's code shows its report on the screen,
     * unless the settings' catch 0 leaves the kernel's own */
    if (catching) {
        ps2_report_catch();
    }
    ps2_packs_open();
    if (!(first = native_disc_file("1ST_READ.BIN"))) {
        stand("no disc: the folder disc, beside the program, holds the "
              "disc's files, 1ST_READ.BIN among them");
    }
    fclose(first);
    fprintf(stderr, "sa1: the settings and the disc are read\n");
    native_card_open(CARD);
    find_statics();
    /* a program PS2Link starts from host: reads the disc and the files
     * beside it from the drive its second argument names, its settings, its
     * log, its save, its names.bin and its programs staying on the host,
     * as the build's own, so a drive's run shows over the network */
    if (argc > 1 && argv[1] && (strncmp(argv[1], "mmce", 4) == 0 || strncmp(argv[1], "mass", 4) == 0)) {
        char folder[256];
        char *slash;

        snprintf(folder, sizeof folder, "%s", argv[1]);
        if ((slash = strrchr(folder, '/'))) {
            slash[1] = 0;
        }
        if (!ps2_usb_open(argv[1]) || chdir(folder) != 0) {
            stand("the drive the second argument names didn't mount");
        }
        native_program_folder = "host:programs/";
        /* the drive's packs, and the host's of the programs */
        ps2_packs_open();
        {
            void ps2_log_shadow(const char *path);

            ps2_log_shadow("log.txt");
        }
        fprintf(stderr, "sa1: the disc and its files are read from %s, the programs from the host\n", folder);
    }
    /* the engine, whose raster is the GS's (gs.cpp): the adapter draws to
     * it as the game calls */
    if (native_play_open) {
        native_play_open(native_disc, native_scripted);
    }
    fprintf(stderr, "sa1: the engine is open\n");
    set_fpu();
    native_asm_init();
    native_threads_place(game_stacks + GAME_STACK_SIZE);
    native_threads_reserve();
    if (sampling) {
        ps2_profile_start();
    }
    if (!watching) {
        ps2_watch_stop();
    }
    /* the heap's reserve against a request it can't meet (heap.cpp) */
    if (zeroing) {
        zero_free();
    }
    if (float_testing) {
        float_test();
    }
    ps2_heap_reserve();
    fprintf(stderr, "sa1: the game starts\n");
    native_run_main(game_stacks, GAME_STACK_SIZE);
    end_run("main returned");
}

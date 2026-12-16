/* the first two pads' records, which play's live pads or a script of keys
 * fill at each scan: port A's from the script, the tape or the live pad, and
 * port B's from the live pad alone. the link's --wrap sends the game's calls
 * of pad_scan to __wrap_pad_scan. its hooks (native.h) may stand in for the
 * keys, and run either side of the game's scan */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native.h"

void __real_pad_scan(void);

/* Shinobi's support word of a controller, which the game's scan looks for
 * in a port's record */
#define PDD_DEV_CONTROLLER 0x000f06feU

int native_scripted;
int native_movies_skip;
/* the game's mode, whose GAME_MODE_MOVIE (src/main.h) a movie plays in */
extern int game_mode;
#define GAME_MODE_MOVIE 8
#define PDD_START 0x8U
static FILE *keys;
static struct native_pad *pad_record, *pad_record_b;

void native_pad_records(void *a, void *b)
{
    pad_record = a;
    pad_record_b = b;
}

/* open the script of keys at path. each line holds a vsync in decimal and the
 * buttons held from it, Shinobi's PDD_DGT bits in hex. a line may go on
 * with the stick's x and y, from -128 to 127. both are 0 where it doesn't. a
 * line "VSYNC place X Y Z" puts the first player there at that vsync, to
 * look at a spot without a tape that reaches it (sa1_player_place), and
 * "VSYNC hurt" hurts it as a check of the game's would (sa1_player_hurt).
 * a line of any other form ends the script, and its last pad stays held */
void native_keys_open(const char *path)
{
    if (!(keys = fopen(path, "r"))) {
        fprintf(stderr, "sa1: no keys at %s\n", path);
        exit(2);
    }
    native_scripted = 1;
}

void sa1_player_place(const float at[3]);
void sa1_player_hurt(void);

static void next_keys(void)
{
    static unsigned long at;
    static unsigned long place_at, hurt_at;
    static float place[3];
    static uint32_t held, next;
    static int x, y, next_x, next_y;
    uint32_t last = pad_record->on;
    char line[128];

    while (keys && native_vsyncs >= at) {
        held = next;
        x = next_x;
        y = next_y;
        next_x = next_y = 0;
        line[0] = 0;
        while (keys && fgets(line, sizeof line, keys)) {
            unsigned long when;
            float to[3];
            char word[8];

            if (sscanf(line, "%lu %7s", &when, word) == 2 && !strcmp(word, "hurt")) {
                hurt_at = when;
                line[0] = 0;
                continue;
            }
            if (sscanf(line, "%lu place %f %f %f", &when, &to[0], &to[1], &to[2]) != 4) {
                break;
            }
            place_at = when;
            memcpy(place, to, sizeof place);
            line[0] = 0;
        }
        if (!line[0] ||
            sscanf(line, "%lu %x %d %d", &at, &next, &next_x, &next_y) < 2) {
            fclose(keys);
            keys = NULL;
        }
    }
    if (place_at != 0 && native_vsyncs >= place_at) {
        sa1_player_place(place);
        place_at = 0;
    }
    if (hurt_at != 0 && native_vsyncs >= hurt_at) {
        sa1_player_hurt();
        hurt_at = 0;
    }
    pad_record->x1 = (int16_t)x;
    pad_record->y1 = (int16_t)y;
    {
        /* Start, a scan held and a scan let go, while a movie plays */
        static int tap;
        uint32_t on = held | (native_movies_skip && game_mode == GAME_MODE_MOVIE && (tap ^= 1) ? PDD_START : 0);

        pad_record->on = on;
        pad_record->off = ~on;
        pad_record->press = on & ~last;
        pad_record->release = last & ~on;
    }
}

int (*native_pad_read)(void *pad, uint32_t port);

/* a tape of the pad: the live pad's each change, written as it comes, and a
 * tape read back in the live pad's place, at the vsync each change came
 * at. a line holds the vsync in decimal, the buttons held, Shinobi's
 * PDD_DGT bits in hex, then the sticks' x1 y1 x2 y2 and the triggers' r l.
 * the game counts vsyncs, not time, so a tape plays the run it was taken
 * from again, on any host */
static FILE *taping, *tape;

void native_pads_record(const char *path)
{
    if (!(taping = fopen(path, "w"))) {
        fprintf(stderr, "sa1: can't write the pad's tape %s\n", path);
        return;
    }
    setvbuf(taping, NULL, _IOLBF, 0);
}

void native_pads_replay(const char *path)
{
    if (!(tape = fopen(path, "r"))) {
        fprintf(stderr, "sa1: no tape of the pad at %s\n", path);
        exit(2);
    }
    native_scripted = 1;
}

/* the live pad's change since the last line, to the tape */
static void tape_write(void)
{
    static struct native_pad last;
    static int written;
    const struct native_pad *p = pad_record;

    if (written && p->on == last.on && p->x1 == last.x1 && p->y1 == last.y1 && p->x2 == last.x2 &&
        p->y2 == last.y2 && p->r == last.r && p->l == last.l) {
        return;
    }
    fprintf(taping, "%lu %x %d %d %d %d %u %u\n", native_vsyncs, (unsigned)p->on, p->x1, p->y1, p->x2, p->y2,
            (unsigned)p->r, (unsigned)p->l);
    /* written out at once, so a run that freezes keeps its tape */
    fflush(taping);
    last = *p;
    written = 1;
}

/* the tape's pad at this vsync into the record */
static void tape_read(void)
{
    static unsigned long at;
    static int ahead;
    static unsigned on, next_on, r, l, next_r, next_l;
    static int x1, y1, x2, y2, nx1, ny1, nx2, ny2;
    uint32_t last = pad_record->on;
    char line[128];

    while (tape) {
        if (!ahead) {
            if (!fgets(line, sizeof line, tape) ||
                sscanf(line, "%lu %x %d %d %d %d %u %u", &at, &next_on, &nx1, &ny1, &nx2, &ny2, &next_r,
                       &next_l) < 2) {
                fclose(tape);
                tape = NULL;
                break;
            }
            ahead = 1;
        }
        if (native_vsyncs < at) {
            break;
        }
        on = next_on;
        x1 = nx1, y1 = ny1, x2 = nx2, y2 = ny2;
        r = next_r, l = next_l;
        nx1 = ny1 = nx2 = ny2 = 0;
        next_r = next_l = 0;
        ahead = 0;
    }
    pad_record->on = on;
    pad_record->off = ~on;
    pad_record->press = on & ~last;
    pad_record->release = last & ~on;
    pad_record->x1 = (int16_t)x1;
    pad_record->y1 = (int16_t)y1;
    pad_record->x2 = (int16_t)x2;
    pad_record->y2 = (int16_t)y2;
    pad_record->r = (uint16_t)r;
    pad_record->l = (uint16_t)l;
}

/* the presses and releases of the vsyncs since the game's last scan, port
 * A's and B's */
static uint32_t pressed[2], released[2];

/* the vsync's press and release, kept with those since the last scan, which
 * the game's next scan takes (__wrap_pad_scan): each press reaches the game
 * once, however many vsyncs pass between its scans */
static void keep_presses(struct native_pad *record, int port)
{
    pressed[port] |= record->press;
    released[port] |= record->release;
    record->press = pressed[port];
    record->release = released[port];
}

/* port's live pad into record, which is a controller only while the pad is
 * there: with port A's gone, port B's is the game's player 1 until A's
 * comes back. a pad gone holds nothing */
static void live_read(struct native_pad *record, uint32_t port)
{
    static int there[2] = {-1, -1};
    int now = native_pad_read(record, port);

    /* the log's word as a port's pad comes or goes, and so whose player
     * each is */
    if (now != there[port]) {
        there[port] = now;
        fprintf(stderr, "sa1: port %c %s, at vsync %lu\n", port ? 'B' : 'A', now ? "holds a pad" : "holds no pad",
                native_vsyncs);
    }
    if (now) {
        record->support = PDD_DEV_CONTROLLER;
    } else {
        record->support = 0;
        record->release = record->on;
        record->press = 0;
        record->on = 0;
        record->off = ~0U;
    }
}

/* the live pad's record is read once for each vsync, as the Dreamcast's
 * library does, and its presses wait for the game's next scan. read at each
 * scan, a press stayed in the record until the next scan, and the game,
 * which takes the record's press before it scans, saw the press that closed
 * its pause menu again, and paused. a press that lasted its one vsync was
 * lost where the game didn't scan in it, as the pause menu's scans, one a
 * picture, miss every other vsync, and its Start went unseen */
void native_pads_vsync(void)
{
    if (tape && pad_record) {
        tape_read();
        sa1_chord(pad_record);
        keep_presses(pad_record, 0);
    } else if (native_pad_read && pad_record) {
        live_read(pad_record, 0);
        sa1_chord(pad_record);
        if (taping) {
            tape_write();
        }
        keep_presses(pad_record, 0);
    }
    /* port B's, live alone, beside a tape or script of port A's too */
    if (native_pad_read && pad_record_b) {
        live_read(pad_record_b, 1);
        keep_presses(pad_record_b, 1);
    }
}

void __wrap_pad_scan(void)
{
    if ((native_pad_read || tape) && pad_record) {
        /* the record holds the vsync's read */
    } else if (pad_record && !native_hook_pads()) {
        next_keys();
        sa1_chord(pad_record);
    }
#ifdef SA_SMALL
    /* the trace's word of each press: what the player last did */
    if (native_trace && pad_record && pad_record->press) {
        fprintf(stderr, "sa1: buttons %08x pressed, at vsync %lu\n",
                (unsigned)pad_record->press, native_vsyncs);
    }
#endif
    /* the scan takes the presses since the last, which stay in the record
     * through the game's step, as the pause menu reads the record itself
     * after the scan, till the next vsync's read; a second scan before it
     * takes none */
    if ((native_pad_read || tape) && pad_record) {
        pad_record->press = pressed[0];
        pad_record->release = released[0];
        pressed[0] = released[0] = 0;
    }
    if (native_pad_read && pad_record_b) {
        pad_record_b->press = pressed[1];
        pad_record_b->release = released[1];
        pressed[1] = released[1] = 0;
    }
    native_hook_pad_scan(pad_record);
    __real_pad_scan();
    native_hook_pad_scanned();
}

/* a movie's MPEG-1 video on the PS2, which the build splits from its SFD
 * (engine/tools/movies_split.cpp): the IPU decodes it, by ps2sdk's libmpeg,
 * which motion-compensates on the EE and gives each picture as RGBA32 in
 * 16 by 16 blocks, a block's rows one after another, the blocks in rows of
 * the picture's. the file streams to the IPU a block of BLOCK bytes at a
 * time by DMA, from two buffers in turn: one fills while the other goes.
 * the decoder takes the scratchpad's first 15 KB and the IPU's DMA while it
 * decodes, which nothing else of the engine's touches (engine/sa1/movie.c).
 *
 * the decoder's memory, the pictures' area, the stream's buffers and
 * libmpeg's own, comes from the 3 MB the Dreamcast's player decodes in
 * (modules/movie/movie.c's WORK, at 0x8c900000), where the stages' programs
 * load: the game loads them again after a movie, so nothing there lives
 * through one. the heap lends it to the decoder's calls (heap.cpp), as a
 * heap broken up by a long run of the title's demos had no block for
 * libmpeg's 654 KB */
#include <dma.h>
#include <kernel.h>
#include <libmpeg.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pspkernel.h"

#define BLOCK (64 * 1024)
/* the Dreamcast's work area for its movie player, at the start of the
 * console's RAM the port holds (engine/psp/psp.h) */
#define WORK_SIZE 0x300000

extern char console_ram[];
void ps2_heap_lend(void *area, size_t bytes);
void ps2_heap_lending(int on);
size_t ps2_heap_lend_end(void);
void ps2_mpeg_close(void);

/* the stream's blocks read ahead: a thread of its own reads the file into
 * a ring of RING blocks while the decoder takes them in turn, so a read,
 * which waits on the IOP, waits beside the decoding and not in it. the
 * decoder's call for a block waits only where the reads fall behind */
#define RING 6
#define READER_STACK (16 * 1024)

static FILE *video;
static uint8_t *ring[RING];
static size_t ring_got[RING];
static int filled, taken, sent;
static int free_slots = -1, full_slots = -1, reader_done = -1, reader = -1;
static volatile int reader_stop;
static uint8_t reader_stack[READER_STACK] __attribute__((aligned(16)));
extern void *_gp;
static MPEGSequenceInfo *sequence;
/* the pictures' two areas, taken in turn (ps2_mpeg_turn): the GS reads the
 * last picture shown from one while the next decodes into the other */
static void *pictures[2], *picture;
static int picture_bytes, current;
/* the stream's reads, in us, for the movie's log (engine/sa1/movie.c):
 * the reader's own, and the decoder's wait for them */
static uint32_t read_us, wait_us;
static s64 picture_time;

/* the reader's thread: each free block of the ring filled from the file in
 * turn, until the file ends or the movie closes. a block of 0 bytes tells
 * the decoder the file ended */
static void read_ahead(void *unused)
{
    (void)unused;
    for (;;) {
        WaitSema(free_slots);
        if (reader_stop) {
            break;
        }
        int slot = filled % RING;
        uint32_t began = sceKernelGetSystemTimeLow();

        ring_got[slot] = fread(ring[slot], 1, BLOCK, video);
        read_us += sceKernelGetSystemTimeLow() - began;
        filled++;
        SignalSema(full_slots);
        if (ring_got[slot] == 0) {
            break;
        }
    }
    SignalSema(reader_done);
    ExitThread();
}

/* the decoder's call for more of the stream: the next block read goes to
 * the IPU once the last has gone, whose block goes back to the reader.
 * 0 at the file's end. a short last block goes out to its 16 bytes, zeros
 * after. the time it waits for the reader is the log's reading */
static int send_block(void *unused)
{
    size_t got;
    int slot;

    (void)unused;
    if (!video) {
        return 0;
    }
    {
        uint32_t began = sceKernelGetSystemTimeLow();

        WaitSema(full_slots);
        wait_us += sceKernelGetSystemTimeLow() - began;
    }
    slot = taken % RING;
    got = ring_got[slot];
    taken++;
    if (got == 0) {
        /* the end stays the end for the decoder's next call */
        taken--;
        SignalSema(full_slots);
        return 0;
    }
    if (got & 15) {
        memset(ring[slot] + got, 0, 16 - (got & 15));
        got = (got + 15) & ~(size_t)15;
    }
    SyncDCache(ring[slot], ring[slot] + got);
    if (sent) {
        dma_channel_wait(DMA_CHANNEL_toIPU, 0);
        /* the block sent last has gone: the reader may fill it again */
        SignalSema(free_slots);
    }
    dma_channel_send_normal(DMA_CHANNEL_toIPU, ring[slot], (int)(got >> 4), 0, 0);
    sent = 1;
    return 1;
}

/* a sequence's head: where its pictures go, one area for each sequence of
 * the same size */
static void *sequence_start(void *unused, MPEGSequenceInfo *info)
{
    int bytes = info->m_Width * info->m_Height * 4;

    (void)unused;
    sequence = info;
    if (pictures[0] && bytes > picture_bytes) {
        free(pictures[0]);
        free(pictures[1]);
        pictures[0] = pictures[1] = NULL;
    }
    if (!pictures[0]) {
        pictures[0] = memalign(64, (size_t)bytes);
        pictures[1] = pictures[0] ? memalign(64, (size_t)bytes) : NULL;
        if (!pictures[1]) {
            free(pictures[0]);
            pictures[0] = NULL;
        }
        picture_bytes = pictures[0] ? bytes : 0;
        current = 0;
    }
    picture = pictures[current];
    return picture;
}

/* the other picture's area for the decodes to come, once the last shown
 * is the GS's to read */
void ps2_mpeg_turn(void)
{
    if (pictures[current ^ 1]) {
        current ^= 1;
        picture = pictures[current];
    }
}

/* the decoder's waits for the stream's reads since the last ask, in us,
 * and the reads' own time in read */
uint32_t ps2_mpeg_read_us(uint32_t *read)
{
    uint32_t us = wait_us;

    *read = read_us;
    read_us = wait_us = 0;
    return us;
}

/* the clock, in us, for the movie's timing (engine/sa1/movie.c): its own
 * reads keep this file's count of it going while a movie plays */
uint32_t ps2_mpeg_us(void)
{
    return sceKernelGetSystemTimeLow();
}

/* the movie's video at path opened, and its pictures a second, from its
 * sequence head's frame rate code, in rate. 0 where it doesn't open, or
 * its head is no MPEG-1 sequence's */
int ps2_mpeg_open(const char *path, double *rate)
{
    static const double rates[16] = {0, 24000.0 / 1001, 24, 25, 30000.0 / 1001, 30, 50, 60000.0 / 1001, 60};
    uint8_t head[8];

    if (!(video = fopen(path, "rb"))) {
        return 0;
    }
    if (fread(head, 1, sizeof head, video) != sizeof head || head[0] != 0 || head[1] != 0 || head[2] != 1 ||
        head[3] != 0xb3 || rates[head[7] & 15] == 0) {
        fclose(video);
        video = NULL;
        return 0;
    }
    *rate = rates[head[7] & 15];
    fseek(video, 0, SEEK_SET);
    ps2_heap_lend(console_ram, WORK_SIZE);
    ps2_heap_lending(1);
    for (int i = 0; i < RING; i++) {
        if (!ring[i] && !(ring[i] = memalign(64, BLOCK))) {
            ps2_heap_lending(0);
            ps2_mpeg_close();
            return 0;
        }
    }
    filled = taken = sent = 0;
    reader_stop = 0;
    {
        ee_sema_t free_sema = {.init_count = RING, .max_count = RING};
        ee_sema_t full_sema = {.init_count = 0, .max_count = RING + 1};
        ee_sema_t done_sema = {.init_count = 0, .max_count = 1};
        ee_thread_t thread = {.func = (void *)read_ahead,
                              .stack = reader_stack,
                              .stack_size = READER_STACK,
                              .gp_reg = &_gp,
                              .initial_priority = 1};

        free_slots = CreateSema(&free_sema);
        full_slots = CreateSema(&full_sema);
        reader_done = CreateSema(&done_sema);
        reader = free_slots >= 0 && full_slots >= 0 && reader_done >= 0 ? CreateThread(&thread) : -1;
        if (reader < 0 || StartThread(reader, NULL) < 0) {
            fprintf(stderr, "sa1: the movie's reader didn't start\n");
            ps2_heap_lending(0);
            ps2_mpeg_close();
            return 0;
        }
    }
    sequence = NULL;
    dma_channel_initialize(DMA_CHANNEL_toIPU, NULL, 0);
    MPEG_Initialize(send_block, NULL, sequence_start, NULL, &picture_time);
    ps2_heap_lending(0);
    return 1;
}

/* the next picture in the order it shows, its sides in width and height.
 * NULL at the stream's end */
const void *ps2_mpeg_next(int *width, int *height)
{
    s64 time;

    int got;

    if (!video) {
        return NULL;
    }
    ps2_heap_lending(1);
    got = MPEG_Picture(picture, &time);
    ps2_heap_lending(0);
    if (!got || !sequence) {
        return NULL;
    }
    *width = sequence->m_Width;
    *height = sequence->m_Height;
    return picture;
}

/* the DMA to the IPU stopped where it still runs: once the decoder stops
 * reading, at the video's end or a skip, the IPU's FIFO stays full and the
 * last block never ends. the channel is held, its start bit cleared, and
 * the DMA let go again, as the EE's manual stops a channel */
static void stop_to_ipu(void)
{
    volatile uint32_t *chcr = (volatile uint32_t *)0x1000b400;
    volatile uint32_t *enabler = (volatile uint32_t *)0x1000f520;
    volatile uint32_t *enablew = (volatile uint32_t *)0x1000f590;

    if (!(*chcr & 0x100)) {
        return;
    }
    uint32_t held = *enabler;

    *enablew = held | 0x10000;
    *chcr &= ~0x100U;
    *enablew = held;
}

void ps2_mpeg_close(void)
{
    if (!video) {
        return;
    }
    stop_to_ipu();
    MPEG_Destroy();
    /* the reader stopped before its file and blocks go: a read under way
     * ends first */
    if (reader >= 0) {
        reader_stop = 1;
        SignalSema(free_slots);
        WaitSema(reader_done);
        DeleteThread(reader);
        reader = -1;
    }
    for (int *sema = &free_slots; sema; sema = sema == &free_slots ? &full_slots : sema == &full_slots ? &reader_done : NULL) {
        if (*sema >= 0) {
            DeleteSema(*sema);
            *sema = -1;
        }
    }
    fclose(video);
    video = NULL;
    free(pictures[0]);
    free(pictures[1]);
    pictures[0] = pictures[1] = picture = NULL;
    picture_bytes = 0;
    for (int i = 0; i < RING; i++) {
        free(ring[i]);
        ring[i] = NULL;
    }
    fprintf(stderr, "sa1: the movie's decoder used %u KB of the work area\n", (unsigned)(ps2_heap_lend_end() >> 10));
}

/* the PS2's sampling profiler, which the settings' sample 1 starts: the EE's
 * timer 1 interrupts about a thousand times a second, and each time the
 * program counter the interrupt stopped, as the kernel gives it, counts in a bucket of
 * 64 bytes of code. the buckets span the program's own code and the
 * console's RAM, where the loader's programs lie. at the run's end the
 * counts go to profile.bin beside the program, which
 * engine/tools/ps2profile.py names by the link's symbols.
 *
 * profile.bin is a head, PROFILE_MAGIC, then the bucket's bytes' log2, then
 * for each span its first address and its count of buckets, then the
 * buckets' counts, 32 bits each, the spans' in order */
#include <kernel.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "psp.h"

#define PROFILE_MAGIC 0x46524250U /* PBRF */
#define BUCKET_SHIFT 6
/* the EE's timer 1, by its registers' addresses: its count, mode and
 * compare value. its clock is the bus's, 147.456 MHz, over 256 */
#define T1_COUNT ((volatile uint32_t *)0x10000800)
#define T1_MODE ((volatile uint32_t *)0x10000810)
#define T1_COMP ((volatile uint32_t *)0x10000820)
#define MODE_BUS_256 2U
#define MODE_ZRET (1U << 6)
#define MODE_CUE (1U << 7)
#define MODE_CMPE (1U << 8)
#define MODE_EQUF (1U << 10)
#define INTERVAL 576U /* a thousandth of a second */

/* the program's code, as gdfs.c knows it: the link gives __executable_start
 * the code's first byte (engine/mk/ps2.mk) and etext its end */
extern char __executable_start[], etext[];

struct span {
    uint32_t first, buckets;
    uint32_t *counts;
};

static struct span spans[2];
static uint32_t samples, outside;
/* the samples count from the run's first report on (main.c's at ten
 * seconds), as the pictures' times do (the baseline's steady reports): the
 * load's work before, the disc's decompression and the textures' making,
 * stays out. ticks counts every sample, for the stall's watch */
static volatile int counting;
static uint32_t ticks;
/* the settings' sample_from and sample_until: the vsyncs the samples count
 * between, to see one stretch of a run */
unsigned long ps2_profile_from, ps2_profile_until = ~0UL;
static int handler_id = -1;

/* the watch of a stall: the last samples' addresses, and a thread above the
 * game's, which each thousandth sample wakes. where the run's vsyncs stand
 * still for STALL_SECONDS of samples, it says where the EE was, once a
 * stall: in a wait of the kernel's, the samples lie outside the spans */
#define RING 64
#define STALL_SECONDS 3
extern unsigned long native_vsyncs;
extern void *_gp;
static uint32_t ring[RING];
static int watch_sema = -1;
static uint8_t watch_stack[16 * 1024] __attribute__((aligned(16)));

/* the last samples, the oldest first, most of them, for report.c's screen:
 * none where no profile runs */
int ps2_watch_samples(uint32_t *out, int most)
{
    uint32_t now = ticks;
    int n = now < RING ? (int)now : RING;

    n = n < most ? n : most;
    for (int i = 0; i < n; i++) {
        out[i] = ring[(now - (uint32_t)n + (uint32_t)i) % RING];
    }
    return n;
}

static void watch(void *arg)
{
    unsigned long last = 0;
    int still = 0, said = 0;

    (void)arg;
    for (;;) {
        WaitSema(watch_sema);
        if (native_vsyncs != last) {
            last = native_vsyncs;
            still = said = 0;
            continue;
        }
        if (++still < STALL_SECONDS || said) {
            continue;
        }
        said = 1;
        fprintf(stderr, "sa1: the vsyncs stand at %lu for %d s; the EE's last sampled addresses:", last, still);
        for (int i = 0; i < RING; i++) {
            fprintf(stderr, " %08x", (unsigned)ring[(ticks + i) % RING]);
        }
        fprintf(stderr, "\n");
    }
}

/* the kernel's dispatch of an interrupt takes exceptions of its own, so
 * COP0's EPC no longer holds the stopped code's address when the handler
 * runs: AddIntcHandler2 gives it as addr */
static s32 sample(s32 cause, void *arg, void *addr)
{
    uint32_t pc = (uint32_t)(uintptr_t)addr;

    (void)cause;
    (void)arg;
    ring[ticks % RING] = pc;
    ticks++;
    if (watch_sema >= 0 && ticks % 1000 == 0) {
        iSignalSema(watch_sema);
    }
    if (!counting || native_vsyncs < ps2_profile_from || native_vsyncs >= ps2_profile_until) {
        goto counted;
    }
    samples++;
    for (int i = 0; i < 2; i++) {
        uint32_t at = pc - spans[i].first;

        if (spans[i].counts && at < spans[i].buckets << BUCKET_SHIFT) {
            spans[i].counts[at >> BUCKET_SHIFT]++;
            goto counted;
        }
    }
    outside++;
counted:
    *T1_MODE = MODE_BUS_256 | MODE_ZRET | MODE_CUE | MODE_CMPE | MODE_EQUF;
    /* no ExitHandler: ps2sdk's enables interrupts here, inside the kernel's
     * dispatch, where another interrupt then lands and can lose a file
     * read's signal, which hangs the read. the kernel's return restores
     * them */
    return -1;
}

static void span_make(struct span *s, uint32_t first, uint32_t bytes)
{
    s->first = first;
    s->buckets = (bytes + (1U << BUCKET_SHIFT) - 1) >> BUCKET_SHIFT;
    s->counts = calloc(s->buckets, sizeof *s->counts);
    if (!s->counts) {
        s->buckets = 0;
    }
}

void ps2_profile_start(void)
{
    span_make(&spans[0], (uint32_t)(uintptr_t)__executable_start,
              (uint32_t)(etext - __executable_start));
    span_make(&spans[1], (uint32_t)(uintptr_t)console_ram, CONSOLE_RAM_SIZE);
    {
        ee_sema_t sema = {.init_count = 0, .max_count = 1};
        ee_thread_t thread = {.func = (void *)watch,
                              .stack = watch_stack,
                              .stack_size = sizeof watch_stack,
                              .gp_reg = &_gp,
                              .initial_priority = 0x10};
        int id;

        if ((watch_sema = CreateSema(&sema)) >= 0 && (id = CreateThread(&thread)) >= 0) {
            StartThread(id, NULL);
        }
    }
    handler_id = AddIntcHandler2(INTC_TIM1, sample, 0, NULL);
    if (handler_id < 0) {
        fprintf(stderr, "sa1: no profile: timer 1's interrupt takes no handler\n");
        return;
    }
    *T1_COUNT = 0;
    *T1_COMP = INTERVAL;
    *T1_MODE = MODE_BUS_256 | MODE_ZRET | MODE_CUE | MODE_CMPE | MODE_EQUF;
    EnableIntc(INTC_TIM1);
    fprintf(stderr, "sa1: the profile samples the EE a thousand times a second\n");
}

void ps2_profile_count(void)
{
    counting = 1;
}

void ps2_profile_write(const char *path)
{
    uint32_t head[2] = {PROFILE_MAGIC, BUCKET_SHIFT};
    FILE *out;

    if (handler_id < 0) {
        return;
    }
    DisableIntc(INTC_TIM1);
    *T1_MODE = 0;
    if (!(out = fopen(path, "wb"))) {
        fprintf(stderr, "sa1: can't write the profile at %s\n", path);
        return;
    }
    fwrite(head, sizeof head, 1, out);
    for (int i = 0; i < 2; i++) {
        uint32_t span[2] = {spans[i].first, spans[i].buckets};

        fwrite(span, sizeof span, 1, out);
    }
    for (int i = 0; i < 2; i++) {
        if (spans[i].buckets) {
            fwrite(spans[i].counts, sizeof(uint32_t), spans[i].buckets, out);
        }
    }
    fclose(out);
    fprintf(stderr, "sa1: the profile holds %u samples, %u outside its spans, in %s\n",
            (unsigned)samples, (unsigned)outside, path);
}

/* what a console run leaves when it stops: its log, kept on the card as it
 * goes, and a report on the screen.
 *
 * the log (main.c's stderr) is a file's, line by line, and the link wraps
 * the C library's _write (engine/mk/ps2.mk), so the log's last TAIL lines
 * stay here too. a file on a drive's FAT, the memory card emulator's SD or
 * a USB drive's, stands written only once it is closed, so a run that froze
 * left none of its log there: where ps2_log_open's commits are on,
 * ps2_log_commit closes the file and opens it again at its end, at each of
 * main.c's reports (ten seconds apart) and as the GS's wait says it is
 * stuck (gs.cpp). a run over PCSX2's host keeps its file open, as its
 * writes land at once.
 *
 * the report (ps2_report_show) takes the screen from the game: VIF1's and
 * the GIF's DMA stop, and ps2sdk's debug text prints why, the vsync, the
 * game's thread's state, the DMA's and VIF1's registers, the EE's addresses
 * a profile last sampled (profile.c, under sample 1), the registers of an
 * exception, and the log's last lines. it comes where the EE takes an
 * exception in the game's code (ps2_report_catch), or where the vsyncs
 * stand still for STALL_SHOW seconds (ps2_watch_start): a photograph of the
 * screen says what the log would. an address names its function by the
 * run's main.elf's symbols */
#include <debug.h>
#include <delaythread.h>
#include <ee_debug.h>
#include <errno.h>
#include <fcntl.h>
#include <kernel.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern unsigned long native_vsyncs;
int ps2_file_sema(void);
extern int ps2_interlaced;

/* ps2sdk's debug text (init_scr) sets NTSC's 480i, which a line doubler or
 * an upscaler shows soft: at 480p, the game's own mode, its 640 by 224
 * shows each line twice (MAGV 1). the display is gsKit's for 480p (gs.cpp),
 * DX 312 and MAGH 1, the 448 lines centred in 480 */
static void scr_480p(void)
{
    SetGsCrt(0, 0x50, 0);
    *(volatile uint64_t *)0x12000000 = 0xff62;             /* PMODE: circuit 2 */
    *(volatile uint64_t *)0x12000090 = 0x1400;             /* DISPFB2: 640 wide at 0 */
    *(volatile uint64_t *)0x120000a0 = 0x001bf4ff08833138; /* DISPLAY2: DX 312 DY 51 MAGH 1 MAGV 1, 1280 by 448 */
}

#define TAIL 22
#define TAIL_WIDTH 100

static char tail[TAIL][TAIL_WIDTH];
static int tail_line, tail_column;

static const char *log_path;
static int log_fd = -1, log_commits;
static int game_thread = -1;
static const char *shadow_path;
static int shadow_fd = -1;
static void log_buffer_set(FILE *log);

int __real__write(int fd, const void *bytes, size_t count);
void ps2_file_wrote(int fd, int wrote); /* files.c */
int __wrap__write(int fd, const void *bytes, size_t count);

int __wrap__write(int fd, const void *bytes, size_t count)
{
    /* the log's lines, or before it opens the console's output, which a
     * boot that stands says why on */
    if (fd >= 0 && (fd == log_fd || (log_fd < 0 && (fd == 1 || fd == 2)))) {
        const char *b = bytes;

        for (size_t i = 0; i < count; i++) {
            if (b[i] == '\n') {
                tail[tail_line][tail_column] = 0;
                tail_line = (tail_line + 1) % TAIL;
                tail_column = 0;
            } else if (tail_column < TAIL_WIDTH - 1) {
                tail[tail_line][tail_column++] = b[i];
            }
        }
        tail[tail_line][tail_column] = 0;
    }
    int wrote = __real__write(fd, bytes, count);

    ps2_file_wrote(fd, wrote);

    /* the drive's copy takes the log's writes too */
    if (fd >= 0 && fd == log_fd && shadow_fd >= 0) {
        ps2_file_wrote(shadow_fd, __real__write(shadow_fd, bytes, count));
    }
    return wrote;
}

/* a copy of the log at path on a drive, its file closed and opened again at
 * each commit as a drive's own log is: a run PS2Link starts from host:, whose
 * disc is a drive's, writes to the drive as a run from the drive does, its
 * log on the host still (main.c) */
void ps2_log_shadow(const char *path)
{
    shadow_path = path;
    shadow_fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    fflush(stderr);
    log_buffer_set(stderr);
}

/* a log on a drive's card goes in blocks, written at each commit or as a
 * block fills: a line at a time, each its own write to the card, stood
 * Station Square's load still for half a minute and more on an MMCE. a run
 * that freezes loses what its block held. the host's goes line by line */
static char log_block[32 * 1024];

static void log_buffer_set(FILE *log)
{
    if (log_commits || shadow_fd >= 0) {
        setvbuf(log, log_block, _IOFBF, sizeof log_block);
    } else {
        setvbuf(log, NULL, _IOLBF, BUFSIZ);
    }
}

/* the log at path, line by line, its last lines kept; commits 1 closes and
 * opens it again at each ps2_log_commit. NULL where it doesn't open */
FILE *ps2_log_open(const char *path, int commits)
{
    FILE *log;

    log_path = path;
    log_commits = commits;
    game_thread = GetThreadId();
    /* an MMCE's run left its card's old log as it was, its own lines on the
     * screen only: a truncate of a file that lies there can fail where a
     * new file's open doesn't, so the old one goes first */
    if (!(log = fopen(path, "w"))) {
        int first = errno;

        if (remove(path) != 0 || !(log = fopen(path, "w"))) {
            fprintf(stderr, "sa1: can't write the log, %s: errno %d, then %d\n", path, first, errno);
            return NULL;
        }
        fprintf(log, "sa1: the log's open as it lay failed, errno %d; it opened once removed\n", first);
    }
    log_buffer_set(log);
    log_fd = fileno(log);
    return log;
}

void ps2_log_commit(void)
{
    if (shadow_fd >= 0) {
        close(shadow_fd);
        shadow_fd = open(shadow_path, O_WRONLY | O_APPEND);
    }
    if (!log_commits || log_fd < 0) {
        return;
    }
    fflush(stderr);
    if (freopen(log_path, "a", stderr)) {
        log_buffer_set(stderr);
        log_fd = fileno(stderr);
    } else {
        log_fd = -1;
    }
}

/* the log's file closed, as the program leaves: its writes stand */
void ps2_log_close(void)
{
    fflush(stderr);
    if (log_fd >= 0) {
        fclose(stderr);
        log_fd = -1;
    }
}

/* a profile's last sampled addresses (profile.c) */
int ps2_watch_samples(uint32_t *out, int most);

void ps2_report_show(const char *why, const EE_RegFrame *frame) __attribute__((noreturn));

/* the code's watch: a sum of each CODE_BLOCK bytes of the program's code,
 * from 0x00100000, where the EE loads it, to etext, taken at the program's
 * start, and each second the watch sums a sixteenth of them again. a block
 * whose sum changed goes to the log, its address, the vsync that found it
 * and its words, which the build's ELF holds as they should be. a USB run
 * took a reserved instruction where the ELF holds a load: something wrote
 * over the code, and when and what it wrote say whose it was. the sums
 * read the code through the uncached mirror, as a DMA's write to memory
 * leaves the data cache's copy as it was */
#define CODE_BLOCK 1024
#define CODE_TOLD 8
extern char etext[];
#define CODE_FIRST ((char *)0x00100000)
static uint32_t *code_sums;
static uint32_t code_blocks, code_next, code_told;
static uint32_t code_changed[CODE_TOLD];
static unsigned long code_found[CODE_TOLD];

/* the sums the code's blocks should have, as the build's step writes them
 * into SONICADV.ELF after its strip (engine/tools/ps2sums.py), found by the
 * two words of magic. a code changed before main, as a launcher's leftover
 * DMA can leave it, differs from them, where the boot's own sums can't see
 * it: on the console a word at 0x2eaac4 was 00000001 at a crash in two
 * links, whose code there differed, with no change after main. count 0 is
 * a table no step filled, as a link's main.elf has */
#define CODE_MOST 3072
struct code_table {
    uint32_t magic[2];
    const char *first, *last;
    uint32_t count;
    uint32_t sums[CODE_MOST];
};
volatile struct code_table ps2_code_table = {{0x31415305u, 0x6d757303u}, CODE_FIRST, etext, 0, {0}};
/* the path usb.cpp found the program at on its drive: empty for one started
 * from anywhere else, whose argv[0] names it */
char ps2_program_path[256];
static volatile int code_mending;

static const volatile uint32_t *code_words(uint32_t block)
{
    return (const volatile uint32_t *)((uintptr_t)(CODE_FIRST + block * CODE_BLOCK) | 0x20000000);
}

static uint32_t code_sum(uint32_t block)
{
    const volatile uint32_t *w = code_words(block);
    uint32_t s = 0;

    for (int i = 0; i < CODE_BLOCK / 4; i++) {
        s = ((s << 5) | (s >> 27)) ^ w[i];
    }
    return s;
}

void ps2_code_watch_start(void)
{
    uint32_t blocks = (uint32_t)(etext - CODE_FIRST) / CODE_BLOCK;

    if (code_sums || !(code_sums = malloc(blocks * sizeof *code_sums))) {
        return;
    }
    for (uint32_t b = 0; b < blocks; b++) {
        code_sums[b] = code_sum(b);
    }
    code_blocks = blocks;
}

/* the code's blocks that differ from the build's sums, mended from the
 * program's own file, program, as it lies on its drive: the log tells the
 * words each held and the file's, and the report lists them as found at
 * the vsync of the mend. the words go to memory past the data cache, then
 * the instruction cache lets its old copies go */
void ps2_code_mend(const char *program)
{
    struct {
        uint8_t ident[16];
        uint16_t type, machine;
        uint32_t version, entry, phoff, shoff, flags;
        uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
    } head;
    struct {
        uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
    } seg;
    uint32_t words[CODE_BLOCK / 4];
    FILE *file = NULL;
    int told = 0, bad = 0;

    if (ps2_code_table.count == 0) {
        fprintf(stderr, "sa1: the program holds no sums of its code\n");
        return;
    }
    if (ps2_code_table.count != code_blocks) {
        fprintf(stderr, "sa1: the program's sums count %u blocks of its code, not %u\n",
                (unsigned)ps2_code_table.count, (unsigned)code_blocks);
        return;
    }
    code_mending = 1;
    for (uint32_t b = 0; b < code_blocks; b++) {
        uint32_t at = (uint32_t)(uintptr_t)(CODE_FIRST + b * CODE_BLOCK), found = 0;
        volatile uint32_t *memory = (volatile uint32_t *)(uintptr_t)(at | 0x20000000);

        if (code_sum(b) == ps2_code_table.sums[b]) {
            continue;
        }
        if (bad++ == 0 && (!program || !(file = fopen(program, "rb")) || fread(&head, sizeof head, 1, file) != 1 ||
                           memcmp(head.ident, "\177ELF", 4) != 0)) {
            fprintf(stderr, "sa1: the code differs from the build's at %08x, and %s won't mend it\n", (unsigned)at,
                    program ? program : "(no path)");
            break;
        }

        for (uint16_t p = 0; p < head.phnum && !found; p++) {
            if (fseek(file, (long)(head.phoff + p * head.phentsize), SEEK_SET) != 0 || fread(&seg, sizeof seg, 1, file) != 1) {
                break;
            }
            if (seg.type == 1 && at >= seg.vaddr && at + CODE_BLOCK <= seg.vaddr + seg.filesz) {
                found = fseek(file, (long)(seg.offset + (at - seg.vaddr)), SEEK_SET) == 0 &&
                        fread(words, sizeof words, 1, file) == 1;
            }
        }
        if (!found) {
            fprintf(stderr, "sa1: can't read the code at %08x from %s\n", (unsigned)at, program);
            continue;
        }
        for (int w = 0; w < CODE_BLOCK / 4; w++) {
            if (memory[w] != words[w] && told++ < 64) {
                fprintf(stderr, "sa1: at %08x the code held %08x, the program %08x\n", (unsigned)(at + w * 4),
                        (unsigned)memory[w], (unsigned)words[w]);
            }
        }
        FlushCache(0);
        for (int w = 0; w < CODE_BLOCK / 4; w++) {
            memory[w] = words[w];
        }
        code_sums[b] = code_sum(b);
        fprintf(stderr, "sa1: the code at %08x %s\n", (unsigned)at,
                code_sums[b] == ps2_code_table.sums[b] ? "is mended" : "still differs: the file isn't the build's");
        if (code_told < CODE_TOLD) {
            code_changed[code_told] = at;
            code_found[code_told++] = native_vsyncs;
        }
    }
    FlushCache(2);
    code_mending = 0;
    if (file) {
        fclose(file);
    }
    fprintf(stderr, "sa1: %d blocks of the code differed from the build's\n", bad);
}

/* count blocks from the last checked on: each whose sum changed goes to
 * the log, the first CODE_TOLD with their words */
static void code_check(uint32_t count)
{
    for (; count > 0 && code_blocks; count--) {
        uint32_t b = code_next, s = code_sum(b);

        code_next = (code_next + 1) % code_blocks;
        if (s == code_sums[b]) {
            continue;
        }
        code_sums[b] = s;
        if (code_told >= CODE_TOLD) {
            continue;
        }
        code_changed[code_told] = (uint32_t)(uintptr_t)(CODE_FIRST + b * CODE_BLOCK);
        code_found[code_told++] = native_vsyncs;
        fprintf(stderr, "sa1: the code at %08x changed, found by vsync %lu; its words:\n",
                (unsigned)(uintptr_t)(CODE_FIRST + b * CODE_BLOCK), native_vsyncs);
        for (int i = 0; i < CODE_BLOCK / 4; i += 8) {
            const volatile uint32_t *w = code_words(b) + i;

            fprintf(stderr, "sa1: %08x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    (unsigned)(uintptr_t)(CODE_FIRST + b * CODE_BLOCK + i * 4), (unsigned)w[0], (unsigned)w[1],
                    (unsigned)w[2], (unsigned)w[3], (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]);
        }
    }
}

/* the watch of a stall: a thread above the game's, which waits on the GS by
 * spinning, that wakes each second by DelayThread's alarm, as the sound's
 * thread does. where the vsyncs stand still for STALL_SHOW seconds, the
 * report takes the screen: a load from a drive takes some seconds, a freeze
 * minutes. a watch woken by timer 1's interrupt, as the profile is, had
 * the game's first file read stop in the kernel's alarms (a load from 0 at
 * 0x82000), in PCSX2 */
#define STALL_SHOW 30
extern void *_gp;
static volatile int watch_off;
static uint8_t watch_stack[8 * 1024] __attribute__((aligned(16)));

static void watch(void *arg)
{
    unsigned long last = (unsigned long)-1;
    int still = 0;

    (void)arg;
    for (;;) {
        DelayThread(1000000);
        if (!watch_off && !code_mending) {
            code_check(code_blocks / 16 + 1);
        }
        if (native_vsyncs != last || watch_off) {
            last = native_vsyncs;
            still = 0;
        } else if (++still >= STALL_SHOW) {
            ps2_report_show("the vsyncs stood still for 30 s", NULL);
        }
    }
}

void ps2_watch_start(void)
{
    static int started;
    ee_thread_t thread = {.func = (void *)watch,
                          .stack = watch_stack,
                          .stack_size = sizeof watch_stack,
                          .gp_reg = &_gp,
                          .initial_priority = 1};
    int id;

    if (!started && (id = CreateThread(&thread)) >= 0) {
        started = 1;
        StartThread(id, NULL);
    }
}

/* the run ended as it means to: its stand at its end is no stall */
void ps2_watch_stop(void)
{
    watch_off = 1;
}

#define REG(a) (*(volatile uint32_t *)(a))

static const char *cause_name(uint32_t code)
{
    static const char *const names[16] = {
        "interrupt",        "TLB modified",      "TLB miss on a load", "TLB miss on a store",
        "address on a load", "address on a store", "bus on a fetch",     "bus on a load or store",
        "syscall",          "break",             "reserved instruction", "coprocessor unusable",
        "overflow",         "trap",              "",                   ""};

    return code < 16 ? names[code] : "";
}

/* the report on the screen, from now on the console's: never returns */
void ps2_report_show(const char *why, const EE_RegFrame *frame) __attribute__((noreturn));

void ps2_report_show(const char *why, const EE_RegFrame *frame)
{
    uint32_t chcr = REG(0x10009000), madr = REG(0x10009010), qwc = REG(0x10009020), tadr = REG(0x10009030);
    uint32_t vif_stat = REG(0x10003c00), vif_code = REG(0x10003c80), gif_stat = REG(0x10003020);
    uint32_t csr = REG(0x12001000);
    uint32_t seen[64], at[16], counts[16];
    int n = ps2_watch_samples(seen, 64), kinds = 0;
    ee_thread_status_t game;
    int known = game_thread >= 0 && ReferThreadStatus(game_thread, &game) >= 0;

    /* VIF1's and the GIF's DMA stop, VIF1 and the GIF reset, so the debug
     * text's own DMA reaches the GS */
    ps2_watch_stop();
    /* an exception's thread flushes what it wrote last: a lock it holds
     * takes it again. the watch's leaves the log's buffer, which the game
     * may hold */
    if (frame) {
        fflush(stderr);
    }
    REG(0x10009000) = 0;
    REG(0x1000a000) = 0;
    REG(0x10003c10) = 1;
    REG(0x10003000) = 1;
    init_scr();
    if (!ps2_interlaced) {
        scr_480p();
    }
    scr_setCursor(0);
    scr_printf("\n  sa1: %s, at vsync %lu\n\n", why, native_vsyncs);
    if (frame) {
        uint32_t code = (frame->cause >> 2) & 31;

        scr_printf("  exception %u (%s): EPC %08x BadVAddr %08x\n", (unsigned)code, cause_name(code),
                   (unsigned)frame->epc, (unsigned)frame->badvaddr);
        scr_printf("  ra %08x sp %08x a0 %08x a1 %08x v0 %08x\n", (unsigned)frame->ra[0], (unsigned)frame->sp[0],
                   (unsigned)frame->a0[0], (unsigned)frame->a1[0], (unsigned)frame->v0[0]);
        scr_printf("  s0 %08x s1 %08x s2 %08x s3 %08x t9 %08x\n", (unsigned)frame->s0[0], (unsigned)frame->s1[0],
                   (unsigned)frame->s2[0], (unsigned)frame->s3[0], (unsigned)frame->t9[0]);
        /* the code checked whole: the blocks that changed since the start,
         * and the word at EPC, as memory holds it */
        code_check(code_blocks);
        if ((uintptr_t)frame->epc >= 0x00100000 && (uintptr_t)frame->epc < 0x02000000 && !(frame->epc & 3)) {
            scr_printf("  the word at EPC: %08x\n",
                       (unsigned)*(const volatile uint32_t *)((uintptr_t)frame->epc | 0x20000000));
        }
    }
    if (code_told) {
        scr_printf("  the code changed:");
        for (uint32_t i = 0; i < code_told; i++) {
            scr_printf(" %08x@%lu", (unsigned)code_changed[i], code_found[i]);
        }
        scr_printf("\n");
    }
    if (known) {
        scr_printf("  the game's thread: status %x, waits %u on %u%s\n", (unsigned)game.status,
                   (unsigned)game.waitType, (unsigned)game.waitId,
                   game.status & 4 && game.waitType == 2 && (int)game.waitId == ps2_file_sema() ? " (the file lock)" : "");
    }
    scr_printf("  D1 CHCR %08x MADR %08x QWC %x TADR %08x\n", (unsigned)chcr, (unsigned)madr, (unsigned)qwc,
               (unsigned)tadr);
    scr_printf("  VIF1 STAT %08x CODE %08x, GIF STAT %08x, GS CSR %08x\n", (unsigned)vif_stat, (unsigned)vif_code,
               (unsigned)gif_stat, (unsigned)csr);
    /* the sampled addresses, the most often first */
    for (int i = 0; i < n; i++) {
        int k = 0;

        while (k < kinds && at[k] != seen[i]) {
            k++;
        }
        if (k == kinds) {
            if (kinds == 16) {
                continue;
            }
            at[kinds] = seen[i];
            counts[kinds++] = 0;
        }
        counts[k]++;
    }
    if (kinds) {
        scr_printf("  the EE's last %d samples, the most often first:\n ", n);
        for (int shown = 0; shown < kinds && shown < 8; shown++) {
            int best = 0;

            for (int k = 1; k < kinds; k++) {
                best = counts[k] > counts[best] ? k : best;
            }
            scr_printf(" %08x x%u%s", (unsigned)at[best], (unsigned)counts[best], shown % 4 == 3 ? "\n " : "");
            counts[best] = 0;
        }
        scr_printf("\n");
    }
    scr_printf("  the log's last lines:\n");
    {
        /* the newest, as many as the screen's 28 rows of 16 lines hold
         * below: debug text past the last row isn't shown */
        int room = 27 - scr_getY(), shown = 0;

        for (int i = 0; i < TAIL && shown < room; i++) {
            shown += tail[(tail_line - i + TAIL) % TAIL][0] != 0;
        }
        /* the oldest of them first: age counts the lines back from the
         * newest */
        for (int age = shown - 1; age >= 0; age--) {
            int found = -1;

            for (int i = 0, k = 0; i < TAIL; i++) {
                int at = (tail_line - i + TAIL) % TAIL;

                if (tail[at][0] && k++ == age) {
                    found = at;
                    break;
                }
            }
            if (found >= 0) {
                scr_printf("  %.76s\n", tail[found]);
            }
        }
    }
    /* then the log too, where its file still takes it: the game may hold
     * the file lock, so the screen goes first */
    fprintf(stderr, "sa1: the report: %s, at vsync %lu\n", why, native_vsyncs);
    if (frame) {
        fprintf(stderr, "sa1: exception %u at EPC %08x, BadVAddr %08x, ra %08x, sp %08x\n",
                (unsigned)((frame->cause >> 2) & 31), (unsigned)frame->epc, (unsigned)frame->badvaddr,
                (unsigned)frame->ra[0], (unsigned)frame->sp[0]);
        if ((uintptr_t)frame->epc >= 0x00100000 && (uintptr_t)frame->epc < 0x02000000 && !(frame->epc & 3)) {
            const volatile uint32_t *w =
                (const volatile uint32_t *)(((uintptr_t)frame->epc & ~(uintptr_t)31) | 0x20000000);

            fprintf(stderr, "sa1: the words at %08x: %08x %08x %08x %08x %08x %08x %08x %08x\n",
                    (unsigned)(frame->epc & ~31U), (unsigned)w[0], (unsigned)w[1], (unsigned)w[2], (unsigned)w[3],
                    (unsigned)w[4], (unsigned)w[5], (unsigned)w[6], (unsigned)w[7]);
        }
    }
    ps2_log_commit();
    for (;;) {
        SleepThread();
    }
}

/* an exception in the game's code: its frame kept, and the thread goes on
 * at crashed, on a stack of its own, where the kernel's return lands, out
 * of the exception's level, with the interrupts the code had */
static EE_RegFrame crash;
static uint8_t crash_stack[16 * 1024] __attribute__((aligned(16)));

static void crashed(void) __attribute__((noreturn));

static void crashed(void)
{
    ps2_report_show("the EE took an exception", &crash);
}

static int caught(EE_RegFrame *frame)
{
    static int once;

    if (once++) {
        for (;;) {
        }
    }
    crash = *frame;
    frame->epc = (uint32_t)(uintptr_t)crashed;
    frame->sp[0] = (uint32_t)(uintptr_t)(crash_stack + sizeof crash_stack - 64);
    frame->sp[1] = frame->sp[2] = frame->sp[3] = 0;
    return 0;
}

/* the address and bus errors, a reserved instruction, an overflow and a
 * trap. ee_dbg_install takes the TLB's refills (causes 1 to 3) and a
 * coprocessor unusable (11) too, which the kernel's own answer: under
 * libeedebug's, the SIF's RPCs ended on a client of 0 at the game's first
 * file, in PCSX2. those go back to the kernel's handlers, and the kernel
 * keeps the interrupts, syscalls and breaks */
void ps2_report_catch(void)
{
    static const int causes[] = {4, 5, 6, 7, 10, 12, 13};
    void *refill[4], *unusable = GetExceptionHandler(11);

    for (int i = 1; i <= 3; i++) {
        refill[i] = GetExceptionHandler(i);
    }
    if (ee_dbg_install(1) < 0) {
        fprintf(stderr, "sa1: no exception's report: ee_dbg_install refused\n");
        return;
    }
    for (unsigned i = 0; i < sizeof causes / sizeof causes[0]; i++) {
        ee_dbg_set_level1_handler(causes[i], caught);
    }
    for (int i = 1; i <= 3; i++) {
        SetVTLBRefillHandler(i, refill[i]);
    }
    SetVCommonHandler(11, unusable);
    FlushCache(0);
    FlushCache(2);
}

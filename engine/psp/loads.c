/* the PSP reads a program as the Dreamcast does: the loader's read writes
 * the program's bytes over the last program at its address. the shim's
 * prs_decompress has decoded the disc's file there, the console's program,
 * and calls native_program_read with the file's name. the build's program of
 * that name, in programs/, then takes its place: its image, zeros for its
 * bss, and its names. a file of the disc that is no program has none there,
 * and its decoded bytes stand. the PS2's slice reads its programs by this
 * file too, under _EE (engine/mk/ps2.mk) */
#include <ctype.h>
#ifdef _EE
#include <kernel.h>
#else
#include <pspkernel.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "names.h"
#include "native.h"
#ifdef _EE
#include "pack.h"
#endif
#include "psp.h"

void port_stop(const char *what, const char *name, uint32_t number)
    __attribute__((noreturn));

/* the files of the disc that hold addresses of their own bytes, as the
 * console loads them, and that the build makes no program of: the fields'
 * messages, whose rows point at their lines, and the shooting stages'
 * paths, whose scenes point at their points. each is known by a part of
 * its name. no rule tells such a word from a number in a file of pictures
 * or of sound, so no other file is touched */
static int holds_own_addresses(const char *name)
{
    const char *base = strrchr(name, '/');

    base = base ? base + 1 : name;
    if (!strncasecmp(base, "shtpath", 7)) {
        return 1;
    }
    for (; *base; base++) {
        if (!strncasecmp(base, "_mes_", 5)) {
            return 1;
        }
    }
    return 0;
}

/* the console's address of console_ram's byte at at */
static uint32_t console_address(const char *at)
{
    return 0x0c000000U + CONSOLE_RAM_FIRST + (uint32_t)(at - console_ram);
}

void native_file_placed(const char *name, void *at, uint32_t bytes)
{
    char *start = at;
    uint32_t first, moved = 0;

    if (!holds_own_addresses(name) || start < console_ram ||
        bytes > CONSOLE_RAM_SIZE ||
        (size_t)(start - console_ram) > CONSOLE_RAM_SIZE - bytes ||
        (uintptr_t)start % 4 != 0) {
        return;
    }
    /* a word that is the console's address of one of the file's bytes
     * becomes the PSP's address of that byte */
    first = console_address(start);
    for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
        uint32_t word;

        memcpy(&word, start + i, sizeof word);
        if (word - first < bytes) {
            word = (uint32_t)(uintptr_t)(start + (word - first));
            memcpy(start + i, &word, sizeof word);
            moved++;
        }
    }
    if (native_trace) {
        fprintf(stderr, "sa1: %s holds %u addresses of its own bytes\n", name,
                (unsigned)moved);
    }
}

/* the folder the programs lie in: the PS2's run from host: whose disc is a
 * drive's reads the build's own from the host (engine/ps2/main.c) */
const char *native_program_folder = "programs/";

/* where the program of head goes, its image and its bss within the console's
 * memory, or a stop: file names it */
static char *program_place(const struct program_head *head, const char *file)
{
    char *image;

    if (head->magic != PROGRAM_MAGIC) {
        port_stop("PROGRAM", file, 0);
    }
    /* a program of another link calls and writes other places (names.h) */
    if (head->mark != psp_build_mark) {
        fprintf(stderr, "sa1: %s is another build's, mark %08x, not %08x\n", file,
                (unsigned)head->mark, (unsigned)psp_build_mark);
        fprintf(stderr, "sa1: copy SONICADV.ELF, names.bin and SA1PROG.PAK from one build\n");
        port_stop("BUILD", file, head->mark);
    }
    /* the link placed the program for a base, and its words hold addresses
     * of the program's own beside it */
    if (head->base != psp_base()) {
        port_stop("BASE", file, psp_base());
    }
    image = (char *)(uintptr_t)head->origin;
    if (image < console_ram || head->image_bytes > CONSOLE_RAM_SIZE ||
        head->bss_bytes > CONSOLE_RAM_SIZE - head->image_bytes ||
        (size_t)(image - console_ram) >
            CONSOLE_RAM_SIZE - head->image_bytes - head->bss_bytes) {
        port_stop("PLACE", file, head->origin);
    }
    return image;
}

/* the program's image is in place: its bss cleared, the caches made to hold
 * it, and its names read from names */
static void program_placed(const struct program_head *head, char *image, FILE *names)
{
    memset(image + head->image_bytes, 0, head->bss_bytes);
    /* the image holds code, and the last program's lay at the same
     * addresses: the processor's data cache may still hold some of the new
     * bytes, and its instruction cache the last program's code. the new
     * bytes go to memory, and the instruction cache gives up all it holds */
#ifdef _EE
    /* the PS2's kernel: 0 writes the data cache back, 2 empties the
     * instruction cache */
    FlushCache(0);
    FlushCache(2);
#else
    sceKernelDcacheWritebackAll();
    sceKernelIcacheInvalidateAll();
#endif
    psp_names_forget(head->origin,
                     head->origin + head->image_bytes + head->bss_bytes);
    if (names) {
        psp_names_read(names, head->base, 0);
    }
}

#ifdef _EE
/* a program from the programs' pack, decoded as it streams: its head, then
 * its image into its place, then its names (engine/ps2/pack.c) */
struct taking {
    struct program_head head;
    const char *file;
    char *image;
    uint32_t got;
    uint8_t *names;
    uint32_t names_bytes, names_room;
};

static int take_program(void *with, const uint8_t *bytes, uint32_t count)
{
    struct taking *t = with;

    while (count > 0) {
        uint32_t n;

        if (t->got < sizeof t->head) {
            n = (uint32_t)sizeof t->head - t->got;
            n = n < count ? n : count;
            memcpy((uint8_t *)&t->head + t->got, bytes, n);
            if (t->got + n == sizeof t->head) {
                t->image = program_place(&t->head, t->file);
            }
        } else if (t->got < sizeof t->head + t->head.image_bytes) {
            n = (uint32_t)sizeof t->head + t->head.image_bytes - t->got;
            n = n < count ? n : count;
            memcpy(t->image + (t->got - sizeof t->head), bytes, n);
        } else {
            n = count;
            if (t->names_bytes + n > t->names_room) {
                uint32_t room = (t->names_bytes + n) * 2;
                uint8_t *more = realloc(t->names, room);

                if (!more) {
                    return -1;
                }
                t->names = more;
                t->names_room = room;
            }
            memcpy(t->names + t->names_bytes, bytes, n);
            t->names_bytes += n;
        }
        t->got += n;
        bytes += n;
        count -= n;
    }
    return 0;
}

static int program_from_pack(const char *path)
{
    const struct pack_entry *e = ps2_pack_find(PACK_PROGRAMS, path);
    struct taking t = {{0, 0, 0, 0, 0, 0}, path, NULL, 0, NULL, 0, 0};
    FILE *names = NULL;

    if (!e) {
        return 0;
    }
    if (native_trace) {
        fprintf(stderr, "sa1: program %s from its pack, at vsync %lu\n", path, native_vsyncs);
    }
    if (ps2_pack_stream(PACK_PROGRAMS, e, take_program, &t) != 0 || !t.image ||
        t.got < sizeof t.head + t.head.image_bytes) {
        port_stop("READ", path, t.got);
    }
    if (t.names_bytes > 0) {
        names = fmemopen(t.names, t.names_bytes, "rb");
    }
    program_placed(&t.head, t.image, names);
    if (names) {
        fclose(names);
    }
    free(t.names);
    return 1;
}
#endif

void native_program_read(const char *file)
{
    char path[96];
    struct program_head head;
    size_t at;
    const char *dot = strrchr(file, '.');
    size_t stem = dot ? (size_t)(dot - file) : strlen(file);
    FILE *program;
    char *image;

#ifdef _EE
    snprintf(path, sizeof path, "PROGRAMS/");
    at = strlen(path);
    for (size_t i = 0; i < stem && at + 5 < sizeof path; i++) {
        path[at++] = (char)toupper((unsigned char)file[i]);
    }
    strcpy(path + at, ".BIN");
    if (program_from_pack(path)) {
        return;
    }
#endif
    snprintf(path, sizeof path, "%s", native_program_folder);
    at = strlen(path);
    for (size_t i = 0; i < stem && at + 5 < sizeof path; i++) {
        path[at++] = (char)toupper((unsigned char)file[i]);
    }
    strcpy(path + at, ".BIN");
    if (!(program = native_buffered(fopen(path, "rb")))) {
        return;
    }
    if (native_trace) {
        fprintf(stderr, "sa1: program %s, at vsync %lu\n", path, native_vsyncs);
    }
    if (fread(&head, sizeof head, 1, program) != 1) {
        port_stop("PROGRAM", file, 0);
    }
    image = program_place(&head, file);
    if (fread(image, 1, head.image_bytes, program) != head.image_bytes) {
        port_stop("READ", file, head.image_bytes);
    }
    program_placed(&head, image, program);
    fclose(program);
}

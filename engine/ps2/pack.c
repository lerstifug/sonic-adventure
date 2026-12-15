/* the PS2's reads of the packs (engine/native/pack.h, engine/ps2/PACKS.md).
 * each pack opens once, its table read whole into memory, and stays open: a
 * file the game asks for is a search of the table, where on an MMCE each
 * open took some 30 ms. a read of an entry's bytes is a seek, where the pack
 * doesn't lie there already, and one read of the IOP, straight into where
 * the bytes go, or for an entry LZ4 packs, reads of up to SCRATCH bytes of its
 * blocks, each block decoded into its place.
 *
 * the game's thread and the sound's both read the data's pack, the textures
 * and the sound banks: each read's seek and read go together under the
 * pack's semaphore, so neither moves the other's place between them. the
 * streams, the music, the voices and the movies, stay files of their own */
#include <errno.h>
#include <stdio.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <delaythread.h>
#include <kernel.h>

#include "native.h"
#include "pack.h"

#define SCRATCH (128U * 1024U)

static const char *const names[PACKS] = {"SA1DISC.PAK", "SA1DATA.PAK", "SA1PROG.PAK"};
extern const char *native_program_folder;

int ps2_packs_loose;

static struct {
    int fd;
    /* where the fd lies, or -1 where that isn't known */
    long at;
    uint32_t count;
    struct pack_entry *table;
    int lock;
} packs[PACKS] = {{-1, -1, 0, NULL, -1}, {-1, -1, 0, NULL, -1}, {-1, -1, 0, NULL, -1}};

static void pack_close(int p)
{
    if (packs[p].fd >= 0) {
        close(packs[p].fd);
    }
    if (packs[p].lock >= 0) {
        DeleteSema(packs[p].lock);
    }
    packs[p].lock = -1;
    free(packs[p].table);
    packs[p].fd = -1;
    packs[p].at = -1;
    packs[p].count = 0;
    packs[p].table = NULL;
}

/* count bytes at offset of pack p into bytes: 0, or -1 */
/* a failed seek or read tries again from where it failed, up to TRIES in
 * all, each failure in the log: an MMCE's read of a sound bank from the
 * disc's pack failed once with an I/O error, at the title, in a run a
 * launcher started (the same reads over PS2Link took none) */
#define TRIES 4

static int pack_read_at(int p, long offset, void *bytes, uint32_t count)
{
    uint8_t *to = bytes;
    int result = 0, tries = 0;

    if (packs[p].lock >= 0) {
        WaitSema(packs[p].lock);
    }
    while (count > 0) {
        int got = -1;

        if (packs[p].at != offset && lseek(packs[p].fd, offset, SEEK_SET) != offset) {
            packs[p].at = -1;
        } else {
            packs[p].at = offset;
            got = read(packs[p].fd, to, count);
        }
        if (got <= 0) {
            fprintf(stderr, "sa1: the pack %d's %s of %lu bytes at %ld failed: %d, errno %d\n", p,
                    packs[p].at == offset ? "read" : "seek", (unsigned long)count, offset, got, errno);
            packs[p].at = -1;
            if (++tries >= TRIES) {
                result = -1;
                break;
            }
            DelayThread(10000);
            continue;
        }
        to += got;
        offset += got;
        count -= (uint32_t)got;
        packs[p].at = offset;
    }
    if (packs[p].lock >= 0) {
        SignalSema(packs[p].lock);
    }
    return result;
}

static void pack_open(int p, const char *path)
{
    struct pack_head head;
    int fd = open(path, O_RDONLY);

    if (fd < 0) {
        return;
    }
    ee_sema_t sema = {0};

    sema.init_count = 1;
    sema.max_count = 1;
    packs[p].fd = fd;
    packs[p].at = 0;
    packs[p].lock = CreateSema(&sema);
    if (pack_read_at(p, 0, &head, sizeof head) != 0 || head.magic != SA_PACK_MAGIC || head.version != SA_PACK_VERSION ||
        head.count == 0 || head.count > (1U << 20) ||
        !(packs[p].table = malloc(head.count * sizeof(struct pack_entry))) ||
        pack_read_at(p, sizeof head, packs[p].table, head.count * sizeof(struct pack_entry)) != 0) {
        fprintf(stderr, "sa1: the pack %s doesn't read, and its files are read loose\n", path);
        pack_close(p);
        return;
    }
    packs[p].count = head.count;
    fprintf(stderr, "sa1: the pack %s holds %u files\n", path, (unsigned)head.count);
}

void ps2_packs_open(void)
{
    char path[256];
    const char *slash = strrchr(native_program_folder, '/');
    int folder = slash ? (int)(slash - native_program_folder) : 0;
    const char *last = folder > 0 ? native_program_folder + folder : native_program_folder;

    for (int p = 0; p < PACKS; p++) {
        pack_close(p);
    }
    if (ps2_packs_loose) {
        fprintf(stderr, "sa1: the settings' loose 1 reads the files loose, not from the packs\n");
        return;
    }
    pack_open(PACK_DISC, names[PACK_DISC]);
    pack_open(PACK_DATA, names[PACK_DATA]);
    /* the programs' pack lies where their folder does: host:programs/'s
     * beside it on the host */
    while (last > native_program_folder && last[-1] != '/' && last[-1] != ':') {
        last--;
    }
    snprintf(path, sizeof path, "%.*s%s", (int)(last - native_program_folder), native_program_folder,
             names[PACK_PROGRAMS]);
    pack_open(PACK_PROGRAMS, path);
}

const struct pack_entry *ps2_pack_find(int pack, const char *path)
{
    uint32_t id = pack_id(path), low = 0, high;

    if (pack < 0 || pack >= PACKS || packs[pack].fd < 0) {
        return NULL;
    }
    high = packs[pack].count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;

        if (packs[pack].table[mid].id < id) {
            low = mid + 1;
        } else {
            high = mid;
        }
    }
    return low < packs[pack].count && packs[pack].table[low].id == id ? &packs[pack].table[low] : NULL;
}

/* a raw entry's stream: where it starts in the pack, its size, where the
 * stream lies in it, and what its reads took, for the trace */
struct view {
    int pack;
    long base;
    uint32_t size, at, reads;
    clock_t took;
    /* a packed entry's bytes, decoded whole, which it reads from */
    uint8_t *memory;
    char path[48];
};

/* the most bytes of a packed entry its stream decodes into memory, and of
 * one as it lies that its stream reads whole into memory at its open: a
 * reader of small pieces, as fgets is of textures/files.txt, took a call to
 * the IOP a byte unbuffered, 19,726 of them and 10 s from an MMCE */
#define MEMORY_MOST (1024U * 1024U)
#define SMALL_MOST (64U * 1024U)

static int view_read(void *cookie, char *bytes, int count)
{
    struct view *v = cookie;
    uint32_t n = count < 0 ? 0 : (uint32_t)count;
    clock_t began = clock();

    n = n < v->size - v->at ? n : v->size - v->at;
    if (n == 0) {
        return 0;
    }
    if (v->memory) {
        memcpy(bytes, v->memory + v->at, n);
    } else if (pack_read_at(v->pack, v->base + (long)v->at, bytes, n) != 0) {
        errno = EIO;
        return -1;
    }
    v->at += n;
    v->reads++;
    v->took += clock() - began;
    return (int)n;
}

static fpos_t view_seek(void *cookie, fpos_t offset, int whence)
{
    struct view *v = cookie;
    long to = whence == SEEK_SET ? (long)offset : whence == SEEK_CUR ? (long)v->at + (long)offset
                                                                      : (long)v->size + (long)offset;

    if (to < 0) {
        errno = EINVAL;
        return -1;
    }
    v->at = (uint32_t)to;
    return (fpos_t)to;
}

static int view_close(void *cookie)
{
    struct view *v = cookie;

    if (native_trace) {
        fprintf(stderr, "sa1: pack's %s: %lu reads of %lu bytes in %lu us\n", v->path, (unsigned long)v->reads,
                (unsigned long)v->size, (unsigned long)v->took);
    }
    free(v->memory);
    free(v);
    return 0;
}

FILE *ps2_pack_fopen(int pack, const char *path)
{
    const struct pack_entry *e = ps2_pack_find(pack, path);
    struct view *v;
    FILE *file;

    if (!e || e->packed == SA_PACK_FOLDER || (e->packed != 0 && e->size > MEMORY_MOST) ||
        !(v = calloc(1, sizeof *v))) {
        return NULL;
    }
    /* a packed one, or a small one, whole into memory, which its reads take */
    if ((e->packed != 0 || e->size <= SMALL_MOST) &&
        (!(v->memory = malloc(e->size ? e->size : 1)) || ps2_pack_read(pack, e, v->memory) != 0)) {
        free(v->memory);
        free(v);
        return NULL;
    }
    v->pack = pack;
    v->base = (long)e->sector * SA_PACK_SECTOR;
    v->size = e->size;
    snprintf(v->path, sizeof v->path, "%s", path);
    if (!(file = funopen(v, view_read, NULL, view_seek, view_close))) {
        free(v->memory);
        free(v);
        return NULL;
    }
    /* each fread one read of the pack, straight into the reader's bytes */
    setvbuf(file, NULL, _IONBF, 0);
    return file;
}

/* the decoded bytes go where: into bytes, or to take */
struct out {
    uint8_t *bytes;
    int (*take)(void *with, const uint8_t *bytes, uint32_t count);
    void *with;
    uint8_t *block;
};

static int decode(int pack, const struct pack_entry *e, struct out *out)
{
    long base = (long)e->sector * SA_PACK_SECTOR;
    uint32_t blocks, *sizes = NULL, done = 0, held = 0, used = 0, read = 0;
    uint8_t *scratch;
    int result = -1;

    if (e->packed == 0) {
        /* as it lies: whole into bytes, or a scratch at a time to take */
        if (out->bytes) {
            return pack_read_at(pack, base, out->bytes, e->size);
        }
        if (!(scratch = malloc(SCRATCH))) {
            return -1;
        }
        for (uint32_t at = 0; at < e->size; at += held) {
            held = e->size - at < SCRATCH ? e->size - at : SCRATCH;
            if (pack_read_at(pack, base + (long)at, scratch, held) != 0 || out->take(out->with, scratch, held) != 0) {
                free(scratch);
                return -1;
            }
        }
        free(scratch);
        return 0;
    }
    if (!(scratch = malloc(SCRATCH))) {
        return -1;
    }
    /* the first piece holds the blocks' table */
    held = e->packed < SCRATCH ? e->packed : SCRATCH;
    if (pack_read_at(pack, base, scratch, held) != 0) {
        goto out;
    }
    read = held;
    memcpy(&blocks, scratch, 4);
    if (blocks == 0 || 4 + 4 * blocks > held || !(sizes = malloc(4 * blocks))) {
        goto out;
    }
    memcpy(sizes, scratch + 4, 4 * blocks);
    used = 4 + 4 * blocks;
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t packed = sizes[b] & ~SA_PACK_STORED, size = e->size - done < SA_PACK_BLOCK ? e->size - done : SA_PACK_BLOCK;
        uint8_t *to = out->bytes ? out->bytes + done : out->block;
        int got;

        if (packed > SA_PACK_BLOCK) {
            goto out;
        }
        /* the block whole in the scratch: what's left moves to its start,
         * and the next piece follows */
        if (held - used < packed) {
            uint32_t want;

            memmove(scratch, scratch + used, held - used);
            held -= used;
            used = 0;
            want = e->packed - read < SCRATCH - held ? e->packed - read : SCRATCH - held;
            if (held + want < packed || pack_read_at(pack, base + (long)read, scratch + held, want) != 0) {
                goto out;
            }
            read += want;
            held += want;
        }
        if (sizes[b] & SA_PACK_STORED) {
            got = packed == size ? (int)size : -1;
            if (got >= 0) {
                memcpy(to, scratch + used, size);
            }
        } else {
            got = pack_lz4_decode(scratch + used, packed, to, size);
        }
        if (got != (int)size || (!out->bytes && out->take(out->with, to, size) != 0)) {
            goto out;
        }
        used += packed;
        done += size;
    }
    result = done == e->size ? 0 : -1;
out:
    free(sizes);
    free(scratch);
    return result;
}

int ps2_pack_read(int pack, const struct pack_entry *entry, void *bytes)
{
    struct out out = {bytes, NULL, NULL, NULL};
    clock_t began = clock();
    int result = entry && entry->packed != SA_PACK_FOLDER ? decode(pack, entry, &out) : -1;

    if (native_trace) {
        fprintf(stderr, "sa1: pack's %08x: %lu bytes, %lu in the pack, in %lu us%s\n", (unsigned)(entry ? entry->id : 0),
                (unsigned long)(entry ? entry->size : 0), (unsigned long)(entry ? entry->packed : 0),
                (unsigned long)(clock() - began), result ? ", failed" : "");
    }
    return result;
}

int ps2_pack_stream(int pack, const struct pack_entry *entry,
                    int (*take)(void *with, const uint8_t *bytes, uint32_t count), void *with)
{
    struct out out = {NULL, take, with, NULL};
    int result;

    if (!entry || entry->packed == SA_PACK_FOLDER || !(out.block = malloc(SA_PACK_BLOCK))) {
        return -1;
    }
    result = decode(pack, entry, &out);
    free(out.block);
    return result;
}

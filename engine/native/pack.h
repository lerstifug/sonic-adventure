/* the packs a small console reads its files from (engine/ps2/PACKS.md): a few
 * large files, each opened once and kept open, where the card, a drive, the
 * network or a disc took each of thousands of files its own open and its own
 * reads. engine/tools/pack.cpp writes them, and engine/ps2/pack.c reads them.
 *
 * a pack is its head, then its table of entries, sorted by id, then each
 * entry's bytes from a sector's start, 2048 bytes, as a disc lays them and a
 * drive's DMA takes them whole. an entry is a file by its path, in the order
 * the game first reads them, so that a load reads forward through the pack.
 *
 * an entry's bytes lie as the file's, or packed by LZ4 in blocks of
 * SA_PACK_BLOCK bytes, each its own, so that a reader decodes a block at a time
 * into where the bytes go, with a buffer of one block: the entry starts with
 * its blocks' count, then each block's packed bytes, SA_PACK_STORED where the
 * block lies as it is, then the blocks */
#ifndef SA_PACK_H
#define SA_PACK_H

#include <stdint.h>

#define SA_PACK_MAGIC 0x4b504153U /* "SAPK" */
#define SA_PACK_VERSION 1U
#define SA_PACK_SECTOR 2048U
#define SA_PACK_BLOCK (64U * 1024U)
/* a block that lies as it is: its size's top bit */
#define SA_PACK_STORED 0x80000000U
/* an entry that is a folder: its packed size */
#define SA_PACK_FOLDER 0xffffffffU

struct pack_head {
    uint32_t magic, version;
    /* the entries, and the sector of the first entry's bytes */
    uint32_t count, first;
    uint32_t reserved[4];
};

struct pack_entry {
    /* pack_id of the path */
    uint32_t id;
    /* the sector its bytes start at */
    uint32_t sector;
    /* the file's bytes */
    uint32_t size;
    /* the bytes it takes in the pack where LZ4 packs it, its blocks' table
     * with them, 0 where it lies as the file does, SA_PACK_FOLDER for a folder */
    uint32_t packed;
};

/* a path's id: FNV-1a of its bytes in upper case, '\\' read as '/' */
static inline uint32_t pack_id(const char *path)
{
    uint32_t h = 2166136261U;

    for (; *path; path++) {
        unsigned char c = (unsigned char)*path;

        c = c == '\\' ? '/' : c >= 'a' && c <= 'z' ? (unsigned char)(c - 32) : c;
        h = (h ^ c) * 16777619U;
    }
    return h;
}

/* decode an LZ4 block of in_size bytes into out, which holds out_size: the
 * bytes it wrote, or -1 where the block is broken or doesn't fit */
static inline int pack_lz4_decode(const uint8_t *in, uint32_t in_size, uint8_t *out, uint32_t out_size)
{
    const uint8_t *ip = in, *end = in + in_size;
    uint8_t *op = out, *out_end = out + out_size;

    while (ip < end) {
        uint32_t token = *ip++, length = token >> 4;

        if (length == 15) {
            uint32_t more;

            do {
                if (ip >= end) {
                    return -1;
                }
                more = *ip++;
                length += more;
            } while (more == 255);
        }
        if (length > (uint32_t)(end - ip) || length > (uint32_t)(out_end - op)) {
            return -1;
        }
        for (uint32_t i = 0; i < length; i++) {
            op[i] = ip[i];
        }
        ip += length;
        op += length;
        /* the last sequence holds literals alone */
        if (ip == end) {
            break;
        }
        if (end - ip < 2) {
            return -1;
        }
        uint32_t offset = (uint32_t)ip[0] | (uint32_t)ip[1] << 8;

        ip += 2;
        if (offset == 0 || offset > (uint32_t)(op - out)) {
            return -1;
        }
        length = (token & 15) + 4;
        if ((token & 15) == 15) {
            uint32_t more;

            do {
                if (ip >= end) {
                    return -1;
                }
                more = *ip++;
                length += more;
            } while (more == 255);
        }
        if (length > (uint32_t)(out_end - op)) {
            return -1;
        }
        const uint8_t *from = op - offset;

        /* byte by byte: a match may overlap the bytes it makes */
        for (uint32_t i = 0; i < length; i++) {
            op[i] = from[i];
        }
        op += length;
    }
    return (int)(op - out);
}

#ifdef _EE
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
/* the packs the PS2 reads (engine/ps2/pack.c): the disc's files beside the
 * folder disc, the textures and the sound beside the program's folder, and
 * the programs where native_program_folder says */
enum { PACK_DISC, PACK_DATA, PACK_PROGRAMS, PACKS };
/* the settings' loose 1 reads the folders' loose files in the packs' place */
extern int ps2_packs_loose;
/* open the packs in the current folder, closing any open first */
void ps2_packs_open(void);
/* the entry of path, or null where the pack isn't open or holds none */
const struct pack_entry *ps2_pack_find(int pack, const char *path);
/* path's file in the pack, to read, as a stream of its own that reads the
 * pack's bytes, unbuffered: one of 64 KB or less reads whole into memory at
 * the open, and one LZ4 packs of 1 MB or less decodes whole into memory.
 * null where the pack holds none, or a larger one packed */
FILE *ps2_pack_fopen(int pack, const char *path);
/* the entry's bytes, decoded, into bytes, which holds its size: 0, or -1
 * where the pack's read failed or its bytes don't decode */
int ps2_pack_read(int pack, const struct pack_entry *entry, void *bytes);
/* the entry's bytes, decoded, handed to take in order, a block at most at a
 * time: 0, or -1 where a read or a block failed or take gave nonzero */
int ps2_pack_stream(int pack, const struct pack_entry *entry,
                    int (*take)(void *with, const uint8_t *bytes, uint32_t count), void *with);
#ifdef __cplusplus
}
#endif
#endif

#endif

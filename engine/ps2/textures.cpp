/* the PS2's textures from the disc, in the PSP's textures.cpp's place
 * (engine/ps2/TEXTURES.md). a texture of a global index, name and file comes
 * from the file's TIM2, textures/NAME.tm2 beside the program, which the
 * host made of each of the disc's texture files ahead of time
 * (engine/tools/textures_tm2.cpp): read whole at the game's own load of the
 * file, where records.c's sa1_textures_loaded makes the load's textures,
 * and kept in memory where textures/resident.txt names it. the console
 * decodes nothing.
 *
 * a file read while the heap is short comes without its pictures' mip
 * levels (read_without_mips): the console's heap holds every texture a
 * stage draws, where the Dreamcast kept them in the PVR's own 8 MB, and
 * Perfect Chaos's ran it out. those pictures draw from their top level
 * alone.
 *
 * the pack stands in for a texture no TIM2 holds: the place of a texture by
 * the index of the disc's textures (textures.bin), as engine/pc/pvr.cpp's
 * find_place picks it, and its texels from the pack beside it
 * (textures.pak, engine/tools/textures_pack.cpp) */
#include <malloc.h>
#include <unistd.h>

#include <algorithm>
#include <stdio.h>
#include <string.h>

#include <map>
#include <string>
#include <vector>

extern "C" {
#include <kernel.h>
}

#include "draw.h"
#include "../native/pack.h"
#include "pspkernel.h"
#include "texels.h"
#include "tim2.h"

extern "C" {
/* the run's vsyncs, the runner's, and the game's mode and its stage's, which
 * say whether a read came during play (src/main.h, src/stage/stage.c) */
extern unsigned long native_vsyncs;
extern int game_mode;
extern short stage_mode;
/* the stage and act playing (src/stage/stage.h) */
extern short stage_current, act_current;
/* textures pak in the settings: the pack's textures, as before the TIM2
 * files (engine/ps2/main.c) */
extern int ps2_textures_pak;
}

/* gs.cpp's: what waits on the GS's reads, let go between pictures */
extern "C" void ps2_raster_settle(void);

namespace pc {
/* gs.cpp's: the raster's texture of texels laid out as head says, which it
 * keeps, or 0 */
uint32_t ps2_texture_add_texels(const ps2::TexelsHead &head, void *texels);
/* and of a TIM2's picture, which draws from the lender's bytes */
uint32_t ps2_texture_add_picture(const ps2::Lent &lent);
} // namespace pc

/* the heap's room (heap.cpp) */
extern "C" uint32_t ps2_heap_room(void);

namespace {

FILE *index_file, *pack_file;

/* path's file from the data's pack, or loose where the pack holds none
 * (engine/ps2/pack.c) */
FILE *data_open(const char *path, const char *mode)
{
    FILE *in = ps2_pack_fopen(PACK_DATA, path);

    return in != nullptr ? in : fopen(path, mode);
}
std::vector<ps2::IndexFile> files;
std::vector<ps2::IndexPlace> places;
bool opened, missing;

bool open_files()
{
    ps2::IndexHead head;
    ps2::PackHead pack;

    if (opened || missing) {
        return opened;
    }
    index_file = data_open("textures.bin", "rb");
    pack_file = data_open("textures.pak", "rb");
    if (index_file == nullptr || pack_file == nullptr || fread(&head, sizeof head, 1, index_file) != 1 ||
        head.magic != ps2::INDEX_MAGIC || fread(&pack, sizeof pack, 1, pack_file) != 1 ||
        pack.magic != ps2::PACK_MAGIC || pack.places != head.places) {
        fprintf(stderr, "sa1: no textures: textures.bin and textures.pak, beside the program, are the build's "
                        "index and pack of the disc's textures\n");
        missing = true;
        return false;
    }
    files.resize(head.files);
    if (fread(files.data(), sizeof(ps2::IndexFile), head.files, index_file) != head.files) {
        missing = true;
        return false;
    }
    opened = true;
    return true;
}

/* the place in the index of the texture of global_index, name and file,
 * by engine/pc/pvr.cpp's find_place's rule: among the files file names, or
 * all, the first of the index and the name, else the first of the index,
 * else the first of the name. a global index of 0 goes by the name */
bool find_place(uint32_t global_index, const std::string &name, uint32_t file, uint32_t &found)
{
    bool by_rule = false, by_name = false, rule_named = false;
    uint32_t second = 0;
    long places_at = static_cast<long>(sizeof(ps2::IndexHead) + files.size() * sizeof(ps2::IndexFile));

    for (const ps2::IndexFile &f : files) {
        if (file != 0 && f.id != file) {
            continue;
        }
        places.resize(f.count);
        if (fseek(index_file, places_at + static_cast<long>(f.first * sizeof(ps2::IndexPlace)), SEEK_SET) != 0 ||
            fread(places.data(), sizeof(ps2::IndexPlace), f.count, index_file) != f.count) {
            continue;
        }
        for (uint32_t i = 0; i < f.count; i++) {
            const ps2::IndexPlace &p = places[i];
            bool same = name == std::string(p.name, strnlen(p.name, sizeof p.name));
            bool rule = global_index == 0 ? same : p.global_index == global_index;

            if (rule && (!by_rule || (same && !rule_named))) {
                found = f.first + i;
                by_rule = true;
                rule_named = same;
            } else if (same && !by_name && !name.empty()) {
                second = f.first + i;
                by_name = true;
            }
        }
        if (by_rule && rule_named) {
            break;
        }
    }
    if (!by_rule && by_name) {
        found = second;
    }
    return by_rule || by_name;
}

/* the texture of global_index, name and file from the pack, or 0 */
uint32_t pack_load(uint32_t global_index, const char *name, uint32_t file)
{
    uint32_t place = 0, at = 0;
    ps2::TexelsHead head;

    if (!open_files() || !find_place(global_index, name != nullptr ? name : "", file, place)) {
        return 0;
    }
    if (fseek(pack_file, static_cast<long>(sizeof(ps2::PackHead) + place * sizeof(uint32_t)), SEEK_SET) != 0 ||
        fread(&at, sizeof at, 1, pack_file) != 1 || at == 0 || fseek(pack_file, static_cast<long>(at), SEEK_SET) != 0 ||
        fread(&head, sizeof head, 1, pack_file) != 1) {
        return 0;
    }
    void *texels = memalign(128, head.bytes);

    if (texels == nullptr) {
        return 0;
    }
    if (fread(texels, 1, head.bytes, pack_file) != head.bytes) {
        free(texels);
        return 0;
    }
    uint32_t made = pc::ps2_texture_add_texels(head, texels);

    if (made == 0) {
        free(texels);
    }
    return made;
}

/* the TIM2 files (engine/ps2/tim2.h), each read whole into one buffer: a
 * name's file, its pictures' places in it, and whether it stays in memory
 * from its first read to the run's end (textures/resident.txt) */
struct Picture {
    uint32_t global_index;
    std::string name;
    uint32_t at; /* its head's byte in the file */
    const uint8_t *bytes; /* its head, in memory */
};
struct Tim2 {
    std::string name;
    /* a loose file's bytes whole, or null where each picture has its own
     * piece of memory, as a pack's file does: a stage's file of 1 to 2 MB
     * whole wanted a block the heap had split, with 6 MB free */
    uint8_t *bytes = nullptr;
    std::vector<uint8_t *> pieces;
    uint32_t size = 0;
    std::vector<Picture> pictures;
    /* it stays in memory to the run's end, and its textures in a fixed
     * place in the GS's memory too, whose numbers the raster keeps, by
     * picture */
    bool resident = false, fixed = false;
    std::map<uint32_t, uint32_t> fixed_made;
    /* the raster's textures of its pictures, which draw from its bytes */
    uint32_t lent = 0;
    /* read without its mip levels, for the heap's room */
    bool mipless = false;
};

/* each texture file's name id, the game's, to its TIM2's name
 * (textures/files.txt); the residents' names and tiers; the files read */
std::map<uint32_t, std::string> tm2_names;
std::map<std::string, std::string> residents;
std::map<std::string, Tim2 *> tm2_open;
bool tm2_read, tm2_missing;
/* whether a load of the game's is making its list's textures: the files
 * read for it stay till its end */
int tm2_batch;
/* a call that holds a file open in its hands, which a shed must not close
 * under it (ps2_textures_shed) */
int tm2_using;

void read_tables()
{
    char line[160];

    if (tm2_read) {
        return;
    }
    tm2_read = true;
    FILE *in = data_open("textures/files.txt", "r");

    if (in == nullptr) {
        fprintf(stderr, "sa1: no textures/files.txt beside the program: the textures come from the pack\n");
        tm2_missing = true;
        return;
    }
    while (fgets(line, sizeof line, in) != nullptr) {
        unsigned id;
        char name[96];

        if (sscanf(line, "%x %95s", &id, name) == 2) {
            tm2_names[id] = name;
        }
    }
    fclose(in);
    /* resident.txt: a line for each name kept, its tier after it */
    if ((in = data_open("textures/resident.txt", "r")) != nullptr) {
        while (fgets(line, sizeof line, in) != nullptr) {
            char name[96], tier[32];

            if (line[0] != '#' && sscanf(line, "%95s %31s", name, tier) == 2) {
                residents[name] = tier;
            }
        }
        fclose(in);
    }
}

/* whether the player is playing: a stage, field or trial at its play, or
 * its fade from black, in which it plays too (src/main.h's GAME_MODE_ACTION,
 * GAME_MODE_FIELD and GAME_MODE_TRIAL, src/stage/stage.c's STAGE_FADE_IN
 * and STAGE_PLAY). a read at any other time comes in the game's own pause */
bool during_play()
{
    return (game_mode == 4 || game_mode == 5 || game_mode == 9) && (stage_mode == 4 || stage_mode == 14);
}

/* a file is read without its mip levels where the heap's room would fall
 * under this, past the whole file */
constexpr uint32_t MIPS_HEAP_KEEP = 2048U << 10;

/* the stages and acts whose own textures fill the heap with their mip
 * levels: a sweep of every stage and act, a run of 1,500 vsyncs each, left
 * them under 1.3 MB of the heap's room. every level starts its own loads
 * with about 5.9 MB of room, so the room at a file's read can't tell these:
 * Mystic Ruins's first two files come to 4.4 MB. there, each file but the
 * residents comes without its mips */
bool lean_stage()
{
    static const struct {
        short stage, act;
    } LEAN[] = {
        {6, 2},  /* Sky Deck's third act */
        {19, 0}, /* Perfect Chaos */
        {21, 0}, /* Egg Walker */
        {26, 1}, {26, 3}, /* Station Square */
        {29, 0}, {29, 1}, /* the Egg Carrier */
        {33, 0}, {33, 1}, {33, 2}, {33, 3}, /* Mystic Ruins */
    };

    for (const auto &l : LEAN) {
        if (stage_current == l.stage && act_current == l.act) {
            return true;
        }
    }
    return false;
}

uint32_t align_128(uint32_t n)
{
    return (n + 127U) & ~127U;
}

/* a TIM2 file's bytes without its pictures' mip levels, read a picture at a
 * time into memory of the size they come to: each picture keeps its head,
 * its top level and its CLUT, at 128 bytes' alignment, and the sizes of its
 * levels past the top go to 0, which make_picture reads as one level. null
 * where it can't */
uint8_t *read_without_mips(FILE *in, long size, uint32_t &kept)
{
    ps2::Tim2Head head;

    if (fseek(in, 0, SEEK_SET) != 0 || fread(&head, sizeof head, 1, in) != 1) {
        return nullptr;
    }
    uint32_t first = head.format == 1 ? ps2::TIM2_ALIGN : sizeof head, total = first;
    /* each picture's head and its levels' sizes, read once at one call */
    struct Heads {
        ps2::Tim2Picture p;
        ps2::Tim2Mips m;
    };
    static_assert(sizeof(Heads) == sizeof(ps2::Tim2Picture) + sizeof(ps2::Tim2Mips), "a picture's heads lie together");
    std::vector<Heads> heads(head.pictures);

    /* the bytes they come to */
    for (uint32_t i = 0, at = first; i < head.pictures; i++) {
        Heads &h = heads[i];
        uint32_t want = static_cast<uint32_t>(sizeof h);

        memset(&h, 0, sizeof h);
        if (at + sizeof h.p > static_cast<uint32_t>(size) || fseek(in, at, SEEK_SET) != 0) {
            return nullptr;
        }
        want = at + want > static_cast<uint32_t>(size) ? static_cast<uint32_t>(size) - at : want;
        if (fread(&h, 1, want, in) != want || h.p.total == 0 ||
            (h.p.mipmaps > 1 && want < sizeof h)) {
            return nullptr;
        }
        if (h.p.mipmaps <= 1) {
            memset(&h.m, 0, sizeof h.m);
        }
        total += h.p.mipmaps > 1 ? align_128(h.p.head_bytes + align_128(h.m.sizes[0]) + h.p.clut_bytes) : h.p.total;
        at += h.p.total;
    }
    uint8_t *bytes = static_cast<uint8_t *>(memalign(128, total));

    if (bytes == nullptr) {
        return nullptr;
    }
    memset(bytes, 0, total);
    memcpy(bytes, &head, sizeof head);
    for (uint32_t i = 0, at = first, to = first; i < head.pictures; i++) {
        ps2::Tim2Picture p = heads[i].p;
        ps2::Tim2Mips m = heads[i].m;
        bool ok = true;

        if (p.mipmaps <= 1) {
            ok = fseek(in, at, SEEK_SET) == 0 && fread(bytes + to, 1, p.total, in) == p.total;
            at += p.total;
            to += p.total;
        } else {
            uint32_t was = p.total, image = align_128(m.sizes[0]);

            /* the head and the top level, then the CLUT past the levels */
            ok = fseek(in, at, SEEK_SET) == 0 &&
                 fread(bytes + to, 1, p.head_bytes + m.sizes[0], in) == p.head_bytes + m.sizes[0] &&
                 (p.clut_bytes == 0 || (fseek(in, at + p.head_bytes + p.image_bytes, SEEK_SET) == 0 &&
                                        fread(bytes + to + p.head_bytes + image, 1, p.clut_bytes, in) == p.clut_bytes));
            p.image_bytes = image;
            p.total = align_128(p.head_bytes + image + p.clut_bytes);
            for (uint32_t k = 1; k < 8; k++) {
                m.sizes[k] = 0;
            }
            memcpy(bytes + to, &p, sizeof p);
            memcpy(bytes + to + sizeof p, &m, sizeof m);
            at += was;
            to += p.total;
        }
        if (!ok) {
            free(bytes);
            return nullptr;
        }
    }
    kept = total;
    return bytes;
}

void free_tm2(Tim2 *t)
{
    free(t->bytes);
    for (uint8_t *piece : t->pieces) {
        free(piece);
    }
    delete t;
}

void close_tm2(Tim2 *t)
{
    tm2_open.erase(t->name);
    free_tm2(t);
}

/* a picture's place in the list, from its head at bytes, at its byte in
 * the file: its global index and name, from its terms past its extended
 * head. false where its head runs past its total */
bool add_picture(Tim2 &t, const uint8_t *bytes, uint32_t at)
{
    ps2::Tim2Picture p;
    ps2::Tim2Terms terms;

    memcpy(&p, bytes, sizeof p);
    uint32_t extended = ps2::extended_at(p.mipmaps);
    uint32_t named = extended + static_cast<uint32_t>(sizeof(ps2::Tim2Extended) + sizeof terms);

    if (named > p.total) {
        return false;
    }
    memcpy(&terms, bytes + extended + sizeof(ps2::Tim2Extended), sizeof terms);
    const char *name = reinterpret_cast<const char *>(bytes + named);

    t.pictures.push_back({terms.global_index, std::string(name, strnlen(name, std::min<uint32_t>(64, p.total - named))),
                          at, bytes});
    return true;
}

/* a pack's file streamed a picture to a piece: the file's head, then each
 * picture's head, whose total sizes its piece, then the rest of it. its
 * piece keeps the file's 128-byte alignment of a picture, as the GS's DMA
 * reads its texels */
struct Pieces {
    Tim2 *t;
    uint32_t at = 0, first = 0, pictures = 0, done = 0;
    uint8_t head[sizeof(ps2::Tim2Head)];
    bool have_head = false;
    uint8_t staged[sizeof(ps2::Tim2Picture)];
    uint32_t staged_n = 0;
    uint8_t *piece = nullptr;
    uint32_t piece_total = 0, piece_n = 0, piece_at = 0;
};

int take_piece(void *with, const uint8_t *bytes, uint32_t count)
{
    Pieces &s = *static_cast<Pieces *>(with);

    while (count > 0) {
        uint32_t n;

        if (!s.have_head) {
            n = std::min<uint32_t>(count, sizeof s.head - s.at);
            memcpy(s.head + s.at, bytes, n);
            if (s.at + n == sizeof s.head) {
                ps2::Tim2Head head;

                memcpy(&head, s.head, sizeof head);
                s.first = head.format == 1 ? ps2::TIM2_ALIGN : sizeof head;
                s.pictures = head.pictures;
                s.have_head = true;
            }
        } else if (s.at < s.first || s.done >= s.pictures) {
            /* the head's padding, or past the last picture */
            n = s.at < s.first ? std::min<uint32_t>(count, s.first - s.at) : count;
        } else if (s.piece == nullptr) {
            n = std::min<uint32_t>(count, sizeof s.staged - s.staged_n);
            memcpy(s.staged + s.staged_n, bytes, n);
            s.staged_n += n;
            if (s.staged_n == sizeof s.staged) {
                ps2::Tim2Picture p;

                memcpy(&p, s.staged, sizeof p);
                if (p.total < sizeof p) {
                    return -1;
                }
                s.piece = static_cast<uint8_t *>(memalign(128, p.total));
                if (s.piece == nullptr) {
                    return -1;
                }
                memcpy(s.piece, s.staged, sizeof p);
                s.piece_total = p.total;
                s.piece_n = sizeof p;
                s.piece_at = s.at + n - static_cast<uint32_t>(sizeof p);
                s.t->pieces.push_back(s.piece);
            }
        } else {
            n = std::min<uint32_t>(count, s.piece_total - s.piece_n);
            memcpy(s.piece + s.piece_n, bytes, n);
            s.piece_n += n;
        }
        if (s.piece != nullptr && s.piece_n == s.piece_total) {
            if (!add_picture(*s.t, s.piece, s.piece_at)) {
                return -1;
            }
            s.piece = nullptr;
            s.staged_n = 0;
            s.done++;
        }
        s.at += n;
        bytes += n;
        count -= n;
    }
    return 0;
}

/* where the heap is short for a file of size bytes, or the stage keeps its
 * heap lean, the file's pictures come without their mip levels */
bool short_for(const std::string &name, uint32_t size, uint32_t room)
{
    return size > 0 && (room < size + MIPS_HEAP_KEEP ||
                        (lean_stage() && residents.find(name) == residents.end()));
}

/* the TIM2 of name from its file at path, or null */
Tim2 *tm2_loose(const std::string &name, const std::string &path, uint32_t room)
{
    FILE *in = fopen(path.c_str(), "rb");

    if (in == nullptr) {
        return nullptr;
    }
    fseek(in, 0, SEEK_END);
    long size = ftell(in);

    fseek(in, 0, SEEK_SET);
    Tim2 *t = new Tim2;
    /* where the heap is short, without its mip levels */
    bool short_heap = short_for(name, static_cast<uint32_t>(size), room);

    t->name = name;
    t->size = static_cast<uint32_t>(size);
    /* stdio's buffer is BUFSIZ, 1 KB (files.c's fstat), and newlib reads a
     * buffered file's fread a buffer at a time: each a call to the IOP,
     * some 3 ms on an MMCE, which took a 2.8 MB file 11 s. unbuffered,
     * newlib reads each fread at one call into its place: the whole file,
     * or read_without_mips's pieces, a few to a picture, where a buffer
     * read past each piece what the next seek dropped */
    setvbuf(in, nullptr, _IONBF, 0);
    /* where the heap has room for the whole file a while, as a lean stage's
     * does, the file reads whole at one call and drops its mips in place:
     * read_without_mips's few calls to a picture took Station Square's
     * ADVSS01.tm2 3.6 s on an MMCE, where its 3 MB whole take 2.8 */
    bool whole_first = short_heap && room >= static_cast<uint32_t>(size) + MIPS_HEAP_KEEP;

    t->bytes = short_heap && !whole_first ? read_without_mips(in, size, t->size) : nullptr;
    t->mipless = t->bytes != nullptr;
    if (t->bytes == nullptr) {
        t->size = static_cast<uint32_t>(size);
        fseek(in, 0, SEEK_SET);
        t->bytes = static_cast<uint8_t *>(memalign(128, static_cast<size_t>(size)));
    }
    if (t->bytes == nullptr || size < static_cast<long>(sizeof(ps2::Tim2Head)) ||
        (!t->mipless && fread(t->bytes, 1, static_cast<size_t>(size), in) != static_cast<size_t>(size))) {
        fclose(in);
        free(t->bytes);
        delete t;
        return nullptr;
    }
    fclose(in);
    if (whole_first && !t->mipless) {
        uint32_t kept = ps2::compact_without_mips(t->bytes, t->size);

        /* the heap's realloc to less keeps the block where it lies, at its
         * alignment, and frees the rest */
        if (kept != 0) {
            void *shrunk = realloc(t->bytes, kept);

            t->bytes = shrunk != nullptr ? static_cast<uint8_t *>(shrunk) : t->bytes;
            t->size = kept;
            t->mipless = true;
        }
    }
    return t;
}

/* the TIM2 of name from the data's pack (engine/ps2/pack.c): whole, or where
 * the heap is short its entry without mips, which the pack's tool made as
 * compact_without_mips does. null where the read fails */
Tim2 *tm2_packed(const std::string &name, const std::string &path, const pack_entry *full, uint32_t room)
{
    const pack_entry *lean = ps2_pack_find(PACK_DATA, (path + ".nomips").c_str());
    bool short_heap = short_for(name, full->size, room);
    const pack_entry *e = short_heap && lean != nullptr ? lean : full;
    Tim2 *t = new Tim2;

    Pieces s;

    t->name = name;
    t->size = e->size;
    t->mipless = e == lean;
    s.t = t;
    if (e->size < sizeof(ps2::Tim2Head) || ps2_pack_stream(PACK_DATA, e, take_piece, &s) != 0 ||
        s.done != s.pictures) {
        free_tm2(t);
        return nullptr;
    }
    return t;
}

/* the TIM2 of the game's file of name id file, read now where it isn't
 * open, or null */
Tim2 *open_tm2(uint32_t file)
{
    read_tables();
    auto named = tm2_names.find(file);

    if (tm2_missing || named == tm2_names.end()) {
        return nullptr;
    }
    auto open = tm2_open.find(named->second);

    if (open != tm2_open.end()) {
        return open->second;
    }
    std::string path = "textures/" + named->second + ".tm2";
    uint32_t began = sceKernelGetSystemTimeLow();
    uint32_t room = ps2_heap_room();
    const pack_entry *full = ps2_pack_find(PACK_DATA, path.c_str());
    Tim2 *t = full != nullptr ? tm2_packed(named->second, path, full, room) : tm2_loose(named->second, path, room);

    if (t == nullptr) {
        return nullptr;
    }
    /* a loose file's pictures, in its bytes whole */
    if (t->bytes != nullptr) {
        ps2::Tim2Head head;

        memcpy(&head, t->bytes, sizeof head);
        uint32_t at = head.format == 1 ? ps2::TIM2_ALIGN : sizeof head;

        for (uint32_t i = 0; i < head.pictures && at + sizeof(ps2::Tim2Picture) <= t->size; i++) {
            ps2::Tim2Picture p;

            memcpy(&p, t->bytes + at, sizeof p);
            if (p.total == 0 || at + p.total > t->size || !add_picture(*t, t->bytes + at, at)) {
                break;
            }
            at += p.total;
        }
    }
    auto tier = residents.find(t->name);

    t->resident = tier != residents.end();
    t->fixed = t->resident && tier->second == "fixed";
    tm2_open[t->name] = t;
    /* the GS's DMA reads the texels from memory, past the EE's cache */
    FlushCache(0);
    fprintf(stderr,
            "sa1: textures %s.tm2, %u bytes, %u pictures, read in %u us at vsync %lu, %u KB of the heap's room, "
            "%s%s%s\n",
            t->name.c_str(), t->size, static_cast<unsigned>(t->pictures.size()),
            static_cast<unsigned>(sceKernelGetSystemTimeLow() - began), native_vsyncs,
            static_cast<unsigned>(room / 1024), during_play() ? "during play" : "at a pause",
            t->fixed ? ", fixed" : t->resident ? ", resident" : "",
            t->mipless ? ", without its mips for the heap's room" : "");
    return t;
}

/* the raster's texture of a picture, drawn from t's bytes as they lie: its
 * texels in the GS's format, and its CLUT. a fixed file's picture is made
 * once, and the raster keeps it past the game's releases */
uint32_t make_picture(Tim2 &t, const Picture &picture)
{
    uint32_t index = static_cast<uint32_t>(&picture - t.pictures.data());
    auto kept = t.fixed_made.find(index);

    if (kept != t.fixed_made.end()) {
        return kept->second;
    }
    ps2::Tim2Picture p;
    ps2::Tim2Terms terms;
    const uint8_t *head = picture.bytes;

    memcpy(&p, head, sizeof p);
    memcpy(&terms, head + ps2::extended_at(p.mipmaps) + sizeof(ps2::Tim2Extended), sizeof terms);
    const uint8_t *texels = head + p.head_bytes;
    ps2::Tim2Mips mips{};
    uint32_t levels = p.mipmaps > 1 ? std::min<uint32_t>(p.mipmaps, ps2::LEVELS_MOST) : 1;

    if (levels > 1) {
        memcpy(&mips, head + sizeof p, sizeof mips);
        /* a picture read without its mips (read_without_mips) */
        if (mips.sizes[1] == 0) {
            levels = 1;
        }
    } else {
        mips.sizes[0] = p.image_bytes;
    }
    ps2::Lent lent = {terms.width,
                      terms.height,
                      p.width,
                      p.height,
                      p.image_type == ps2::TIM2_4   ? ps2::GS_PSM_4
                      : p.image_type == ps2::TIM2_8 ? ps2::GS_PSM_8
                      : p.image_type == ps2::TIM2_32 ? ps2::GS_PSM_32
                                                     : ps2::GS_PSM_16,
                      texels,
                      levels,
                      {mips.sizes[0], mips.sizes[1], mips.sizes[2], mips.sizes[3], mips.sizes[4], mips.sizes[5],
                       mips.sizes[6]},
                      p.clut_colors != 0 ? texels + p.image_bytes : nullptr,
                      p.clut_colors,
                      (terms.flags & ps2::TERMS_CUTS) != 0,
                      &t,
                      t.fixed};
    uint32_t id = pc::ps2_texture_add_picture(lent);

    if (id != 0) {
        t.lent++;
        if (t.fixed) {
            t.fixed_made[index] = id;
        }
    }
    return id;
}

/* the picture of global_index, or else of name, in t: find_place's rule
 * within one file */
const Picture *find_picture(const Tim2 &t, uint32_t global_index, const std::string &name)
{
    const Picture *by_name = nullptr;

    for (const Picture &p : t.pictures) {
        if (global_index != 0 && p.global_index == global_index && (name.empty() || p.name == name)) {
            return &p;
        }
        if (global_index != 0 && p.global_index == global_index && by_name == nullptr) {
            by_name = &p;
        }
    }
    if (by_name != nullptr) {
        return by_name;
    }
    for (const Picture &p : t.pictures) {
        if (!name.empty() && p.name == name) {
            return &p;
        }
    }
    return nullptr;
}

/* a file read outside a load's batch, or past its end, closes unless it
 * stays or a texture still draws from it */
void close_spent()
{
    for (auto it = tm2_open.begin(); it != tm2_open.end();) {
        Tim2 *t = (it++)->second;

        if (!t->resident && t->lent == 0) {
            close_tm2(t);
        }
    }
}

} // namespace

/* the open files, each with its size and the textures drawn from it, for
 * the log at a change of the game's mode (main.c) */
extern "C" void ps2_textures_list(void)
{
    for (const auto &open : tm2_open) {
        const Tim2 *t = open.second;

        fprintf(stderr, "sa1:   %s.tm2, %u KB, %u textures drawn from it%s\n", t->name.c_str(),
                static_cast<unsigned>(t->size / 1024), static_cast<unsigned>(t->lent),
                t->fixed ? ", fixed" : t->resident ? ", resident" : "");
    }
}

/* the files that stay (textures/resident.txt) but that no texture draws from
 * now, closed, for a request the heap couldn't meet (heap.cpp): the next
 * load that names one reads it again. a fixed file's textures keep their
 * place, and a call that holds a file stays its own. the bytes freed */
extern "C" uint32_t ps2_textures_shed(void)
{
    uint32_t freed = 0;

    if (tm2_using != 0) {
        return 0;
    }
    for (auto it = tm2_open.begin(); it != tm2_open.end();) {
        Tim2 *t = (it++)->second;

        if (t->resident && !t->fixed && t->lent == 0) {
            freed += t->size;
            close_tm2(t);
        }
    }
    return freed;
}

namespace pc {
/* the raster dropped one of a file's textures, and no stream reads it: the
 * file closes once none is left, unless it stays */
void ps2_texture_returned(void *lender)
{
    Tim2 *t = static_cast<Tim2 *>(lender);

    if (t->lent > 0 && --t->lent == 0 && !t->resident && tm2_batch == 0) {
        close_tm2(t);
    }
}
} // namespace pc

/* the texture of a global index, name and file, from the file's TIM2: read
 * now where it isn't open, at the game's own load where the load names its
 * textures (records.c's sa1_textures_loaded), else at a draw. the pack
 * stands in where no TIM2 holds it, or where the settings' textures pak
 * asks */
extern "C" uint32_t psp_texture_load(uint32_t global_index, const char *name, uint32_t file)
{
    std::string named = name != nullptr ? name : "";
    uint32_t made = 0;

    if (!ps2_textures_pak) {
        struct Using {
            Using() { tm2_using++; }
            ~Using() { tm2_using--; }
        } in_hand;
        Tim2 *t = file != 0 ? open_tm2(file) : nullptr;
        const Picture *p = t != nullptr ? find_picture(*t, global_index, named) : nullptr;

        /* a texture of no file's, or one its file lacks: any open file's */
        for (auto it = tm2_open.begin(); p == nullptr && it != tm2_open.end(); ++it) {
            t = it->second;
            p = find_picture(*t, global_index, named);
        }
        if (p != nullptr) {
            made = make_picture(*t, *p);
        }
        if (tm2_batch == 0) {
            close_spent();
        }
        if (made != 0) {
            return made;
        }
        static int said;

        if (said++ < 40) {
            auto named_file = tm2_names.find(file);

            fprintf(stderr, "sa1: no TIM2 holds the texture of global index %u, %s, of %s: the pack's\n",
                    static_cast<unsigned>(global_index), named.c_str(),
                    named_file != tm2_names.end() ? named_file->second.c_str() : "no file");
        }
    }
    return pack_load(global_index, name, file);
}

/* a load of the game's makes its textures between these: its files stay
 * open till the end, for the next of its textures, and close then unless
 * they stay */
/* a movie's picture loads as a texture each picture: its texels are the
 * decoder's, nothing waits on the GS to go, and a wait for the GS to draw
 * the last picture took 10 ms of the console's each (engine/sa1/movie.c) */
static int textures_quick;

extern "C" void ps2_textures_quick(int on)
{
    textures_quick = on;
}

/* whether the load is a movie's picture's, which the trace's line of each
 * texture made leaves out: two lines a picture to a log over the network
 * took 10 ms of the console's each (engine/psp/sa1/walk.h) */
extern "C" int ps2_textures_quiet(void)
{
    return textures_quick;
}

extern "C" void ps2_textures_begin(void)
{
    /* what the last scene drew goes first, its files and the model cache
     * the load forgot, before this load's files come (gs.cpp) */
    if (tm2_batch == 0 && !textures_quick) {
        ps2_raster_settle();
    }
    tm2_batch++;
}

extern "C" void ps2_textures_end(void)
{
    if (tm2_batch > 0 && --tm2_batch == 0) {
        close_spent();
    }
}

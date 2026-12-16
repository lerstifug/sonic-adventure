/* a pack of files for a small console to read (engine/native/pack.h,
 * engine/ps2/PACKS.md).
 *
 *   pack OUT [-z | -Z .EXT,...] [-m] [-x .EXT,...] [-n PART]... [-o ORDER]... DIR[=PREFIX]... FILE[=PATH]...
 *
 * each file under each DIR is an entry, its path PREFIX/ and its path under
 * DIR, and each folder an entry of its own. a FILE is an entry by PATH, or by
 * its name. -z packs an entry by LZ4 where
 * that saves an eighth of its bytes or more, and -Z only the entries of the
 * extensions given. -m adds, for each .tm2, an entry
 * of the TIM2 without its pictures' mip levels, its path NAME.tm2.nomips, as
 * the console keeps a texture where its heap is short (engine/ps2/tim2.h's
 * compact_without_mips). -x leaves out the files of the extensions given,
 * and -n those whose names hold PART.
 * ORDER lists paths, one a line, in the order the game first reads them: the
 * pack lays those first, in that order, and the rest by their paths.
 *
 * the pack is written whole beside OUT and moved over it at the end. every
 * packed block is decoded again and compared before it's written */
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

#include "pack.h"
#include "tim2.h"

namespace fs = std::filesystem;

namespace {

struct Source {
    fs::path file; /* empty for a folder */
    std::string path;
    bool nomips = false;
};

std::string upper(std::string s)
{
    for (char &c : s) {
        c = c == '\\' ? '/' : static_cast<char>(toupper(static_cast<unsigned char>(c)));
    }
    return s;
}

/* LZ4's block format, as pack_lz4_decode reads it: the last 5 bytes are
 * literals, and no match starts in the last 12 */
constexpr uint32_t MIN_MATCH = 4, LAST_LITERALS = 5, MATCH_LIMIT = 12, DEPTH = 256;

void put_length(std::vector<uint8_t> &out, uint32_t n)
{
    while (n >= 255) {
        out.push_back(255);
        n -= 255;
    }
    out.push_back(static_cast<uint8_t>(n));
}

void put_sequence(std::vector<uint8_t> &out, const uint8_t *literals, uint32_t count, uint32_t offset, uint32_t match)
{
    uint32_t extra = match ? match - MIN_MATCH : 0;
    uint8_t token = static_cast<uint8_t>((count < 15 ? count : 15) << 4 | (match ? (extra < 15 ? extra : 15) : 0));

    out.push_back(token);
    if (count >= 15) {
        put_length(out, count - 15);
    }
    out.insert(out.end(), literals, literals + count);
    if (match) {
        out.push_back(static_cast<uint8_t>(offset));
        out.push_back(static_cast<uint8_t>(offset >> 8));
        if (extra >= 15) {
            put_length(out, extra - 15);
        }
    }
}

uint32_t hash4(const uint8_t *p)
{
    uint32_t v;

    memcpy(&v, p, 4);
    return (v * 2654435761U) >> 16;
}

/* the longest match for the bytes at i among the earlier ones that hash
 * alike, along the chain */
uint32_t longest(const uint8_t *in, uint32_t n, uint32_t i, const std::vector<int32_t> &head,
                 const std::vector<int32_t> &chain, uint32_t &offset)
{
    uint32_t best = 0, limit = n - LAST_LITERALS;
    int32_t at = head[hash4(in + i)];

    for (uint32_t depth = 0; at >= 0 && depth < DEPTH; depth++, at = chain[static_cast<uint32_t>(at)]) {
        uint32_t from = static_cast<uint32_t>(at);

        if (i - from > 65535) {
            break;
        }
        if (in[from + best] != in[i + best]) {
            continue;
        }
        uint32_t length = 0;

        while (i + length < limit && in[from + length] == in[i + length]) {
            length++;
        }
        if (length > best) {
            best = length;
            offset = i - from;
        }
    }
    return best >= MIN_MATCH ? best : 0;
}

/* a block of n bytes by LZ4, greedy with a step of lazy matching */
std::vector<uint8_t> lz4(const uint8_t *in, uint32_t n)
{
    std::vector<uint8_t> out;
    std::vector<int32_t> head(1 << 16, -1), chain(n, -1);
    uint32_t i = 0, anchor = 0;
    auto insert = [&](uint32_t at) {
        uint32_t h = hash4(in + at);

        chain[at] = head[h];
        head[h] = static_cast<int32_t>(at);
    };

    while (n >= MATCH_LIMIT && i + MATCH_LIMIT <= n) {
        uint32_t offset = 0, length = longest(in, n, i, head, chain, offset);

        if (length == 0) {
            insert(i++);
            continue;
        }
        /* a longer match a byte on takes this one's place */
        if (i + 1 + MATCH_LIMIT <= n) {
            uint32_t next_offset = 0;

            insert(i);
            uint32_t next = longest(in, n, i + 1, head, chain, next_offset);

            if (next > length + 1) {
                insert(++i);
                length = next;
                offset = next_offset;
            }
        } else {
            insert(i);
        }
        put_sequence(out, in + anchor, i - anchor, offset, length);
        for (uint32_t k = i + 1; k < i + length && k + 4 <= n; k++) {
            insert(k);
        }
        i += length;
        anchor = i;
    }
    put_sequence(out, in + anchor, n - anchor, 0, 0);
    return out;
}

/* an entry's bytes as the pack holds them: as they are, or its blocks'
 * table and its blocks by LZ4. packed says which */
std::vector<uint8_t> pack_bytes(const std::vector<uint8_t> &file, bool squeeze, bool &packed, const std::string &path)
{
    packed = false;
    if (!squeeze || file.size() < 256) {
        return file;
    }
    uint32_t blocks = static_cast<uint32_t>((file.size() + SA_PACK_BLOCK - 1) / SA_PACK_BLOCK);
    std::vector<uint32_t> sizes;
    std::vector<uint8_t> data, back(SA_PACK_BLOCK);

    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t from = b * SA_PACK_BLOCK, n = std::min<uint32_t>(SA_PACK_BLOCK, static_cast<uint32_t>(file.size()) - from);
        std::vector<uint8_t> block = lz4(file.data() + from, n);

        if (block.size() >= n) {
            sizes.push_back(n | SA_PACK_STORED);
            data.insert(data.end(), file.begin() + from, file.begin() + from + n);
            continue;
        }
        int got = pack_lz4_decode(block.data(), static_cast<uint32_t>(block.size()), back.data(), SA_PACK_BLOCK);

        if (got != static_cast<int>(n) || memcmp(back.data(), file.data() + from, n) != 0) {
            fprintf(stderr, "pack: block %u of %s doesn't decode to its bytes\n", b, path.c_str());
            exit(1);
        }
        sizes.push_back(static_cast<uint32_t>(block.size()));
        data.insert(data.end(), block.begin(), block.end());
    }
    std::vector<uint8_t> out(4 + 4 * blocks);

    memcpy(out.data(), &blocks, 4);
    memcpy(out.data() + 4, sizes.data(), 4 * blocks);
    out.insert(out.end(), data.begin(), data.end());
    if (out.size() + out.size() / 7 > file.size()) {
        return file;
    }
    packed = true;
    return out;
}

std::vector<uint8_t> read_file(const fs::path &file)
{
    std::ifstream in(file, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    return bytes;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: pack OUT [-z] [-m] [-x .EXT,...] [-o ORDER]... DIR[=PREFIX]...\n");
        return 2;
    }
    fs::path out = argv[1];
    bool squeeze = false, nomips = false;
    std::vector<std::string> left_out, left_named, orders, squeezed_kinds;
    std::vector<Source> sources;
    std::map<uint32_t, std::string> ids;

    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];

        if (a == "-z") {
            squeeze = true;
        } else if (a == "-Z" && i + 1 < argc) {
            std::string list = upper(argv[++i]);

            squeeze = true;
            for (size_t at = 0; at <= list.size();) {
                size_t comma = list.find(',', at);

                comma = comma == std::string::npos ? list.size() : comma;
                if (comma > at) {
                    squeezed_kinds.push_back(list.substr(at, comma - at));
                }
                at = comma + 1;
            }
        } else if (a == "-m") {
            nomips = true;
        } else if (a == "-x" && i + 1 < argc) {
            std::string list = upper(argv[++i]);

            for (size_t at = 0; at <= list.size();) {
                size_t comma = list.find(',', at);

                comma = comma == std::string::npos ? list.size() : comma;
                if (comma > at) {
                    left_out.push_back(list.substr(at, comma - at));
                }
                at = comma + 1;
            }
        } else if (a == "-n" && i + 1 < argc) {
            left_named.push_back(upper(argv[++i]));
        } else if (a == "-o" && i + 1 < argc) {
            orders.push_back(argv[++i]);
        } else {
            size_t eq = a.find('=');
            fs::path dir = eq == std::string::npos ? a : a.substr(0, eq);
            std::string prefix = eq == std::string::npos ? "" : upper(a.substr(eq + 1));

            /* a file is an entry of its own, its path PREFIX or its name */
            if (fs::is_regular_file(dir)) {
                sources.push_back({dir, prefix.empty() ? upper(dir.filename().string()) : prefix});
                continue;
            }
            if (!prefix.empty() && prefix.back() != '/') {
                prefix += '/';
            }
            if (!fs::is_directory(dir)) {
                fprintf(stderr, "pack: no folder %s\n", dir.string().c_str());
                return 1;
            }
            std::vector<fs::path> found;

            for (const auto &e : fs::recursive_directory_iterator(dir)) {
                found.push_back(e.path());
            }
            std::sort(found.begin(), found.end());
            for (const fs::path &p : found) {
                std::string path = prefix + upper(fs::relative(p, dir).generic_string());

                if (fs::is_directory(p)) {
                    sources.push_back({fs::path(), path});
                    continue;
                }
                std::string ext = upper(p.extension().string());

                if (std::find(left_out.begin(), left_out.end(), ext) != left_out.end() ||
                    std::any_of(left_named.begin(), left_named.end(), [&](const std::string &n) {
                        return upper(p.filename().string()).find(n) != std::string::npos;
                    })) {
                    continue;
                }
                sources.push_back({p, path});
                if (nomips && ext == ".TM2") {
                    sources.push_back({p, path + ".NOMIPS", true});
                }
            }
            /* the prefix's folders too, which a change of folder asks of */
            for (size_t at = prefix.find('/'); at != std::string::npos; at = prefix.find('/', at + 1)) {
                sources.push_back({fs::path(), prefix.substr(0, at)});
            }
        }
    }
    /* the order: the listed paths first, as listed, then the rest by path */
    std::map<std::string, size_t> rank;

    for (const std::string &o : orders) {
        std::ifstream in(o);
        std::string line;

        while (std::getline(in, line)) {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                line.pop_back();
            }
            if (!line.empty() && line[0] != '#') {
                rank.emplace(upper(line), rank.size());
            }
        }
    }
    std::stable_sort(sources.begin(), sources.end(), [&](const Source &a, const Source &b) {
        auto ra = rank.find(a.nomips ? a.path.substr(0, a.path.size() - 7) : a.path);
        auto rb = rank.find(b.nomips ? b.path.substr(0, b.path.size() - 7) : b.path);
        size_t ka = ra == rank.end() ? SIZE_MAX : ra->second, kb = rb == rank.end() ? SIZE_MAX : rb->second;

        if (ka != kb) {
            return ka < kb;
        }
        return a.path < b.path;
    });
    sources.erase(std::unique(sources.begin(), sources.end(),
                              [](const Source &a, const Source &b) { return a.path == b.path; }),
                  sources.end());
    for (const Source &s : sources) {
        auto [at, fresh] = ids.emplace(pack_id(s.path.c_str()), s.path);

        if (!fresh) {
            fprintf(stderr, "pack: %s and %s share the id %08x\n", at->second.c_str(), s.path.c_str(), at->first);
            return 1;
        }
    }
    uint32_t count = static_cast<uint32_t>(sources.size());
    uint32_t table_end = static_cast<uint32_t>(sizeof(pack_head) + count * sizeof(pack_entry));
    uint32_t first = (table_end + SA_PACK_SECTOR - 1) / SA_PACK_SECTOR;
    fs::path temp = out;

    temp += ".new";
    FILE *f = fopen(temp.string().c_str(), "wb");

    if (f == nullptr) {
        fprintf(stderr, "pack: can't write %s\n", temp.string().c_str());
        return 1;
    }
    std::vector<pack_entry> table;
    std::vector<uint8_t> pad(SA_PACK_SECTOR, 0);
    uint64_t sector = first, raw = 0, kept = 0;
    uint32_t squeezed = 0;

    fseek(f, static_cast<long>(first) * SA_PACK_SECTOR, SEEK_SET);
    for (const Source &s : sources) {
        pack_entry e{pack_id(s.path.c_str()), static_cast<uint32_t>(sector), 0, 0};

        if (s.file.empty()) {
            e.packed = SA_PACK_FOLDER;
            table.push_back(e);
            continue;
        }
        std::vector<uint8_t> file = read_file(s.file);

        if (s.nomips) {
            uint32_t n = ps2::compact_without_mips(file.data(), static_cast<uint32_t>(file.size()));

            if (n == 0) {
                fprintf(stderr, "pack: %s isn't a TIM2 the console reads\n", s.file.string().c_str());
                return 1;
            }
            file.resize(n);
        }
        /* FAT32 holds a file of less than 4 GB */
        if (sector * SA_PACK_SECTOR + file.size() > 0xffffffffULL) {
            fprintf(stderr, "pack: %s lies past 4 GB\n", s.path.c_str());
            return 1;
        }
        bool packed;
        size_t dot = s.path.rfind('.');
        std::string kind = dot == std::string::npos ? "" : s.path.substr(dot);
        bool squeeze_this = squeeze && (squeezed_kinds.empty() ||
                                        std::find(squeezed_kinds.begin(), squeezed_kinds.end(), kind) !=
                                            squeezed_kinds.end());
        std::vector<uint8_t> bytes = pack_bytes(file, squeeze_this, packed, s.path);

        e.size = static_cast<uint32_t>(file.size());
        e.packed = packed ? static_cast<uint32_t>(bytes.size()) : 0;
        fwrite(bytes.data(), 1, bytes.size(), f);
        uint32_t tail = static_cast<uint32_t>(bytes.size() % SA_PACK_SECTOR);

        if (tail != 0) {
            fwrite(pad.data(), 1, SA_PACK_SECTOR - tail, f);
        }
        sector += (bytes.size() + SA_PACK_SECTOR - 1) / SA_PACK_SECTOR;
        raw += file.size();
        kept += bytes.size();
        squeezed += packed ? 1 : 0;
        table.push_back(e);
    }
    std::sort(table.begin(), table.end(), [](const pack_entry &a, const pack_entry &b) { return a.id < b.id; });
    pack_head head{SA_PACK_MAGIC, SA_PACK_VERSION, count, first, {0, 0, 0, 0}};

    fseek(f, 0, SEEK_SET);
    fwrite(&head, sizeof head, 1, f);
    fwrite(table.data(), sizeof(pack_entry), table.size(), f);
    if (fclose(f) != 0) {
        fprintf(stderr, "pack: the write of %s failed\n", temp.string().c_str());
        return 1;
    }
    fs::rename(temp, out);
    printf("pack: %s, %u entries, %llu MB of files in %llu MB, %u packed by LZ4, %llu MB in all\n",
           out.string().c_str(), count, static_cast<unsigned long long>(raw >> 20),
           static_cast<unsigned long long>(kept >> 20), squeezed,
           static_cast<unsigned long long>((sector * SA_PACK_SECTOR) >> 20));
    return 0;
}

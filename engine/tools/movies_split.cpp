// the disc's movies as the PS2 plays them: each SFD, an MPEG-1 program
// stream, split into its MPEG-1 video, game/movies/NAME.m1v, which the IPU
// decodes as it streams (engine/sa1/movie.c), and its ADX sound,
// game/movies/NAME.adx, which the sound streams as it does the music's.
// usage: movies_split ORIG GAME, ORIG the disc's files, GAME the run's
// folder. it writes game/movies/report.csv, a line for each movie: its name,
// its pictures, its video's bytes and its sound's
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace {

const char *const MOVIES[] = {"SLH448_1", "SAH448_6", "SA1_600", "SA2_600", "SA3_600",
                              "SA4_600",  "SA5_600",  "SA6_600", "SA7_300", "SA8_600"};

bool read_all(const std::string &path, std::vector<uint8_t> &bytes)
{
    FILE *in = fopen(path.c_str(), "rb");

    if (in == nullptr) {
        return false;
    }
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    bytes.resize(size > 0 ? static_cast<size_t>(size) : 0);
    bool whole = size > 0 && fread(bytes.data(), 1, bytes.size(), in) == bytes.size();
    fclose(in);
    return whole;
}

bool write_all(const std::string &path, const std::vector<uint8_t> &bytes)
{
    FILE *out = fopen(path.c_str(), "wb");

    if (out == nullptr) {
        return false;
    }
    bool whole = fwrite(bytes.data(), 1, bytes.size(), out) == bytes.size();
    return fclose(out) == 0 && whole;
}

// the payloads of the program stream's packets of the video's stream, 0xe0,
// and the sound's, 0xc0, each in order. MPEG-1's packet head: stuffing of
// 0xff, the buffer's size where its top bits are 01, and a PTS, a PTS and a
// DTS, or the 0x0f of neither
bool split(const std::vector<uint8_t> &in, std::vector<uint8_t> &video, std::vector<uint8_t> &sound)
{
    size_t n = in.size(), i = 0;

    while (i + 4 <= n) {
        if (in[i] != 0 || in[i + 1] != 0 || in[i + 2] != 1) {
            i++;
            continue;
        }
        uint8_t code = in[i + 3];

        if (code == 0xba) {
            // a pack's head: MPEG-1's 12 bytes, or MPEG-2's 14 and its stuffing
            if (i + 14 > n) {
                break;
            }
            i += (in[i + 4] & 0xf0) == 0x20 ? 12 : 14 + (in[i + 13] & 7);
            continue;
        }
        if (code == 0xb9) {
            i += 4;
            continue;
        }
        if (code < 0xbb || i + 6 > n) {
            i++;
            continue;
        }
        size_t start = i + 6, end = start + (static_cast<size_t>(in[i + 4]) << 8 | in[i + 5]);

        if (end > n) {
            return false;
        }
        if (code == 0xe0 || code == 0xc0) {
            size_t j = start;

            while (j < end && in[j] == 0xff) {
                j++;
            }
            if (j < end && (in[j] & 0xc0) == 0x40) {
                j += 2;
            }
            if (j < end && (in[j] & 0xf0) == 0x20) {
                j += 5;
            } else if (j < end && (in[j] & 0xf0) == 0x30) {
                j += 10;
            } else if (j < end && in[j] == 0x0f) {
                j++;
            }
            if (j > end) {
                return false;
            }
            std::vector<uint8_t> &out = code == 0xe0 ? video : sound;
            out.insert(out.end(), in.begin() + static_cast<long>(j), in.begin() + static_cast<long>(end));
        }
        i = end;
    }
    return !video.empty();
}

} // namespace

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: movies_split ORIG GAME\n");
        return 2;
    }
    std::string orig = argv[1], game = argv[2];
    std::string folder = game + "/movies";
    std::string report = "movie,pictures,video bytes,sound bytes\n";

#ifdef _WIN32
    std::string make = "mkdir \"" + folder + "\" 2> nul";
#else
    std::string make = "mkdir -p '" + folder + "'";
#endif
    if (system(make.c_str()) != 0) {
        // mkdir on Windows answers 1 for a folder that is there
    }
    for (const char *name : MOVIES) {
        std::vector<uint8_t> in, video, sound;
        std::string path = orig + "/SONICADV/" + name + ".SFD";

        if (!read_all(path, in)) {
            fprintf(stderr, "movies_split: can't read %s\n", path.c_str());
            return 1;
        }
        if (!split(in, video, sound)) {
            fprintf(stderr, "movies_split: %s holds no MPEG-1 video\n", path.c_str());
            return 1;
        }
        if (sound.size() < 2 || sound[0] != 0x80 || sound[1] != 0x00) {
            fprintf(stderr, "movies_split: %s's sound is no ADX file\n", path.c_str());
            return 1;
        }
        unsigned pictures = 0;

        for (size_t i = 0; i + 3 < video.size(); i++) {
            pictures += video[i] == 0 && video[i + 1] == 0 && video[i + 2] == 1 && video[i + 3] == 0;
        }
        if (!write_all(folder + "/" + name + ".m1v", video) || !write_all(folder + "/" + name + ".adx", sound)) {
            fprintf(stderr, "movies_split: can't write %s's files in %s\n", name, folder.c_str());
            return 1;
        }
        report += std::string(name) + "," + std::to_string(pictures) + "," + std::to_string(video.size()) + "," +
                  std::to_string(sound.size()) + "\n";
    }
    std::vector<uint8_t> text(report.begin(), report.end());

    if (!write_all(folder + "/report.csv", text)) {
        fprintf(stderr, "movies_split: can't write %s/report.csv\n", folder.c_str());
        return 1;
    }
    return 0;
}

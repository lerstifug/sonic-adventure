/* textures_index DISC DIR writes DIR's textures.bin, the PSP's index of the
 * disc's textures, on the build's host.
 *
 * the index (engine/pc/pvr.cpp's, under SA_SMALL) says where each of the
 * disc's textures lies. a small console would build it at its first start,
 * from every PVM of the disc, PRS files decoded whole among them, and the
 * PSP's heap has no room for the largest's decoding beside the game. the
 * host builds the same index from the same disc by the same source, and
 * both are little-endian, as engine/tools/textures_pack.cpp does the PS2's */
#include <stdio.h>
#include <unistd.h>

#include <string>

#include "disc.h"
#include "pvr.h"

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "textures_index DISC DIR\n");
        return 2;
    }
    std::string root = argv[1], dir = argv[2];
    pc::Disc disc;
    pc::Textures textures;

    /* the index goes to textures.bin in the working directory, as a run's
     * does beside its program */
    if (chdir(dir.c_str()) != 0) {
        fprintf(stderr, "textures_index: can't go to %s\n", dir.c_str());
        return 1;
    }
    remove("textures.bin");
    disc.add_root(root);
    textures.index(disc, "SONICADV");

    FILE *index = fopen("textures.bin", "rb");

    if (index == nullptr) {
        fprintf(stderr, "textures_index: no index was written\n");
        return 1;
    }
    fclose(index);
    return 0;
}

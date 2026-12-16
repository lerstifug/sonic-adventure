/* the PS2's files on a drive a launcher starts the program from, as PCSX2's
 * host: gives it the folder of SONICADV.ELF, its settings, its disc and its
 * textures and sounds beside it. the launcher resets the IOP as it starts the
 * program, which drops its own drivers, so the program loads ps2sdk's, as its
 * own bytes (engine/mk/ps2.mk), by the device its path names:
 *
 *   massN:   a USB drive, or an SD card on the memory card port's MX4SIO
 *            (SD4SIO) adapter, FAT32 or exFAT: iomanX, through which the EE's
 *            file calls reach the drivers' devices, the block devices'
 *            manager, the FAT and exFAT file system, and USB mass storage.
 *            where the program isn't there within two seconds, the MX4SIO's
 *            driver too, which takes the serial ports' manager before it.
 *            the block devices number their drives as they come, so the
 *            program looks for its own path on each massN: and goes to the
 *            folder where it lies
 *   mmceN:   a memory card emulator's SD card (SD2PSX, MemCard PRO 2), slot
 *            N + 1: iomanX, the serial ports' manager and MMCE's. the
 *            program looks for its own path on mmce0: and mmce1: and goes
 *            to the folder where it lies
 *
 * the serial ports' manager is ps2sdk's, not the BIOS's: the pads' then go
 * on it (ps2_sio2_open, window.cpp). a drive takes a moment to mount after
 * its driver loads: the program waits for its own file there, up to five
 * seconds. a program started from anywhere else loads none of them */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

extern "C" {
#include <delaythread.h>
#include <kernel.h>
#include <loadfile.h>
#include <sbv_patches.h>
#include <sifrpc.h>

/* FILEXIO's start, which hands libc's file calls to it; its header bars
 * newlib's port from naming it, as the calls themselves go by libc */
int fileXioInit(void);

extern unsigned char iomanX_irx[], fileXio_irx[], usbd_irx[], bdm_irx[], bdmfs_fatfs_irx[], usbmass_bd_irx[], sio2man_irx[],
    mx4sio_bd_irx[], mmceman_irx[], padman_irx[];
extern unsigned int size_iomanX_irx, size_fileXio_irx, size_usbd_irx, size_bdm_irx, size_bdmfs_fatfs_irx, size_usbmass_bd_irx,
    size_sio2man_irx, size_mx4sio_bd_irx, size_mmceman_irx, size_padman_irx;
}

extern "C" int ps2_file_xio;

/* the path the program was found at on its drive, where a mend of its code
 * reads it (report.c) */
extern "C" char ps2_program_path[256];

namespace {

bool rpc_open;
bool sio2_loaded;

/* a module from the program's bytes. the IOP's loader takes them once
 * sbv's patch lets it */
int load(const char *name, unsigned char *irx, unsigned int size)
{
    int ret = 0;

    if (!rpc_open) {
        SifInitRpc(0);
        sbv_patch_enable_lmb();
        rpc_open = true;
    }
    /* a boot that stands here names the module it stood in (report.c) */
    fprintf(stderr, "sa1: the IOP's %s loads\n", name);
    int id = SifExecModuleBuffer(irx, size, 0, nullptr, &ret);

    if (id < 0 || ret == 1) {
        fprintf(stderr, "sa1: the IOP's %s didn't load: %d, %d\n", name, id, ret);
        return 0;
    }
    return 1;
}

/* program's path on each massN:, N 0 to 9: its folder becomes the one
 * relative paths read where the file lies there */
bool find_mass(const char *program, int tenths)
{
    const char *rest = strchr(program, ':');
    char path[256];

    if (rest == nullptr || strlen(rest) + 8 > sizeof path) {
        return false;
    }
    for (int tries = 0; tries < tenths; tries++) {
        for (int n = 0; n < 10; n++) {
            snprintf(path, sizeof path, "mass%d%s", n, rest);
            FILE *self = fopen(path, "rb");

            if (self == nullptr) {
                continue;
            }
            fclose(self);
            snprintf(ps2_program_path, sizeof ps2_program_path, "%s", path);
            if (strncmp(path, program, rest - program) != 0 || strlen(program) != strlen(path)) {
                char *slash = strrchr(path, '/');

                if (slash != nullptr) {
                    slash[1] = '\0';
                    chdir(path);
                }
                fprintf(stderr, "sa1: the program lies at mass%d:, not %.*s\n", n, static_cast<int>(rest - program), program);
            }
            return true;
        }
        DelayThread(100000);
    }
    return false;
}

/* program's path on mmce0: or mmce1:, its folder the one relative paths
 * read where the file lies. a launcher may name the device as it pleases:
 * wLaunchELF started a USB run as mass:SA1/SONICADV.ELF, without its unit
 * or the slash after the colon, so the path goes by what follows the
 * colon, after a slash, on each unit. a path that named neither opened no
 * file, the drive stood unmounted, and the run stopped before its log */
bool find_mmce(const char *program, int tenths)
{
    const char *rest = strchr(program, ':');
    char path[256];

    if (rest == nullptr || strlen(rest) + 8 > sizeof path) {
        return false;
    }
    rest += strspn(rest + 1, "/") + 1;
    for (int tries = 0; tries < tenths; tries++) {
        for (int n = 0; n < 2; n++) {
            snprintf(path, sizeof path, "mmce%d:/%s", n, rest);
            FILE *self = fopen(path, "rb");

            if (self == nullptr) {
                continue;
            }
            fclose(self);
            snprintf(ps2_program_path, sizeof ps2_program_path, "%s", path);
            if (strcmp(path, program) != 0) {
                fprintf(stderr, "sa1: the program lies at %s, not %s\n", path, program);
            }
            char *slash = strrchr(path, '/');

            slash[1] = '\0';
            chdir(path);
            return true;
        }
        DelayThread(100000);
    }
    return false;
}

/* iomanX and FILEXIO, its file server, which the EE's file calls take from
 * here on in the BIOS FILEIO's place: FILEIO answers its getstat and dread
 * by sifman's DMA with the IOP's interrupts open, which can run SIF0's DMA
 * past its list's end and over the EE's kernel (engine/ps2/files.c). 0
 * where either didn't load */
bool files_open()
{
    if (!load("iomanX", iomanX_irx, size_iomanX_irx) || !load("fileXio", fileXio_irx, size_fileXio_irx) ||
        fileXioInit() < 0) {
        return false;
    }
    ps2_file_xio = 1;
    return true;
}

} // namespace

/* ps2sdk's serial ports' manager, once: the pads' driver and the memory card
 * port's drives go on it. 0 where it didn't load */
extern "C" int ps2_sio2_open(void)
{
    if (!sio2_loaded) {
        sio2_loaded = load("sio2man", sio2man_irx, size_sio2man_irx) != 0;
    }
    return sio2_loaded;
}

/* the pads' driver, ps2sdk's on its serial ports' manager, which libpadx
 * speaks to (window.cpp). 0 where either didn't load */
extern "C" int ps2_pads_open(void)
{
    return ps2_sio2_open() && load("padman", padman_irx, size_padman_irx);
}

/* the drivers that reach program, the path the launcher gave it, where it
 * lies on a drive. it returns 0 where the drive didn't mount */
extern "C" int ps2_usb_open(const char *program)
{
    if (program == nullptr) {
        return 1;
    }
    if (strncmp(program, "mmce", 4) == 0) {
        if (!files_open() || !ps2_sio2_open() ||
            !load("mmceman", mmceman_irx, size_mmceman_irx)) {
            return 0;
        }
        if (find_mmce(program, 50)) {
            return 1;
        }
        fprintf(stderr, "sa1: the memory card emulator holding %s didn't mount\n", program);
        return 0;
    }
    if (strncmp(program, "mass", 4) != 0) {
        return 1;
    }
    if (!files_open() || !load("usbd", usbd_irx, size_usbd_irx) ||
        !load("bdm", bdm_irx, size_bdm_irx) || !load("bdmfs_fatfs", bdmfs_fatfs_irx, size_bdmfs_fatfs_irx) ||
        !load("usbmass_bd", usbmass_bd_irx, size_usbmass_bd_irx)) {
        return 0;
    }
    /* a USB drive first; the MX4SIO only where none holds the program, so
     * a memory card in slot 2 goes untouched otherwise */
    if (find_mass(program, 20)) {
        return 1;
    }
    if (ps2_sio2_open() && load("mx4sio_bd", mx4sio_bd_irx, size_mx4sio_bd_irx) && find_mass(program, 30)) {
        return 1;
    }
    fprintf(stderr, "sa1: the drive holding %s didn't mount\n", program);
    return 0;
}

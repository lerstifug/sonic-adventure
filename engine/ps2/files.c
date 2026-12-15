/* fstat for the PS2's files, by lseek, in the place of ps2sdk's, which asks
 * the BIOS's FILEIO for the file's getstat. newlib asks it of each FILE as
 * it first buffers or seeks, so of every file the game reads.
 *
 * FILEIO's getstat (and its dread) hands its answer to sifman's SetDma
 * without suspending the IOP's interrupts, as every other caller does.
 * where SIF0's DMA is busy, SetDma adds to its waiting list of tags, first
 * taking the END bit off the list's last tag: where the DMA's end comes
 * between that and the new last tag's END, sifman's handler starts the list
 * with no END in it, and the DMA runs past it, through stale and zero tags,
 * onto the IOP's words beyond, which copied the IOP's RAM from 0 over the
 * EE's kernel from 0x100 and stopped runs at their stage's load with
 * PCSX2's "Jump to unmapped recLUT page (PC: 0xafb00010)". lseek's answer
 * comes back in FILEIO's reply, by sifcmd, which suspends them.
 *
 * the stat is a regular file's of its size, the rest zero, as ps2sdk's
 * gives a host file but for its times and permissions, which nothing reads;
 * st_blksize zero, as there, keeps stdio's buffers BUFSIZ. the link wraps
 * _fstat (engine/mk/ps2.mk) */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int __wrap__fstat(int fd, struct stat *st);
/* each file's place, kept by the wrapped open, read and lseek below: -1
 * where it isn't known, which the seek of SEEK_CUR asks */
#define PLACES 64
static off_t place[PLACES];

/* a write of report.c's wrapped _write, of wrote bytes, moves the place */
void ps2_file_wrote(int fd, int wrote);

void ps2_file_wrote(int fd, int wrote)
{
    if (fd >= 0 && fd < PLACES && place[fd] >= 0) {
        place[fd] = wrote >= 0 ? place[fd] + wrote : -1;
    }
}

int __wrap__fstat(int fd, struct stat *st)
{
    off_t at;

    /* a stream of no file's, as funopen's, asks of -1 */
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    /* each a call to the IOP, some 2 ms on an MMCE */
    at = fd < PLACES && place[fd] >= 0 ? place[fd] : lseek(fd, 0, SEEK_CUR);
    off_t end = at < 0 ? -1 : lseek(fd, 0, SEEK_END);

    if (end < 0 || lseek(fd, at, SEEK_SET) != at) {
        errno = EBADF;
        return -1;
    }
    memset(st, 0, sizeof *st);
    st->st_mode = S_IFREG | S_IRUSR | S_IRGRP | S_IROTH;
    st->st_size = end;
    return 0;
}

/* the files open, the IOP's handles the EE holds, by descriptor: an MMCE's
 * card holds 7 open at once and fails the next open with errno 1, as it does
 * a name it lacks, so a failed open on a drive lists them. mmceman's close
 * answers the card's handle, not 0, where it closes. the link wraps _open
 * and _close (engine/mk/ps2.mk) */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>

#define HELD 64
int ps2_files_open;
static char held[HELD][48];
int __real__open(const char *name, int flags, ...);
int __wrap__open(const char *name, int flags, ...);
int __real__close(int fd);
int __wrap__close(int fd);
extern int ps2_file_xio;

/* each file's reads, seeks and the time they took, from its open,
 * logged at its close where the trace is on */
#include <time.h>
extern int native_trace;
static struct {
    clock_t opened, open_took, reading, seeking;
    uint32_t reads, seeks, bytes;
} timed[HELD];
int __real__read(int fd, void *bytes, size_t count);
int __wrap__read(int fd, void *bytes, size_t count);
int __real__lseek(int fd, int at, int whence);
int __wrap__lseek(int fd, int at, int whence);

int __wrap__read(int fd, void *bytes, size_t count)
{
    clock_t began = clock();
    int got = __real__read(fd, bytes, count);

    if (fd >= 0 && fd < PLACES && place[fd] >= 0) {
        place[fd] = got >= 0 ? place[fd] + got : -1;
    }
    if (fd >= 0 && fd < HELD) {
        timed[fd].reading += clock() - began;
        timed[fd].reads++;
        timed[fd].bytes += got > 0 ? (uint32_t)got : 0;
    }
    return got;
}

int __wrap__lseek(int fd, int at, int whence)
{
    clock_t began = clock();
    int to = __real__lseek(fd, at, whence);

    if (fd >= 0 && fd < PLACES) {
        place[fd] = to;
    }

    if (fd >= 0 && fd < HELD) {
        timed[fd].seeking += clock() - began;
        timed[fd].seeks++;
    }
    return to;
}

int __wrap__open(const char *name, int flags, ...)
{
    va_list args;
    int mode, fd;
    clock_t began = clock();

    va_start(args, flags);
    mode = va_arg(args, int);
    va_end(args);
    if ((fd = __real__open(name, flags, mode)) >= 0) {
        ps2_files_open++;
        if (fd < PLACES) {
            place[fd] = (flags & O_APPEND) ? -1 : 0;
        }
        if (fd < HELD) {
            snprintf(held[fd], sizeof held[fd], "%s", name);
            memset(&timed[fd], 0, sizeof timed[fd]);
            timed[fd].opened = began;
            timed[fd].open_took = clock() - began;
        }
    } else if (ps2_file_xio && strncmp(name, "host:", 5) != 0 && !strstr(name, "log.txt")) {
        int error = errno;

        fprintf(stderr, "sa1: the open of %s failed, errno %d, with %d open:", name, error, ps2_files_open);
        for (int i = 0; i < HELD; i++) {
            if (held[i][0]) {
                fprintf(stderr, " %d %s;", i, held[i]);
            }
        }
        fprintf(stderr, "\n");
        errno = error;
    }
    return fd;
}

int __wrap__close(int fd)
{
    clock_t began = clock();
    int result = __real__close(fd);

    if (native_trace && fd >= 0 && fd < HELD && held[fd][0] && !strstr(held[fd], "log.txt") &&
        timed[fd].reads + timed[fd].seeks > 0) {
        clock_t now = clock();

        fprintf(stderr,
                "sa1: file %s: open %lu us, %lu reads of %lu bytes in %lu us, %lu seeks in %lu us, close %lu us, "
                "%lu us open, ends at %lu ms\n",
                held[fd], (unsigned long)timed[fd].open_took, (unsigned long)timed[fd].reads,
                (unsigned long)timed[fd].bytes, (unsigned long)timed[fd].reading, (unsigned long)timed[fd].seeks,
                (unsigned long)timed[fd].seeking, (unsigned long)(now - began),
                (unsigned long)(now - timed[fd].opened), (unsigned long)(now / 1000));
    }
    if (result >= 0) {
        ps2_files_open--;
        if (fd >= 0 && fd < HELD) {
            held[fd][0] = 0;
        }
    }
    return result;
}

/* the lock the EE's file calls take: BIOS FILEIO's, or FILEXIO's once a
 * program on a drive has loaded it (usb.cpp). the sound's calls to the
 * IOP take it too, so none crosses a file call (window.cpp, spu.cpp) */
extern int _fio_io_sema, __lock_sema_id;
int ps2_file_xio;
int ps2_file_sema(void);

int ps2_file_sema(void)
{
    return ps2_file_xio ? __lock_sema_id : _fio_io_sema;
}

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
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int __wrap__fstat(int fd, struct stat *st);

int __wrap__fstat(int fd, struct stat *st)
{
    off_t at;

    /* a stream of no file's, as funopen's, asks of -1 */
    if (fd < 0) {
        errno = EBADF;
        return -1;
    }
    at = lseek(fd, 0, SEEK_CUR);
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

/* the count of files open, the IOP's handles the EE holds, which the trace
 * gives at each of the game's opens (engine/native/gdfs.c): a handle a
 * reader never closes shows as a count that climbs. the link wraps _open
 * and _close (engine/mk/ps2.mk) */
#include <stdarg.h>

int ps2_files_open;
int __real__open(const char *name, int flags, ...);
int __wrap__open(const char *name, int flags, ...);
int __real__close(int fd);
int __wrap__close(int fd);

int __wrap__open(const char *name, int flags, ...)
{
    va_list args;
    int mode, fd;

    va_start(args, flags);
    mode = va_arg(args, int);
    va_end(args);
    if ((fd = __real__open(name, flags, mode)) >= 0) {
        ps2_files_open++;
    }
    return fd;
}

int __wrap__close(int fd)
{
    int result = __real__close(fd);

    if (result == 0) {
        ps2_files_open--;
    }
    return result;
}

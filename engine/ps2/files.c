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

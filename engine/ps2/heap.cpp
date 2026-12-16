/* the PS2's heap: its room, and a reserve against a request it can't meet.
 *
 * the console's heap holds every texture a stage draws, where the
 * Dreamcast kept them in the PVR's own 8 MB, and the port's caches take the
 * room the game leaves: the model cache (sa1/models.h), the blends' sort and
 * the mirrored copies (gs.cpp), and the TIM2's mip levels (textures.cpp)
 * each give way by the heap's room. a burst of the game's own requests
 * between two looks can still meet a heap the caches filled: Perfect
 * Chaos's opening scene ran it out. so the program holds a reserve, which
 * the link's wraps of malloc and its kin (engine/mk/ps2.mk) give back where
 * a request fails, and try again. the model cache then goes whole at the
 * picture's look (ps2_heap_look), and the reserve comes back once the heap
 * has room for it */
#include <algorithm>
#include <kernel.h>
#include <malloc.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

extern "C" {
uint32_t ps2_textures_shed(void);
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__real_memalign(size_t, size_t);
void __real_free(void *);
}

namespace {

constexpr size_t RESERVE = 1024U << 10;
/* the room past the reserve the heap holds before it's taken back */
constexpr uint32_t RESERVE_AGAIN = 2048U << 10;

void *reserve;
volatile int spent;

/* the heap's large blocks in use, each with its size and the code that
 * asked for it, which a request that failed lists in the place each lies,
 * so the log shows what parts the heap's room */
constexpr size_t BIG = 32U << 10;
constexpr int BIGS = 384;
struct Big {
    void *at;
    size_t size;
    void *caller;
};
Big bigs[BIGS];
int big_count;

void big_add(void *at, size_t size, void *caller)
{
    if (at == nullptr || size < BIG) {
        return;
    }
    char *from = static_cast<char *>(at);

    DIntr();
    /* a block the C library freed by its own _free_r, as fclose frees a
     * file's buffer, passed no wrap: a new block over it says it's gone */
    for (int i = 0; i < big_count;) {
        char *old = static_cast<char *>(bigs[i].at);

        if (old < from + size && from < old + bigs[i].size) {
            bigs[i] = bigs[--big_count];
        } else {
            i++;
        }
    }
    if (big_count < BIGS) {
        bigs[big_count++] = {at, size, caller};
    }
    EIntr();
}

void big_forget(void *at)
{
    if (at == nullptr || malloc_usable_size(at) < BIG) {
        return;
    }
    DIntr();
    for (int i = 0; i < big_count; i++) {
        if (bigs[i].at == at) {
            bigs[i] = bigs[--big_count];
            break;
        }
    }
    EIntr();
}

/* the largest block the heap could give now, under asked */
size_t largest_under(size_t asked)
{
    size_t low = 0, high = asked;

    while (high - low > 4096) {
        size_t mid = low + (high - low) / 2;
        void *p = __real_malloc(mid);

        if (p != nullptr) {
            __real_free(p);
            low = mid;
        } else {
            high = mid;
        }
    }
    return low;
}

/* a request that failed: its size and asker, the heap's free room, its
 * largest block, and its large blocks in place, with the room between */
void tell_short(size_t asked, void *caller)
{
    static int told;
    struct mallinfo m = mallinfo();
    uintptr_t top = reinterpret_cast<uintptr_t>(sbrk(0)), end = reinterpret_cast<uintptr_t>(EndOfHeap());
    Big sorted[BIGS];
    int n;

    if (told++ >= 8) {
        return;
    }
    DIntr();
    n = big_count;
    for (int i = 0; i < n; i++) {
        sorted[i] = bigs[i];
    }
    EIntr();
    std::sort(sorted, sorted + n, [](const Big &a, const Big &b) { return a.at < b.at; });
    fprintf(stderr,
            "sa1: a request of %u KB from %p failed: the heap's free blocks hold %u KB, %u KB lie past its top, "
            "the largest block it could give %u KB; its blocks of 32 KB and more, in place:\n",
            static_cast<unsigned>(asked / 1024), caller, static_cast<unsigned>(m.fordblks / 1024),
            static_cast<unsigned>(end > top ? (end - top) / 1024 : 0), static_cast<unsigned>(largest_under(asked) / 1024));
    uintptr_t last = 0;

    for (int i = 0; i < n; i++) {
        uintptr_t at = reinterpret_cast<uintptr_t>(sorted[i].at);

        fprintf(stderr, "sa1:   %08x %5u KB from %p%s", static_cast<unsigned>(at),
                static_cast<unsigned>(sorted[i].size / 1024), sorted[i].caller, last != 0 ? "" : "\n");
        if (last != 0) {
            fprintf(stderr, ", %u KB after the last\n", static_cast<unsigned>((at - last) / 1024));
        }
        last = at + sorted[i].size;
    }
    fprintf(stderr, "sa1:   the top at %08x, %u KB after the last\n", static_cast<unsigned>(top),
            static_cast<unsigned>(last != 0 && top > last ? (top - last) / 1024 : 0));
}
/* the blocks of 32 KB and more the heap holds, summed by who asked, and the
 * largest block it could give: a soak's log of each title screen, where a
 * loop of the demos should find the heap as the last left it */
extern "C" void ps2_heap_callers(void)
{
    struct Sum {
        void *caller;
        size_t size;
        int count;
    } sums[BIGS];
    int n = 0;
    size_t held = 0;

    DIntr();
    for (int i = 0; i < big_count; i++) {
        int j = 0;

        while (j < n && sums[j].caller != bigs[i].caller) {
            j++;
        }
        if (j == n) {
            sums[n++] = {bigs[i].caller, 0, 0};
        }
        sums[j].size += bigs[i].size;
        sums[j].count++;
        held += bigs[i].size;
    }
    EIntr();
    std::sort(sums, sums + n, [](const Sum &a, const Sum &b) { return a.size > b.size; });
    fprintf(stderr, "sa1: the heap holds %u KB in blocks of 32 KB and more, and could give one of %u KB:\n",
            static_cast<unsigned>(held / 1024), static_cast<unsigned>(largest_under(16u << 20) / 1024));
    for (int i = 0; i < n; i++) {
        fprintf(stderr, "sa1:   %5u KB in %d from %p\n", static_cast<unsigned>(sums[i].size / 1024), sums[i].count,
                sums[i].caller);
    }
}

/* the game's thread, the one whose requests may close texture files */
int game_thread = -1;

/* a request that failed, again once the resident textures that nothing
 * draws from gave their room back (textures.cpp): the game's thread's
 * alone, as no other touches the texture files. a soak of the title's
 * demos came to Mystic Ruins's event with them held, 2.6 MB, and ran
 * short loading its program */
bool shed(size_t asked)
{
    if (game_thread < 0 || GetThreadId() != game_thread) {
        return false;
    }
    uint32_t freed = ps2_textures_shed();

    if (freed == 0) {
        return false;
    }
    fprintf(stderr, "sa1: the heap ran short for a request of %u bytes: the resident textures gave back %u KB\n",
            static_cast<unsigned>(asked), static_cast<unsigned>(freed / 1024));
    return true;
}

/* a request that failed, again with the reserve given back */
bool give_back(size_t asked)
{
    void *r = reserve;

    if (r == nullptr) {
        return false;
    }
    reserve = nullptr;
    free(r);
    spent = 1;
    fprintf(stderr, "sa1: the heap ran short: its reserve of %u KB went to a request of %u bytes\n",
            static_cast<unsigned>(RESERVE / 1024), static_cast<unsigned>(asked));
    return true;
}

} // namespace

/* an area the heap is lent for a while, as the movie's decoder borrows
 * the Dreamcast's own work area for its player (engine/ps2/mpeg.c): while
 * lending is on, the game thread's requests come from it, first fit, where
 * it has room, and a block of it goes back to it wherever it's freed. the
 * heap's own blocks stay as they are, so a heap broken up by a long run
 * still plays a movie */
namespace {

constexpr int PIECES = 48;
struct Piece {
    char *at;
    size_t size;
};
char *lent;
size_t lent_bytes, lent_most;
int lending;
Piece pieces[PIECES];
int piece_count;

bool in_lent(const void *p)
{
    return lent != nullptr && p >= lent && p < lent + lent_bytes;
}

/* a block of n bytes at a multiple of align from the lent area, the pieces
 * in their order of address, or null where there's no gap for it */
void *lent_take(size_t align, size_t n)
{
    if (!lending || lent == nullptr || piece_count == PIECES || GetThreadId() != game_thread) {
        return nullptr;
    }
    align = align < 16 ? 16 : align;
    n = n == 0 ? 1 : n;
    char *from = lent;
    for (int i = 0; i <= piece_count; i++) {
        char *at = reinterpret_cast<char *>((reinterpret_cast<uintptr_t>(from) + align - 1) & ~(align - 1));
        char *until = i < piece_count ? pieces[i].at : lent + lent_bytes;

        if (at <= until && static_cast<size_t>(until - at) >= n) {
            std::copy_backward(pieces + i, pieces + piece_count, pieces + piece_count + 1);
            pieces[i] = {at, n};
            piece_count++;
            lent_most = std::max(lent_most, static_cast<size_t>(at + n - lent));
            return at;
        }
        if (i < piece_count) {
            from = pieces[i].at + pieces[i].size;
        }
    }
    return nullptr;
}

/* the size of the lent block at p, which goes back to the area where
 * keep is 0 */
size_t lent_size(void *p, int keep)
{
    for (int i = 0; i < piece_count; i++) {
        if (pieces[i].at == p) {
            size_t size = pieces[i].size;

            if (!keep) {
                std::copy(pieces + i + 1, pieces + piece_count, pieces + i);
                piece_count--;
            }
            return size;
        }
    }
    return 0;
}

} // namespace

extern "C" {

/* the heap's room: its free blocks, and what sbrk can take yet, up to the
 * kernel's end of the heap. a look walks the heap's free blocks */
uint32_t ps2_heap_room(void)
{
    struct mallinfo m = mallinfo();
    uintptr_t top = reinterpret_cast<uintptr_t>(sbrk(0)), end = reinterpret_cast<uintptr_t>(EndOfHeap());

    return static_cast<uint32_t>(m.fordblks) + (end > top ? static_cast<uint32_t>(end - top) : 0U);
}

/* the reserve, taken at the program's start (main.c) */
void ps2_heap_reserve(void)
{
    if (reserve == nullptr) {
        reserve = __real_malloc(RESERVE);
    }
    game_thread = GetThreadId();
}

/* once a picture (sa1/models.h's look): whether the reserve went since the
 * last look, which empties the model cache, and the reserve again where
 * the heap has room for it */
int ps2_heap_look(uint32_t room)
{
    int was = spent;

    spent = 0;
    if (reserve == nullptr && room >= RESERVE + RESERVE_AGAIN) {
        reserve = __real_malloc(RESERVE);
        if (reserve != nullptr) {
            fprintf(stderr, "sa1: the heap's reserve is back\n");
        }
    }
    return was;
}

/* the area at area, of bytes, lent to the heap until ps2_heap_lend_end */
void ps2_heap_lend(void *area, size_t bytes)
{
    lent = static_cast<char *>(area);
    lent_bytes = bytes;
    lent_most = 0;
    piece_count = 0;
    lending = 0;
}

/* whether the game thread's requests take from the lent area */
void ps2_heap_lending(int on)
{
    lending = on;
}

/* the lent area given back, and the most of it that was used, in bytes. a
 * block still out of it is told, which nothing may use from here on */
size_t ps2_heap_lend_end(void)
{
    if (piece_count != 0) {
        fprintf(stderr, "sa1: %d blocks of the lent area were still out at its end\n", piece_count);
    }
    lent = nullptr;
    lent_bytes = 0;
    piece_count = 0;
    lending = 0;
    return lent_most;
}

void *__wrap_malloc(size_t n)
{
    void *p = lent_take(16, n);

    if (p != nullptr) {
        return p;
    }
    p = __real_malloc(n);

    if (p == nullptr && shed(n)) {
        p = __real_malloc(n);
    }
    if (p == nullptr) {
        tell_short(n, __builtin_return_address(0));
    }
    if (p == nullptr && give_back(n)) {
        p = __real_malloc(n);
    }
    big_add(p, n, __builtin_return_address(0));
    return p;
}

void __wrap_free(void *p)
{
    if (in_lent(p)) {
        lent_size(p, 0);
        return;
    }
    big_forget(p);
    __real_free(p);
}

void *__wrap_calloc(size_t n, size_t size)
{
    void *p = lent_take(16, n * size);

    if (p != nullptr) {
        std::fill_n(static_cast<char *>(p), n * size, 0);
        return p;
    }
    p = __real_calloc(n, size);

    if (p == nullptr && shed(n * size)) {
        p = __real_calloc(n, size);
    }
    if (p == nullptr) {
        tell_short(n * size, __builtin_return_address(0));
    }
    if (p == nullptr && give_back(n * size)) {
        p = __real_calloc(n, size);
    }
    big_add(p, n * size, __builtin_return_address(0));
    return p;
}

void *__wrap_realloc(void *old, size_t n)
{
    /* a lent block moves to a new one, of the area where it has room */
    if (in_lent(old)) {
        size_t had = lent_size(old, 1);
        void *p = n != 0 ? __wrap_malloc(n) : nullptr;

        if (p != nullptr || n == 0) {
            if (p != nullptr) {
                std::copy_n(static_cast<char *>(old), std::min(had, n), static_cast<char *>(p));
            }
            lent_size(old, 0);
        }
        return p;
    }
    big_forget(old);
    void *p = __real_realloc(old, n);

    if (p == nullptr && n != 0 && shed(n)) {
        p = __real_realloc(old, n);
    }
    if (p == nullptr && n != 0) {
        tell_short(n, __builtin_return_address(0));
    }
    if (p == nullptr && n != 0 && give_back(n)) {
        p = __real_realloc(old, n);
    }
    /* a realloc that failed leaves old where it was */
    if (p != nullptr) {
        big_add(p, n, __builtin_return_address(0));
    } else if (old != nullptr && n != 0) {
        big_add(old, malloc_usable_size(old), __builtin_return_address(0));
    }
    return p;
}

void *__wrap_memalign(size_t align, size_t n)
{
    void *p = lent_take(align, n);

    if (p != nullptr) {
        return p;
    }
    p = __real_memalign(align, n);

    if (p == nullptr && shed(n)) {
        p = __real_memalign(align, n);
    }
    if (p == nullptr) {
        tell_short(n, __builtin_return_address(0));
    }
    if (p == nullptr && give_back(n)) {
        p = __real_memalign(align, n);
    }
    big_add(p, n, __builtin_return_address(0));
    return p;
}
}

/* play math by the host's own FPU, for a host too slow for fast.c's
 * integers: the PSP and the PS2, whose processors take some hundred
 * instructions for a sum of four products made as the SH-4 makes it, where
 * the game makes thousands of them a picture. FIPR and FTRV are the FPU's
 * own here, each in its operation's order, under the mode its caller holds,
 * as the game's adds and multiplies are on every host. so their bits are
 * that FPU's: not math.c's, and not another host's.
 *
 * FMAC and FSRRA stay fast.c's, the console's bits: they cost little, and
 * the FPU's differ where the game's collision tells a side of a polygon by
 * them. by the FPU's, Emerald Coast caught the player at a seam of its
 * ground, near -855 46 1560, until he jumped, where the console's let him
 * by; exact FIPR and FTRV alone didn't, and doubled a picture's time. the
 * rest are fast.c's too, which this file holds under fast_ names for the
 * four, and for FSQRT, whose answers it keeps as FSRRA's (memo_kept) */
#include "play_math.h"

#define SA_NUMERIC_FPU
#include "fast.c"
#undef sa_fmac
#undef sa_fipr
#undef sa_ftrv
#undef sa_fsrra
#undef sa_fsqrt

/* the SH-4's FMAC rounds once, where the FPU's multiply and add round
 * twice */
float sa_fmac(float f0, float fm, float fn)
{
    return fast_fmac(f0, fm, fn);
}

float sa_fipr(const float a[4], const float b[4])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

/* each sum whole before any goes out, where out may be v: written out, as
 * the loop over a stack array took the EE half again as long */
void sa_ftrv(const float m[16], const float v[4], float out[4])
{
    float v0 = v[0], v1 = v[1], v2 = v[2], v3 = v[3];
    float s0 = m[0] * v0 + m[4] * v1 + m[8] * v2 + m[12] * v3;
    float s1 = m[1] * v0 + m[5] * v1 + m[9] * v2 + m[13] * v3;
    float s2 = m[2] * v0 + m[6] * v1 + m[10] * v2 + m[14] * v3;
    float s3 = m[3] * v0 + m[7] * v1 + m[11] * v2 + m[15] * v3;

    out[0] = s0;
    out[1] = s1;
    out[2] = s2;
    out[3] = s3;
}

/* a normal positive word's answer of fast.c's, kept in a slot of memo by
 * the word's hash, which only the same word reads. a zero, which no such
 * word is, marks a slot empty. the game asks FSRRA and FSQRT again of the
 * same words picture after picture */
#define MEMO_SLOTS 1024

struct memo_slot {
    uint32_t in, out;
};

static inline int memo_takes(uint32_t bits)
{
    return (bits & MAGNITUDE) - 0x00800000U < 0x7f000000U && !(bits & SIGN);
}

static inline float memo_kept(struct memo_slot *memo, float a, uint32_t bits, float (*fast)(float))
{
    struct memo_slot *slot = &memo[(bits * 2654435761U) >> 22 & (MEMO_SLOTS - 1)];

    if (slot->in != bits) {
        slot->out = bits_of(fast(a));
        slot->in = bits;
    }
    return float_of(slot->out);
}

/* the SH-4's FSRRA is its own approximation, which a divide by the FPU's
 * square root doesn't give. fast.c's takes five of the console's multiplies
 * for it, some hundreds of the EE's instructions */
float sa_fsrra(float a)
{
    static struct memo_slot memo[MEMO_SLOTS];
    uint32_t bits = bits_of(a);

    return memo_takes(bits) ? memo_kept(memo, a, bits, fast_fsrra) : fast_fsrra(a);
}

/* FSQRT, the root toward zero: fast.c's corrects the FPU's guess by 64-bit
 * squares, which the EE makes by the runtime's calls */
float sa_fsqrt(float a)
{
    static struct memo_slot memo[MEMO_SLOTS];
    uint32_t bits = bits_of(a);

    return memo_takes(bits) ? memo_kept(memo, a, bits, fast_fsqrt) : fast_fsqrt(a);
}

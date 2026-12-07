/* Ninja's matrix stack and transforms, written out for the EE, where the
 * game's C calls them: the link's wraps (engine/mk/ps2.mk) send each call
 * here in the place of asm2c.py's wrapper, whose C keeps every SH-4
 * register in memory and tests FPSCR.SZ at each move, near 300 instructions
 * for njCalcPoint's 40. the assembly's own calls still go to its
 * translation.
 *
 * each runs its body's instructions in their order through the same play
 * math (play_math.h), FTRV and FIPR by their operands as asm2c.py passes
 * them, and C's adds and multiplies as its, so each gives the translation's
 * bits. XMTRX is the translation's (native_xmtrx). where a body turns a
 * matrix in memory, it loads the columns it turns into XMTRX's place for
 * the FTRVs, the rest staying XMTRX's, and puts XMTRX back: those columns
 * meet the vector's zeros, which can still set a zero's sign, so they are
 * the same here */
#include <stdint.h>
#include <string.h>

#include "play_math.h"

float *native_xmtrx(void);

/* XMTRX's place, the translation's static array: asked once, where each
 * call asked native_xmtrx again */
static float *xmtrx(void)
{
    static float *at;

    if (!at) {
        at = native_xmtrx();
    }
    return at;
}

/* FIPR and FTRV: where play math's build is fpu's (engine/mk/ps2.mk), its
 * sums as engine/numeric/fpu.c makes them, each in its order, inline here,
 * where a call of each made the EE's frame and the matrix calls make
 * thousands a picture. any other build's are its own calls */
#ifdef PS2_MATH_FPU
static inline float fipr(const float a[4], const float b[4])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
}

static inline void ftrv(const float m[16], const float v[4], float out[4])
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
#else
#define fipr sa_fipr
#define ftrv sa_ftrv
#endif

/* a matrix's 16 words from from to to, by the EE's 128-bit loads and stores
 * where both lie on qwords, as XMTRX and Ninja's stack do: memcpy, not
 * knowing it, moved halves of doublewords, unaligned, 32 instructions for
 * 8 */
static inline void copy_matrix(float *to, const float *from)
{
    if ((((uintptr_t)to | (uintptr_t)from) & 15) == 0) {
        __asm__ volatile("lq $8, 0(%1)\n\tlq $9, 16(%1)\n\tlq $10, 32(%1)\n\tlq $11, 48(%1)\n\t"
                         "sq $8, 0(%0)\n\tsq $9, 16(%0)\n\tsq $10, 32(%0)\n\tsq $11, 48(%0)"
                         :
                         : "r"(to), "r"(from)
                         : "$8", "$9", "$10", "$11", "memory");
        return;
    }
    memcpy(to, from, 16 * sizeof(float));
}

/* sdk/ninja/njGlobal.c's */
extern float *_nj_current_matrix_ptr_;
extern int32_t _max_stack_size_;
extern int32_t _stack_size_;
extern int32_t _nj_matrix_flag_;

/* FNEG: the sign bit alone */
static float negated(float f)
{
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    u ^= 0x80000000U;
    memcpy(&f, &u, sizeof f);
    return f;
}

/* a turn's two vectors, by FSCA's sine and cosine of ang, as each axis's
 * body lays them out in FV0 and FV4 */
enum axis { AXIS_X, AXIS_Y, AXIS_Z };

static void turn_vectors(enum axis axis, uint32_t ang, float a[4], float b[4])
{
    float sc[2], s, c;

    sa_fsca(ang, sc);
    s = sc[0];
    c = sc[1];
    if (axis == AXIS_X) {
        a[0] = 0.0F, a[1] = c, a[2] = s, a[3] = 0.0F;
        b[0] = 0.0F, b[1] = negated(s), b[2] = c, b[3] = 0.0F;
    } else if (axis == AXIS_Y) {
        a[0] = c, a[1] = 0.0F, a[2] = negated(s), a[3] = 0.0F;
        b[0] = s, b[1] = 0.0F, b[2] = c, b[3] = 0.0F;
    } else {
        a[0] = c, a[1] = s, a[2] = 0.0F, a[3] = 0.0F;
        b[0] = negated(s), b[1] = c, b[2] = 0.0F, b[3] = 0.0F;
    }
}

/* the columns of 4 floats each axis's turn takes and gives: X's second and
 * third, Y's first and third, Z's first and second */
static const int turn_columns[3][2] = {{4, 8}, {0, 8}, {0, 4}};

/* a turn about axis by ang: of XMTRX where m is null, else of m */
static void turn(float *m, enum axis axis, uint32_t ang)
{
    float *x = xmtrx();
    float a[4], b[4], ra[4], rb[4];
    int first = turn_columns[axis][0], second = turn_columns[axis][1];

    turn_vectors(axis, ang, a, b);
    if (!m) {
        ftrv(x, a, ra);
        ftrv(x, b, rb);
        memcpy(&x[first], ra, sizeof ra);
        memcpy(&x[second], rb, sizeof rb);
        return;
    }
    {
        float mixed[16];

        memcpy(mixed, x, sizeof mixed);
        memcpy(&mixed[first], &m[first], 4 * sizeof(float));
        memcpy(&mixed[second], &m[second], 4 * sizeof(float));
        ftrv(mixed, a, ra);
        ftrv(mixed, b, rb);
        memcpy(&m[first], ra, sizeof ra);
        memcpy(&m[second], rb, sizeof rb);
    }
}

void __wrap_njRotateX(float *m, int32_t ang)
{
    turn(m, AXIS_X, (uint32_t)ang);
}

void __wrap_njRotateY(float *m, int32_t ang)
{
    turn(m, AXIS_Y, (uint32_t)ang);
}

void __wrap_njRotateZ(float *m, int32_t ang)
{
    turn(m, AXIS_Z, (uint32_t)ang);
}

/* Z, then Y, then X, each left out whose angle is 0 */
void __wrap_njRotateXYZ(float *m, int32_t angx, int32_t angy, int32_t angz)
{
    if (angz) {
        turn(m, AXIS_Z, (uint32_t)angz);
    }
    if (angy) {
        turn(m, AXIS_Y, (uint32_t)angy);
    }
    if (angx) {
        turn(m, AXIS_X, (uint32_t)angx);
    }
}

/* XMTRX's last column, or m's, takes (x, y, z, 1) turned: by FTRV, or by a
 * FIPR of each column of m in turn */
static void translate(float *m, float x, float y, float z)
{
    float v[4] = {x, y, z, 1.0F};

    if (!m) {
        float *xm = xmtrx(), r[4];

        ftrv(xm, v, r);
        memcpy(&xm[12], r, sizeof r);
        return;
    }
    for (int i = 0; i < 4; i++) {
        float column[4] = {m[i], m[4 + i], m[8 + i], m[12 + i]};

        m[12 + i] = fipr(column, v);
    }
}

void __wrap_njTranslate(float *m, float x, float y, float z)
{
    translate(m, x, y, z);
}

void __wrap_njTranslateV(float *m, const float *v)
{
    translate(m, v[0], v[1], v[2]);
}

/* pd = (ps, 1) turned. pd may be ps */
void __wrap_njCalcPoint(const float *m, const float *ps, float *pd)
{
    float v[4] = {ps[0], ps[1], ps[2], 1.0F};

    if (!m) {
        float r[4];

        ftrv(xmtrx(), v, r);
        pd[2] = r[2];
        pd[1] = r[1];
        pd[0] = r[0];
        return;
    }
    for (int i = 0; i < 3; i++) {
        float column[4] = {m[i], m[4 + i], m[8 + i], m[12 + i]};

        pd[i] = fipr(column, v);
    }
}

/* vd = (vs, 0) turned, and made a unit where _nj_matrix_flag_ says: its
 * FIPR with itself, then FSRRA */
void __wrap_njCalcVector(const float *m, const float *vs, float *vd)
{
    float v[4] = {vs[0], vs[1], vs[2], 0.0F}, r[4];

    if (!m) {
        ftrv(xmtrx(), v, r);
    } else {
        for (int i = 0; i < 3; i++) {
            float column[4] = {m[i], m[4 + i], m[8 + i], 0.0F};

            r[i] = fipr(column, v);
        }
    }
    r[3] = 0.0F;
    if (_nj_matrix_flag_) {
        float scale = sa_fsrra(fipr(r, r));

        r[2] *= scale;
        r[1] *= scale;
        r[0] *= scale;
    }
    vd[2] = r[2];
    vd[1] = r[1];
    vd[0] = r[0];
}

/* v made a unit; the result is its length, its square times FSRRA's */
float __wrap_njUnitVector(float *v)
{
    float f[4] = {v[0], v[1], v[2], 0.0F};
    float squared = fipr(f, f), scale = sa_fsrra(squared);

    v[2] = f[2] * scale;
    v[1] = f[1] * scale;
    v[0] = f[0] * scale;
    return squared * scale;
}

float __wrap_njScalor(const float *v)
{
    float f[4] = {v[0], v[1], v[2], 0.0F};

    return sa_fsqrt(fipr(f, f));
}

void __wrap_njGetMatrix(float *m)
{
    copy_matrix(m, xmtrx());
}

/* XMTRX into the stack's slot, and the slot moves on: the new one takes
 * XMTRX too where m is null, else XMTRX takes m */
int32_t __wrap_njPushMatrix(const float *m)
{
    float *top = _nj_current_matrix_ptr_, *x = xmtrx();

    if (_stack_size_ >= _max_stack_size_) {
        return 0;
    }
    _stack_size_++;
    copy_matrix(top, x);
    _nj_current_matrix_ptr_ = top + 16;
    if (!m) {
        copy_matrix(top + 16, x);
    } else {
        copy_matrix(x, m);
    }
    return 1;
}

/* n slots back, where at least one stays, and XMTRX takes that slot's */
int32_t __wrap_njPopMatrix(uint32_t n)
{
    uint32_t depth = (uint32_t)_stack_size_ - n;

    if (depth < 1U) {
        return 0;
    }
    _stack_size_ = (int32_t)depth;
    _nj_current_matrix_ptr_ -= 16 * n;
    copy_matrix(xmtrx(), _nj_current_matrix_ptr_);
    return 1;
}

/* the translation's own (asm2c.py's C for the game's call), which the link's
 * wrap reaches as __real_ */
uintptr_t __real_njInvertMatrix(uintptr_t m);

/* m inverted in place, or XMTRX where m is null, and 1, or 0 where its
 * determinant is 0. the assembly (sdk/ninja/njInvertMatrix.c) reads the
 * sixteen words it inverts and writes the sixteen it gives, and keeps the
 * rest: its memory path touches no XMTRX, its current path writes only
 * XMTRX, njDetMatrix reads alone, and its other stores lie on its own stack
 * past R15. so the same words give the same words, and the inverses it last
 * made are kept by their words: the collision inverts each object's matrix
 * again each picture, the same for an object that stands still */
#define INVERSES 64
static struct {
    uint32_t in[16], out[16];
    uintptr_t result;
    uint32_t current; /* 1 for XMTRX's, 2 for memory's, 0 for none */
} inverses[INVERSES];

uintptr_t __wrap_njInvertMatrix(uintptr_t m)
{
    float *at = m ? (float *)m : xmtrx();
    uint32_t words[16], hash = 0;
    uint32_t current = m ? 2U : 1U;

    memcpy(words, at, sizeof words);
    for (int i = 0; i < 16; i++) {
        hash = (hash ^ words[i]) * 0x9e3779b1U;
    }
    hash = (hash ^ hash >> 16) & (INVERSES - 1);
    if (inverses[hash].current == current && memcmp(inverses[hash].in, words, sizeof words) == 0) {
        memcpy(at, inverses[hash].out, sizeof words);
        return inverses[hash].result;
    }
    uintptr_t result = __real_njInvertMatrix(m);

    memcpy(inverses[hash].in, words, sizeof words);
    memcpy(inverses[hash].out, at, sizeof words);
    inverses[hash].result = result;
    inverses[hash].current = current;
    return result;
}

/* the runtime's asinf and acosf, each answer kept in a slot by its word's
 * hash, which only the same word reads: the game asks them of the same
 * words picture after picture, and the runtime's asinf takes a software
 * square root. the slot's word is the argument's bits, and a slot no call
 * filled is told by its own flag */
float __real_asinf(float);
float __real_acosf(float);

#define ARC_MEMO 512

struct arc_memo {
    uint32_t in, out, filled;
};

static inline uint32_t arc_word(float f)
{
    uint32_t u;

    memcpy(&u, &f, sizeof u);
    return u;
}

static inline float arc_kept(struct arc_memo *memo, float a, float (*real)(float))
{
    uint32_t bits = arc_word(a);
    struct arc_memo *slot = &memo[(bits * 2654435761U) >> 23 & (ARC_MEMO - 1)];
    float out;

    if (slot->filled && slot->in == bits) {
        memcpy(&out, &slot->out, sizeof out);
        return out;
    }
    out = real(a);
    slot->filled = 0;
    slot->in = bits;
    slot->out = arc_word(out);
    slot->filled = 1;
    return out;
}

float __wrap_asinf(float a)
{
    static struct arc_memo memo[ARC_MEMO];

    return arc_kept(memo, a, __real_asinf);
}

float __wrap_acosf(float a)
{
    static struct arc_memo memo[ARC_MEMO];

    return arc_kept(memo, a, __real_acosf);
}

#!/usr/bin/env python3
# engine/ps2/model.vsm's corner loops, scheduled: python3 engine/tools/model_vsm.py
# rewrites the program above its clip ("; the clip of the triangle" on,
# written by hand, which it keeps as it finds it).
#
# the corners go two at a time, A and B. each loop's instructions come in a
# reference order, A's work and B's taking turns, which fixes the order of
# what the two share (ACC, Q, P, the clip flag, VI01, memory); a list
# scheduler then places each in the first cycle its operands allow, the
# upper and lower pipes apart, the longest path to the loop's end first,
# and never holding more values than the registers the clip leaves free.
# virtual registers ('A.P') take physical ones after, by their live ranges.
#
# the latencies, in cycles from an instruction's issue to one that reads its
# result: the FMAC's 4 (ACC's 1 to the next that adds to it), a load's 4,
# an integer's 1, DIV's 7 and ERSQRT's 18. the VU stalls on a VF or VI
# result not yet there; Q, P and the clip flag it doesn't wait for, and
# each reader of them is placed past its latency, which a stall only
# lengthens
import os
import sys
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
PROGRAM = os.path.join(HERE, '..', 'ps2', 'model.vsm')
CLIP_MARK = '; the clip of the triangle'

LAT = dict(fmac=4, acc=1, lq=4, ialu=1, mfir=4, div=7, ersqrt=18, cf=5)


class Op:
    def __init__(self, pipe, fmt, reads, writes, lat, res=None, mem_r=(), mem_w=()):
        self.pipe = pipe      # 'U' or 'L'
        self.fmt = fmt        # its text, registers as {name}
        self.reads = reads    # ('R', name, lane), ('ACC', lane), 'Q', 'P', 'CF'
        self.writes = writes
        self.lat = lat
        self.res = res        # ('fdiv', 7) or ('efu', 18): the unit it holds
        self.mem_r = mem_r
        self.mem_w = mem_w
        self.after = []
        self.t = None


def R(name, lanes):
    return [('R', name, l) for l in lanes]


def is_vi(name):
    return name.startswith('VI') or name.split('.')[-1].startswith('i')


# the upper pipe
def U(op, dest, fd, fs, ft, bc=None):
    """op: mul add sub max mini madd msub, or mula madda msuba to ACC; bc a
    lane, or 'q'"""
    to_acc = op in ('mula', 'madda', 'msuba')
    reads = R(fs, dest)
    if bc == 'q':
        reads.append('Q')
        ftt = 'Q'
    elif bc:
        reads += R(ft, bc)
        ftt = '{%s}%s' % (ft, bc)
    else:
        reads += R(ft, dest)
        ftt = '{%s}' % ft
    if op in ('madd', 'msub', 'madda', 'msuba'):
        reads += [('ACC', l) for l in dest]
    mn = op + (bc or '') + ('' if dest == 'xyzw' else '.' + dest)
    if to_acc:
        return Op('U', '%s ACC, {%s}, %s' % (mn, fs, ftt), reads, [('ACC', l) for l in dest], LAT['acc'])
    return Op('U', '%s {%s}, {%s}, %s' % (mn, fd, fs, ftt), reads, R(fd, dest), LAT['fmac'])


def CONV(op, dest, fd, fs):
    mn = op + ('' if dest == 'xyzw' else '.' + dest)
    return Op('U', '%s {%s}, {%s}' % (mn, fd, fs), R(fs, dest), R(fd, dest), LAT['fmac'])


def CLIPW(fs, ft):
    return Op('U', 'clipw.xyz {%s}, {%s}w' % (fs, ft), R(fs, 'xyz') + R(ft, 'w'), ['CF'], LAT['cf'])


def OPMULA(fs, ft):
    return Op('U', 'opmula.xyz ACC, {%s}, {%s}' % (fs, ft), R(fs, 'xyz') + R(ft, 'xyz'),
              [('ACC', l) for l in 'xyz'], LAT['acc'])


def OPMSUB(fd, fs, ft):
    return Op('U', 'opmsub.xyz {%s}, {%s}, {%s}' % (fd, fs, ft),
              R(fs, 'xyz') + R(ft, 'xyz') + [('ACC', l) for l in 'xyz'], R(fd, 'xyz'), LAT['fmac'])


# the lower pipe
def LQ(dest, ft, off, vi, key):
    mn = 'lq' + ('' if dest == 'xyzw' else '.' + dest)
    return Op('L', '%s {%s}, %d({%s})' % (mn, ft, off, vi), R(vi, 'i'), R(ft, dest), LAT['lq'], mem_r=[key])


def SQ(dest, fs, off, vi, key):
    mn = 'sq' + ('' if dest == 'xyzw' else '.' + dest)
    return Op('L', '%s {%s}, %d({%s})' % (mn, fs, off, vi), R(fs, dest) + R(vi, 'i'), [], 0, mem_w=[key])


def MTIR(it, fs, lane):
    return Op('L', 'mtir {%s}, {%s}%s' % (it, fs, lane), R(fs, lane), R(it, 'i'), LAT['ialu'])


def MFIR(dest, ft, vi):
    return Op('L', 'mfir.%s {%s}, {%s}' % (dest, ft, vi), R(vi, 'i'), R(ft, dest), LAT['mfir'])


def IOP(op, d, s, t):
    if op in ('iaddiu', 'isubiu'):
        return Op('L', '%s {%s}, {%s}, %s' % (op, d, s, t), R(s, 'i'), R(d, 'i'), LAT['ialu'])
    return Op('L', '%s {%s}, {%s}, {%s}' % (op, d, s, t), R(s, 'i') + R(t, 'i'), R(d, 'i'), LAT['ialu'])


def DIV(fs, lane):
    return Op('L', 'div Q, VF00w, {%s}%s' % (fs, lane), R(fs, lane), ['Q'], LAT['div'], res=('fdiv', 7))


def ERSQRT(fs, lane):
    return Op('L', 'ersqrt P, {%s}%s' % (fs, lane), R(fs, lane), ['P'], LAT['ersqrt'], res=('efu', 18))


def MFP(dest, ft):
    return Op('L', 'mfp.%s {%s}, P' % (dest, ft), ['P'], R(ft, dest), LAT['mfir'])


def WAITQ():
    return Op('L', 'waitq', ['Q'], [], 0)


def WAITP():
    return Op('L', 'waitp', ['P'], [], 0)


def FCAND(mask):
    return Op('L', 'fcand VI01, 0x%06x' % mask, ['CF'], R('VI01', 'i'), LAT['ialu'])


def schedule(ops, limits, pinned):
    """places ops, in reference order, in cycles (op.t); returns the count"""
    n = len(ops)
    preds = [[] for _ in range(n)]
    last_w, readers = {}, defaultdict(list)
    mem_r, mem_w = defaultdict(list), {}
    for i, op in enumerate(ops):
        for k in op.reads:
            if k[0] == 'R' and k[1] in ('VF00', 'VI00'):
                continue
            if k in last_w:
                preds[i].append((last_w[k], ops[last_w[k]].lat))
            readers[k].append(i)
        for k in op.writes:
            preds[i] += [(j, 0) for j in readers[k] if j != i]
            if k in last_w:
                j = last_w[k]
                preds[i].append((j, max(1, ops[j].lat - op.lat + 1)))
            last_w[k] = i
            readers[k] = []
        for key in op.mem_r:
            if key in mem_w:
                preds[i].append((mem_w[key], 1))
            mem_r[key].append(i)
        for key in op.mem_w:
            preds[i] += [(j, 1) for j in mem_r[key]]
            if key in mem_w:
                preds[i].append((mem_w[key], 1))
            mem_w[key] = i
            mem_r[key] = []
    index = {id(op): i for i, op in enumerate(ops)}
    for i, op in enumerate(ops):
        preds[i] += [(index[id(a)], 0) for a in op.after]
    succs = [[] for _ in range(n)]
    for i in range(n):
        for j, l in preds[i]:
            succs[j].append((i, l))
    prio = [0] * n
    for i in reversed(range(n)):
        prio[i] = max([1] + [l + prio[s] for s, l in succs[i]])

    def names(keys):
        return {k[1] for k in keys if isinstance(k, tuple) and k[0] == 'R' and '.' in k[1] and k[1] not in pinned}
    wr = [names(op.writes) for op in ops]
    rd = [names(op.reads) for op in ops]
    left_uses = defaultdict(int)
    for i in range(n):
        for nm in rd[i] | wr[i]:
            left_uses[nm] += 1
    live = set()

    def fits(i):
        births = {nm for nm in wr[i] if nm not in live}
        deaths = {nm for nm in rd[i] | wr[i] if left_uses[nm] == 1 and nm in live}
        for kind, most in limits.items():
            def mine(s):
                return sum(1 for nm in s if ('I' if is_vi(nm) else 'F') == kind)
            if mine(births) and mine(live) + mine(births) - mine(deaths) > most:
                return False
        return True
    done = [False] * n
    busy = {'fdiv': -1, 'efu': -1}
    t, left = 0, n
    while left:
        for pipe in ('U', 'L'):
            best = None
            for i, op in enumerate(ops):
                if done[i] or op.pipe != pipe:
                    continue
                if any(not done[j] or ops[j].t + l > t for j, l in preds[i]):
                    continue
                if op.res and busy[op.res[0]] > t:
                    continue
                if not fits(i):
                    continue
                if best is None or prio[i] > prio[best]:
                    best = i
            if best is not None:
                ops[best].t = t
                done[best] = True
                left -= 1
                if ops[best].res:
                    busy[ops[best].res[0]] = t + ops[best].res[1]
                live |= wr[best]
                for nm in rd[best] | wr[best]:
                    left_uses[nm] -= 1
                    if left_uses[nm] == 0:
                        live.discard(nm)
        t += 1
        if t > 5000:
            raise RuntimeError('the schedule is stuck, %s live' % sorted(live))
    return max(op.t for op in ops) + 1


def allocate(ops, vf_pool, vi_pool, pinned):
    """each virtual register a physical one, by its live range: from its
    first write to its last read"""
    first, last = {}, {}
    for op in ops:
        for k in op.writes:
            if k[0] == 'R' and '.' in k[1]:
                first[k[1]] = min(first.get(k[1], op.t), op.t)
                last[k[1]] = max(last.get(k[1], op.t), op.t + 1)
        for k in op.reads:
            if k[0] == 'R' and '.' in k[1]:
                if k[1] not in first:
                    raise RuntimeError('%s read before it is written' % k[1])
                last[k[1]] = max(last.get(k[1], op.t), op.t)
    phys = dict(pinned)
    free_at = {}
    for nm in sorted(first, key=lambda nm: first[nm]):
        if nm in phys:
            continue
        pool = vi_pool if is_vi(nm) else vf_pool
        cand = [p for p in pool if free_at.get(p, -1) <= first[nm]]
        if not cand:
            raise RuntimeError('no register for %s at cycle %d' % (nm, first[nm]))
        p = min(cand, key=lambda p: free_at.get(p, -1))
        phys[nm] = p
        free_at[p] = last[nm]
    return phys


def emit(ops, cycles, phys):
    rows = [['NOP', 'NOP'] for _ in range(cycles)]
    for op in ops:
        txt = op.fmt
        for nm, p in phys.items():
            txt = txt.replace('{%s}' % nm, p)
        rows[op.t][0 if op.pipe == 'U' else 1] = txt.replace('{', '').replace('}', '')
    return [L2(u, l) for u, l in rows]


def L2(u, l='NOP'):
    return '        %-30s %s' % (u, l)


def corner(X, o, env, prevs):
    """the work of corner X, its qwords o on from VI04: the groups each
    loop's reference order takes in turns, A's and B's"""
    P, N, T, V, S, E, C, K, L, Uu, D, O = ['%s.%s' % (X, n) for n in 'P N T V S E C K L U D O'.split()]
    ip, ifog, istart, ik = ['%s.%s' % (X, n) for n in ('ip', 'if', 'is', 'ik')]
    ring = 3 if X == 'B' else 0
    g = defaultdict(list)
    g[1] += [LQ('xyzw', P, o, 'VI04', ('c', o)), LQ('xyzw', N, o + 1, 'VI04', ('c', o + 1))]
    if not env:
        g[1].append(LQ('xy', T, o + 2, 'VI04', ('c', o + 2)))
    # the point to view space, its w its z; an env map's u and v
    g[2] += [U('mula', 'xyzw', None, 'VF01', P, 'x'), U('madda', 'xyzw', None, 'VF02', P, 'y'),
             U('madda', 'xyzw', None, 'VF03', P, 'z'), U('madd', 'xyzw', V, 'VF04', 'VF00', 'w')]
    if env:
        g[2] += [U('mula', 'xy', None, 'VF01', N, 'x'), U('madda', 'xy', None, 'VF02', N, 'y'),
                 U('madd', 'xy', T, 'VF03', N, 'z'), U('mul', 'xy', T, T, 'VF06', 'z'),
                 U('add', 'xy', T, T, 'VF06', 'z')]
    # the palette's entry: 191.5 plus the normal's dot with the light's 127.5
    # times, held to 64 to 319
    g[3] += [U('mula', 'w', None, 'VF09', 'VF00', 'w'), U('madda', 'w', None, 'VF05', N, 'x'),
             U('madda', 'w', None, 'VF06', N, 'y'), U('madd', 'w', L, 'VF24', N, 'z'),
             U('max', 'w', L, L, 'VF09', 'x'), U('mini', 'w', L, L, 'VF09', 'y'), CONV('ftoi0', 'w', L, L),
             MTIR(ip, L, 'w'), LQ('xyzw', E, 0, ip, ('palette',))]
    # the word: its turn times 1e30 to VF14, and 4 where it starts a strip
    if X == 'A':
        g[4].append(U('mul', 'w', 'VF14', P, 'VF08', 'z'))
    else:
        g[4].append(U('mul', 'z', 'VF14', 'VF08', P, 'w'))
    g[4] += [CONV('ftoi0', 'w', P, P), MTIR(istart, P, 'w'), IOP('iaddiu', istart, istart, '2'),
             IOP('iand', istart, istart, 'G.im')]
    # projected; CLIP's tests; u and v, to the ring at the texture's scale
    g[5] += [DIV(V, 'z'), U('mul', 'xy', S, V, 'VF05'), U('mul', 'xy', L, S, 'VF31'),
             U('sub', 'z', L, V, 'VF31', 'w'), CLIPW(L, V), U('mul', 'xy', T, T, 'VF08'),
             SQ('xyzw', T, ring + 1, 'VI12', ('ring', X, 1)), WAITQ(), U('mul', 'xy', S, S, None, 'q'),
             U('mul', 'z', S, 'VF05', None, 'q'), U('mul', 'xy', T, T, None, 'q'), U('add', 'z', T, 'VF00', None, 'q'),
             U('add', 'xy', S, S, 'VF06')]
    # the fog, in S's w: the table's step of 4 sqrt(density) over sqrt(z)
    g[6] += [ERSQRT(V, 'z'), WAITP(), MFP('w', S), U('mul', 'w', S, S, 'VF24', 'x'),
             U('max', 'w', S, S, 'VF24', 'y'), U('mini', 'w', S, S, 'VF24', 'z'), CONV('ftoi0', 'w', S, S),
             MTIR(ifog, S, 'w'), LQ('w', S, 0, ifog, ('fog',)),
             SQ('xyz', V, ring, 'VI12', ('ring', X, 0, 'xyz')), SQ('w', S, ring, 'VI12', ('ring', X, 0, 'w'))]
    # the color: the entry's whole numbers and the rest times 256, each
    # times its scale, plus the corner's offset's, plus the add
    g[7] += [CONV('ftoi0', 'xyzw', C, E), CONV('itof0', 'xyzw', C, C), U('sub', 'xyzw', E, E, C),
             U('mul', 'xyzw', E, E, 'VF09', 'z'),
             U('mula', 'xyzw', None, C, 'VF18'), U('madda', 'xyzw', None, E, 'VF20'),
             U('madda', 'xyzw', None, N, 'VF21'), U('madd', 'xyzw', C, 'VF19', 'VF00', 'w'),
             U('mul', 'xyzw', C, C, 'VF07'), SQ('xyzw', C, ring + 2, 'VI12', ('ring', X, 2)),
             CONV('ftoi0', 'xyzw', K, C)]
    g[8] += [SQ('xyzw', T, o, 'VI04', ('c', o)), SQ('xyzw', K, o + 1, 'VI04', ('c', o + 1))]
    # the cull: the area of the last three pixels times the turn, held to
    # 0 to 1 past the start's and CLIP's (in U's w), 2048 times it on the fog
    p0, p1 = prevs
    du = U('sub', 'xy', Uu, p1, p0)
    dv = U('sub', 'xy', D, S, p0)
    du.after = [dv]
    g[9] += [dv, du, OPMULA(Uu, D), OPMSUB(Uu, Uu, D),
             U('mul', 'z', Uu, Uu, 'VF14', 'w' if X == 'A' else 'z'), U('max', 'z', Uu, Uu, Uu, 'w'),
             U('mini', 'z', Uu, Uu, 'VF00', 'w'), U('mul', 'w', Uu, 'VF08', Uu, 'z'), U('add', 'w', S, S, Uu),
             CONV('ftoi4', 'xyzw', O, S), SQ('xyzw', O, o + 2, 'VI04', ('c', o + 2))]
    return g


def pair(env):
    a = corner('A', 0, env, ('VF22', 'VF23'))
    b = corner('B', 3, env, ('VF23', 'A.S'))
    ops = [IOP('iaddiu', 'G.im', 'VI00', '4')]
    for k in range(1, 9):
        ops += a[k] + b[k]
    # each triangle's three corners' tests: B's CLIP came last, so A's are
    # the six bits on
    ops += [FCAND(0xffffc0), IOP('iadd', 'A.ik', 'A.is', 'VI01'), IOP('iadd', 'G.ic', 'VI01', 'VI00'),
            FCAND(0x03ffff), IOP('iadd', 'B.ik', 'B.is', 'VI01'), IOP('ior', 'G.ic', 'G.ic', 'VI01')]
    for X in 'AB':
        ops += [MFIR('w', X + '.U', X + '.ik'), CONV('itof0', 'w', X + '.U', X + '.U')]
    ops += a[9] + b[9]
    ops += [U('add', 'xy', 'VF22', 'VF00', 'A.S'), U('add', 'xy', 'VF23', 'VF00', 'B.S'),
            IOP('iaddiu', 'VI04', 'VI04', '6')]
    return ops


def unpack(n):
    ops = []
    for i in range(n):
        o = 3 * i
        N, T, W = 'u%d.N' % i, 'u%d.T' % i, 'u%d.W' % i
        ops += [LQ('xyzw', N, o + 1, 'VI10', ('c', o + 1)), LQ('xyzw', T, o + 2, 'VI10', ('c', o + 2)),
                CONV('itof15', 'xyz', N, N), CONV('itof0', 'w', N, N), CONV('itof0', 'xyzw', T, T),
                U('mul', 'w', W, T, 'VF00', 'w'),
                SQ('w', W, o, 'VI10', ('c', o)), SQ('xyzw', N, o + 1, 'VI10', ('c', o + 1)),
                SQ('xyzw', T, o + 2, 'VI10', ('c', o + 2))]
    ops += [IOP('iaddiu', 'VI10', 'VI10', str(3 * n)), IOP('isubiu', 'VI11', 'VI11', str(n))]
    return ops


# what the clip leaves the loops: the registers it writes, so none of the
# loops' holds a value across it; VI09 to VI11 the stub after each loop reads
VF_POOL = ['VF10', 'VF11', 'VF12', 'VF13', 'VF15', 'VF16', 'VF17', 'VF25', 'VF26', 'VF27', 'VF28', 'VF29', 'VF30']
VI_POOL = ['VI06', 'VI07', 'VI08', 'VI15']
PINNED = {'A.ik': 'VI10', 'B.ik': 'VI11', 'G.ic': 'VI09'}


def loop(name, env):
    ops = pair(env)
    cycles = schedule(ops, {'F': len(VF_POOL), 'I': len(VI_POOL)}, PINNED)
    rows = emit(ops, cycles, allocate(ops, VF_POOL, VI_POOL, PINNED))
    # the branch after the body reads VI09 two cycles after its last write,
    # at the soonest
    if any(('R', 'G.ic', 'i') in op.writes and op.t > cycles - 2 for op in ops):
        rows.append(L2('NOP'))
    out = ['%s:' % name] + rows + [
        L2('NOP', 'ibne VI09, VI00, %s_clips' % name), L2('NOP'),
        '%s_back:' % name,
        L2('NOP', 'isubiu VI03, VI03, 2'), L2('NOP', 'isub VI12, VI05, VI12'),
        L2('NOP', 'ibgtz VI03, %s' % name), L2('NOP'),
        L2('NOP', 'b model_strip'), L2('NOP')]
    # A's clip where its tests and start call for it; then B's, where B is
    # one of the batch's (two or more corners were left), its turn to VF14's
    # w and its place in the ring to VI12 while the clip takes them
    stub = ['%s_clips:' % name,
            L2('NOP', 'isubiu VI06, VI10, 1'), L2('NOP', 'isw.y VI11, 15(VI02)'),
            L2('NOP', 'ibne VI06, VI00, %s_clip_b' % name), L2('NOP'),
            L2('NOP', 'bal VI15, model_clip'), L2('NOP'),
            '%s_clip_b:' % name,
            L2('NOP', 'ilw.y VI06, 15(VI02)'), L2('NOP', 'isubiu VI07, VI03, 1'), L2('NOP'), L2('NOP'), L2('NOP'),
            L2('NOP', 'isubiu VI06, VI06, 1'), L2('NOP', 'iblez VI07, %s_clip_end' % name), L2('NOP'),
            L2('NOP', 'ibne VI06, VI00, %s_clip_end' % name), L2('NOP'),
            L2('mulz.w VF14, VF00, VF14z', 'iaddiu VI12, VI12, 3'),
            L2('NOP', 'bal VI15, model_clip'), L2('NOP'),
            L2('NOP', 'isubiu VI12, VI12, 3'),
            '%s_clip_end:' % name,
            L2('NOP', 'b %s_back' % name), L2('NOP')]
    return out, stub, cycles


def unpack_loop(n):
    ops = unpack(n)
    cycles = schedule(ops, {'F': len(VF_POOL), 'I': 3}, {})
    rows = emit(ops, cycles, allocate(ops, VF_POOL, ['VI06', 'VI07', 'VI08'], {}))
    return ['model_unpack:'] + rows + [L2('NOP'), L2('NOP', 'ibgtz VI11, model_unpack'), L2('NOP')], cycles


HEAD = r'''; the PS2's VU1 program for a model's batch (engine/ps2/gs.cpp's
; ps2_vu_open and ps2_vu_close, which engine/ps2/sa1/models.h fills): the
; corners of one or more of a meshset's strips, each carried by the model's
; matrix to view space, projected, lit, textured, fogged, culled, and sent to
; the GS as one triangle strip by XGKICK. the strips join with no corner of
; their own: each strip's first two corners draw nothing, by XYZF2's ADC bit,
; which the GS takes as XYZF3.
;
; written by engine/tools/model_vsm.py, which schedules the corners' loops:
; edit that, not what lies above the clip here. the clip, model_clip on, is
; written by hand, and the script keeps it
;
; VU1's memory: qwords 0 to 63 hold the picture's fog table (strip.vsm's,
; each step's fog in x and in w), 64 to 319 the palette models.h's draws
; light by, and from 320 two buffers of 352 qwords take turns (VIF's BASE and
; OFFSET). XTOP gives this batch's:
;
;   0       the fog's terms: 4 times the square root of its density, the
;           table's steps' least and most, 4 and 63; then the light's z
;           times 127.5
;   1       x: the corners' count, an integer; y: 1 where they come
;           packed, as the model cache keeps them (gs.cpp's ps2_vu_pack),
;           else 0; w: 1 for an env map's, whose corners' u and v are each
;           its normal's x and y turned to view space by the matrix, times
;           127.5, plus 127.5, as the walk's, else 0
;   2-5     the model's matrix, Ninja's rows: a point is a row times it. each
;           row's w is its z, so a point's w in view space is its z
;   6       the screen's scale: focal x, focal y, the depth's most; the
;           light's x times 127.5
;   7       its bias: center x and y, as the GS's pixels place them; 127.5;
;           the light's y times 127.5
;   8       the color's scale for the GS: red, green, blue and alpha's, alpha
;           1 where the draw highlights
;   9       the texture's scale, u and v of the stored sides over 255; 1e30;
;           2048, the ADC bit of XYZF2's fourth word over 16
;   10      the palette's first entry and last, 64 and 319; 256; 191.5, the
;           first entry plus 127.5
;   11      the scale of the palette entry's color: red, green, blue, alpha
;           (0 where the draw highlights); an offset's pass takes 0 for the
;           three
;   12      what adds to it: red, green, blue, alpha, of 255 (alpha 0 where
;           the draw highlights)
;   13      the scale of the entry's offset: 0, 0, 0, and 1 where the draw
;           highlights by it; an offset's pass takes the color's three
;   14      the scale of the corner's own offset's most: 0, 0, 0, and 1
;           where the draw highlights by it
;   15      one over the reach's half width and half height, in a corner's
;           pixels before the divide over its depth; the near plane's depth;
;           twice it. a corner whose pixels lie past either, or nearer than
;           the near plane, draws no triangle: CLIP tests each, and a triangle
;           any of whose three corners it put outside takes the ADC bit, as a
;           culled one does. in memory the clip keeps its return in x, and a
;           pair's clips B's tests in y
;   16      the GIF tag of a clipped triangle's fan: as the strip's, its
;           PRIM a fan's and its count 0
;   17      the GIF tag of the strip: PRE, PRIM, PACKED, ST RGBAQ XYZF2,
;           which the corners after it follow as XGKICK sends them
;   18-     the corners, three qwords each: the point's x, y and z, and the
;           corner's word; the normal's x, y and z, and the corner's own
;           offset's most of its three, of 255; the u and v, in the
;           texture's 255 to a side, and 0, 0. the word is 2 where the
;           corner starts a strip, else the cull's turn for the triangle it
;           ends, 1 to drop it where its pixels turn one way, -1 the other,
;           0 never. packed, the normal and the offset's most, and the u
;           and v, come as whole numbers, the normal's three times 32767,
;           and the word in the third qword's w: the program first turns
;           them to floats in place, four corners at a time, and the word to
;           the first qword's w
;
; each corner's three qwords become what the GS takes of it, in place: ST
; with Q, RGBAQ and XYZF2, after the tag at 17. a corner reads all three
; before it writes, so the strip needs no room of its own. RGBAQ takes the
; Q of the ST before it.
;
; the corners go two at a time, A and B, their work interleaved so that
; each result is ready, or near it, as the instruction that reads it
; issues. a batch of an odd count takes a B past its last corner, which the
; strip's tag doesn't send and whose clip doesn't go: a buffer's corners
; reach 257 at most, 80 of them, and the unpacking's four at a time, 258 on
; written after
;
; a palette entry is a qword, a channel a word: the color's red, green,
; blue and alpha, each a whole number, plus the offset's red, green, blue
; and most of its three, over 256 (gs.cpp's palette_entry). a corner takes
; the entry its normal's dot with the light picks, as the walk does
; (engine/psp/sa1/walk.h): 127.5 plus 127.5 times the dot, held to 0 to
; 255. the whole numbers are its color, the rest times 256 its offset; the
; corner's color the color times qword 11, plus the offset times 13, plus
; the corner's own offset's most times 14 (in w), plus 12, times the GS's
; scale. a highlighted corner's alpha is so its offset's most, unscaled,
; which the GS's HIGHLIGHT2 adds to the texel's three, as gs.cpp's
; send_packet gives it.
;
; the fog as strip.vsm's: the table's step of the square root of the density
; over z, held to 4 to 63 (strip.vsm's 1 to 255 under the root, times 4).
; an unfogged draw's GS takes no fog, and its corners take the table's all
; the same, which gs.cpp's open_vu fills before any picture's
;
; a corner's triangle draws nothing where its pixels' area times its turn
; is above 0, or where it starts a strip, or where CLIP put a corner of it
; outside: VF14's w holds A's turn times 1e30, its z B's, and VF22 and VF23
; the last two corners' pixels
;
; the clip (model_clip): a buffer's qwords past its corners' room, 258 on,
; hold a GIF tag of nothing (258), the last four corners' view-space data
; as a ring, three qwords each (259 to 270: the point and fog, the u and v
; at the texture's scale, the color as the GS takes it; A's in the first or
; third, B's after it), two polygons' room for the cut (A at 271, B at 295,
; eight corners each), and the fans that go out (319 to 351). VI12 is the
; ring's corner, VI13 the output's next qword, VI14 its last fan's tag. VI05
; holds the sum of A's two places in the ring
        .vu
        .align 4
        .global VU1Model_CodeStart
        .global VU1Model_CodeEnd
'''

PROLOGUE = [
    'VU1Model_CodeStart:',
    L2('NOP', 'xtop VI02'),
    L2('NOP', 'NOP'),
    L2('NOP', 'ilw.x VI03, 1(VI02)'),
    L2('NOP', 'lq VF24, 0(VI02)'),
] + [L2('NOP', 'lq VF%02d, %d(VI02)' % (r, q)) for r, q in
     ((1, 2), (2, 3), (3, 4), (4, 5), (5, 6), (6, 7), (7, 8), (8, 9), (9, 10), (18, 11), (19, 12), (20, 13), (21, 14),
      (31, 15))] + [
    L2('NOP', 'ilw.y VI09, 1(VI02)'),
    L2('NOP', 'iaddiu VI10, VI02, 18'),
    L2('NOP', 'iadd VI11, VI03, VI00'),
    L2('NOP', 'NOP'),
    L2('NOP', 'NOP'),
    L2('NOP', 'ibeq VI09, VI00, model_unpacked'),
    L2('NOP', 'NOP'),
]

START = [
    'model_unpacked:',
    L2('sub.xy VF22, VF00, VF00', 'iaddiu VI12, VI02, 259'),
    L2('sub.xy VF23, VF00, VF00', 'iaddiu VI13, VI02, 319'),
    L2('sub VF28, VF00, VF00', 'iaddiu VI14, VI02, 319'),
    L2('NOP', 'iaddiu VI06, VI00, 0x4000'),
    L2('NOP', 'iadd VI05, VI12, VI12'),
    L2('NOP', 'iadd VI06, VI06, VI06'),
    L2('NOP', 'iaddiu VI05, VI05, 6'),
    L2('NOP', 'sq VF28, 258(VI02)'),
    L2('NOP', 'isw.x VI06, 258(VI02)'),
    L2('NOP', 'ilw.w VI08, 1(VI02)'),
    L2('NOP', 'iaddiu VI04, VI02, 18'),
    L2('NOP', 'NOP'),
    L2('NOP', 'NOP'),
    L2('NOP', 'NOP'),
    L2('NOP', 'ibne VI08, VI00, model_env'),
    L2('NOP', 'NOP'),
]

END = [
    "; the strip, then the fans still held; the tag of nothing at 258 waits",
    "; out the strip's transfer, so the program ends only when VU1 has sent",
    "; all it wrote: the VIF fills this buffer again with the batch after",
    "; next once the next batch's program starts, which on the console",
    "; doesn't wait for the GIF, and a strip still on its way took that",
    "; batch's corners",
    'model_strip:',
    L2('NOP', 'iaddiu VI06, VI02, 17'),
    L2('NOP', 'NOP'),
    L2('NOP', 'xgkick VI06'),
    L2('NOP', 'iaddiu VI06, VI02, 319'),
    L2('NOP', 'NOP'),
    L2('NOP', 'ibeq VI13, VI06, model_done'),
    L2('NOP', 'NOP'),
    L2('NOP', 'bal VI15, model_flush'),
    L2('NOP', 'NOP'),
    'model_done:',
    L2('NOP', 'iaddiu VI07, VI02, 258'),
    L2('NOP', 'NOP'),
    L2('NOP', 'xgkick VI07'),
    L2('NOP[E]', 'NOP'),
    L2('NOP', 'NOP'),
    '',
    "; a pair's clips, where either triangle's corners CLIP put outside: each",
    "; that starts no strip, B's only where it is the batch's, A's first",
]


def main():
    text = open(PROGRAM).read()
    at = text.find(CLIP_MARK)
    if at < 0:
        sys.exit('model_vsm: no clip in ' + PROGRAM)
    pair_rows, pair_stub, pc = loop('model_pair', False)
    env_rows, env_stub, ec = loop('model_env', True)
    unpack_rows, uc = unpack_loop(4)
    body = PROLOGUE + unpack_rows + START + pair_rows + env_rows + END + pair_stub + env_stub
    out = HEAD + '\n'.join(body) + '\n\n' + text[at:]
    open(PROGRAM, 'w').write(out)
    print('model_vsm: a pair %d cycles, an env map\'s pair %d, four corners\' unpacking %d' % (pc, ec, uc))


if __name__ == '__main__':
    main()

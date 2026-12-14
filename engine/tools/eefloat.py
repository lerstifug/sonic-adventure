"""Give each add.s, sub.s, mul.s and div.s of a game source's PS2 assembly a
call to engine/ps2/eefloat.S, whose answers are the SH-4's, in place.

    python3 engine/tools/eefloat.py FILE.s

GCC writes FILE.s from the game's C with PS2_FIXED's registers out of its
hands (engine/mk/ps2.mk): $13, $14, $15, $24, $f10 and $f11. Each operation

    add.s   $fD,$fS,$fT

becomes, in a .set noreorder of its own,

    mov.s   $f10,$fS
    jal     ee_fadd_D
    mov.s   $f11,$fT        (the call's delay slot)

where ee_fadd_D leaves the answer in $fD as it returns.

The call writes $31. Where some path from the operation still reads the
return address in $31, by a jr $31, a save of $31 or a tail call, the call
is wrapped in move $15,$31 and move $31,$15: a backward pass over the
function's branches finds where. A leaf holds it throughout, a function
whose GCC shrink-wraps its save holds it on its fast paths, and one that
saves it holds it again from its epilogue's load. GCC takes $31 as any
register where a function saved it, and there it holds data the same way.
A jr through $25 is GCC's indirect tail call, which returns through $31;
one through any other register, a switch's, may go to any label of the
function.

An operation in a branch's delay slot, under .set noreorder with no label
between, goes before the branch, and a nop
takes the slot: no branch reads the operation's answer or the registers the
call changes. A branch-likely's slot, which runs only as it branches, fails
the tool, as GCC writes none under the PS2's flags.

sqrt.s stays the FPU's: the game's square roots reach play math's sa_fsqrt,
and the few sqrt.s left are the C library's.
"""

import re
import sys

OPS = {'add.s': 'ee_fadd', 'sub.s': 'ee_fsub', 'mul.s': 'ee_fmul', 'div.s': 'ee_fdiv'}
INSN = re.compile(r'\t([a-z][a-z0-9.]*)(?:\t(.*))?$')
BRANCHES = {'b', 'beq', 'bne', 'beqz', 'bnez', 'bgez', 'bgtz', 'blez', 'bltz', 'bgezal', 'bltzal', 'bal',
            'bc1t', 'bc1f', 'j', 'jal', 'jr', 'jalr'}
LIKELY = {'beql', 'bnel', 'beqzl', 'bnezl', 'bgezl', 'bgtzl', 'blezl', 'bltzl', 'bgezall', 'bltzall', 'bc1tl',
          'bc1fl'}
RESERVED = re.compile(r'\$(13|14|15|24|f10|f11)\b')
RA_SAVE = re.compile(r'\t(sw|sd|sq)\t\$31,')
RA_LOAD = re.compile(r'\t(lw|ld|lq)\t\$31,')
RA = re.compile(r'\$31\b')
# what reads its first operand, where most write it
READS_FIRST = {'sb', 'sh', 'sw', 'sd', 'sq', 'swl', 'swr', 'sdl', 'sdr', 'swc1', 'sdc1', 'sc', 'scd',
               'mtc1', 'dmtc1', 'ctc1', 'mtc0', 'mthi', 'mtlo', 'mthi1', 'mtlo1', 'mtsa', 'pmthi', 'pmtlo',
               'mult', 'multu', 'div', 'divu', 'dmult', 'dmultu', 'ddiv', 'ddivu', 'mult1', 'multu1',
               'div1', 'divu1', 'madd', 'maddu', 'madd1', 'maddu1', 'teq', 'tne', 'tge', 'tgeu', 'tlt',
               'tltu', 'cache', 'pref'}
# what writes its first operand and keeps part of what it held
MERGES = {'movn', 'movz', 'lwl', 'lwr', 'ldl', 'ldr'}


def insn(line):
    m = INSN.match(line)
    return (m[1], m[2] or '') if m else (None, None)


LINKS = {'jal', 'jalr', 'bal', 'bgezal', 'bltzal'}
CONDITIONAL = BRANCHES - {'b', 'j', 'jal', 'jr', 'jalr', 'bal'}


def wrap_plan(body):
    """for each line of a function's body, whether $31 holds a value some
    path from there still reads: the return address, which a jr $31, a save
    of $31 or a tail call reads. a backward pass over the function's flow,
    each branch's delay slot run before its branch takes"""
    labels = {}
    for i, line in enumerate(body):
        if line.endswith(':') and not line.startswith('\t'):
            labels[line[:-1]] = i
    noreorder = False
    order = []  # (line, op, args, in a delay slot's place after a branch)
    for i, line in enumerate(body):
        if re.match(r'\t\.set\tnoreorder\b', line):
            noreorder = True
        elif re.match(r'\t\.set\treorder\b', line):
            noreorder = False
        op, args = insn(line)
        if op:
            order.append((i, op, args or '', noreorder))
    n = len(order)
    succ = [[] for _ in range(n)]
    use = [False] * n
    kill = [False] * n
    everywhere = sorted({next((k for k, o in enumerate(order) if o[0] > at), n) for at in labels.values()})
    for k, (i, op, args, slots) in enumerate(order):
        regs = [r.strip() for r in args.split(',')] if args else []
        names = [bool(RA.search(r)) for r in regs]
        # GCC takes $31 as any register where the function saved it: it
        # writes it, reads it, holds an address in it or stores it
        if op in LINKS:
            writes = not (op == 'jalr' and len(regs) == 2)
            if op == 'jalr' and len(regs) == 2:
                writes = names[0]
                names = names[1:]
            reads = any(names) if op != 'jal' else False
        else:
            writes = bool(names) and names[0] and op not in READS_FIRST and op not in BRANCHES
            reads = any(names[1:] if writes and op not in MERGES else names)
        kill[k] = writes
        use[k] = reads
    for k, (i, op, args, slots) in enumerate(order):
        regs = [r.strip() for r in args.split(',')] if args else []
        after = k + 1
        if op in BRANCHES and op not in LINKS:
            # where control goes once the branch takes: past its slot
            if slots and k + 1 < n:
                succ[k] = [k + 1]
                k_from = k + 1
            else:
                k_from = k
            target = regs[-1] if regs else ''
            if op == 'jr':
                outs = [] if target == '$31' else everywhere
                if target == '$25':
                    # GCC's indirect tail call: the callee returns through $31
                    use[k] = True
            elif target in labels:
                outs = [next((m for m, o in enumerate(order) if o[0] > labels[target]), n)]
            else:
                # a tail call: the callee returns through $31
                use[k] = True
                outs = []
            if op in CONDITIONAL:
                outs = outs + [k_from + 1]
            if k_from == k:
                succ[k] = outs
            else:
                succ[k + 1] = outs
        elif not succ[k] and (k == 0 or order[k - 1][1] not in BRANCHES or order[k - 1][1] in LINKS
                              or not order[k - 1][3]):
            succ[k] = [after]
    live = [False] * (n + 1)
    changed = True
    while changed:
        changed = False
        for k in range(n - 1, -1, -1):
            out = any(live[m] for m in succ[k] if m < n)
            now = use[k] or (out and not kill[k])
            if now != live[k]:
                live[k] = now
                changed = True
    plan = [True] * len(body)
    for k, (i, op, args, slots) in enumerate(order):
        plan[i] = live[k]
    return plan


def call(op, args, live, where):
    regs = [r.strip() for r in args.split(',')]
    if len(regs) != 3:
        sys.exit(f'{where}: {op} {args}: not three registers')
    d, s, t = regs
    out = ['\t.set\tpush', '\t.set\tnoreorder']
    if live:
        out.append('\tmove\t$15,$31')
    if not re.fullmatch(r'\$f([0-9]|1[2-9]|2[0-9]|3[01])', d):
        sys.exit(f'{where}: {op} {args}: no routine answers in {d}')
    out += [f'\tmov.s\t$f10,{s}', f'\tjal\t{OPS[op]}_{d[2:]}', f'\tmov.s\t$f11,{t}']
    if live:
        out.append('\tmove\t$31,$15')
    out.append('\t.set\tpop')
    return out


def rewrite(lines, path):
    out = []
    i = 0
    calls = 0
    while i < len(lines):
        line = lines[i]
        m = re.match(r'\t\.ent\t(\S+)', line)
        if not m:
            out.append(line)
            i += 1
            continue
        end = i
        while not re.match(r'\t\.end\t', lines[end]):
            end += 1
        body = lines[i:end + 1]
        live = wrap_plan(body)
        done = []
        noreorder = False
        branch_at = None
        for j, text in enumerate(body):
            op, args = insn(text)
            where = f'{path}:{i + j + 1}'
            if re.match(r'\t\.set\tnoreorder\b', text):
                noreorder = True
            elif re.match(r'\t\.set\treorder\b', text):
                noreorder = False
            if op and RESERVED.search(args or ''):
                sys.exit(f'{where}: {text.strip()}: names a register PS2_FIXED keeps from GCC')
            if op not in OPS:
                if op:
                    branch_at = j
                done.append(text)
                continue
            # the branch whose delay slot this is: the instruction before it,
            # under noreorder, with no label between
            prev = len(done) - 1
            while prev >= 0 and insn(done[prev])[0] is None and not done[prev].rstrip().endswith(':'):
                prev -= 1
            pop = insn(done[prev])[0] if noreorder and prev >= 0 else None
            if pop in LIKELY:
                sys.exit(f"{where}: {text.strip()} in a branch-likely's delay slot")
            calls += 1
            if pop in BRANCHES:
                done[prev:prev] = call(op, args, live[branch_at], where)
                done.append('\tnop')
            else:
                done += call(op, args, live[j], where)
        out += done
        i = end + 1
    return out, calls


def main():
    path = sys.argv[1]
    with open(path) as f:
        lines = f.read().split('\n')
    out, calls = rewrite(lines, path)
    with open(path, 'w') as f:
        f.write('\n'.join(out))


if __name__ == '__main__':
    main()

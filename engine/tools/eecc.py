"""Compile C for the PS2 with its float operations the SH-4's: GCC writes the
assembly with FIXED's registers out of its hands, engine/tools/eefloat.py
gives each add.s, sub.s, mul.s and div.s its call to engine/ps2/eefloat.S,
and GCC assembles the text.

    python3 engine/tools/eecc.py CC [ARG]... -c -o OUT IN

takes a compile as CC would run it, one source to one object. The assembly
lies beside OUT, as OUT with .s for .o. A -MD's dependencies name OUT, as
the compile's would.
"""

import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import eefloat  # noqa: E402

# the registers eefloat.S's routines and their calls take: $13, $14 and $24
# for its work, $15 for a leaf's return address over a call, $f10 and $f11
# for the operands and the answer. each is one a call may change, so the
# engine's code, which holds them as GCC likes, keeps none of them over a
# call into the game's: $f20 to $f31 are a callee's to keep, and $f12 to $f19
# carry arguments. GCC can't do without $25, which an indirect call takes
FIXED = ['-ffixed-13', '-ffixed-14', '-ffixed-15', '-ffixed-24', '-ffixed-f10', '-ffixed-f11']


def main():
    cc, args = sys.argv[1], sys.argv[2:]
    if '-c' not in args or '-o' not in args:
        sys.exit('eecc: a compile takes -c and -o OUT')
    out = args[args.index('-o') + 1]
    source = args[-1]
    text = os.path.splitext(out)[0] + '.s'
    flags = [a for i, a in enumerate(args[:-1]) if a != '-c' and not (a == '-o' or (i and args[i - 1] == '-o'))]
    deps = ['-MT', out] if '-MD' in flags and '-MT' not in flags else []
    subprocess.run([cc, *flags, *FIXED, *deps, '-S', '-o', text, source], check=True)
    with open(text) as f:
        lines = f.read().split('\n')
    lines, _ = eefloat.rewrite(lines, text)
    with open(text, 'w') as f:
        f.write('\n'.join(lines))
    plain = [a for i, a in enumerate(flags) if not a.startswith('-M') and not (i and flags[i - 1] in ('-MF', '-MT'))]
    subprocess.run([cc, *plain, '-c', '-o', out, text], check=True)


if __name__ == '__main__':
    try:
        main()
    except subprocess.CalledProcessError as e:
        sys.exit(e.returncode)

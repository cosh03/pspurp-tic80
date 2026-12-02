#!/usr/bin/env python3
"""Summarise tools/prof.mjs samples: self (pc) and inclusive (pc+ra+backtrace) by function.
Usage: symprof.py pcs.txt fake08.elf [addr2line]"""
import os, sys, subprocess, collections
pcs, elf = sys.argv[1], sys.argv[2]
def default_a2l():  # $PSPDEV, else <workspace>/tc/pspdev (workspace = $PSPURP_WORKSPACE or parent of the repo), else /usr/local/pspdev
    w = os.environ.get('PSPURP_WORKSPACE') or os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    d = os.environ.get('PSPDEV') or (f'{w}/tc/pspdev' if os.path.isdir(f'{w}/tc/pspdev') else '/usr/local/pspdev')
    return f'{d}/bin/psp-addr2line'
a2l = sys.argv[3] if len(sys.argv) > 3 else default_a2l()
rows = [l.split() for l in open(pcs) if l.strip()]
addrs = sorted({a for r in rows for a in r})
out = subprocess.run([a2l, '-f', '-C', '-e', elf] + ['0x' + a for a in addrs], capture_output=True, text=True).stdout.splitlines()
fn = {a: out[2 * i] for i, a in enumerate(addrs)}
self_c = collections.Counter(fn[r[0]] for r in rows)
incl = collections.Counter()
for r in rows:
    for f in {fn[a] for a in r}:
        incl[f] += 1
n = len(rows)
print(f'{n} samples\n-- self --')
for f, c in self_c.most_common(25): print(f'{100*c/n:5.1f}% {f[:110]}')
print('-- inclusive --')
for f, c in incl.most_common(30): print(f'{100*c/n:5.1f}% {f[:110]}')

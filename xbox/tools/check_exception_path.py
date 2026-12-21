#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Checks that what the Wii's DSI handler runs in exception context keeps that context's rules.

The handler (xbox/runtime/dsi_wii.c) calls wl_xb_dsi_fast and wl_xb_dsi_device_fast with MSR[FP]
and MSR[RI] clear (PowerPC Programming Environments 6.4): an FP or paired-single instruction there
is an FP-unavailable exception nested in the DSI, which libogc 3.1 takes as a fresh one and loses
the interrupted thread's FP registers (its FPU entry saves the owner and drops it; the rfi back
leaves the handler's values). The floating-point catcher's program-exception entry
(wl/platform/wii/fpcatch_wii.c) calls wl_fpcatch_wii_note the same way, a third root. The
handlers also run on the interrupted code's r2 and r13, so no small-data access (r2/r13-relative)
may be reached, and no call through a register (bctrl, blrl, a bctr that is not a jump table): what
they reach must be what this check saw.

The call graph is walked from the three roots in the linked ELF (objdump per function, so a 100 MB
title ELF costs only the functions reached): every bl and every branch to another function's start
(a tail call) is an edge. Each function reached fails the check on
  - an FP or paired-single instruction (lfs/lfd/stfs/stfd/stfiwx and their forms, f*, ps_*, psq_*,
    mffs, mtfsf, mtfsfi, mtfsb0, mtfsb1);
  - an access or address relative to r2 or r13 (the SDA bases);
  - bctrl, blrl, or a bctr not after a jump table's lwzx/add and mtctr;
  - (with --lib) a function defined in none of the allowed objects of those archives, nor in the
    --allow names.

Usage: check_exception_path.py [--objdump X] [--nm Y] [--root NAME]... [--lib A.a]...
       [--objects stem,...] [--allow name,...] ELF
       check_exception_path.py --self-test
Exit status 0 when every function reached keeps the rules, 1 otherwise (each failure printed with
the path from a root), 2 on a usage or tool error.
"""
import argparse
import re
import subprocess
import sys

ROOTS = ['wl_xb_dsi_fast', 'wl_xb_dsi_device_fast', 'wl_fpcatch_wii_note']
# (a program that never installs the floating-point catcher has its entry dropped by --gc-sections)
OPTIONAL_ROOTS = {'wl_fpcatch_wii_note'}
# the objects whose functions exception context may run (xbox/runtime's paging and devices, and
# wl/platform's memfast copy) and the C library's names it may call
OBJECTS = ['mem_wii', 'dsi_wii', 'mem', 'paging', 'page_pack', 'page_census', 'mmio', 'ppc_decode',
           'frame_loan', 'memfast', 'memfast_wii', 'dabr_wii', 'fpcatch', 'fpcatch_wii']
ALLOW = ['memcpy', 'memset', 'memmove', 'memcmp']

FP = re.compile(r'^(lfs|lfsu|lfsx|lfsux|lfd|lfdu|lfdx|lfdux|stfs|stfsu|stfsx|stfsux|stfd|stfdu|stfdx|'
                r'stfdux|stfiwx|f[a-z]+\.?|ps_[a-z0-9]+\.?|psq_[a-z]+|mffs\.?|mtfsf\.?|mtfsfi\.?|'
                r'mtfsb[01]\.?)$')
SDA_BASE = re.compile(r'\((r2|r13)\)')
SDA_ADDI = re.compile(r'^(r\d+),(r2|r13),')
INSN = re.compile(r'^\s*([0-9a-f]+):\s+(?:[0-9a-f]{2} ){4}\s*(\S+)\s*(.*)$')
TARGET = re.compile(r'([0-9a-f]+) <([^>]+)>')


def run(cmd):
    try:
        return subprocess.run(cmd, check=True, capture_output=True, text=True).stdout
    except (OSError, subprocess.CalledProcessError) as e:
        print(f'check_exception_path: {" ".join(cmd)}: {e}', file=sys.stderr)
        sys.exit(2)


def functions(nm, elf):
    """name -> (start, size) and start -> name, the ELF's function symbols."""
    by_name, by_addr = {}, {}
    for line in run([nm, '-S', '--defined-only', elf]).splitlines():
        parts = line.split()
        if len(parts) != 4 or parts[2] not in 'tTwW':
            continue
        start, size = int(parts[0], 16), int(parts[1], 16)
        if size == 0:
            continue
        by_name.setdefault(parts[3], (start, size))
        by_addr.setdefault(start, parts[3])
    return by_name, by_addr


def disassemble(objdump, elf, start, size):
    out = run([objdump, '-d', f'--start-address=0x{start:x}', f'--stop-address=0x{start + size:x}', elf])
    insns = []
    for line in out.splitlines():
        m = INSN.match(line)
        if m:
            insns.append((int(m.group(1), 16), m.group(2), m.group(3)))
    return insns


def problems(insns):
    """The rule breaks in one function's instructions."""
    bad = []
    for i, (addr, op, args) in enumerate(insns):
        where = f'{addr:08x} {op} {args}'.rstrip()
        if FP.match(op):
            bad.append('FP or paired-single instruction: ' + where)
        elif SDA_BASE.search(args) or (op in ('addi', 'la', 'addis') and SDA_ADDI.match(args)):
            bad.append('small-data (r2/r13) access: ' + where)
        elif op in ('bctrl', 'blrl') or op.startswith('bcctrl') or op.startswith('bclrl'):
            bad.append('call through a register: ' + where)
        elif op == 'bctr':
            before = [o for _, o, _ in insns[max(0, i - 3):i]]
            if not (before and before[-1] == 'mtctr' and any(o in ('lwzx', 'add') for o in before[:-1])):
                bad.append('branch through CTR that is not a jump table: ' + where)
    return bad


def edges(insns, start, size, by_addr):
    """Functions this one calls or tail-branches to (by address)."""
    out = []
    for _, op, args in insns:
        if not op.startswith('b') or op in ('bctr', 'bctrl', 'blr', 'blrl'):
            continue
        m = TARGET.search(args)
        if not m:
            continue
        target = int(m.group(1), 16)
        if start <= target < start + size and not op.startswith('bl'):
            continue  # a branch inside the function
        if target in by_addr:
            out.append(target)
    return out


def allowed_names(nm, libs, objects):
    """The function names the allowed objects of these archives define."""
    names = set()
    member = None
    stems = set(objects)
    for lib in libs:
        for line in run([nm, '--defined-only', lib]).splitlines():
            if line.endswith(':') and not line.startswith(' '):
                base = line[:-1].rsplit('/', 1)[-1]
                member = re.sub(r'(\.c)?\.(obj|o)$', '', base)
                continue
            parts = line.split()
            if member in stems and len(parts) == 3 and parts[1] in 'tTwW':
                names.add(parts[2])
    return names


def check(objdump, nm, elf, roots, libs, objects, allow):
    by_name, by_addr = functions(nm, elf)
    allowed = (allowed_names(nm, libs, objects) | set(allow)) if libs else None
    parent = {}
    seen = set()
    todo = []
    failures = 0
    for r in roots:
        if r not in by_name:
            if r in OPTIONAL_ROOTS:
                print(f'check_exception_path: {elf}: no {r} (not linked): not checked')
                continue
            print(f'check_exception_path: {elf}: no function {r}', file=sys.stderr)
            return 2
        todo.append(by_name[r][0])
    while todo:
        start = todo.pop()
        if start in seen:
            continue
        seen.add(start)
        name = by_addr[start]
        size = by_name[name][1] if by_name.get(name, (None,))[0] == start else 4
        insns = disassemble(objdump, elf, start, size)
        bad = problems(insns)
        base = re.sub(r'\.(part|constprop|isra|cold)\.\d+$', '', name)
        if allowed is not None and base not in allowed and name not in allowed:
            bad.append('a function none of the allowed objects defines (--objects, --allow)')
        if bad:
            path = [name]
            p = start
            while p in parent and len(path) < 16:
                p = parent[p]
                path.append(by_addr[p])
            print(f'{name} (reached: {" <- ".join(path)}):')
            for b in bad[:8]:
                print('    ' + b)
            failures += len(bad)
        for t in edges(insns, start, size, by_addr):
            if t not in seen:
                parent.setdefault(t, start)
                todo.append(t)
    print(f'check_exception_path: {len(seen)} functions reached from {", ".join(roots)}: '
          f'{"ok" if failures == 0 else f"{failures} problems"}')
    return 0 if failures == 0 else 1


def self_test():
    """The rules against synthetic disassembly (the host's ctest runs this)."""
    def insns(text):
        out = []
        for line in text.strip().splitlines():
            parts = line.split(None, 2) + ['']
            out.append((int(parts[0], 16), parts[1], parts[2]))
        return out
    ok = insns('100 lwz r9,0(r3)\n104 stw r9,4(r3)\n108 blr')
    jump = insns('100 lwzx r9,r10,r9\n104 add r9,r9,r10\n108 mtctr r9\n10c bctr')
    cases = [
        (ok, 0),
        (jump, 0),
        (insns('100 lfd f1,0(r3)\n104 blr'), 1),
        (insns('100 psq_st f1,0(r3),0,0'), 1),
        (insns('100 fmr f1,f2'), 1),
        (insns('100 mffs f0'), 1),
        (insns('100 lwz r9,-32600(r13)'), 1),
        (insns('100 addi r3,r2,-30000'), 1),
        (insns('100 stw r0,8(r2)'), 1),
        (insns('100 bctrl'), 1),
        (insns('100 blrl'), 1),
        (insns('100 lwz r9,0(r3)\n104 mtctr r9\n108 bctr'), 1),
        (insns('100 addi r3,r1,8'), 0),
        (insns('100 lwz r12,0(r12)'), 0),
    ]
    bad = 0
    for i, (case, want) in enumerate(cases):
        got = len(problems(case))
        if got != want:
            print(f'self-test case {i}: {got} problems, expected {want}: {case}')
            bad += 1
    calls = insns('100 bl 200 <other>\n104 b 108 <f+0x8>\n108 b 300 <tail>\n10c beq 104 <f+0x4>')
    got = sorted(edges(calls, 0x100, 0x10, {0x200: 'other', 0x300: 'tail', 0x100: 'f'}))
    if got != [0x200, 0x300]:
        print(f'self-test edges: {got}')
        bad += 1
    print(f'check_exception_path self-test: {"ok" if bad == 0 else f"{bad} failures"}')
    return 0 if bad == 0 else 1


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('elf', nargs='?')
    ap.add_argument('--objdump', default='powerpc-eabi-objdump')
    ap.add_argument('--nm', default='powerpc-eabi-nm')
    ap.add_argument('--root', action='append', help='a root function (default: ' + ', '.join(ROOTS) + ')')
    ap.add_argument('--lib', action='append', default=[], help='an archive whose allowed objects may be reached')
    ap.add_argument('--objects', default=','.join(OBJECTS), help='the allowed objects (source file stems)')
    ap.add_argument('--allow', default=','.join(ALLOW), help='other function names that may be reached')
    ap.add_argument('--self-test', action='store_true')
    a = ap.parse_args()
    if a.self_test:
        return self_test()
    if a.elf is None:
        ap.print_usage(sys.stderr)
        return 2
    return check(a.objdump, a.nm, a.elf, a.root or ROOTS, a.lib, [o for o in a.objects.split(',') if o],
                 [n for n in a.allow.split(',') if n])


if __name__ == '__main__':
    sys.exit(main())

#!/usr/bin/env python3
"""rebase_build.py — carry hand-found addresses from one Steam build of an edition to the next.

  python3 tools/rebase_build.py OLD_TAG NEW_TAG OLD_EXE NEW_EXE [--va 0x.. ...] [--manual EDITION] [--report]

OLD_TAG / NEW_TAG = folders under OSS_IDA_LOCAL (fingerprints.jsonl + data_xrefs.tsv of both builds).  Functions go
through OpenSummoners' tools/ida/crosswalk.py; data goes through the instructions that reference it: matched
functions are disassembled and aligned, and each old address votes for the address in the same operand of the new
code.  Nothing is guessed: no vote, or a split vote, prints UNMAPPED / SPLIT and exits 1.

--manual EDITION  map every `EDITION` row of tools/symgen_manual.tsv (printed as the new rows, not written)
--va              map these addresses
--report          the functions whose code changed beyond operands, with size old -> new
"""
import argparse
import collections
import difflib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from symgen import PE  # noqa: E402

import capstone  # noqa: E402
from capstone import x86  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(os.path.dirname(ROOT), "OpenSummoners", "tools", "ida"))
import crosswalk as cw  # noqa: E402

MD = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
MD.detail = True


def vals(ins):
    """every absolute address an instruction can hold: displacements and immediates, in operand order"""
    out = []
    for op in ins.operands:
        if op.type == x86.X86_OP_MEM:
            out.append(op.mem.disp & 0xFFFFFFFF)
        elif op.type == x86.X86_OP_IMM:
            out.append(op.imm & 0xFFFFFFFF)
    return out


def shape(ins):
    return (ins.mnemonic, tuple((o.type, o.size, o.reg if o.type == x86.X86_OP_REG else
                                 (o.mem.base, o.mem.index, o.mem.scale) if o.type == x86.X86_OP_MEM else 0)
                                for o in ins.operands))


def data_votes(po, pn, A, B, m, lo, hi):
    votes = collections.defaultdict(collections.Counter)
    for a, (b, _how) in m.items():
        ia = list(MD.disasm(po.read(a, A[a]["size"]), a))
        ib = list(MD.disasm(pn.read(b, B[b]["size"]), b))
        if A[a]["bhash"] == B[b]["bhash"] and len(ia) == len(ib):
            pairs = zip(ia, ib)
        else:
            sm = difflib.SequenceMatcher(None, [shape(i) for i in ia], [shape(i) for i in ib], autojunk=False)
            pairs = ((ia[k.a + j], ib[k.b + j]) for k in sm.get_matching_blocks() for j in range(k.size))
        for x, y in pairs:
            vx, vy = vals(x), vals(y)
            if len(vx) == len(vy):
                for p, q in zip(vx, vy):
                    if lo <= p < hi:
                        votes[p][q] += 1
    return votes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("old"), ap.add_argument("new"), ap.add_argument("old_exe"), ap.add_argument("new_exe")
    ap.add_argument("--va", nargs="*", type=lambda s: int(s, 0), default=[])
    ap.add_argument("--manual")
    ap.add_argument("--report", action="store_true")
    a = ap.parse_args()
    A, B = cw.load(a.old), cw.load(a.new)
    po, pn = PE(a.old_exe), PE(a.new_exe)
    m = cw.crosswalk(A, B)
    lo = next(s for s in po.secs if s[0] == ".rdata")[1]
    last = next(s for s in po.secs if s[0] == ".data")
    votes = data_votes(po, pn, A, B, m, lo, last[1] + last[2])
    bad = 0

    def put(va, label=""):
        nonlocal bad
        if va in A:
            if va not in m:
                bad += 1
                return None, "UNMAPPED function"
            b, how = m[va]
            return b, f"func {how} {'same' if A[va]['bhash'] == B[b]['bhash'] else 'CHANGED'} {A[va]['size']}->{B[b]['size']}"
        c = votes.get(va)
        if not c:
            bad += 1
            return None, "UNMAPPED (no aligned reference)"
        (b, n), *rest = c.most_common(2)
        if rest and rest[0][1] * 10 > n:
            bad += 1
            return None, f"SPLIT {[(hex(x), k) for x, k in c.most_common(4)]}"
        return b, f"data {n}/{sum(c.values())} votes"

    same = sum(A[x]["bhash"] == B[y[0]]["bhash"] for x, y in m.items())
    print(f"# {a.old}: {len(A)} fns, {a.new}: {len(B)} fns; matched {len(m)}, code identical but for operands {same}")
    if a.manual:
        for l in open(os.path.join(ROOT, "tools", "symgen_manual.tsv")):
            c = l.split("#")[0].split()
            if len(c) >= 4 and c[2] == a.manual:
                b, how = put(int(c[3], 16))
                print(f"{c[0]:<17} {c[1]} {c[2]:<8}  {'0x%x' % b if b else '?':<10} # {c[3]} {how}")
    for va in a.va:
        b, how = put(va)
        print(f"0x{va:x} -> {'0x%x' % b if b else '?'}  {how}")
    if a.report:
        for x, (y, how) in sorted(m.items()):
            if A[x]["bhash"] != B[y]["bhash"]:
                print(f"changed {x:08x} -> {y:08x} {how:5} {A[x]['size']:6} -> {B[y]['size']:6}  {A[x]['name']}")
        new = {v[0] for v in m.values()}
        for x in sorted(set(A) - set(m)):
            print(f"only old {x:08x} {A[x]['size']} {A[x]['name']}")
        for y in sorted(set(B) - new):
            print(f"only new {y:08x} {B[y]['size']} {B[y]['name']}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())

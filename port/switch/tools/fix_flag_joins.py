#!/usr/bin/env python3
"""Repair the lifter's `_flags` fallback conditions in lifted C.

When the lifter cannot see which instruction set the flags for a conditional
jump (the jump sits behind a label, e.g. after `jmp` over alignment padding,
or where two paths meet), it writes `if (_flags /* jge: ... */)`. `_flags` is
a local that nothing ever assigns (`int _flags = 0;`), so every such jump is
NEVER taken and every such cmov never moves. In WW that froze the game in an
AI loop (sub_0022EF00 at 0x0022F100: the loop's exit test `cmp esi, ecx; jmp
over padding; jge exit` never fired).

This pass walks each function's control flow (fall-through and gotos), finds
every flag setter that can reach the fallback, and when they all agree on the
kind of setter, writes the same condition the lifter writes after that setter
in straight-line code. The setters' _fa/_fb/_fas/_fbs/_cf/_fca/_fcb/g_fp_cmp
values are ordinary locals, still holding the right values at the jump.
Anything ambiguous is left alone and reported.

Usage: fix_flag_joins.py IN.c OUT.c [--report]
       fix_flag_joins.py --scan DIR      (report only, every .c under DIR)
"""
import os
import re
import sys
from collections import Counter, defaultdict

LABEL = re.compile(r"^\s*(loc_[0-9A-Fa-f]+): ;")
GOTO = re.compile(r"goto (loc_[0-9A-Fa-f]+)")
FALLBACK = re.compile(r"if \(_flags /\* ((?:j|cmov|set)[a-z]+)(?::[^*]*)?\*/\)")

# Condition the lifter writes after a straight-line `cmp`.
CMP = {
    "ja": "CMP_A(_fa, _fb)", "jae": "CMP_AE(_fa, _fb)", "jnb": "CMP_AE(_fa, _fb)",
    "jb": "CMP_B(_fa, _fb)", "jnae": "CMP_B(_fa, _fb)", "jbe": "CMP_BE(_fa, _fb)",
    "je": "CMP_EQ(_fa, _fb)", "jz": "CMP_EQ(_fa, _fb)",
    "jne": "CMP_NE(_fa, _fb)", "jnz": "CMP_NE(_fa, _fb)",
    "jg": "CMP_G(_fas, _fbs)", "jge": "CMP_GE(_fas, _fbs)",
    "jl": "CMP_L(_fas, _fbs)", "jle": "CMP_LE(_fas, _fbs)",
}
TEST = {
    "je": "TEST_Z(_fa, _fb)", "jz": "TEST_Z(_fa, _fb)",
    "jne": "TEST_NZ(_fa, _fb)", "jnz": "TEST_NZ(_fa, _fb)",
    "js": "TEST_S(_fas, _fbs)", "jns": "(!TEST_S(_fas, _fbs))",
    "jl": "TEST_S(_fas, _fbs)", "jge": "(!TEST_S(_fas, _fbs))",
    "jle": "CMP_LE(_fas & _fbs, 0)", "jg": "(!CMP_LE(_fas & _fbs, 0))",
    "jbe": "CMP_BE(_fa & _fb, 0)", "ja": "(!CMP_BE(_fa & _fb, 0))",
    "jae": "1", "jb": "0",  # test clears CF
    "jp": "RECOMP_PARITY8((_fa) & (_fb))", "jnp": "(!RECOMP_PARITY8((_fa) & (_fb)))",
}
# Result setters: ZF/SF come from the published result in _fa/_fas.
RES_ZS = {"je": "(_fa == 0)", "jz": "(_fa == 0)", "jne": "(_fa != 0)", "jnz": "(_fa != 0)",
          "js": "(_fas < 0)", "jns": "(_fas >= 0)"}
# Logic ops clear OF and CF, so the signed/unsigned forms reduce to ZF/SF.
LOGIC = dict(RES_ZS, **{"jl": "(_fas < 0)", "jge": "(_fas >= 0)", "jle": "(_fas <= 0)",
                        "jg": "(_fas > 0)", "jbe": "(_fa == 0)", "ja": "(_fa != 0)",
                        "jb": "0", "jae": "1"})
SUB = dict(RES_ZS, **{
    "jg": "CMP_G((uint32_t)_fa + (uint32_t)_fb, (uint32_t)_fb)",
    "jge": "CMP_GE((uint32_t)_fa + (uint32_t)_fb, (uint32_t)_fb)",
    "jl": "CMP_L((uint32_t)_fa + (uint32_t)_fb, (uint32_t)_fb)",
    "jle": "CMP_LE((uint32_t)_fa + (uint32_t)_fb, (uint32_t)_fb)",
    "jb": "_cf", "jae": "!_cf", "jbe": "(_cf || _fa == 0)", "ja": "(!_cf && _fa != 0)"})
ADD = dict(RES_ZS, **{"jb": "_cf", "jae": "!_cf", "jbe": "(_cf || _fa == 0)",
                      "ja": "(!_cf && _fa != 0)"})
INCDEC = dict(RES_ZS, **{
    "jg": "(!((_fas < 0) != (_fb != 0)) && _fa != 0)",
    "jge": "!((_fas < 0) != (_fb != 0))", "jl": "((_fas < 0) != (_fb != 0))",
    "jle": "(((_fas < 0) != (_fb != 0)) || _fa == 0)",
    "jo": "(_fb != 0)", "jno": "(_fb == 0)"})
SHIFT = dict(RES_ZS, **{"jb": "_cf", "jae": "!_cf"})
FCOMP = {"ja": "(_fca > _fcb)", "jae": "(_fca >= _fcb)",
         "jb": "(_fca < _fcb || (_fca != _fca || _fcb != _fcb))",
         "jbe": "(_fca <= _fcb || (_fca != _fca || _fcb != _fcb))"}
FCOMI = {"ja": "(g_fp_cmp == 1)", "jae": "(g_fp_cmp == 0 || g_fp_cmp == 1)",
         "jb": "(g_fp_cmp < 0 || g_fp_cmp == 2)", "jbe": "(g_fp_cmp != 1)",
         "je": "(g_fp_cmp == 0 || g_fp_cmp == 2)", "jne": "(g_fp_cmp == -1 || g_fp_cmp == 1)"}
# Other result setters (neg/adc/sbb/imul/shld/shrd): the lifter itself reads the
# signed conditions after neg as if OF were clear; do the same.
RES = dict(RES_ZS, **{"jg": "(_fas > 0)", "jge": "(_fas >= 0)", "jl": "(_fas < 0)",
                      "jle": "(_fas <= 0)"})
TABLES = {"cmp": CMP, "test": TEST, "logic": LOGIC, "sub": SUB, "add": ADD,
          "incdec": INCDEC, "shift": SHIFT, "res": RES, "fcomp": FCOMP, "fcomi": FCOMI}
OP_KIND = {"and": "logic", "or": "logic", "xor": "logic", "sub": "sub", "add": "add",
           "inc": "incdec", "dec": "incdec", "shl": "shift", "sal": "shift", "shr": "shift",
           "sar": "shift", "neg": "res", "adc": "res", "sbb": "res", "imul": "res",
           "shld": "res", "shrd": "res", "shift": "shift"}
NEGATE = {"jae": "jb", "jnb": "jb", "jne": "je", "jnz": "je", "jbe": "ja", "jle": "jg", "jge": "jl",
          "jns": "js", "jnp": "jp", "jno": "jo"}


DECL = re.compile(r"^\s*(?:double|float|uint32_t|int32_t|int)\s+_f")


def setter_kind(line):
    """Kind of flag setter on this line, or None if it sets no flags we track."""
    if DECL.match(line):
        return None  # the zero-initialised declarations at the top
    if re.search(r"\b_flags = ", line):
        return "rep"  # repe cmps / repne scas really write ZF into _flags: leave those alone
    if "_fca = " in line:
        return "fcomp"
    if "g_fp_cmp = " in line:
        return "fcomi"
    if "_fa = " in line or "_fas = " in line:
        m = re.search(r"/\* ([a-z]+)", line)
        if not m:
            # The declarations at the top, or the first half of a two-line
            # setter whose second line carries the comment (and the kind).
            return None
        op = m.group(1)
        if op == "cmp":
            return "cmp"
        if op == "test":
            return "test"
        return OP_KIND.get(op, "?" + op)
    return None


def condition(kinds, cc):
    """Condition for jcc/cmov/set mnemonic suffix cc given the reaching setter kinds."""
    kinds = set(kinds)
    if len(kinds) != 1:
        # je/jne/js/jns read only the result, the same for every result setter.
        res = {"logic", "sub", "add", "incdec", "shift", "res"}
        if kinds <= res and cc in RES_ZS:
            return RES_ZS[cc]
        return None
    k = next(iter(kinds))
    table = TABLES.get(k)
    if not table:
        return None
    if cc in table:
        return table[cc]
    if cc in NEGATE and NEGATE[cc] in table:
        return "(!(%s))" % table[NEGATE[cc]]
    return None


def split_functions(lines):
    """Yield (start, end) line ranges of `void sub_...(void)` bodies."""
    start = None
    for i, l in enumerate(lines):
        if l.startswith("void sub_") or l.startswith("static void sub_"):
            if start is not None:
                yield start, i
            start = i
    if start is not None:
        yield start, len(lines)


def code_part(s):
    return re.sub(r"/\*.*?\*/", "", s).strip()


def ends_flow(code):
    return (code.startswith("goto ") or code.startswith("return") or code.endswith("return;")
            or code.endswith("return; }") or code.endswith("return;}"))


def fix_function(lines, a, b, stats, report):
    # Pass 1: for each label, the set of "sources" reaching it: a setter kind, a
    # label reference ("M:loc"), or "ENTRY".
    preds = defaultdict(set)
    last = "ENTRY"
    fall = True
    for i in range(a, b):
        l = lines[i]
        s = l.strip()
        if not s or s.startswith("/*") or s.startswith("*") or s.startswith("//"):
            continue
        m = LABEL.match(l)
        if m:
            if fall:
                preds[m.group(1)].add(last)
            last = "M:" + m.group(1)
            fall = True
            continue
        k = setter_kind(l)
        code = code_part(s)
        for g in GOTO.findall(code):
            preds[g].add(last)
        if k:
            last = k
        fall = not ends_flow(code)
    # Pass 2: rewrite fallbacks.
    last = "ENTRY"
    for i in range(a, b):
        l = lines[i]
        m = LABEL.match(l)
        if m:
            last = "M:" + m.group(1)
            continue
        f = FALLBACK.search(l)
        if f:
            mnem = f.group(1)
            cc = "j" + re.sub(r"^(j|cmov|set)", "", mnem)
            srcs = set()

            def resolve(x, seen):
                if x.startswith("M:"):
                    if x in seen:
                        return
                    seen.add(x)
                    for p in preds.get(x[2:], ()):
                        resolve(p, seen)
                else:
                    srcs.add(x)
            resolve(last, set())
            cond = None if "ENTRY" in srcs or not srcs else condition(srcs, cc)
            key = (mnem, "+".join(sorted(srcs)))
            if cond:
                lines[i] = l[:f.start()] + "if (%s /* %s: flags joined (fix_flag_joins) */)" % (
                    cond, mnem) + l[f.end():]
                stats["fixed"][key] += 1
            else:
                stats["left"][key] += 1
                if report is not None:
                    report.append("%s %s" % (lines[a].strip()[5:17], l.strip()[:100]))
        k = setter_kind(l)
        if k:
            last = k


def fix_text(text, stats, report=None):
    lines = text.split("\n")
    for a, b in split_functions(lines):
        if any("_flags /*" in lines[i] for i in range(a, b)):
            fix_function(lines, a, b, stats, report)
    return "\n".join(lines)


def new_stats():
    return {"fixed": Counter(), "left": Counter()}


def main(argv):
    if argv[1:2] == ["--scan"]:
        stats, report = new_stats(), []
        for dp, _, fs in os.walk(argv[2]):
            for f in sorted(fs):
                if f.endswith(".c"):
                    fix_text(open(os.path.join(dp, f), errors="replace").read(), stats, report)
        print("fixed %d, left %d" % (sum(stats["fixed"].values()), sum(stats["left"].values())))
        for k, n in stats["fixed"].most_common():
            print("  fixed %4d %s" % (n, k))
        for k, n in stats["left"].most_common():
            print("  LEFT  %4d %s" % (n, k))
        for r in report[:80]:
            print("    " + r)
        return 0
    src, out = argv[1], argv[2]
    stats = new_stats()
    text = fix_text(open(src, errors="replace").read(), stats)
    with open(out, "w") as fh:
        fh.write(text)
    if "--report" in argv:
        sys.stderr.write("%s: fixed %d, left %d\n" % (os.path.basename(src), sum(stats["fixed"].values()),
                                                       sum(stats["left"].values())))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))

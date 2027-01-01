"""rePOP: the counters the game's loader shares with its file threads, made safe for several cores.
The Xbox had one core, so "load, add, store" was as good as one step. Here a file thread and the loader can meet in it and one
change is lost: a block of the streaming cache then stays "in use" for ever, and once all eight are wanted the loader waits for ever
(black screen after quitting to the menu). Each place below becomes one atomic step; no lock, so no new lock order.
Usage: shared_counts.py <localized .c, changed in place>. Every place must be found exactly, else the build stops.
"""
import re, sys

p = sys.argv[1]
s = open(p, encoding="utf-8", errors="surrogateescape").read()
AT = "(uint32_t __attribute__((may_alias)) *)&"


def body(fn):
    m = re.search(r"\nvoid %s(?:_gen)?\(void\)\n\{.*?\n\}" % fn, s, re.S)
    if not m:
        sys.exit("shared_counts: %s is not in %s" % (fn, p))
    return m.start(), m.end()


def step(fn, times, reg, cell, how, by, change):
    """reg = cell; <change>; ... cell = reg;  ->  reg = the old value, taken in one step with the change"""
    global s
    a, b = body(fn)
    pat = re.compile(r"(?m)^(\s*)%s = %s;(\n(?:(?!^\s*(?:loc_\w+: ;|if \(|goto )).*\n){0,16}?)\s*%s = %s;$"
                     % (reg, re.escape(cell), re.escape(cell), reg))
    def one(m):
        if change not in m.group(2) or re.search(r"(?m)^\s*%s = (?!%s [+-] )" % (reg, reg), m.group(2)):
            sys.exit("shared_counts: %s: unexpected code between load and store of %s" % (fn, cell))
        return "%s%s = __atomic_fetch_%s(%s%s, %s, __ATOMIC_ACQ_REL); /* one step: shared_counts.py */%s" % (
            m.group(1), reg, how, AT, cell, by, m.group(2).rstrip("\n"))
    t, n = pat.subn(one, s[a:b])
    if n != times:
        sys.exit("shared_counts: %s: %s found %d times, not %d" % (fn, cell, n, times))
    s = s[:a] + t + s[b:]


def swap(fn, old, new):
    global s
    a, b = body(fn)
    if s[a:b].count(old) != 1:
        sys.exit("shared_counts: %s: '%s' found %d times" % (fn, old, s[a:b].count(old)))
    s = s[:a] + s[a:b].replace(old, new) + s[b:]


if p.endswith("base_0000.c"):
    step("sub_00095750", 1, "ecx", "MEM32_R(eax, 0xC)", "sub", "1u", "ecx--;")                          # a block is let go
    step("sub_00095BE0", 2, "ecx", "MEM32_R(eax, 0xC)", "sub", "1u", "ecx--;")
    step("sub_00095BE0", 1, "esi", "MEM32(ebx)", "sub", "eax", "esi = esi - eax;")                      # bytes ready in the stream
    step("sub_00096130", 1, "esi", "MEM32(eax)", "add", "edx", "esi = esi + edx;")
    step("sub_00096130", 1, "edx", "MEM32_R(eax, 4)", "sub", "MEM32_R(ecx, 0x18)", "edx = edx - ecx;")   # bytes asked for
    step("sub_00095FD0", 1, "eax", "MEM32_R(esi, 4)", "add", "MEM32_R(edi, 0x18)", "eax = eax + ecx;")
    swap("sub_00095BE0", "_fa = (uint32_t)(MEM32_R(eax, 0x38))", "_fa = __atomic_load_n(%sMEM32_R(eax, 0x38), __ATOMIC_ACQUIRE)" % AT)
elif p.endswith("memory_0000.c"):
    step("sub_00097CB0", 1, "eax", "MEM32_R(ebp, 0xC)", "add", "1u", "eax++;")                          # a block is taken
    step("sub_00097DD0", 1, "eax", "MEM32_R(edi, 0xC)", "add", "1u", "eax++;")
    swap("sub_00098140", "MEM32_R(esi, 0x38) = 0;", "__atomic_store_n(%sMEM32_R(esi, 0x38), 0u, __ATOMIC_RELEASE);" % AT)
else:
    sys.exit("shared_counts: nothing for %s" % p)
open(p, "w", encoding="utf-8", errors="surrogateescape").write(s)

"""Static x87 stack translation for one lifted function (run 36).

The lifted code keeps the x87 stack in thread-local memory (g_fp_stack[8],
g_fp_top) and every fld/fmul/fstp reads and writes it through a run-time
index, so nothing stays in a register. Inside a run of code without labels,
calls or returns the stack depth is known statically, so a slot pushed in the
run becomes a numbered local (L_F[k]: constant index, a register). Slots that
existed before the run are read and written in memory as before. Before every
label, goto, call and return the live locals are written back to g_fp_stack
and g_fp_top is set, so other code sees exactly the dynamic state; after a
label or a call the run restarts from memory. Arithmetic and RECOMP_FP_PC are
untouched: the same operations in the same order. Any stack access in a form
this does not know leaves the function unchanged (translate() returns None).
"""
import re

TOKEN = re.compile(r"fp_push\(|fp_pop\(\)|fp_top\(\)|fp_st1\(\)|fp_st\((\d+)\)|"
                   r"g_fp_stack\[\(g_fp_top \+ (\d+)\) & 7u?\]|g_fp_stack\[g_fp_top\]|g_fp_top|g_fp_stack")
LABEL = re.compile(r"^loc_[0-9A-Fa-f]+: ;")
BOUNDARY = re.compile(r"\bgoto\b|\bsub_[0-9A-Fa-f]+[A-Za-z0-9_]*\(\);|RECOMP_ABI_CALL|RECOMP_ICALL|RECOMP_ITAIL|\breturn\b")
CALL = re.compile(r"\bsub_[0-9A-Fa-f]+[A-Za-z0-9_]*\(\);|RECOMP_ABI_CALL|RECOMP_ICALL")


class Unknown(Exception):
    pass


def slot(r):
    """st value at relative index r (r >= 0: local pushed in this run)."""
    if r >= 0:
        if r > 7:
            raise Unknown("depth")
        return "L_F[%d]" % r
    if r < -8:
        raise Unknown("depth")
    return "g_fp_stack[(L_fpT0 + %du) & 7u]" % (-r - 1)


class Run:
    def __init__(self):
        self.d = 0
        self.max = 0
        self.top_d = 0      # the depth g_fp_top in memory currently reflects

    def restart(self):
        self.d = 0
        self.top_d = 0

    def spill(self):
        parts = ["g_fp_stack[(L_fpT0 - %du) & 7u] = L_F[%d]" % (r + 1, r) for r in range(max(self.d, 0))]
        if self.d != self.top_d:
            parts.append("g_fp_top = (L_fpT0 - (%d)) & 7u" % self.d)
            self.top_d = self.d
        return ("{ " + "; ".join(parts) + "; }") if parts else ""

    def subst(self, code, i=0, stop=None):
        """Rewrite code[i:] up to the matching ')' if stop; returns (text, end)."""
        out = []
        depth = 0
        while i < len(code):
            m = TOKEN.search(code, i)
            # find a closing paren before the next token when inside fp_push(...)
            if stop:
                j = i
                nxt = m.start() if m else len(code)
                while j < nxt:
                    c = code[j]
                    if c == '(':
                        depth += 1
                    elif c == ')':
                        if depth == 0:
                            out.append(code[i:j])
                            return "".join(out), j + 1
                        depth -= 1
                    j += 1
            if not m:
                out.append(code[i:])
                return "".join(out), len(code)
            out.append(code[i:m.start()])
            t = m.group(0)
            if t == "fp_push(":
                inner, end = self.subst(code, m.end(), stop=True)
                out.append("(%s = (%s))" % (slot(self.d), inner))
                self.d += 1
                self.max = max(self.max, self.d)
                i = end
                continue
            if t == "fp_pop()":
                out.append("((void)0)")
                self.d -= 1
            elif t == "fp_top()" or t == "g_fp_stack[g_fp_top]":
                out.append(slot(self.d - 1))
            elif t == "fp_st1()":
                out.append(slot(self.d - 2))
            elif m.group(1) is not None:
                out.append(slot(self.d - 1 - int(m.group(1))))
            elif m.group(2) is not None:
                out.append(slot(self.d - 1 - int(m.group(2))))
            elif t == "g_fp_top":
                # a read of TOP (status word): the physical top now; assignments are unknown
                rest = code[m.end():m.end() + 3]
                if re.match(r"\s*=[^=]", rest):
                    raise Unknown("g_fp_top assignment")
                out.append("((L_fpT0 - (%d)) & 7u)" % self.d)
            else:
                raise Unknown(t)
            i = m.end()
        return "".join(out), i


def preprocessor_lines(body):
    """Indexes of #-directive lines and their backslash continuations."""
    pp, cont = set(), False
    for k, l in enumerate(body):
        if cont or l.lstrip().startswith("#"):
            pp.add(k)
            cont = l.rstrip().endswith("\\")
        else:
            cont = False
    return pp


def translate(body):
    """body: the function's lines between its braces. A new list, or None."""
    pp = preprocessor_lines(body)
    code_lines = [l.partition("/*")[0] for k, l in enumerate(body) if k not in pp]
    ops = sum(len(TOKEN.findall(l)) for l in code_lines)
    bounds = sum(1 for l in code_lines if LABEL.match(l) or BOUNDARY.search(l))
    if ops < 12 or ops < 3 * bounds:
        return None
    run = Run()
    out = ["    double L_F[8]; uint32_t L_fpT0 = (uint32_t)g_fp_top; (void)L_F;"]
    try:
        for k, line in enumerate(body):
            if k in pp:
                out.append(line)
                continue
            code, sep, comment = line.partition("/*")
            if LABEL.match(line):
                out.append("    " + run.spill())
                out.append(line)
                out.append("    L_fpT0 = (uint32_t)g_fp_top;")
                run.restart()
                continue
            boundary = BOUNDARY.search(code)
            if boundary:
                # the operands of this line (a compare, a pushed argument) use
                # the state before it; any x87 access on such a line is unusual
                if TOKEN.search(code):
                    raise Unknown("x87 access on a boundary line")
                out.append("    " + run.spill())
                out.append(line)
                if CALL.search(code):
                    out.append("    L_fpT0 = (uint32_t)g_fp_top;")
                    run.restart()
                continue
            new, _ = run.subst(code)
            out.append(new + sep + comment)
        out.append("    " + run.spill())   # falling off the end
    except Unknown:
        return None
    return out

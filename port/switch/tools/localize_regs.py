#!/usr/bin/env python3
"""Register localization for lifted sources (rePOP Switch build).

The lifted code keeps the x86 registers in thread-local globals (g_eax ...),
and every guest memory access is a volatile load or store. A volatile store
may alias any global as far as the compiler knows, so after every guest store
it wrote the registers back and loaded them again: a one-line `mov` became
three to five dependent memory operations (console run 20 profile: the title
thread is ~72% lifted code).

This rewrite gives each lifted function local copies of eax..edi (not ebp,
which the lifter already localizes). They are loaded from the globals on
entry and stored back before every call out and every return, and loaded
again after a call returns:

  * RECOMP_ABI_CALL (direct calls; the indirect-call macros use it as well)
    is redefined to store, call and reload;
  * direct calls `sub_X();` (tail jumps, guarded indirect arms, entry hooks)
    are wrapped the same way, `sub_X(); return;` stores once and returns;
  * every `return;` and the end of every function store first.

Header macros that name g_esp/g_eax directly (indirect-call failure paths)
expand inside the functions after `g_eax` and friends are redefined to the
locals, so they update the copies. Nothing else in the lifted code reads the
register globals between calls (checked: helpers in recomp_types.h touch
them only through macros).

usage: localize_regs.py <in.c> <out.c> [--label-barrier]

--label-barrier (run 28, the unfolded files, whose guest memory accesses are
plain rather than volatile -- CMake RESOT_PLAIN_MEM): every loop header -- a
label (`loc_X: ;`) that some later `goto` in its function jumps back to
(jump tables are explicit gotos too) -- becomes a compiler memory barrier, so
a loop polling a value another thread writes (a lock, a GPU fence) still
reads memory each time round, as with volatile. Forward-only labels stay
plain: no loop runs through them, and a barrier at every label (one per 5-10
x86 instructions) left the compiler nothing to optimize. The guest memory
base is read into a local once per function (XBOX_PTR redefined to use it):
a barrier would otherwise reload it.
"""
import os
import re
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import fp_static

REGS = ["eax", "ecx", "edx", "esp", "ebx", "esi", "edi"]

PRELUDE = []
PRELUDE.append("/* RE-SoT: register localization (port/switch/tools/localize_regs.py). */")
PRELUDE.append("#ifndef RESOT_RL_HELPERS")
PRELUDE.append("#define RESOT_RL_HELPERS")
# Run 30 (Switch): each register global is one load or store off the thread
# pointer (read once per function), its offset folded into the instruction
# (R_AARCH64_TLSLE_LDST32_TPREL_LO12; the registers sit in the TLS block's
# first 4 KB, see CMakeLists -mtls-size=12). GCC itself emits add+ldr per
# access. The memory clobber keeps them where RL_OUT/RL_IN put them: around
# calls and returns.
PRELUDE.append("#if defined(__aarch64__) && defined(__SWITCH__)")
for r in REGS:
    PRELUDE.append('static inline uint32_t rl_ld_%s(void) { uint32_t v; __asm__ __volatile__("ldr %%w0, [%%1, #:tprel_lo12:g_%s]" : "=r"(v) : "r"(__builtin_thread_pointer()) : "memory"); return v; }' % (r, r))
    PRELUDE.append('static inline void rl_st_%s(uint32_t v) { __asm__ __volatile__("str %%w0, [%%1, #:tprel_lo12:g_%s]" :: "r"(v), "r"(__builtin_thread_pointer()) : "memory"); }' % (r, r))
# Run 31: the x87 stack (g_fp_stack[8], g_fp_top) the same way, for the
# functions localize_fp() picks; offsets folded into ldr/str d (8-aligned).
PRELUDE.append('static inline int rl_ld_fpt(void) { int v; __asm__ __volatile__("ldr %w0, [%1, #:tprel_lo12:g_fp_top]" : "=r"(v) : "r"(__builtin_thread_pointer()) : "memory"); return v; }')
PRELUDE.append('static inline void rl_st_fpt(int v) { __asm__ __volatile__("str %w0, [%1, #:tprel_lo12:g_fp_top]" :: "r"(v), "r"(__builtin_thread_pointer()) : "memory"); }')
for k in range(8):
    PRELUDE.append('static inline double rl_ld_fps%d(void) { double v; __asm__ __volatile__("ldr %%d0, [%%1, #:tprel_lo12:g_fp_stack+%d]" : "=w"(v) : "r"(__builtin_thread_pointer()) : "memory"); return v; }' % (k, 8 * k))
    PRELUDE.append('static inline void rl_st_fps%d(double v) { __asm__ __volatile__("str %%d0, [%%1, #:tprel_lo12:g_fp_stack+%d]" :: "w"(v), "r"(__builtin_thread_pointer()) : "memory"); }' % (k, 8 * k))
PRELUDE.append('static inline uint32_t rl_ld_fpcw(void) { uint32_t v; __asm__ __volatile__("ldrh %w0, [%1, #:tprel_lo12:g_fp_control_word]" : "=r"(v) : "r"(__builtin_thread_pointer()) : "memory"); return v; }')
PRELUDE.append("#else")
PRELUDE.append("static inline uint32_t rl_ld_fpcw(void) { return g_fp_control_word; }")
PRELUDE.append("static inline int rl_ld_fpt(void) { return g_fp_top; }")
PRELUDE.append("static inline void rl_st_fpt(int v) { g_fp_top = v; }")
for k in range(8):
    PRELUDE.append("static inline double rl_ld_fps%d(void) { return g_fp_stack[%d]; }" % (k, k))
    PRELUDE.append("static inline void rl_st_fps%d(double v) { g_fp_stack[%d] = v; }" % (k, k))
for r in REGS:
    PRELUDE.append("static inline uint32_t rl_ld_%s(void) { return g_%s; }" % (r, r))
    PRELUDE.append("static inline void rl_st_%s(uint32_t v) { g_%s = v; }" % (r, r))
PRELUDE.append("#endif")
PRELUDE.append("#endif")
for r in REGS:
    PRELUDE.append("#undef %s" % r)
    PRELUDE.append("#define %s L_%s" % (r, r))
    PRELUDE.append("#define g_%s L_%s" % (r, r))
# Run 45 (Switch): SSE registers xmm0..xmm7 in locals too (--xmm), for the
# functions localize_xmm() picks. Plain C copies of the 16-byte thread-locals
# (the lifted file is compiled with -include recomp_funcs.h, which declares
# them); only the registers a function names are synced around its calls and
# returns, the others stay in the thread-locals the callee sees.
PRELUDE.append("#ifndef RESOT_RL_XMM_HELPERS")
PRELUDE.append("#define RESOT_RL_XMM_HELPERS")
for k in range(8):
    PRELUDE.append("static inline RecompXmm rl_ld_xmm%d(void) { return g_xmm%d; }" % (k, k))
    PRELUDE.append("static inline void rl_st_xmm%d(RecompXmm v) { g_xmm%d = v; }" % (k, k))
PRELUDE.append("typedef float RlV __attribute__((vector_size(16)));")
PRELUDE.append("static inline RlV rl_v_from_x(RecompXmm x) { RlV v; __builtin_memcpy(&v, &x, 16); return v; }")
PRELUDE.append("static inline RlV rl_v_from_v(RlV v) { return v; }")
PRELUDE.append("static inline RecompXmm rl_u(RlV v) { RecompXmm x; __builtin_memcpy(&x, &v, 16); return x; }")
PRELUDE.append("static inline RlV rl_vs(float f) { return (RlV){f, 0.0f, 0.0f, 0.0f}; }")
PRELUDE.append("static inline RlV rl_vz(void) { return (RlV){0.0f, 0.0f, 0.0f, 0.0f}; }")
PRELUDE.append("#endif")
PRELUDE.append("#define rl_v(e) _Generic((e), RecompXmm: rl_v_from_x, default: rl_v_from_v)(e)")
PRELUDE.append("#define RL_OUT_XMM() ((void)0)")
PRELUDE.append("#define RL_IN_XMM() ((void)0)")
PRELUDE.append("#define RL_OUT_FP() ((void)0)")
PRELUDE.append("#define RL_IN_FP() ((void)0)")
PRELUDE.append("#define RL_IN_CW() ((void)0)")
PRELUDE.append("#define RL_OUT() (RL_OUT_FP(), RL_OUT_XMM(), " + ", ".join("rl_st_%s(L_%s)" % (r, r) for r in REGS) + ")")
PRELUDE.append("#define RL_IN() (RL_IN_FP(), RL_IN_CW(), RL_IN_XMM(), " + ", ".join("L_%s = rl_ld_%s()" % (r, r) for r in REGS) + ")")
PRELUDE.append("#undef RECOMP_ABI_CALL")
PRELUDE.append("#define RECOMP_ABI_CALL(va, fn) do { RL_OUT(); (fn)(); RL_IN(); } while (0)")
PRELUDE_TEXT = "\n".join(PRELUDE) + "\n"

DECL = "    uint32_t " + ", ".join("L_%s = rl_ld_%s()" % (r, r) for r in REGS) + ";\n"

FUNC_START = re.compile(r"^void ([A-Za-z_][0-9A-Za-z_]*)\(void\)\s*$")
LABEL = re.compile(r"^(loc_[0-9A-Fa-f]+): ;")
GOTO = re.compile(r"\bgoto (loc_[0-9A-Fa-f]+);")
FP_USE = re.compile(r"\b(fp_push|fp_pop|fp_top|fp_st1?|g_fp_top|g_fp_stack)\b")
SYNC_POINT = re.compile(r"\b(sub_[0-9A-Fa-f]+[A-Za-z0-9_]*\(\);|RECOMP_ABI_CALL|RECOMP_ICALL|RECOMP_ITAIL|return;)")
FP_LOCAL_OPEN = (
    "    double L_fps[8] = {" + ", ".join("rl_ld_fps%d()" % k for k in range(8)) + "}; int L_fpt = rl_ld_fpt();\n"
    "#define g_fp_top L_fpt\n#define g_fp_stack L_fps\n"
    "#undef RL_OUT_FP\n#define RL_OUT_FP() (rl_st_fpt(L_fpt), " + ", ".join("rl_st_fps%d(L_fps[%d])" % (k, k) for k in range(8)) + ")\n"
    "#undef RL_IN_FP\n#define RL_IN_FP() (L_fpt = rl_ld_fpt(), " + ", ".join("L_fps[%d] = rl_ld_fps%d()" % (k, k) for k in range(8)) + ")")
FP_LOCAL_CLOSE = "#undef g_fp_top\n#undef g_fp_stack\n#undef RL_OUT_FP\n#define RL_OUT_FP() ((void)0)\n#undef RL_IN_FP\n#define RL_IN_FP() ((void)0)"


FP_PC = re.compile(r"\bRECOMP_FP_PC\(")
CW_WRITE = re.compile(r"\bg_fp_control_word\s*=[^=]")
CW_OPEN = ("    uint32_t L_fpcw = rl_ld_fpcw();\n#define g_fp_control_word L_fpcw\n"
           "#undef RL_IN_CW\n#define RL_IN_CW() (L_fpcw = rl_ld_fpcw())")
CW_CLOSE = "#undef g_fp_control_word\n#undef RL_IN_CW\n#define RL_IN_CW() ((void)0)"


def localize_cw(lines):
    """Run 33: the x87 control word read once per function (and after each
    call) by every RECOMP_FP_PC: functions that only read it. One that loads
    it (fldcw: an assignment) keeps the thread-local."""
    code = [l.partition("/*")[0] for l in lines]
    return sum(len(FP_PC.findall(l)) for l in code) >= 3 and not any(CW_WRITE.search(l) for l in code)


def localize_fp(lines):
    """Run 31: keep the x87 stack in locals when the function does much more
    x87 work than it has calls and returns (each of those syncs 9 values to
    the thread-local stack and back: x87 results come back in st0)."""
    ops = sum(len(FP_USE.findall(l.partition("/*")[0])) for l in lines)
    syncs = sum(len(SYNC_POINT.findall(l.partition("/*")[0])) for l in lines)
    return ops >= 8 and ops >= 4 * (syncs + 1)
XMM_USE = re.compile(r"\bxmm([0-7])\b")


def localize_xmm(lines):
    """Run 45: the xmm registers a function names, if it uses them much more
    than it syncs them (each call stores and reloads every one of them, each
    return stores them). Returns the sorted register numbers, or []."""
    used, ops, syncs = set(), 0, 0
    for l in lines:
        code = l.partition("/*")[0]
        for m in XMM_USE.finditer(code):
            used.add(int(m.group(1)))
            ops += 1
        syncs += len(SYNC_POINT.findall(code))
    if not used or ops < 6 or ops < len(used) * (syncs + 1):
        return []
    return sorted(used)


def xmm_open(regs, vec=()):
    plain = [k for k in regs if k not in vec]
    decl = ""
    if plain:
        decl += "    RecompXmm " + ", ".join("L_xmm%d = rl_ld_xmm%d()" % (k, k) for k in plain) + ";\n"
    if vec:
        decl += "    RlV " + ", ".join("L_xmm%d = rl_v(rl_ld_xmm%d())" % (k, k) for k in vec) + ";\n"
    defs = "".join("#define g_xmm%d L_xmm%d\n" % (k, k) for k in regs)
    st = lambda k: ("rl_st_xmm%d(rl_u(L_xmm%d))" if k in vec else "rl_st_xmm%d(L_xmm%d)") % (k, k)
    ld = lambda k: ("L_xmm%d = rl_v(rl_ld_xmm%d())" if k in vec else "L_xmm%d = rl_ld_xmm%d()") % (k, k)
    return (decl + defs +
            "#undef RL_OUT_XMM\n#define RL_OUT_XMM() (" + ", ".join(st(k) for k in regs) + ")\n"
            "#undef RL_IN_XMM\n#define RL_IN_XMM() (" + ", ".join(ld(k) for k in regs) + ")")


# Run 47 (Switch): a localized xmm register as a 128-bit vector (RlV) instead
# of the RecompXmm union, which GCC keeps in a pair of integer registers (each
# movss/addss then costs fmov+bfi/bfxil moves). Lane access .f[k] becomes the
# vector subscript; a whole-register assignment converts its value with rl_v,
# a whole-register read with rl_u. Not for registers whose address is taken
# (XMM_LOAD_LOW/HIGH, &xmmN).
XMM_ADDR = re.compile(r"(XMM_LOAD_(LOW|HIGH)\(\s*xmm([0-7])\b|&\s*\(?\s*xmm([0-7])\b)")


def xmm_vec_regs(lines, regs):
    bad = set()
    for l in lines:
        code = l.partition("/*")[0]
        for m in XMM_ADDR.finditer(code):
            bad.add(int(m.group(3) or m.group(4)))
    return [k for k in regs if k not in bad]


def _stmt_end(code, start):
    depth = 0
    for j in range(start, len(code)):
        ch = code[j]
        if ch in "([{": depth += 1
        elif ch in ")]}": depth -= 1
        elif ch == ";" and depth == 0: return j
    return -1


def _whole_call(expr, name):
    """The argument text if expr is exactly name(...), else None."""
    if not expr.startswith(name + "(") or not expr.endswith(")"):
        return None
    depth = 0
    for j in range(len(name), len(expr)):
        if expr[j] == "(": depth += 1
        elif expr[j] == ")":
            depth -= 1
            if depth == 0 and j != len(expr) - 1:
                return None
    return expr[len(name) + 1:-1]


def _vec_rhs(expr, regs):
    inner = _whole_call(expr, "XMM_SCALAR")
    if inner is not None:
        return "rl_vs(%s)" % inner           # movss load: lane 0, upper lanes zero
    if expr == "XMM_ZERO()":
        return "rl_vz()"
    m = re.fullmatch(r"xmm([%s])" % regs, expr)
    if m:
        return "@%s@" % m.group(1)           # movaps between vector registers
    return "rl_v(%s)" % expr


def xmm_vec_line(line, vec):
    if not vec:
        return line
    code, sep, comment = line.partition("/*")
    regs = "".join(str(k) for k in vec)
    # whole-register assignments: xmmN = EXPR;  ->  @N@ = rl_v(EXPR);
    pat = re.compile(r"\bxmm([%s])\s*=(?!=)\s*" % regs)
    pos = 0
    while True:
        m = pat.search(code, pos)
        if not m: break
        end = _stmt_end(code, m.end())
        if end < 0: break
        expr = code[m.end():end]
        rep = "@%s@ = %s" % (m.group(1), _vec_rhs(expr.strip(), regs))
        code = code[:m.start()] + rep + code[end:]
        pos = m.start() + len(rep)
    code = re.sub(r"\bxmm([%s])\.f\[" % regs, r"@\1@[", code)
    code = re.sub(r"\bxmm([%s])\b" % regs, r"rl_u(@\1@)", code)
    code = re.sub(r"@([0-7])@", r"L_xmm\1", code)
    return code + sep + comment


def xmm_close(regs):
    return ("".join("#undef g_xmm%d\n" % k for k in regs) +
            "#undef RL_OUT_XMM\n#define RL_OUT_XMM() ((void)0)\n#undef RL_IN_XMM\n#define RL_IN_XMM() ((void)0)")


BARRIER = r'\1: __asm__ __volatile__("" ::: "memory");' 
CALL_RET = re.compile(r"\b(sub_[0-9A-Fa-f]+[A-Za-z0-9_]*)\(\);\s*return;")
CALL = re.compile(r"\b(sub_[0-9A-Fa-f]+[A-Za-z0-9_]*)\(\);")
RET = re.compile(r"\breturn;")


def rewrite_body_line(line):
    # comments may mention calls; only touch the code part
    code, sep, comment = line.partition("/*")
    code = CALL_RET.sub(lambda m: "{ RL_OUT(); %s(); return; }" % m.group(1), code)
    code = CALL.sub(lambda m: "{ RL_OUT(); %s(); RL_IN(); }" % m.group(1), code)
    # returns not already preceded by RL_OUT() from the patterns above
    out, pos = [], 0
    for m in RET.finditer(code):
        before = code[max(0, m.start() - 40):m.start()]
        out.append(code[pos:m.start()])
        if re.search(r"\(\);\s*$", before) and "RL_OUT();" in before:
            out.append("return;")
        else:
            out.append("{ RL_OUT(); return; }")
        pos = m.end()
    out.append(code[pos:])
    return "".join(out) + sep + comment


def main():
    barrier = "--label-barrier" in sys.argv[3:]
    fpstack = "--fp-stack" in sys.argv[3:]
    fpcw = "--fp-cw" in sys.argv[3:]
    fpstatic = "--fp-static" in sys.argv[3:]
    xmmloc = "--xmm" in sys.argv[3:]
    xmmvec = "--xmm-vec" in sys.argv[3:]
    vec_funcs = 0
    xmm_funcs = 0
    static_funcs = 0
    fp_funcs = cw_funcs = 0
    src = open(sys.argv[1], encoding="utf-8", errors="surrogateescape").read().split("\n")
    out = [PRELUDE_TEXT]
    if barrier:
        out.append("#undef XBOX_PTR\n#define XBOX_PTR(addr) ((uintptr_t)(uint32_t)(addr) + L_membase)\n")
    i, n, funcs = 0, len(src), 0
    while i < n:
        line = src[i]
        m = FUNC_START.match(line)
        if m and i + 1 < n and src[i + 1].strip() == "{":
            funcs += 1
            out.append(line)
            out.append(src[i + 1])
            out.append(DECL.rstrip("\n"))
            if barrier:
                out.append("    const uintptr_t L_membase = g_xbox_mem_base_ro;")
            i += 2
            body_end = i
            while body_end < n and src[body_end] != "}":
                body_end += 1
            if fpstatic:
                new_body = fp_static.translate(src[i:body_end])
                if new_body is not None:
                    src = src[:i] + new_body + src[body_end:]
                    n = len(src)
                    body_end = i + len(new_body)
                    static_funcs += 1
            fp_local = fpstack and localize_fp(src[i:body_end])
            if fp_local:
                out.append(FP_LOCAL_OPEN)
                fp_funcs += 1
            cw_local = fpcw and localize_cw(src[i:body_end])
            if cw_local:
                out.append(CW_OPEN)
                cw_funcs += 1
            xmm_regs = localize_xmm(src[i:body_end]) if xmmloc else []
            vec_regs = xmm_vec_regs(src[i:body_end], xmm_regs) if (xmm_regs and xmmvec) else []
            if xmm_regs:
                out.append(xmm_open(xmm_regs, vec_regs))
                xmm_funcs += 1
                if vec_regs:
                    vec_funcs += 1
            loops = set()
            if barrier:
                seen = set()
                for k in range(i, body_end):
                    m = LABEL.match(src[k])
                    if m:
                        seen.add(m.group(1))
                    for g in GOTO.finditer(src[k]):
                        if g.group(1) in seen:
                            loops.add(g.group(1))
            while i < n and src[i] != "}":
                line = rewrite_body_line(xmm_vec_line(src[i], vec_regs))
                if loops:
                    m = LABEL.match(line)
                    if m and m.group(1) in loops:
                        line = LABEL.sub(BARRIER, line, count=1)
                out.append(line)
                i += 1
            out.append("    RL_OUT();")
            if i < n:
                out.append(src[i])   # the closing brace
            if xmm_regs:
                out.append(xmm_close(xmm_regs))
            if fp_local:
                out.append(FP_LOCAL_CLOSE)
            if cw_local:
                out.append(CW_CLOSE)
            i += 1
            continue
        out.append(line)
        i += 1
    open(sys.argv[2], "w", encoding="utf-8", errors="surrogateescape").write("\n".join(out))
    sys.stderr.write("localize_regs: %s: %d functions, %d with a local x87 stack, %d with a local control word, "
                     "%d with static x87 slots, %d with local xmm (%d as vectors)\n" % (sys.argv[1], funcs, fp_funcs, cw_funcs, static_funcs, xmm_funcs, vec_funcs))


if __name__ == "__main__":
    main()

"""reWW: renames the definition of lifted functions to sub_X_gen and leaves every call alone,
so calls from the same file reach the host's native sub_X as well. Usage:
    rename_def.py <localized .c, changed in place> sub_X [sub_Y ...]
"""
import sys

p, names = sys.argv[1], sys.argv[2:]
s = open(p, encoding="utf-8", errors="surrogateescape").read()
for n in names:
    head = "\nvoid %s(void)\n{" % n
    if s.count(head) != 1:
        sys.exit("rename_def: %s is not defined once in %s" % (n, p))
    s = s.replace(head, "\nvoid %s(void);\nvoid %s_gen(void)\n{" % (n, n))
open(p, "w", encoding="utf-8", errors="surrogateescape").write(s)

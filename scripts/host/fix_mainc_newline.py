"""One-shot fixer for the mangled pr_emerg line in init/main.c.

The escape-sequence hygiene: this file builds its search/replace
fragments with chr() calls only, so no shell or heredoc layer can
mangle the backslash.
"""
p = "init/main.c"
s = open(p).read()

NL = chr(10)          # newline
BS = chr(92)          # backslash
BAD = ('pr_emerg("HAWAII-BOOTWDT: all reset paths failed' + NL + '");')
GOOD = ('pr_emerg("HAWAII-BOOTWDT: all reset paths failed' + BS +
        'n");')

n = s.count(BAD)
assert n == 1, "expected 1 mangled fragment, found %d" % n
open(p, "w").write(s.replace(BAD, GOOD, 1))

# verify: the line must now end with a literal backslash-n sequence
for line in open(p).readlines():
    if "all reset paths failed" in line:
        print(repr(line))
        assert line.rstrip("\n").endswith('failed' + BS + 'n");'), line
print("fragment fixed")

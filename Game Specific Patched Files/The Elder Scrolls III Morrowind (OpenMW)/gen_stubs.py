#!/usr/bin/env python3
# Generates, from the core's GL proc table (build/<preset>/generated/
# gl_entry.gen.cpp), stubs.S (an exported arm64 stub for every GL name,
# jumping through wmglhost_procs, or saying so and aborting while its entry is
# empty), names.inc (the names, in table order) and procs.c (the table itself
# and that report).
#
#   gen_stubs.py path/to/gl_entry.gen.cpp output-directory
import os
import re
import sys

source = open(sys.argv[1]).read()
start = source.index('const ProcEntry kProcTable[] = {')
names = re.findall(r'\{"(gl[A-Za-z0-9_]*)"', source[start:source.index('};', start)])
out = sys.argv[2]
with open(os.path.join(out, 'names.inc'), 'w') as f:
    for n in names:
        f.write('"%s",\n' % n)
with open(os.path.join(out, 'procs.c'), 'w') as f:
    f.write('#include <stdio.h>\n#include <stdlib.h>\n'
            '__attribute__((visibility("default"))) void *wmglhost_procs[%d];\n'
            'static const char *const names[] = {\n#include "names.inc"\n};\n'
            '/* A GL function called while the table is empty: the glue never made a\n'
            ' * context, so the game\'s window library is not the glue (the wrong\n'
            ' * -Dorg.lwjgl.*.libname, or none). Said, not a jump to address 0. */\n'
            '__attribute__((noreturn, visibility("hidden"))) void wmglhost_unloaded(unsigned index) {\n'
            '    fprintf(stderr, "WineMetalGL: %%s was called before the glue made an OpenGL context: "\n'
            '                    "the game did not load its window library (SDL or GLFW) from the glue.\\n", names[index]);\n'
            '    abort();\n}\n' % len(names))
with open(os.path.join(out, 'stubs.S'), 'w') as f:
    f.write('.text\n')
    for i, n in enumerate(names):
        assert i < 65536
        f.write('.globl _%s\n.p2align 2\n_%s:\n  adrp x16, _wmglhost_procs@PAGE\n'
                '  add x16, x16, _wmglhost_procs@PAGEOFF\n  ldr x16, [x16, #%d]\n  cbz x16, 1f\n  br x16\n'
                '1:\n  mov w0, #%d\n  b _wmglhost_unloaded\n' % (n, n, i * 8, i))

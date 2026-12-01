#!/usr/bin/env python3
"""Generate the Linux engine's bridge of the WineMetalGL Wine module.

On MetalSharp's Linux engine the Wine module's unix side (winemetalgl.so) is an x86-64 Linux library that cannot call
the core (libwinemetalgl.dylib, arm64 macOS) itself. It calls it through fexdarwin's thunks instead
(fexdarwin_thunks.h): every GL command of the core becomes

  - a guest stub (x86-64, in winemetalgl.so) with the command's signature, which packs its arguments into one
    struct and makes one thunk call, the core table entry the module's unix calls use (struct wmgl_core_procs);
  - a host handler (arm64, in the bridge plugin) that unpacks them, turns guest pointers into host pointers and
    calls the core.

Guest memory is host memory at an offset (fexdarwin_thunk_api.guest_base). A pointer argument is translated, except
where GL reads it as an offset into a bound buffer (vertex arrays with an array buffer, indices with an element
buffer, pixels with a pixel pack or unpack buffer, indirect draws with an indirect buffer, query results with a query
buffer): those are translated only when no such buffer is bound. Opaque handles (sync objects, callbacks) are passed
unchanged. Commands whose arguments need more (pointer arrays, returned strings and pointers, pointers written back)
are in MANUAL and implemented by hand in src/wine/bridge/host.c.

    thunk_gen.py --registry third_party/khronos/gl.xml --extensions tools/gen/extensions.txt --out DIR

Writes into OUTDIR:
  wine_gl_thunk_guest.gen.c  the guest stubs and wmgl_thunk_fill_core()
  wine_gl_thunk_host.gen.c   the host handlers, their table and the core's names
  wine_gl_thunk_bytes.gen.h  the guest thunks' bytes (0F 3F and the SHA-256 of their names, bridge_abi.h)
"""

import argparse
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gl_gen  # noqa: E402
from wine_gen import OPAQUE_POINTERS, RECORDS_POINTER  # noqa: E402

# Hand-written host handlers (src/wine/bridge/host.c).
MANUAL = {
    "glGetString", "glGetStringi",
    "glShaderSource", "glShaderSourceARB", "glCreateShaderProgramv", "glCreateShaderProgramvEXT",
    "glTransformFeedbackVaryings", "glTransformFeedbackVaryingsEXT", "glGetUniformIndices",
    "glMultiDrawElements", "glMultiDrawElementsEXT", "glMultiDrawElementsBaseVertex",
    "glMultiDrawElementsBaseVertexEXT",
    "glGetPointerv", "glGetPointervEXT", "glGetPointervKHR",
    "glGetVertexAttribPointerv", "glGetVertexAttribPointervARB",
    "glGetBufferPointerv", "glGetBufferPointervARB", "glGetBufferPointervOES", "glGetNamedBufferPointerv",
    "glDebugMessageCallback", "glDebugMessageCallbackARB", "glDebugMessageCallbackAMD", "glDebugMessageCallbackKHR",
    "glObjectPtrLabel", "glObjectPtrLabelKHR", "glGetObjectPtrLabel", "glGetObjectPtrLabelKHR",
}

# Buffer bindings that make a pointer argument an offset.
ARRAY_BUFFER, ELEMENT_BUFFER, UNPACK_BUFFER, PACK_BUFFER, INDIRECT_BUFFER, QUERY_BUFFER = (
    "0x8894", "0x8895", "0x88EF", "0x88ED", "0x8F43", "0x9193")

UNPACK_COMMAND = re.compile(
    r"^gl(Compressed)?(Tex|Texture|MultiTex)(Sub)?Image[123]D|^glDrawPixels$|^glBitmap$|^glPolygonStipple$|"
    r"^glColor(Sub)?Table|^glConvolutionFilter[12]D|^glSeparableFilter2D$")
UNPACK_PARAMS = {"pixels", "data", "bitmap", "mask", "table", "image", "row", "column"}
PACK_COMMAND = re.compile(
    r"^glReadn?Pixels|^glGetn?(Compressed)?(Tex|Texture|MultiTex)(Sub)?Image|^glGetn?PolygonStipple|"
    r"^glGetn?ColorTable|^glGetn?ConvolutionFilter|^glGetn?SeparableFilter|^glGetn?Histogram|^glGetn?Minmax")
PACK_PARAMS = {"pixels", "data", "img", "mask", "table", "image", "row", "column", "span", "values"}
ELEMENT_COMMAND = re.compile(r"^gl(Draw(Range)?Elements|DrawElementsInstanced)(?!.*Indirect)")
INDIRECT_COMMAND = re.compile(r"^gl(Multi)?Draw(Arrays|Elements)Indirect")
QUERY_COMMAND = re.compile(r"^glGetQueryObject(i|ui|i64|ui64)v")


def base_type(ptype):
    return ptype.replace("const", "").strip()


def is_pointer(ptype):
    return "*" in ptype


def is_opaque(ptype):
    return base_type(ptype) in OPAQUE_POINTERS


def binding_of(cmd, pname):
    """The buffer binding whose buffer makes this pointer argument an offset, or None."""
    if cmd in RECORDS_POINTER or re.match(r"^gl(Vertex|Normal|Color|TexCoord|SecondaryColor|FogCoord|EdgeFlag|Index)"
                                          r"Pointer(EXT|ARB|NV)?$|^glVertexAttrib[IL]?Pointer", cmd):
        return ARRAY_BUFFER if pname == "pointer" else None
    if cmd == "glInterleavedArrays":
        return ARRAY_BUFFER if pname == "pointer" else None
    if INDIRECT_COMMAND.match(cmd):
        return INDIRECT_BUFFER if pname == "indirect" else None
    if ELEMENT_COMMAND.match(cmd):
        return ELEMENT_BUFFER if pname == "indices" else None
    if PACK_COMMAND.match(cmd):
        return PACK_BUFFER if pname in PACK_PARAMS else None
    if UNPACK_COMMAND.match(cmd):
        return UNPACK_BUFFER if pname in UNPACK_PARAMS else None
    if QUERY_COMMAND.match(cmd):
        return QUERY_BUFFER if pname == "params" else None
    return None


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--registry", required=True)
    parser.add_argument("--extensions", required=True)
    parser.add_argument("--out", required=True)
    args = parser.parse_args()

    ext_names = [l.split("#")[0].strip() for l in open(args.extensions)]
    ext_names = [l for l in ext_names if l]
    commands, selected, missing = gl_gen.load(args.registry, ext_names)
    if missing:
        raise SystemExit("extensions not in registry: " + ", ".join(sorted(missing)))
    names = sorted(selected)
    unknown = MANUAL - set(names)
    if unknown:
        raise SystemExit("manual commands that are not commands: " + ", ".join(sorted(unknown)))
    os.makedirs(args.out, exist_ok=True)
    most = max(len(commands[c]["params"]) for c in names)
    counts = {"bound": 0, "pointer": 0}

    with open(os.path.join(args.out, "wine_gl_thunk_bytes.gen.h"), "w") as out:
        out.write("/* Generated by tools/gen/thunk_gen.py. Do not edit. */\n#pragma once\n\n")
        for macro, name in (("DRIVER", "winemetalgl_bridge_driver_v1"), ("GL", "winemetalgl_bridge_gl_v1")):
            digest = hashlib.sha256(name.encode()).digest()
            out.write('#define WMGL_BRIDGE_%s_THUNK_BYTES "0x0f, 0x3f, %s"\n' % (macro, ", ".join("0x%02x" % b for b in digest)))

    with open(os.path.join(args.out, "wine_gl_thunk_guest.gen.c"), "w") as out:
        out.write("/* Generated by tools/gen/thunk_gen.py. Do not edit. */\n\n#include \"bridge_guest.h\"\n\n")
        for index, cmd in enumerate(names):
            params, ret = commands[cmd]["params"], commands[cmd]["ret"]
            decl = ", ".join("%s %s" % (t, n) for t, n in params) or "void"
            out.write("static %s stub_%s(%s)\n{\n    struct wmgl_bridge_gl call;\n" % (ret, cmd, decl))
            out.write("    call.id = %d;\n" % index)
            for i, (t, n) in enumerate(params):
                out.write("    call.args[%d] = 0; memcpy( &call.args[%d], &%s, sizeof(%s) );\n" % (i, i, n, n))
            out.write("    wmgl_bridge_gl_call( &call );\n")
            if ret != "void":
                out.write("    { %s result; memcpy( &result, &call.ret, sizeof(result) ); return result; }\n" % ret)
            out.write("}\n\n")
        out.write("void wmgl_thunk_fill_core( void )\n{\n")
        for cmd in names:
            out.write("    core.p_%s = stub_%s;\n" % (cmd, cmd))
        out.write("}\n")

    with open(os.path.join(args.out, "wine_gl_thunk_host.gen.c"), "w") as out:
        out.write("/* Generated by tools/gen/thunk_gen.py. Do not edit. */\n\n#include \"bridge_host.h\"\n\n")
        out.write("#if WMGL_BRIDGE_MAX_ARGS < %d\n#error WMGL_BRIDGE_MAX_ARGS is too small\n#endif\n\n" % most)
        out.write("const char *const wmgl_bridge_names[] =\n{\n")
        for cmd in names:
            out.write('    "%s",\n' % cmd)
        out.write("};\nconst unsigned int wmgl_bridge_count = %d;\n\n" % len(names))
        for index, cmd in enumerate(names):
            params, ret = commands[cmd]["params"], commands[cmd]["ret"]
            proto = ", ".join(t for t, _ in params) or "void"
            if cmd in MANUAL:
                out.write("extern void manual_%s( const uint64_t *args, uint64_t *ret );\n" % cmd)
                continue
            out.write("static void host_%s( const uint64_t *args, uint64_t *ret )\n{\n" % cmd)
            out.write("    %s (*fn)(%s) = (%s (*)(%s))wmgl_bridge_procs[%d];\n" % (ret, proto, ret, proto, index))
            call = []
            for i, (t, n) in enumerate(params):
                out.write("    %s %s; memcpy( &%s, &args[%d], sizeof(%s) );\n" % (t, n, n, i, n))
                if is_pointer(t) and not is_opaque(t):
                    binding = binding_of(cmd, n)
                    if binding:
                        out.write("    %s = (%s)wmgl_bridge_pointer_unless_bound( (uint64_t)(uintptr_t)%s, %s );\n"
                                  % (n, t, n, binding))
                        counts["bound"] += 1
                    else:
                        out.write("    %s = (%s)wmgl_bridge_pointer( (uint64_t)(uintptr_t)%s );\n" % (n, t, n))
                        counts["pointer"] += 1
                call.append(n)
            invoke = "fn(%s)" % ", ".join(call)
            if ret == "void":
                out.write("    %s;\n    (void)ret;\n" % invoke)
            elif is_pointer(ret) and not is_opaque(ret):
                out.write("    { uint64_t guest = wmgl_bridge_guest_pointer( (const void *)%s ); memcpy( ret, &guest, 8 ); }\n"
                          % invoke)
            else:
                out.write("    { %s result = %s; *ret = 0; memcpy( ret, &result, sizeof(result) ); }\n" % (ret, invoke))
            out.write("}\n\n")
        out.write("const wmgl_bridge_handler wmgl_bridge_handlers[] =\n{\n")
        for cmd in names:
            out.write("    %s_%s,\n" % ("manual" if cmd in MANUAL else "host", cmd))
        out.write("};\n")
    print("thunk_gen: %d commands, %d pointer arguments translated, %d translated unless a buffer is bound, "
          "%d manual, at most %d arguments" % (len(names), counts["pointer"], counts["bound"], len(MANUAL), most))


if __name__ == "__main__":
    main()

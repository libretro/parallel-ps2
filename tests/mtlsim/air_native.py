#!/usr/bin/env python3
"""air_native.py: the Metal renderer's functions as this machine's code, for
mtlsim (mtlsim.h).

   air_native.py <out directory> <the library, as the core unpacks it>

Takes the library apart as Metal would (the container, the hash of the
bitcode of each function), has llvm-dis read the AIR and writes, for each
function,

   <name>.ll      the AIR as it is, with what it calls of Metal's defined
                  and a way in for mtlsim: sim_<name>(in, resources, out)
   air_native.c   what each function takes and gives, from the AIR's own
                  metadata

clang then compiles both. Anything in the AIR this does not know fails
here, so mtlsim never guesses. Needs llvm-dis of an LLVM that still reads
bitcode of LLVM 3.5, as 18 does (LLVM_DIS names it).
"""

import hashlib
import os
import re
import struct
import subprocess
import sys


def fail(why):
    sys.exit("air_native.py: " + why)


def tags(data):
    """A run of the container's tags: name, 16-bit length, data"""
    at, out = 0, {}
    while data[at:at + 4] != b"ENDT":
        name = data[at:at + 4]
        size = struct.unpack_from("<H", data, at + 4)[0]
        out[name] = data[at + 6:at + 6 + size]
        at += 6 + size
        if at >= len(data):
            fail("a tag list with no end")
    return out


def take_apart(lib):
    """(name, stage, bitcode) of each function"""
    if lib[:4] != b"MTLB":
        fail("not a Metal library")
    size, entries, entries_size, public, public_size, private, private_size, \
        code, code_size = struct.unpack_from("<9Q", lib, 16)
    if size != len(lib) or code + code_size != size:
        fail("the library's sizes do not add up")
    count, at, out = struct.unpack_from("<I", lib, entries)[0], entries + 4, []
    for i in range(count):
        length  = struct.unpack_from("<I", lib, at)[0]
        entry   = tags(lib[at + 4:at + length])
        at     += length
        name    = entry[b"NAME"].rstrip(b"\0").decode()
        offsets = struct.unpack("<3Q", entry[b"OFFT"])
        length  = struct.unpack("<Q", entry[b"MDSZ"])[0]
        for part, offset in ((public, offsets[0]), (private, offsets[1])):
            tags(lib[part + offset + 4:])
        bitcode = lib[code + offsets[2]:code + offsets[2] + length]
        if code + offsets[2] + length > size:
            fail(name + ": the bitcode runs past the library")
        if hashlib.sha256(bitcode).digest() != entry[b"HASH"]:
            fail(name + ": the bitcode is not what its hash says")
        out.append((name, entry[b"TYPE"][0], bitcode))
    if at != entries + 4 + entries_size:
        fail("the library's entries do not add up")
    return out


def split_args(text):
    """Top-level commas of an argument or operand list"""
    out, depth, cur = [], 0, ""
    for ch in text:
        if ch in "<({[":
            depth += 1
        elif ch in ">)}]":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    if cur.strip():
        out.append(cur.strip())
    return out


def comps(kind):
    m = re.match(r"<(\d) x (float|i32)>", kind)
    return int(m.group(1)) if m else 1


def integer(kind):
    return "MTLSIM_INTEGER" if "i32" in kind else "0"


LLVM_HAS = ("floor", "ceil", "rint", "trunc", "sqrt", "log2")


def define_air(name, result, args):
    """What a function of Metal's does, for the ones the shaders call"""
    names = ["%%a%d" % i for i in range(len(args))]
    head  = "define internal %s @%s(%s) {\n" % (
        result, name, ", ".join("%s %s" % a for a in zip(args, names)))
    m = re.match(r"air\.(\w+)\.((v\d)?f32)$", name)
    if m and m.group(1) in LLVM_HAS:
        llvm = "llvm.%s.%s" % (m.group(1), m.group(2))
        return (head + "  %%r = call %s @%s(%s)\n  ret %s %%r\n}\n"
                % (result, llvm, ", ".join("%s %s" % a for a in zip(args, names)), result)
                + "declare %s @%s(%s)\n" % (result, llvm, ", ".join(args)))
    if m and m.group(1) in ("fmin", "fmax"):
        # (with one of them no number, the other)
        n = comps(result)
        flags = "<%d x i1>" % n if n > 1 else "i1"
        return head + (
            "  %%c = fcmp %s %s %%a0, %%a1\n  %%n = fcmp uno %s %%a1, %%a1\n"
            "  %%o = or %s %%c, %%n\n"
            "  %%r = select %s %%o, %s %%a0, %s %%a1\n  ret %s %%r\n}\n" % (
                "olt" if m.group(1) == "fmin" else "ogt", result, result, flags,
                flags, result, result, result))
    m = re.match(r"air\.convert\.([fsu])\.(?:v\d)?[fi]32\.([fsu])\.(?:v\d)?[fi]32$", name)
    if m and "f" in m.groups() and m.group(1) != m.group(2):
        how = {"fs": "sitofp", "fu": "uitofp", "sf": "fptosi", "uf": "fptoui"}[m.group(1) + m.group(2)]
        return head + "  %%r = %s %s %%a0 to %s\n  ret %s %%r\n}\n" % (how, args[0], result, result)
    m = re.match(r"air\.dfd([xy])\.(v2)?f32$", name)
    if m:
        down = "xy".index(m.group(1))
        if m.group(2):
            return head + (
                "  %%o = alloca [2 x float], align 16\n"
                "  %%x = extractelement <2 x float> %%a0, i32 0\n"
                "  %%y = extractelement <2 x float> %%a0, i32 1\n"
                "  call void @mtlsim_derivative(i32 %d, float %%x, float %%y, ptr %%o)\n"
                "  %%r = load <2 x float>, ptr %%o, align 4\n  ret <2 x float> %%r\n}\n" % down)
        return head + (
            "  %%o = alloca [2 x float], align 16\n"
            "  call void @mtlsim_derivative(i32 %d, float %%a0, float 0.0, ptr %%o)\n"
            "  %%r = load float, ptr %%o, align 4\n  ret float %%r\n}\n" % down)
    if name == "air.sample_texture_2d.v4f32":
        # texture, sampler, where, an offset?, the offset, a level?, level
        # or bias
        return head + (
            "  %o = alloca [4 x float], align 16\n"
            "  %u = extractelement <2 x float> %a2, i32 0\n"
            "  %v = extractelement <2 x float> %a2, i32 1\n"
            "  %l = zext i1 %a5 to i32\n"
            "  call void @mtlsim_sample(ptr %a0, ptr %a1, float %u, float %v, i32 %l, float %a6, ptr %o)\n"
            "  %r = load <4 x float>, ptr %o, align 4\n  ret <4 x float> %r\n}\n")
    if name == "air.read_texture_2d.v4f32":
        return head + (
            "  %o = alloca [4 x float], align 16\n"
            "  %x = extractelement <2 x i32> %a1, i32 0\n"
            "  %y = extractelement <2 x i32> %a1, i32 1\n"
            "  call void @mtlsim_read(ptr %a0, i32 %x, i32 %y, i32 %a2, ptr %o)\n"
            "  %r = load <4 x float>, ptr %o, align 4\n  ret <4 x float> %r\n}\n")
    if name in ("air.get_width_texture_2d", "air.get_height_texture_2d"):
        return head + ("  %%r = call i32 @mtlsim_size(ptr %%a0, i32 %d, i32 %%a1)\n"
                       "  ret i32 %%r\n}\n" % ("height" in name))
    if name == "air.discard_fragment":
        return head + "  call void @mtlsim_discard()\n  ret void\n}\n"
    fail("the shaders call %s, which mtlsim does not have" % name)


def native(name, stage, bitcode, out):
    text = subprocess.run([os.environ.get("LLVM_DIS", "llvm-dis"), "-o", "-"], input=bitcode,
                          stdout=subprocess.PIPE, check=True).stdout.decode()
    nodes = dict(re.findall(r"^(!\d+) = !\{(.*)\}$", text, re.M))
    named = dict(re.findall(r"^(!air\.\w+) = !\{(.*)\}$", text, re.M))
    root  = named.get("!air.fragment" if stage else "!air.vertex")
    if not root:
        fail(name + ": no entry point of its stage")
    fn, outs, ins = split_args(nodes[root])
    version = [int(n) for n in re.findall(r"i32 (\d+)", nodes[named["!air.version"]])]
    if not fn.endswith("@" + name):
        fail(name + ": the entry point is not the function the library names")
    define = re.search(r"^define (.*) @%s\((.*)\) (#\d+ )?\{$" % re.escape(name),
                       text, re.M)
    result = define.group(1)
    whole  = not result.startswith("<{")
    kinds  = [re.match(r"(<\d x \w+>|float|i32|ptr)", a).group(1)
              for a in split_args(define.group(2))]

    def strings(node):
        return re.findall(r'!"([^"]*)"', node)

    def ints(node):
        return [int(i) for i in re.findall(r"i32 (-?\d+)", node)]

    table_args, load, call = [], [], []
    nin = nptr = 0
    for i, ref in enumerate(split_args(nodes[ins])):
        node, kind, words = nodes[ref], kinds[i], strings(nodes[ref])
        what = words[0]
        if kind == "ptr":
            load.append("  %%p%d = getelementptr ptr, ptr %%res, i32 %d\n"
                        "  %%a%d = load ptr, ptr %%p%d\n" % (i, nptr, i, i))
            nptr += 1
        else:
            load.append("  %%p%d = getelementptr [4 x float], ptr %%in, i32 %d\n"
                        "  %%a%d = load %s, ptr %%p%d, align 4\n"
                        % (i, nin, i, kind, i))
            nin += 1
        call.append("%s %%a%d" % (kind, i))
        if what == "air.fragment_input":
            flat = "air.flat" in words
            if not flat and not {"air.center", "air.perspective"} <= set(words):
                fail("%s: how %s is interpolated is not said" % (name, words[1]))
            table_args.append(("MTLSIM_VARYING", 0, comps(kind), integer(kind) + (" | MTLSIM_FLAT" if flat else ""),
                               words[1]))
        elif what == "air.position":
            table_args.append(("MTLSIM_POSITION", 0, 4, 0, ""))
        elif what == "air.vertex_id":
            table_args.append(("MTLSIM_VERTEX_ID", 0, 1, 0, ""))
        elif what == "air.render_target":
            if ints(node)[1:3] != [0, 0] or "air.compile.framebuffer_fetch_enable" not in text:
                fail(name + ": which attachment is read, or that one is, is not said")
            table_args.append(("MTLSIM_TARGET", 0, 4, 0, ""))
        elif what == "air.buffer":
            table_args.append(("MTLSIM_BUFFER", ints(node)[1], 0, 0, ""))
        elif what == "air.texture":
            table_args.append(("MTLSIM_TEXTURE", ints(node)[1], 0, 0, ""))
        elif what == "air.sampler":
            table_args.append(("MTLSIM_SAMPLER", ints(node)[1], 0, 0, ""))
        else:
            fail("%s: an argument that is %s" % (name, what))

    table_outs, store = [], []
    out_kinds = [] if result == "void" else [result] if whole else split_args(result[2:-2].strip())
    for i, ref in enumerate(split_args(nodes[outs])):
        words = strings(nodes[ref])
        if words[0] == "air.position":
            table_outs.append(("MTLSIM_POSITION", 0, 4, 0, ""))
        elif words[0] == "air.point_size":
            table_outs.append(("MTLSIM_POINT_SIZE", 0, 1, 0, ""))
        elif words[0] == "air.vertex_output":
            table_outs.append(("MTLSIM_VARYING", 0, comps(out_kinds[i]), integer(out_kinds[i]), words[1]))
        elif words[0] == "air.render_target":
            # the first attachment, and which of the two colours it is
            # (of that, Metal takes no notice in AIR before 2.0)
            place = ints(nodes[ref])[:1 if version < [2] else 2] + [0]
            if place[0]:
                fail(name + ": more than one colour attachment")
            table_outs.append(("MTLSIM_TARGET", place[1], comps(out_kinds[i]), integer(out_kinds[i]), ""))
        elif words[:3] == ["air.depth", "air.depth_qualifier", "air.any"]:
            table_outs.append(("MTLSIM_DEPTH", 0, 1, 0, ""))
        else:
            fail("%s: a result that is %s" % (name, words[0]))
        value = "%r"
        if not whole:
            store.append("  %%r%d = extractvalue %s %%r, %d\n" % (i, result, i))
            value = "%%r%d" % i
        store.append("  %%o%d = getelementptr [4 x float], ptr %%out, i32 %d\n"
                     "  store %s %s, ptr %%o%d, align 4\n"
                     % (i, i, out_kinds[i], value, i))

    # the AIR, for this machine: no triple, no address spaces, and what it
    # declares of Metal's defined
    body = []
    for line in text.split("\n"):
        if line.startswith(("target ", "attributes ", "source_filename")):
            continue
        if re.search(r"= (sitofp|uitofp|fptosi|fptoui|frem) ", line):
            fail(name + ": an instruction Apple's compiler has a function for: " + line.strip())
        m = re.match(r"declare (.*) @(air\.[\w.]+)\((.*)\)", line)
        if m:
            types = [re.sub(r" (nocapture|readonly)", "", a)
                     for a in split_args(re.sub(r" addrspace\(\d\)", "", m.group(3)))]
            body.append(define_air(m.group(2), m.group(1), types))
            continue
        line = re.sub(r" addrspace\(\d\)", "", line)
        line = re.sub(r"\) #\d+( \{)?$", lambda g: ")" + (g.group(1) or ""), line)
        body.append(line)
    body.append("declare void @mtlsim_sample(ptr, ptr, float, float, i32, float, ptr)\n"
                "declare void @mtlsim_read(ptr, i32, i32, i32, ptr)\n"
                "declare i32 @mtlsim_size(ptr, i32, i32)\n"
                "declare void @mtlsim_derivative(i32, float, float, ptr)\n"
                "declare void @mtlsim_discard()\n")
    body.append("define void @sim_%s(ptr %%in, ptr %%res, ptr %%out) {\n%s"
                "  %scall %s @%s(%s)\n%s  ret void\n}\n"
                % (name, "".join(load), "" if result == "void" else "%r = ", result, name, ", ".join(call),
                   "".join(store)))
    with open(os.path.join(out, name + ".ll"), "w") as f:
        f.write("\n".join(body))
    return table_args, table_outs


def main():
    if len(sys.argv) < 3:
        fail("usage: air_native.py <out directory> <library>...")
    functions, libraries = [], []
    for path in sys.argv[2:]:
        with open(path, "rb") as f:
            lib = f.read()
        fnv = 2166136261
        for b in lib:
            fnv = ((fnv ^ b) * 16777619) & 0xffffffff
        functions += [(len(libraries),) + tuple(of) for of in take_apart(lib)]
        libraries.append((len(lib), fnv))
    table = ['/* made by air_native.py */', '#include "mtlsim.h"', ""]
    rows  = []
    for library, name, stage, bitcode in functions:
        args, outs = native(name, stage, bitcode, sys.argv[1])

        def rows_of(items):
            return ",\n".join('\t{ %s, %d, %d, %s, "%s" }' % i for i in items) or "\t{ 0 }"
        table += ["void sim_%s(const float *in, void *const *res, float *out);" % name,
                  "static const mtlsim_arg_t %s_args[] = {\n%s\n};" % (name, rows_of(args)),
                  "static const mtlsim_arg_t %s_outs[] = {\n%s\n};" % (name, rows_of(outs))]
        rows.append('\t{ "%s", %d, sim_%s, %s_args, %s_outs, %d, %d, %d }'
                    % (name, stage, name, name, name, len(args), len(outs), library))
    table += ["const mtlsim_function_t mtlsim_functions[] = {\n%s\n};" % ",\n".join(rows),
              "const unsigned mtlsim_num_functions = %d;" % len(rows),
              "const mtlsim_library_t mtlsim_libraries[] = {\n%s\n};" % ",\n".join("\t{ %du, 0x%08xu }" % l for l in libraries),
              "const unsigned mtlsim_num_libraries = %d;" % len(libraries), ""]
    with open(os.path.join(sys.argv[1], "air_native.c"), "w") as f:
        f.write("\n".join(table))


main()

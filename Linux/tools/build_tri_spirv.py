# build_tri_spirv.py <dxc> <msm_tri.h> <out folder>: the Triangle Mesh generator's passes as SPIR-V for the Vulkan
# engine (round 101), from the very shader text the Windows engine compiles (Engine\msm_tri.h, kTriHlsl) - as
# build_spirv.py does for SMFG's own, with the same three things put in front for Vulkan (push constants, r32ui, the
# bindings' shifts). The drawing is a vertex and a pixel shader: the vertex shader's place on the screen is turned
# over for Vulkan (-fvk-invert-y), so the triangles land where Direct3D puts them and wind the same way.
# Writes <pass>.spv for each and tri_spirv.h (each one as a C array, compiled into the engine).
import sys, os, re, subprocess

COMPUTE = ["TriSearchMain", "TriFineMain", "TriExactMain", "TriRelaxMain", "TriMeshMain", "TriLargeMain", "TriWordsMain", "TriBlendMain"]
DRAWN = [("TriVS", "vs_6_0", ["-fvk-invert-y"]), ("TriPS", "ps_6_0", [])]

dxc, header, out = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
src = open(header, encoding="utf-8").read()
tag = 'static const char kTriHlsl[] = R"hlsl('
start = src.index(tag) + len(tag)
end = src.index(')hlsl";', start)
hlsl = src[start:end].replace(')hlsl" R"hlsl(', "")


def swap(text, old, new):
    if text.count(old) != 1:
        raise SystemExit("not found once in the shader text: " + old)
    return text.replace(old, new)


numbers = hlsl[hlsl.index("cbuffer Numbers : register(b0)"):]
numbers = numbers[:numbers.index("};") + 2]
fields = [("float2", "inv_a"), ("float2", "inv_out"), ("float4", "k"), ("float4", "m"), ("float4", "n"), ("float4", "o"), ("float4", "q"),
          ("float4", "r")]
struct = ("struct MsmNumbers { " + " ".join("%s %s_;" % f for f in fields) + " };\n"
          "[[vk::push_constant]] MsmNumbers msm_pc;\n" + "".join("static %s %s;\n" % f for f in fields) +
          "void MsmNumbersIn() { " + " ".join("%s = msm_pc.%s_;" % (n, n) for _, n in fields) + " }\n")
hlsl = swap(hlsl, numbers, struct)
entry = re.compile(r"(void (\w+Main)\(uint3 id : SV_DispatchThreadID\)\s*\{)")
if len(entry.findall(hlsl)) < len(COMPUTE):
    raise SystemExit("fewer passes' beginnings than passes")
hlsl = entry.sub(lambda m: m.group(1) + "\n    MsmNumbersIn();", hlsl)
for begins in ("Drawn TriVS(uint vid : SV_VertexID)\n{", "float4 TriPS(Drawn v) : SV_Target\n{"):
    hlsl = swap(hlsl.replace("\r\n", "\n"), begins, begins + "\n    MsmNumbersIn();")
hlsl = swap(hlsl, "RWTexture2D<uint> out1 : register(u1);", '[[vk::image_format("r32ui")]] RWTexture2D<uint> out1 : register(u1);')
source = os.path.join(out, "msm_tri_vk.hlsl")
open(source, "w", encoding="utf-8", newline="\n").write(hlsl)

blobs = []
for name, profile, more in [(n, "cs_6_0", []) for n in COMPUTE] + DRAWN:
    target = os.path.join(out, name + ".spv")
    cmd = [dxc, "-spirv", "-T", profile, "-E", name, "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0",
           "-fvk-s-shift", "32", "0", "-fspv-target-env=vulkan1.1"] + more + ["-Fo", target, source]
    run = subprocess.run(cmd, capture_output=True, text=True)
    if run.returncode != 0:
        sys.stderr.write(run.stdout + run.stderr)
        raise SystemExit(name + ": DXC refused it")
    blobs.append((name, open(target, "rb").read()))
    print(name, os.path.getsize(target), "bytes")

with open(os.path.join(out, "tri_spirv.h"), "w", newline="\n") as h:
    h.write("// tri_spirv.h - made by Linux/tools/build_tri_spirv.py from Engine/msm_tri.h (do not edit): the Triangle Mesh's passes as SPIR-V.\n#pragma once\n#include <cstdint>\n#include <cstddef>\n\n")
    for name, data in blobs:
        words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
        h.write("static const uint32_t kSpv%s[] = {\n" % name)
        for i in range(0, len(words), 12):
            h.write("    " + ", ".join("0x%08x" % w for w in words[i:i + 12]) + ",\n")
        h.write("};\n")
    h.write("\nstruct TriSpirvPass { const char *name; const uint32_t *code; size_t bytes; };\n")
    h.write("static const TriSpirvPass kTriSpirv[] = {\n")
    for name, data in blobs:
        h.write('    { "%s", kSpv%s, sizeof(kSpv%s) },\n' % (name, name, name))
    h.write("};\n")
print("tri_spirv.h written")

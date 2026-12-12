# build_smsr_spirv.py <dxc> <Engine\smsr.h> <out folder>: SMSR 1.0's five passes as SPIR-V for the Vulkan engine
# (Linux\engine\smsr_vk.h), from the very shader text the Windows engine compiles (Engine\smsr.h, kSmsrHlsl).
# For Vulkan: the numbers (b0) become push constants (32 bytes, the cbuffer's members as they were); t0..t8 at
# bindings 0..8, u0..u3 at 16..19, the network's numbers (b1) at 25.
# Writes smsr_spirv.h (each pass as a C array, compiled into the engine).
import sys, os, re, subprocess

# (Round 88o: the three body layers each a pass of its own - as Engine\smsr.h has them since 88k.)
PASSES = ["SmsrHeadMain", "SmsrBody0Main", "SmsrBody1Main", "SmsrBody2Main", "SmsrTailMain"]
dxc, header, out = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
src = open(header, encoding="utf-8").read().replace("\r\n", "\n")
tag = 'static const char kSmsrHlsl[] = R"hlsl('
start = src.index(tag) + len(tag)
hlsl = src[start:src.index(')hlsl";', start)]

numbers = hlsl[hlsl.index("cbuffer SmsrNumbers : register(b0)"):]
numbers = numbers[:numbers.index("};") + 2]
fields = ["gX", "gY", "gW", "gH", "gLayer", "gN1", "gN2", "gN3"]
struct = ("struct SmsrPc { " + " ".join("int %s_;" % f for f in fields) + " };\n"
          "[[vk::push_constant]] SmsrPc smsr_pc;\n" + "".join("static int %s;\n" % f for f in fields) +
          "void SmsrNumbersIn() { " + " ".join("%s = smsr_pc.%s_;" % (f, f) for f in fields) + " }\n")
if hlsl.count(numbers) != 1: raise SystemExit("the numbers are not there once")
hlsl = hlsl.replace(numbers, struct)
entry = re.compile(r"(void (Smsr\w+Main)\(uint3 id : SV_DispatchThreadID\)\s*\{)")
if len(entry.findall(hlsl)) != len(PASSES): raise SystemExit("not the five passes")
hlsl = entry.sub(lambda m: m.group(1) + "\n    SmsrNumbersIn();", hlsl)
source = os.path.join(out, "smsr_vk.hlsl")
open(source, "w", encoding="utf-8", newline="\n").write(hlsl)

blobs = []
for name in PASSES:
    target = os.path.join(out, name + ".spv")
    cmd = [dxc, "-spirv", "-T", "cs_6_0", "-E", name, "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0",
           "-fvk-b-shift", "24", "0", "-fspv-target-env=vulkan1.1", "-Fo", target, source]
    run = subprocess.run(cmd, capture_output=True, text=True)
    if run.returncode != 0:
        sys.stderr.write(run.stdout + run.stderr)
        raise SystemExit(name + ": DXC refused it")
    blobs.append((name, open(target, "rb").read()))
    print(name, os.path.getsize(target), "bytes")

with open(os.path.join(out, "smsr_spirv.h"), "w", newline="\n") as h:
    h.write("// smsr_spirv.h - made by Linux/tools/build_smsr_spirv.py from Engine/smsr.h (do not edit): SMSR 1.0's passes as SPIR-V.\n#pragma once\n#include <cstdint>\n#include <cstddef>\n\n")
    for name, data in blobs:
        words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
        h.write("static const uint32_t kSpv%s[] = {\n" % name)
        for i in range(0, len(words), 12):
            h.write("    " + ", ".join("0x%08x" % w for w in words[i:i + 12]) + ",\n")
        h.write("};\n")
    h.write("\nstruct SmsrSpirvPass { const char *name; const uint32_t *code; size_t bytes; };\n")
    h.write("static const SmsrSpirvPass kSmsrSpirv[] = {\n")
    for name, data in blobs:
        h.write('    { "%s", kSpv%s, sizeof(kSpv%s) },\n' % (name, name, name))
    h.write("};\n")
print("smsr_spirv.h written")

# (The network's numbers beside them: the Linux build takes only some of Engine's files.)
weights = open(os.path.join(os.path.dirname(header), "smsr_weights.h"), encoding="utf-8").read().replace("\r\n", "\n")
open(os.path.join(out, "smsr_weights.h"), "w", encoding="utf-8", newline="\n").write(weights)
print("smsr_weights.h copied")

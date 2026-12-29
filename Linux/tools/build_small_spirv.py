# build_small_spirv.py <dxc> <engine/small_vk.hlsl> <out folder>: the pass that makes a real frame small, as SPIR-V for the Linux layer
# (engine/small_vk.h). The frame at binding 0 (t0), the buffer at 16 (u0), the sampler at 32 (s0), the numbers as push constants.
# Writes small_spirv.h.
import sys, os, subprocess

dxc, source, out = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
target = os.path.join(out, "SmallLumaMain.spv")
run = subprocess.run([dxc, "-spirv", "-T", "cs_6_0", "-E", "SmallLumaMain", "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0",
                      "-fvk-s-shift", "32", "0", "-fspv-target-env=vulkan1.1", "-Fo", target, source], capture_output=True, text=True)
if run.returncode != 0:
    sys.stderr.write(run.stdout + run.stderr)
    raise SystemExit("SmallLumaMain: DXC refused it")
data = open(target, "rb").read()
words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
with open(os.path.join(out, "small_spirv.h"), "w", newline="\n") as h:
    h.write("// small_spirv.h - made by Linux/tools/build_small_spirv.py from engine/small_vk.hlsl (do not edit).\n#pragma once\n#include <cstdint>\n\n")
    h.write("static const uint32_t kSpvSmallLuma[] = {\n")
    for i in range(0, len(words), 12):
        h.write("    " + ", ".join("0x%08x" % w for w in words[i:i + 12]) + ",\n")
    h.write("};\n")
print("small_spirv.h written,", len(data), "bytes of SPIR-V")

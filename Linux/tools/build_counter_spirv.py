# build_counter_spirv.py <dxc> <engine/counter_vk.hlsl> <out folder>: the FPS counter's stamp pass as SPIR-V for the Linux
# layer (engine/counter_vk.h) - twice: for frames of 32 bits a pixel (an R32_UINT patch) and for scRGB (WIDE, RGBA16F).
# The card at binding 0 (t0), the patch at 16 (u0), the numbers as push constants. Writes counter_spirv.h.
import sys, os, subprocess

dxc, source, out = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
blobs = []
for name, defines in (("CounterStamp", []), ("CounterStampWide", ["-D", "WIDE=1"])):
    target = os.path.join(out, name + ".spv")
    cmd = [dxc, "-spirv", "-T", "cs_6_0", "-E", "StampMain", "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0",
           "-fspv-target-env=vulkan1.1", *defines, "-Fo", target, source]
    run = subprocess.run(cmd, capture_output=True, text=True)
    if run.returncode != 0:
        sys.stderr.write(run.stdout + run.stderr)
        raise SystemExit(name + ": DXC refused it")
    blobs.append((name, open(target, "rb").read()))
    print(name, os.path.getsize(target), "bytes")

with open(os.path.join(out, "counter_spirv.h"), "w", newline="\n") as h:
    h.write("// counter_spirv.h - made by Linux/tools/build_counter_spirv.py from engine/counter_vk.hlsl (do not edit).\n#pragma once\n#include <cstdint>\n\n")
    for name, data in blobs:
        words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
        h.write("static const uint32_t kSpv%s[] = {\n" % name)
        for i in range(0, len(words), 12):
            h.write("    " + ", ".join("0x%08x" % w for w in words[i:i + 12]) + ",\n")
        h.write("};\n")
print("counter_spirv.h written")

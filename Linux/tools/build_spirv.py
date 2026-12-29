# build_spirv.py <dxc> <msm_fg.h> <out folder>: SMFG's passes as SPIR-V for the Vulkan engine (Linux\engine), from the
# very shader text the Windows engine compiles (Engine\msm_fg.h, kMsmHlsl) - so the two never drift apart. Three
# things are put in front of it for Vulkan: the pass's numbers become push constants, the one image the passes add to
# atomically says its format (r32ui), and the bindings are told apart by DXC's shifts - t0..t7 at bindings 0..7, u0 and
# u1 at 16 and 17, the sampler at 32 (Linux\engine\msm_vk.h makes its descriptor layout the same way). 1.1.5, the light
# form: t8 and t9 at 8 and 9, the lists of tiles (t10, u2) at 10 and 18, the frames in between (u3 on) at 19, five of them
# (x6 is the most here) - so its passes for more, and for a picture past the lists, are not made. The pictures written name
# no format ("unknown"): what is written is whatever the game's frames are.
# Writes <pass>.spv for each pass and msm_spirv.h (each one as a C array, compiled into the engine).
import sys, os, subprocess

PASSES = ["LumaMain", "HalveMain", "SearchMain", "RefineMain", "RelaxMain", "FarMain", "FillMain", "CrossSplatMain",
          "CrossMain", "SubpelMain", "LargeMain", "MarkMain", "ClearMain", "SplatMain", "ResolveMain", "EdgeMain",
          "AlignMain", "WarpMain",
          # 1.1.5, the light form (msm_fg.h's part 8):
          "SmallMain", "CurveMain", "PickMain", "SettleMain", "MeetMain", "WipeMain", "HideMain", "MarkLightMain", "FlagMain",
          "Light1Main", "Light2Main", "Light3Main", "Light4Main", "Light5Main",
          "Marked1Main", "Marked2Main", "Marked3Main", "Marked4Main", "Marked5Main"]

dxc, header, out = sys.argv[1], sys.argv[2], sys.argv[3]
os.makedirs(out, exist_ok=True)
src = open(header, encoding="utf-8").read()
tag = 'static const char kMsmHlsl[] = R"hlsl('
start = src.index(tag) + len(tag)
end = src.index(')hlsl";', start)
hlsl = src[start:end].replace(')hlsl" R"hlsl(', "")

def swap(text, old, new):
    if text.count(old) != 1:
        raise SystemExit("not found once in the shader text: " + old)
    return text.replace(old, new)

# (DXC takes push constants only as a struct: the cbuffer's members become one, and each pass begins by copying it into
# module-level variables of the members' own names - the rest of the text reads them as it read the cbuffer, and a
# local of the same name (there are: "q") hides them as it hid the cbuffer's. Same offsets as the cbuffer: 112 bytes.)
import re
numbers = hlsl[hlsl.index("cbuffer Numbers : register(b0)"):]
numbers = numbers[:numbers.index("};") + 2]
fields = [("float2", "inv_a"), ("float2", "inv_out"), ("float4", "k"), ("float4", "m"), ("float4", "n"), ("float4", "o"), ("float4", "q"),
          ("float4", "r")]   # (round 88: r - round 86's light share and linear HDR - 112 bytes now)
struct = ("struct MsmNumbers { " + " ".join("%s %s_;" % f for f in fields) + " };\n"
          "[[vk::push_constant]] MsmNumbers msm_pc;\n" + "".join("static %s %s;\n" % f for f in fields) +
          "void MsmNumbersIn() { " + " ".join("%s = msm_pc.%s_;" % (n, n) for _, n in fields) + " }\n")
hlsl = swap(hlsl, numbers, struct)
entry = re.compile(r"(void (\w+Main)\(uint3 id : (?:SV_DispatchThreadID|SV_GroupThreadID, uint3 group : SV_GroupID)\)\s*\{)")
count = len(entry.findall(hlsl))
hlsl = entry.sub(lambda m: m.group(1) + "\n    MsmNumbersIn();", hlsl)
if count < len(PASSES):
    raise SystemExit("found %d passes' beginnings, not %d" % (count, len(PASSES)))
hlsl = swap(hlsl, "RWTexture2D<uint> out1 : register(u1);", '[[vk::image_format("r32ui")]] RWTexture2D<uint> out1 : register(u1);')
hlsl = swap(hlsl, "RWTexture2D<float4> out0 : register(u0);", '[[vk::image_format("unknown")]] RWTexture2D<float4> out0 : register(u0);')
hlsl = swap(hlsl, "RWTexture2D<float4> outs[12] : register(u3);", '[[vk::image_format("unknown")]] RWTexture2D<float4> outs[5] : register(u3);')
# (1.1.6: a game in scRGB - half floats - has negative parts in its colours outside sRGB. What the cubic's rings are kept from, going under
# nothing, cut those off too, in all that moves: another green in every frame in between than in the game's own. Kept as far down as the two
# frames themselves are there, read plainly. The Windows engine never has such frames - its HDR is HDR10 - so its text stays as it is.)
hlsl = swap(hlsl, "    float3 a = t0.SampleLevel(lin, uv_a, 0).rgb, b = t1.SampleLevel(lin, uv_b, 0).rgb;\n    if (sharp)\n",
            "    float3 a = t0.SampleLevel(lin, uv_a, 0).rgb, b = t1.SampleLevel(lin, uv_b, 0).rgb;\n"
            "    const float3 least = r.y > 0.5f ? min(lerp(a, b, share), 0.0f) : 0.0f;\n    if (sharp)\n")
hlsl = swap(hlsl, "const float3 c = max(lerp(a, b, share), 0.0f);", "const float3 c = max(lerp(a, b, share), least);")
hlsl = swap(hlsl, "    return r.y > 0.5f ? max(c, 0.0f) : saturate(c);\n",
            "    [branch] if (r.y > 0.5f) return max(c, min(t.SampleLevel(lin, uv, 0).rgb, 0.0f));\n    return saturate(c);\n")
source = os.path.join(out, "msm_fg_vk.hlsl")
open(source, "w", encoding="utf-8", newline="\n").write(hlsl)

blobs = []
for name in PASSES:
    target = os.path.join(out, name + ".spv")
    cmd = [dxc, "-spirv", "-T", "cs_6_0", "-E", name, "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0",
           "-fvk-s-shift", "32", "0", "-fspv-target-env=vulkan1.1", "-Fo", target, source]
    run = subprocess.run(cmd, capture_output=True, text=True)
    if run.returncode != 0:
        sys.stderr.write(run.stdout + run.stderr)
        raise SystemExit(name + ": DXC refused it")
    blobs.append((name, open(target, "rb").read()))
    print(name, os.path.getsize(target), "bytes")

with open(os.path.join(out, "msm_spirv.h"), "w", newline="\n") as h:
    h.write("// msm_spirv.h - made by Linux/tools/build_spirv.py from Engine/msm_fg.h (do not edit): SMFG's passes as SPIR-V.\n#pragma once\n#include <cstdint>\n#include <cstddef>\n\n")
    for name, data in blobs:
        words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
        h.write("static const uint32_t kSpv%s[] = {\n" % name)
        for i in range(0, len(words), 12):
            h.write("    " + ", ".join("0x%08x" % w for w in words[i:i + 12]) + ",\n")
        h.write("};\n")
    h.write("\nstruct MsmSpirvPass { const char *name; const uint32_t *code; size_t bytes; };\n")
    h.write("static const MsmSpirvPass kMsmSpirv[] = {\n")
    for name, data in blobs:
        h.write('    { "%s", kSpv%s, sizeof(kSpv%s) },\n' % (name, name, name))
    h.write("};\n")
print("msm_spirv.h written")

# SMFG's numbers (struct MsmTune) as the Windows engine has them, word for word - one place to tune both.
t0 = src.index("struct MsmTune\n{")
t1 = src.index("\n};", t0) + 3
with open(os.path.join(out, "msm_tune.h"), "w", newline="\n") as h:
    h.write("// msm_tune.h - made by Linux/tools/build_spirv.py from Engine/msm_fg.h (do not edit): SMFG's numbers.\n#pragma once\n\n")
    h.write(src[t0:t1].replace("\r\n", "\n") + "\n")
print("msm_tune.h written")

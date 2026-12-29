# build_smai_spirv.py <dxc> <engine/smai_vk.hlsl> <../Engine/msm_ai12.h> <out folder>: SMAI's passes as SPIR-V for the Linux engine
# (engine/smai_vk.inl). Two kinds of them:
#   - the network's (engine/smai_vk.hlsl): a layer in several shapes - for any card, in half floats (H1) or whole ones (H0), PX by PY places a
#     thread (P12, P22, P42); by the card's matrix units (A: runs of sixteen places, B: of sixteen outputs at once) - and what lies between the layers;
#   - the drawing's, from the very text the Windows engine compiles (Engine/msm_ai12.h, kTwelveHlsl) after SMFG's (msm_fg_vk.hlsl in the out
#     folder: tools/build_spirv.py makes it, and is run before this).
# Writes smai_spirv.h (each pass as a C array, by name).
import os, re, subprocess, sys, tempfile
from concurrent.futures import ThreadPoolExecutor

dxc, source, twelve, out = [os.path.abspath(a) for a in sys.argv[1:5]]
headers = os.path.join(os.path.dirname(dxc), "..", "..", "inc", "hlsl")      # (DXC's own: vk/khr/cooperative_matrix.h)
work = tempfile.mkdtemp(prefix="smai-spirv-")
plain = ["-T", "cs_6_2", "-enable-16bit-types", "-HV", "2021", "-O3", "-fspv-target-env=vulkan1.1"]
matrix = ["-T", "cs_6_2", "-enable-16bit-types", "-HV", "2021", "-O3", "-fspv-target-env=vulkan1.3", "-fspv-use-vulkan-memory-model", "-I", headers, "-D", "COOP=1"]
jobs = []       # (name, its beginning's name, what DXC is told, the file)
def defines(**d): return [x for k, v in d.items() for x in ("-D", "%s=%s" % (k, v))]
for half in (1, 0):
    for taps, stride, px, py, lx, ly in ((3, 1, 1, 2, 10, 6), (3, 1, 2, 2, 10, 6), (3, 2, 2, 2, 10, 6), (1, 1, 4, 2, 10, 12)):
        jobs.append(("LayerT%dS%dP%d%dH%d" % (taps, stride, px, py, half), "LayerMain", plain + defines(HALF=half, TAPS=taps, STRIDE=stride, PX=px, PY=py, LX=lx, LY=ly), source))
    jobs.append(("AlikeH%d" % half, "AlikeMain", plain + defines(HALF=half, ALIKE=1), source))
for taps, stride in ((3, 1), (3, 2), (1, 1)):
    for a in (3, 5):
        for b in (1, 2, 4):
            jobs.append(("LayerT%dS%dA%dB%d" % (taps, stride, a, b), "LayerMain", matrix + defines(TAPS=taps, STRIDE=stride, NA=a, NB=b), source))
jobs.append(("AlikeA5B4", "AlikeMain", matrix + defines(ALIKE=1, NA=5, NB=4), source))
for name in ("PrepMain", "SideMain", "AddMain", "TwiceMain", "ReadMain", "BestMain", "LeanMain", "FieldMain"):
    jobs.append((name, name, plain, source))

text = open(twelve, encoding="utf-8").read()
tag = 'static const char kTwelveHlsl[] = R"hlsl('
start = text.index(tag) + len(tag)
drawing = text[start:text.index(')hlsl";', start)].replace(')hlsl" R"hlsl(', "")
# (1.1.6: as build_spirv.py's - a scRGB game's colours outside sRGB keep their negative parts in what moves.)
cut = "        float3 c = max((w.x * a + w.y * b) / (w.x + w.y), 0.0f);\n"
if drawing.count(cut) != 1: raise SystemExit("not found once in Engine/msm_ai12.h: " + cut)
drawing = drawing.replace(cut, "        float3 c = (w.x * a + w.y * b) / (w.x + w.y), least = 0.0f;\n"
    "        [branch] if (r.y > 0.5f) least = min((w.x * t0.SampleLevel(lin, uv_a, 0).rgb + w.y * t1.SampleLevel(lin, uv_b, 0).rgb) / (w.x + w.y), 0.0f);\n"
    "        c = max(c, least);\n")
entry = re.compile(r"(void (\w+Main)\(uint3 id : (?:SV_DispatchThreadID|SV_GroupThreadID, uint3 group : SV_GroupID)\)\s*\{)")
drawn = [m[1] for m in entry.findall(drawing)]
wanted = ["MidMain", "SumsMain", "NudgeMain", "WordsMain", "HoldMain"] + ["Plain%dMain" % i for i in range(1, 6)] + ["Held%dMain" % i for i in range(1, 6)]
if set(drawn) != set(wanted): raise SystemExit("Engine/msm_ai12.h has other passes than this knows: " + ", ".join(sorted(set(drawn) ^ set(wanted))))
drawing = entry.sub(lambda m: m.group(1) + "\n    MsmNumbersIn();", drawing)
whole = os.path.join(work, "smai_draw_vk.hlsl")
open(whole, "w", encoding="utf-8", newline="\n").write(open(os.path.join(out, "msm_fg_vk.hlsl"), encoding="utf-8").read() + drawing)
for name in wanted:
    jobs.append((name, name, ["-T", "cs_6_0", "-O3", "-fvk-t-shift", "0", "0", "-fvk-u-shift", "16", "0", "-fvk-s-shift", "32", "0", "-fspv-target-env=vulkan1.1"], whole))

def make(job):
    name, begins, told, file = job
    target = os.path.join(work, name + ".spv")
    run = subprocess.run([dxc, "-spirv", "-E", begins] + told + ["-Fo", target, file], capture_output=True, text=True)
    if run.returncode != 0: raise SystemExit(name + ": DXC refused it\n" + run.stdout + run.stderr)
    return name, begins, open(target, "rb").read()
with ThreadPoolExecutor(max(2, (os.cpu_count() or 4) // 2)) as pool: blobs = list(pool.map(make, jobs))

with open(os.path.join(out, "smai_spirv.h"), "w", newline="\n") as h:
    h.write("// smai_spirv.h - made by Linux/tools/build_smai_spirv.py from Linux/engine/smai_vk.hlsl and Engine/msm_ai12.h (do not edit): SMAI's passes as SPIR-V.\n#pragma once\n#include <cstdint>\n#include <cstddef>\n\n")
    for name, _, data in blobs:
        words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
        h.write("static const uint32_t kSmai%s[] = {\n" % name)
        for i in range(0, len(words), 16): h.write(",".join("0x%x" % w for w in words[i:i + 16]) + ",\n")
        h.write("};\n")
    h.write("\nstruct SmaiSpirvPass { const char *name, *begins; const uint32_t *code; size_t bytes; };\nstatic const SmaiSpirvPass kSmaiSpirv[] = {\n")
    for name, begins, _ in blobs: h.write('    { "%s", "%s", kSmai%s, sizeof(kSmai%s) },\n' % (name, begins, name, name))
    h.write("};\n")
for name in os.listdir(work): os.remove(os.path.join(work, name))
os.rmdir(work)
print("smai_spirv.h written: %d passes, %d KB of SPIR-V" % (len(blobs), sum(len(b[2]) for b in blobs) // 1024))

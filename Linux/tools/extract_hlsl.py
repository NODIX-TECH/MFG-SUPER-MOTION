# extract_hlsl.py <msm_fg.h> <out.hlsl>: SMFG's shader text, as the Windows engine has it (kMsmHlsl: raw-string pieces
# joined), for the Vulkan build - made into SPIR-V by DXC (Linux\tools\build_spirv.*).
import sys, re
src = open(sys.argv[1], encoding="utf-8").read()
start = src.index('static const char kMsmHlsl[] = R"hlsl(') + len('static const char kMsmHlsl[] = R"hlsl(')
end = src.index(')hlsl";', start)
body = src[start:end]
body = body.replace(')hlsl" R"hlsl(', '')
open(sys.argv[2], "w", encoding="utf-8", newline="\n").write(body)
print(len(body), "characters")

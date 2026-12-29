#!/bin/bash
# build-linux.sh - MFG SUPER MOTION for Linux's engine, built on Linux (here: WSL Ubuntu) with g++:
#   out-linux/libmfgsm_vk.so   the Vulkan layer (SMAI and SMFG frame generation in the game; Adaptive Motion Learning)
#   out-linux/mfgsm-video      Super Video (SMAI and SMFG on videos, through ffmpeg)
#   out-linux/ai               SMAI's networks
#   out-linux/vkgame           the stand-in game for the tests (not shipped)
#   out-linux/vkbench          SMFG alone: frames in, frames out, what they cost (not shipped)
#   out-linux/learntruth       Adaptive Motion Learning against a game whose delay and gain are known (not shipped)
# The shaders are the ones made from Engine/msm_fg.h by tools/build_spirv.py, SMAI's by tools/build_smai_spirv.py (engine/spirv, made on
# Windows by build-win.cmd - DXC's Linux build gives the same SPIR-V). Adaptive Motion Learning and the wide look are the Windows
# engine's own files (../Engine/sm_learn.inl, sm_guard.inl, sm_wide.h) - engine/aml_*.h give them what they lean on.
# C++ runtime linked in, nothing of it shown outside: the layer goes into every kind of game, with whatever C++
# runtime the game brought. Needs: g++, libx11-dev, libxi-dev, libxcb1-dev (X11 and XInput2 are opened at run time).
set -e
cd "$(dirname "$0")"
VH=third_party/vh/Vulkan-Headers-vulkan-sdk-1.4.363.0/include
CXX=${CXX:-g++}
mkdir -p out-linux
FLAGS="-O2 -std=c++17 -Wall -Wno-unused-function -Wno-missing-field-initializers -I $VH -I engine -I engine/compat -I ../Engine"
STATIC="-static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL"
${CC:-gcc} -O2 -fPIC -c engine/glibc_compat.c -o out-linux/glibc_compat.o
$CXX $FLAGS -fPIC -shared -fvisibility=hidden $STATIC -Wl,-z,defs engine/layer.cpp out-linux/glibc_compat.o -o out-linux/libmfgsm_vk.so -lpthread -ldl
$CXX $FLAGS $STATIC engine/video.cpp out-linux/glibc_compat.o -o out-linux/mfgsm-video -ldl -lpthread
rm -f out-linux/glibc_compat.o
$CXX $FLAGS tests/vkgame.cpp -o out-linux/vkgame -ldl -lxcb -lX11 -lXi
$CXX $FLAGS tests/vkbench.cpp -o out-linux/vkbench -ldl
$CXX -O2 -std=c++17 -w -I tests/winshim -I engine -I engine/compat -I ../Engine ../Engine/tests/learntruth.cpp -o out-linux/learntruth -ldl -lpthread
# SMAI's networks (1.1.6: the very files the Windows engine runs), in ai/ beside the layer and mfgsm-video, which read them at run time.
rm -rf out-linux/ai && mkdir -p out-linux/ai && cp ../Engine/runtime/ai/smai12.onnx ../Engine/runtime/ai/smai12-lite.onnx out-linux/ai/
# (1.1.4: the FPS counter's letters in the layer are DejaVu Sans Bold's - engine/counter_font.h: its licence beside it.)
cp engine/LICENSE-DejaVu.txt out-linux/
strip --strip-unneeded out-linux/libmfgsm_vk.so out-linux/mfgsm-video
# The newest C library the two shipped files ask for (they must start on older Linux too).
for f in out-linux/libmfgsm_vk.so out-linux/mfgsm-video; do
    echo "$f: needs $(objdump -T "$f" | grep -o 'GLIBC_[0-9.]*' | sort -uV | tail -1)"
done

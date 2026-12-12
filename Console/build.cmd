@echo off
rem Console Link's native side (2026-11-16): libchiaki and its libraries (CMakeLists.txt), with Visual Studio's own
rem clang-cl, CMake and Ninja - nothing installed beside Visual Studio. Into Console\build.
setlocal
cd /d "%~dp0"
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
set "PATH=C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin;C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Tools\Llvm\x64\bin;%~dp0tools\protoc\bin;%PATH%"
if not exist third_party\chiaki\lib\protobuf\takion.pb.c (
  pushd third_party\nanopb
  "C:\dev\ARMO\ARMO\ai learning\venv\Scripts\python.exe" generator\nanopb_generator.py -D ..\chiaki\lib\protobuf -I ..\chiaki\lib\protobuf ..\chiaki\lib\protobuf\takion.proto || exit /b 1
  popd
)
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1
cmake --build build %* || exit /b 1

if exist third_party\libdatachannel\CMakeLists.txt if exist third_party\mbedtls3\CMakeLists.txt (
  if not exist build-xbox\mbedtls3-install\lib\mbedtls.lib (
    cmake -S third_party\mbedtls3 -B build-xbox\mbedtls3-build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DCMAKE_INSTALL_LIBDIR=lib -DENABLE_PROGRAMS=OFF -DENABLE_TESTING=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DMBEDTLS_FATAL_WARNINGS=OFF -DGEN_FILES=OFF || exit /b 1
    cmake --build build-xbox\mbedtls3-build || exit /b 1
    cmake --install build-xbox\mbedtls3-build --prefix build-xbox\mbedtls3-install || exit /b 1
  )
  cmake -S xbox_native -B build-xbox\app -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl || exit /b 1
  cmake --build build-xbox\app %* || exit /b 1
)
exit /b 0

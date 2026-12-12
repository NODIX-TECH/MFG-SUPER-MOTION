# Console Link (2026-11-16): the PS5 / PS4 player's library side - libchiaki (chiaki-ng, AGPL-3.0, third_party\chiaki)
# for the home network, with mbedtls 2.28 (its crypto), opus 1.5.2 (its sound), jerasure + gf-complete (its FEC) and
# nanopb (its protobuf; takion.pb.c / .h made beforehand by build.cmd with tools\protoc). Remote Play over the internet
# is left out (chiaki_local.c). Built with Visual Studio's clang-cl and Ninja: build.cmd.
cmake_minimum_required(VERSION 3.20)
project(mfgsm_console C CXX)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# opus
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
# (clang-cl is taken for MSVC by opus's build, which then gives its SSE4.1 files no -msse4.1: plain C - a stream's
#  sound is a few hundred microseconds a second to decode either way.)
set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
add_subdirectory(${TP}/opus EXCLUDE_FROM_ALL)

# mbedtls 2.28
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
add_subdirectory(${TP}/mbedtls EXCLUDE_FROM_ALL)

# gf-complete + jerasure (as chiaki-ng's own third-party build lists them)
add_library(gf_complete STATIC
  ${TP}/gf-complete/src/gf.c ${TP}/gf-complete/src/gf_wgen.c ${TP}/gf-complete/src/gf_w4.c ${TP}/gf-complete/src/gf_w8.c
  ${TP}/gf-complete/src/gf_w16.c ${TP}/gf-complete/src/gf_w32.c ${TP}/gf-complete/src/gf_w64.c ${TP}/gf-complete/src/gf_w128.c
  ${TP}/gf-complete/src/gf_rand.c ${TP}/gf-complete/src/gf_general.c ${TP}/gf-complete/src/gf_cpu.c)
target_include_directories(gf_complete PUBLIC ${TP}/gf-complete/include)
target_compile_options(gf_complete PRIVATE /FIintrin.h)      # (its MSVC branch calls __cpuidex without including it)
add_library(jerasure STATIC
  ${TP}/jerasure/src/galois.c ${TP}/jerasure/src/jerasure.c ${TP}/jerasure/src/reed_sol.c ${TP}/jerasure/src/cauchy.c ${TP}/jerasure/src/liberation.c)
target_include_directories(jerasure PUBLIC ${TP}/jerasure/include ${TP}/jerasure/include/jerasure)
target_link_libraries(jerasure PUBLIC gf_complete)

# nanopb
add_library(nanopb STATIC ${TP}/nanopb/pb_common.c ${TP}/nanopb/pb_encode.c ${TP}/nanopb/pb_decode.c)
target_include_directories(nanopb PUBLIC ${TP}/nanopb)
target_compile_definitions(nanopb PUBLIC PB_C99_STATIC_ASSERT)

# libchiaki
set(CL ${TP}/chiaki/lib)
set(CHIAKI_LIB_ENABLE_OPUS 1)
set(CHIAKI_LIB_ENABLE_PI_DECODER 0)
set(CHIAKI_LIB_ENABLE_FFMPEG_DECODER 0)
configure_file(${CL}/config.h.in ${CMAKE_CURRENT_BINARY_DIR}/chiaki_gen/chiaki/config.h)
set(CHIAKI_SOURCES
  common.c sock.c session.c thread.c base64.c http.c log.c ctrl.c rpcrypt.c takion.c senkusha.c streamconnection.c ecdh.c
  launchspec.c random.c gkcrypt.c audio.c audioreceiver.c audiosender.c videoreceiver.c frameprocessor.c packetstats.c
  discovery.c congestioncontrol.c stoppipe.c reorderqueue.c discoveryservice.c feedback.c feedbacksender.c controller.c
  takionsendbuffer.c time.c fec.c regist.c opusdecoder.c opusencoder.c orientation.c bitstream.c
  remote/rudp.c remote/rudpsendbuffer.c)
list(TRANSFORM CHIAKI_SOURCES PREPEND ${CL}/src/)
add_library(chiaki STATIC ${CHIAKI_SOURCES} ${CL}/protobuf/takion.pb.c ${CMAKE_CURRENT_SOURCE_DIR}/chiaki_local.c)
target_include_directories(chiaki PUBLIC ${CL}/include ${CMAKE_CURRENT_BINARY_DIR}/chiaki_gen ${CL}/protobuf PRIVATE ${CL}/src ${CMAKE_CURRENT_SOURCE_DIR}/stub)
target_compile_definitions(chiaki PUBLIC CHIAKI_LIB_ENABLE_MBEDTLS _CRT_SECURE_NO_WARNINGS _WINSOCK_DEPRECATED_NO_WARNINGS WIN32_LEAN_AND_MEAN)
target_link_libraries(chiaki PUBLIC nanopb jerasure opus mbedtls mbedcrypto mbedx509 ws2_32 wsock32 bcrypt iphlpapi)

# The player (player\): register / wake / stream. The stream needs FFmpeg's shared libraries in tools\ffmpeg (D3D11VA
# decoding); without them the build keeps stream_pending.cpp.
set(FFMPEG_DIR ${CMAKE_CURRENT_SOURCE_DIR}/tools/ffmpeg)
if(EXISTS ${FFMPEG_DIR}/include/libavcodec/avcodec.h)
  set(PLAYER_STREAM player/stream.cpp player/pad.cpp)
else()
  set(PLAYER_STREAM player/stream_pending.cpp)
endif()
add_executable(mfgsm-console player/main.cpp ${PLAYER_STREAM})
target_link_libraries(mfgsm-console PRIVATE chiaki)
target_compile_definitions(mfgsm-console PRIVATE _CRT_SECURE_NO_WARNINGS)
if(EXISTS ${FFMPEG_DIR}/include/libavcodec/avcodec.h)
  target_include_directories(mfgsm-console PRIVATE ${FFMPEG_DIR}/include)
  target_link_directories(mfgsm-console PRIVATE ${FFMPEG_DIR}/lib)
  target_link_libraries(mfgsm-console PRIVATE avcodec avutil d3d11 dxgi xinput hid setupapi winmm ole32 user32 gdi32)
  # (FFmpeg's DLLs beside the player)
  add_custom_command(TARGET mfgsm-console POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different ${FFMPEG_DIR}/bin/avcodec-62.dll ${FFMPEG_DIR}/bin/avutil-60.dll ${FFMPEG_DIR}/bin/swresample-6.dll $<TARGET_FILE_DIR:mfgsm-console>)
endif()

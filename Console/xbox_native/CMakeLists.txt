cmake_minimum_required(VERSION 3.21)
project(mfgsm_xbox C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

set(TP "${CMAKE_CURRENT_SOURCE_DIR}/../third_party")
set(MBEDTLS3_INSTALL "${CMAKE_CURRENT_SOURCE_DIR}/../build-xbox/mbedtls3-install")
list(PREPEND CMAKE_PREFIX_PATH "${MBEDTLS3_INSTALL}")

# Suppress third-party compiler/linker warning-as-error flags under clang-cl.
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)

set(USE_MBEDTLS ON CACHE BOOL "" FORCE)
set(USE_GNUTLS OFF CACHE BOOL "" FORCE)
set(USE_NICE OFF CACHE BOOL "" FORCE)
set(NO_WEBSOCKET ON CACHE BOOL "" FORCE)
set(NO_MEDIA OFF CACHE BOOL "" FORCE)
set(NO_EXAMPLES ON CACHE BOOL "" FORCE)
set(NO_TESTS ON CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_DEPS_LIBS OFF CACHE BOOL "" FORCE)
set(WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(BUILD_WITH_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_WARNINGS OFF CACHE BOOL "" FORCE)
set(ENABLE_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(LIBSRTP_TEST_APPS OFF CACHE BOOL "" FORCE)
set(sctp_werror OFF CACHE BOOL "" FORCE)
set(sctp_debug OFF CACHE BOOL "" FORCE)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)

add_subdirectory("${TP}/opus" opus_build EXCLUDE_FROM_ALL)
add_subdirectory("${TP}/libdatachannel" libdatachannel_build EXCLUDE_FROM_ALL)

set(FFMPEG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../tools/ffmpeg")
if(NOT EXISTS "${FFMPEG_DIR}/include/libavcodec/avcodec.h")
  message(FATAL_ERROR "FFmpeg development files not found in ${FFMPEG_DIR}")
endif()

add_executable(mfgsm-xbox
  main.cpp
  ../player/pad.cpp
  ../third_party/chiaki/lib/src/controller.c)

target_include_directories(mfgsm-xbox BEFORE PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/shim"
  "${CMAKE_CURRENT_SOURCE_DIR}")

target_include_directories(mfgsm-xbox PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/../player"
  "${TP}/chiaki/lib/include"
  "${TP}/libdatachannel/deps/json/single_include"
  "${TP}/opus/include"
  "${FFMPEG_DIR}/include")

target_compile_definitions(mfgsm-xbox PRIVATE
  _CRT_SECURE_NO_WARNINGS
  _WINSOCK_DEPRECATED_NO_WARNINGS
  WIN32_LEAN_AND_MEAN
  NOMINMAX)

target_link_directories(mfgsm-xbox PRIVATE "${FFMPEG_DIR}/lib")
target_link_libraries(mfgsm-xbox PRIVATE
  LibDataChannel::LibDataChannelStatic
  opus
  avcodec
  avutil
  d3d11
  dxgi
  d2d1
  dwrite
  xinput
  hid
  setupapi
  winmm
  ole32
  user32
  gdi32
  ws2_32
  iphlpapi
  bcrypt)

add_custom_command(TARGET mfgsm-xbox POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_SOURCE_DIR}/../build"
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:mfgsm-xbox>
    "${CMAKE_CURRENT_SOURCE_DIR}/../build/mfgsm-xbox.exe")

cmake_minimum_required(VERSION 3.19)
project(VazBridge VERSION 3.2.5.1 LANGUAGES C CXX)

# This project produces two binaries that must be built for different CPU
# architectures, so it is configured twice (see build.ps1 / build-mingw.sh):
#
#   VAZB_PART=plugin  (x64)   -> VazModular.vst3 bundle (64-bit VST3 plugin)
#   VAZB_PART=host32  (Win32) -> VazBridge32.exe (runs the original 32-bit engine)
#
set(VAZB_PART "plugin" CACHE STRING "plugin (x64) or host32 (Win32)")
set_property(CACHE VAZB_PART PROPERTY STRINGS plugin host32)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(MSVC)
  add_compile_options(/MP /W3 /utf-8)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS NOMINMAX UNICODE _UNICODE)
endif()

if(VAZB_PART STREQUAL "host32")
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "host32 must be built as 32-bit (Win32 / i686)")
  endif()
  add_executable(VazBridge32 WIN32 host32/main.cpp)
  target_link_libraries(VazBridge32 PRIVATE ole32 user32 gdi32 advapi32 shell32)
  if(MINGW)
    target_compile_definitions(VazBridge32 PRIVATE UNICODE _UNICODE)
    target_link_options(VazBridge32 PRIVATE -municode -static)
  endif()
  return()
endif()

# ----------------------------------------------------------------------------
# 64-bit VST3 plugin
# ----------------------------------------------------------------------------
set(VST3_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/external/vst3sdk" CACHE PATH "VST3 SDK root")
if(NOT EXISTS "${VST3_SDK_ROOT}/pluginterfaces/base/funknown.h")
  message(FATAL_ERROR "VST3 SDK not found at ${VST3_SDK_ROOT}. Run: git submodule update --init --recursive")
endif()
if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(WARNING "Building the plugin as 32-bit; most current DAWs need the x64 build.")
endif()

set(S ${VST3_SDK_ROOT})
add_library(vst3sdk_min STATIC
  ${S}/base/source/baseiids.cpp
  ${S}/base/source/fbuffer.cpp
  ${S}/base/source/fdebug.cpp
  ${S}/base/source/fobject.cpp
  ${S}/base/source/fstreamer.cpp
  ${S}/base/source/fstring.cpp
  ${S}/base/source/updatehandler.cpp
  ${S}/base/thread/source/flock.cpp
  ${S}/base/thread/source/fcondition.cpp
  ${S}/pluginterfaces/base/conststringtable.cpp
  ${S}/pluginterfaces/base/coreiids.cpp
  ${S}/pluginterfaces/base/funknown.cpp
  ${S}/pluginterfaces/base/ustring.cpp
  ${S}/public.sdk/source/common/commoniids.cpp
  ${S}/public.sdk/source/common/pluginview.cpp
  ${S}/public.sdk/source/main/pluginfactory.cpp
  ${S}/public.sdk/source/vst/vstbus.cpp
  ${S}/public.sdk/source/vst/vstcomponentbase.cpp
  ${S}/public.sdk/source/vst/vstinitiids.cpp
  ${S}/public.sdk/source/vst/vstparameters.cpp
  ${S}/public.sdk/source/vst/vstsinglecomponenteffect.cpp
)
target_include_directories(vst3sdk_min PUBLIC ${S})
target_compile_definitions(vst3sdk_min PUBLIC $<IF:$<CONFIG:Debug>,DEVELOPMENT=1,RELEASE=1>)
set_target_properties(vst3sdk_min PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(VazModular MODULE
  plugin/bridgeclient.cpp
  plugin/vazplugin.cpp
  plugin/vazview.cpp
  plugin/factory.cpp
  ${S}/public.sdk/source/main/dllmain.cpp
  plugin/vazmodular.def
)
target_link_libraries(VazModular PRIVATE vst3sdk_min user32 gdi32 ole32)
target_compile_definitions(VazModular PRIVATE UNICODE _UNICODE NOMINMAX)
if(MINGW)
  target_link_options(VazModular PRIVATE -static -static-libgcc -static-libstdc++)
endif()

# Lay out the standard VST3 bundle:
#   VazModular.vst3/Contents/x86_64-win/VazModular.vst3   (the DLL)
#   VazModular.vst3/Contents/x86_64-win/VazBridge32.exe   (copied in by the build script)
set(VAZB_BUNDLE "${CMAKE_BINARY_DIR}/VST3/VazModular.vst3")
set_target_properties(VazModular PROPERTIES
  PREFIX ""
  SUFFIX ".vst3"
  LIBRARY_OUTPUT_DIRECTORY "${VAZB_BUNDLE}/Contents/x86_64-win"
  LIBRARY_OUTPUT_DIRECTORY_DEBUG "${VAZB_BUNDLE}/Contents/x86_64-win"
  LIBRARY_OUTPUT_DIRECTORY_RELEASE "${VAZB_BUNDLE}/Contents/x86_64-win"
  LIBRARY_OUTPUT_DIRECTORY_RELWITHDEBINFO "${VAZB_BUNDLE}/Contents/x86_64-win")

set(VAZB_HOST32_EXE "" CACHE FILEPATH "Path to a built VazBridge32.exe to copy into the bundle")
if(VAZB_HOST32_EXE)
  add_custom_command(TARGET VazModular POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${VAZB_HOST32_EXE}"
            "${VAZB_BUNDLE}/Contents/x86_64-win/VazBridge32.exe")
endif()

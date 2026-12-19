# =============================================================================
# Desperados: Wanted Dead or Alive - static recompilation host
#
# Windows (32-bit, MSVC x86): the whole pipeline, requirements checked first,
# is ..\build.ps1. By hand:
#   py -3 tools/rebase.py && py -3 tools/catalog.py && py -3 run_lift.py
#   build.cmd                # vcvarsall amd64_x86 + CMake + Ninja -> build/desperados.exe
#   build\desperados.exe --run
#
# macOS (Apple silicon or Intel) or Linux: the same lifted code on
# pcrecomp's win32hle host, built by ..\build-mac.sh (or macport.py build):
#   cmake -S . -B build-mac -G Ninja && cmake --build build-mac
#   build-mac/desperados --game game
# =============================================================================
cmake_minimum_required(VERSION 3.20)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
project(desperados C)

if(NOT WIN32)
  # A lifted Win32 game as a native program: win32hle answers its imports on
  # SDL2 and the host's libc, and it opens its own window (mac/port.c).
  set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
  if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo)
  endif()
  include(${PCRECOMP}/cmake/pcrecomp_hle.cmake)
  pcrecomp_hle_executable(desperados SOURCES mac/port.c mac/glpresent.c)
  find_library(OPENGL_FRAMEWORK OpenGL)
  if(OPENGL_FRAMEWORK)
    target_link_libraries(desperados PRIVATE ${OPENGL_FRAMEWORK})
  endif()
  if(APPLE)
    target_compile_options(desperados PRIVATE -Wno-deprecated-declarations)
  endif()
  return()
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
  message(FATAL_ERROR "the host must be 32-bit: use build.cmd (vcvarsall amd64_x86)")
endif()
if(NOT MSVC)
  message(FATAL_ERROR "runtime/native32 is MSVC x86 inline assembly")
endif()
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

set(PCRECOMP "${CMAKE_SOURCE_DIR}/../pcrecomp" CACHE PATH "pcrecomp checkout")
include(${PCRECOMP}/cmake/pcrecomp_gen.cmake)

add_executable(desperados WIN32
  src/runtime/host.c
  src/runtime/glpresent.c
  ${PCRECOMP}/runtime/native32/native32.c
  ${PCRECOMP}/runtime/recomp32/image_loader.c
  ${PCRECOMP}/runtime/recomp32/recomp_trace.c
)
pcrecomp_gen_sources(desperados)   # /Od
target_include_directories(desperados PRIVATE
  src/runtime src/recomp/gen ${PCRECOMP}/runtime ${PCRECOMP}/runtime/native32 ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(desperados PRIVATE RECOMP_RETADDR=0u _CRT_SECURE_NO_WARNINGS
                                     RECOMP_FLAT_MEMORY RECOMP_LOCAL_REGS)
# Linked high and not relocatable, so the guest's 0x00400000 is free.
# /NXCOMPAT is load-bearing: a native call into guest code faults, and that
# fault is the callback trampoline.
# The Windows subsystem with main(): no console window when GOG or Explorer
# starts the installed game (host.c's log_setup finds somewhere to write).
target_link_options(desperados PRIVATE /BASE:0x60000000 /FIXED:NO /DYNAMICBASE:NO
                                     /NXCOMPAT /LARGEADDRESSAWARE /STACK:0x40000
                                     /MANIFESTUAC:NO /MAP /ENTRY:mainCRTStartup)
set_source_files_properties(src/runtime/host.c PROPERTIES COMPILE_OPTIONS "/W3")
target_link_libraries(desperados PRIVATE user32 gdi32 kernel32 winmm advapi32 dxguid dbghelp opengl32)

# The game's icon and version, from the original exe's resources (made by
# tools/resources.py), so the installed exe looks like the game's.
if(EXISTS "${CMAKE_SOURCE_DIR}/work/desperados.rc")
  target_sources(desperados PRIVATE "${CMAKE_SOURCE_DIR}/work/desperados.rc")
endif()

option(DESPERADOS_TRACE "record a ring buffer of lifted function entries" OFF)
if(DESPERADOS_TRACE)
  target_compile_definitions(desperados PRIVATE RECOMP_TRACE=1)
endif()

# libbioshockremastered.so: clean-room Win32 runtime + Lazy JIT (or optional AOT bundle)
# + D3D11/DXGI bridge over DXVK Native 1.9.2b for arm64-v8a (16-KiB page aligned, ARMv8.0-A baseline).
cmake_minimum_required(VERSION 3.22)
project(bioshockremastered C CXX ASM)
set(AC_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)
set(PCRECOMP ${AC_ROOT}/third_party/pcrecomp)
option(AC_LAZY_JIT "Build clean-room Lazy JIT arm64 library (zero generated C)" ON)
set(AC_JIT_LIB "" CACHE FILEPATH "path to arm64 libacjit.a when AC_LAZY_JIT=ON")
set(AC_AOT_BUNDLE "" CACHE FILEPATH "optional precompiled ARM64 AOT bundle (.bin) linked into libbioshockremastered.so")
set(DXVK_SOURCE ${AC_ROOT}/work/dxvk-source CACHE PATH "prepared DXVK (d3d11+dxgi)")
file(GLOB RT_SOURCES CONFIGURE_DEPENDS ${AC_ROOT}/runtime/src/*.c)

set(COMMON_DEFS RECOMP_STRICT_ICALL RECOMP_X87_WINDOW "RECOMP_TLS=__thread" RECOMP_CPU_STRUCT RECOMP_CPU_TLS_SLOT=2 RECOMP_FAST_DISPATCH AC_LAZY_JIT)

# Strip NDK's default Cortex-A53 erratum 843419 linker workaround.
foreach(v CMAKE_SHARED_LINKER_FLAGS CMAKE_SHARED_LINKER_FLAGS_RELEASE CMAKE_EXE_LINKER_FLAGS)
  if(DEFINED ${v})
    string(REPLACE "-Wl,--fix-cortex-a53-843419" "" ${v} "${${v}}")
    string(REPLACE "--fix-cortex-a53-843419" "" ${v} "${${v}}")
  endif()
endforeach()

add_link_options("-Wl,-z,max-page-size=16384")

add_subdirectory(${AC_ROOT}/gfx/dxvk dxvk)
# BSR_ARCH: the baseline stays ARMv8.0. With -DBSR_ARCH=armv8.2-a (processors from 2018 on) the atomic
# instructions are inline instead of behind a helper function (-moutline-atomics), which costs DXVK's
# threads 3 to 25 %.
set(BSR_ARCH "armv8-a" CACHE STRING "processor baseline of the native code")
target_compile_options(tm_dxvk PRIVATE -march=${BSR_ARCH} -moutline-atomics)

add_library(bsr_d3d11 STATIC ${AC_ROOT}/gfx/d3d11/d3d11_bridge.cpp)
target_include_directories(bsr_d3d11 PRIVATE ${AC_ROOT}/runtime/include ${PCRECOMP}/runtime/recomp32 ${AC_ROOT}/gfx/d3d11)
target_link_libraries(bsr_d3d11 PRIVATE tm_dxvk)
target_compile_definitions(bsr_d3d11 PRIVATE ${COMMON_DEFS})
target_compile_options(bsr_d3d11 PRIVATE -O3 -march=${BSR_ARCH} -moutline-atomics -fno-stack-protector -g -w -fno-strict-aliasing -fsigned-char)
set_property(TARGET bsr_d3d11 PROPERTY POSITION_INDEPENDENT_CODE ON)

set(ADRENO_DIR "")
if(EXISTS ${AC_ROOT}/third_party/libadrenotools/CMakeLists.txt)
  set(ADRENO_DIR ${AC_ROOT}/third_party/libadrenotools)
  add_subdirectory(${ADRENO_DIR} adrenotools)
endif()

set(AOT_SOURCES "")
if(AC_AOT_BUNDLE AND EXISTS "${AC_AOT_BUNDLE}")
  set(AOT_ASM "${CMAKE_CURRENT_BINARY_DIR}/aot_bundle.S")
  file(WRITE "${AOT_ASM}"
    ".section .rodata.aot_bundle,\"a\",@progbits\n"
    ".balign 16\n"
    ".globl ac_aot_bundle_start\n"
    ".hidden ac_aot_bundle_start\n"
    "ac_aot_bundle_start:\n"
    "  .incbin \"${AC_AOT_BUNDLE}\"\n"
    ".globl ac_aot_bundle_end\n"
    ".hidden ac_aot_bundle_end\n"
    "ac_aot_bundle_end:\n")
  list(APPEND AOT_SOURCES "${AOT_ASM}")
endif()

add_library(bioshockremastered SHARED
  ${CMAKE_CURRENT_SOURCE_DIR}/jni_main.c
  ${CMAKE_CURRENT_SOURCE_DIR}/vk_driver.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/framegen.cpp
  ${RT_SOURCES}
  ${AOT_SOURCES})
target_include_directories(bioshockremastered PRIVATE ${AC_ROOT}/runtime/include ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(bioshockremastered PRIVATE ${COMMON_DEFS})
if(AOT_SOURCES)
  target_compile_definitions(bioshockremastered PRIVATE AC_AOT_BUNDLE=1)
endif()
if(ADRENO_DIR)
  target_compile_definitions(bioshockremastered PRIVATE AC_ADRENOTOOLS)
  target_link_libraries(bioshockremastered PRIVATE adrenotools)
  target_link_options(bioshockremastered PRIVATE "-Wl,--exclude-libs,libadrenotools.a:liblinkernsbypass.a")
endif()
target_compile_options(bioshockremastered PRIVATE -O2 -march=${BSR_ARCH} -moutline-atomics -fno-stack-protector -g -Wall -Wno-unused-parameter -Wno-missing-field-initializers -fno-strict-aliasing -fsigned-char)
target_link_libraries(bioshockremastered PRIVATE ${AC_JIT_LIB} bsr_d3d11 tm_dxvk vulkan aaudio log android m z)
target_link_options(bioshockremastered PRIVATE "-Wl,-z,max-page-size=16384")
set_target_properties(bioshockremastered PROPERTIES LINKER_LANGUAGE CXX)

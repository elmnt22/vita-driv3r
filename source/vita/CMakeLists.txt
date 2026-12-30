# SPDX-License-Identifier: GPL-3.0-only - Copyright (c) 2026 @tbgports; see LICENSE_SCOPE.md
# Driv3r (PC, EU v1.0) - the PS Vita build: the same lifted C as the Windows
# host, on pcrecomp's win32hle, d3d9gl on vitaGL, and src/dx on SceAudio/SceCtrl.
#   python run_lift.py --all      # -> src/recomp/gen/ (once, shared with the PC build)
#   vita\build.cmd                # vitasdk + CMake + Ninja -> build-vita/driv3r.vpk
# The VPK holds the program and its LiveArea only; the game's files are the
# user's own, copied to ux0:data/driv3r.
cmake_minimum_required(VERSION 3.20)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(NOT DEFINED ENV{VITASDK})
    message(FATAL_ERROR "set VITASDK to the vitasdk folder")
  endif()
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()
project(driv3r_vita C ASM)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Driv3r")
set(VITA_TITLEID "DRVR00003")
set(VITA_VERSION "00.10")
# the extended memory budget: code (~70 MB), the guest arena, vitaGL's pools
set(VITA_MKSFOEX_FLAGS "${VITA_MKSFOEX_FLAGS} -d ATTRIBUTE2=12")

set(ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")
set(PCRECOMP "${ROOT}/../pcrecomp" CACHE PATH "pcrecomp checkout")
set(HLE "${PCRECOMP}/runtime/win32hle")
set(HLE_ARENA "0x0C400000u" CACHE STRING "guest arena bytes (VAs 0..HLE_ARENA-1)")
set(GEN_DIR "${ROOT}/src/recomp/gen" CACHE PATH "the lifted code (another lift for an A/B build)")
file(GLOB GEN_SOURCES CONFIGURE_DEPENDS "${GEN_DIR}/*.c")
if(NOT GEN_SOURCES)
  message(FATAL_ERROR "src/recomp/gen is empty -- run run_lift.py --all first")
endif()

# kubridge's exception API (the crash handler, src/runtime/vita_crash.c) through a
# weak stub: without kubridge.skprx the eboot still loads and the calls fail
set(KUB_STUB ${CMAKE_CURRENT_BINARY_DIR}/kubridge_stub)
set(KUB_FUNCS kuKernelRegisterExceptionHandler kuKernelReleaseExceptionHandler
              kuKernelRegisterAbortHandler kuKernelReleaseAbortHandler)
set(KUB_SOURCES)
foreach(f ${KUB_FUNCS})
  list(APPEND KUB_SOURCES ${KUB_STUB}/kubridge_kubridge_${f}.S)
endforeach()
add_custom_command(OUTPUT ${KUB_SOURCES}
  COMMAND "$ENV{VITASDK}/bin/vita-libs-gen" "${CMAKE_CURRENT_SOURCE_DIR}/kubridge/kubridge_nids.yml" "${KUB_STUB}"
  DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/kubridge/kubridge_nids.yml
  COMMENT "Generating the weak kubridge stub" VERBATIM)
set_source_files_properties(${KUB_SOURCES} PROPERTIES GENERATED TRUE
  COMPILE_OPTIONS "-Wa,--defsym,GEN_WEAK_EXPORTS=1")

add_executable(driv3r
  ${ROOT}/src/runtime/vita_main.c
  ${ROOT}/src/runtime/vita_crash.c
  ${ROOT}/src/runtime/vita_splash.c ${ROOT}/src/runtime/vita_pictures.S
  ${KUB_SOURCES}
  ${ROOT}/src/runtime/hle.c
  ${ROOT}/src/runtime/widescreen.c
  ${ROOT}/src/runtime/guest_com.c ${ROOT}/src/runtime/fx.c ${ROOT}/src/runtime/render.c ${ROOT}/src/runtime/rthread.c ${ROOT}/src/runtime/front_thread.c ${ROOT}/src/runtime/tick_native.c ${ROOT}/src/runtime/tick_stream.c ${ROOT}/src/runtime/tick_text.c ${ROOT}/src/runtime/tick_event.c ${ROOT}/src/runtime/tick_small.c ${ROOT}/src/runtime/tick_collide.c ${ROOT}/src/runtime/tick_shape.c ${ROOT}/src/runtime/tick_people.c ${ROOT}/src/runtime/tick_logic.c ${ROOT}/src/runtime/tick_sound.c ${ROOT}/src/runtime/tick_quads.c ${ROOT}/src/runtime/tick_things.c ${ROOT}/src/runtime/tick_sweep.c ${ROOT}/src/runtime/tick_tyres.c ${ROOT}/src/runtime/tick_contact.c ${ROOT}/src/runtime/tick_rays.c ${ROOT}/src/runtime/tick_ground.c ${ROOT}/src/runtime/tick_probe.c ${ROOT}/src/runtime/tick_boat.c ${ROOT}/src/runtime/tick_feel.c ${ROOT}/src/runtime/tick_step.c ${ROOT}/src/runtime/tick_carlook.c ${ROOT}/src/runtime/tick_near.c ${ROOT}/src/runtime/tick_person.c ${ROOT}/src/runtime/tick_maths.c ${ROOT}/src/runtime/tick_anim.c ${ROOT}/src/runtime/tick_cars.c ${ROOT}/src/runtime/tick_boxes.c ${ROOT}/src/runtime/tick_spray.c ${ROOT}/src/runtime/frame_trace.c ${ROOT}/src/runtime/name_entry.c ${ROOT}/src/runtime/menu_pad.c
  ${ROOT}/src/runtime/pad_preset.c
  ${ROOT}/src/dx/dsound8.c ${ROOT}/src/dx/dinput8.c ${ROOT}/src/dx/dx_vita.c
  ${ROOT}/src/d3d9gl/d3d9gl_obj.c ${ROOT}/src/d3d9gl/d3d9gl_dev.c ${ROOT}/src/d3d9gl/draw_capture.c
  ${ROOT}/src/d3d9gl/ff.c ${ROOT}/src/d3d9gl/shader.c ${ROOT}/src/d3d9gl/gl_vita.c ${ROOT}/src/d3d9gl/glq.c
  ${HLE}/host_lite.c ${HLE}/guest_mem.c ${HLE}/hle_path.c ${HLE}/pe_loader.c
  ${HLE}/kernel32.c ${HLE}/kernel32_ext.c ${HLE}/kernel32_crt.c ${HLE}/module.c
  ${HLE}/user32.c ${HLE}/advapi32.c ${HLE}/ole32.c ${HLE}/storage.c ${HLE}/bink.c
  ${GEN_SOURCES}
)
# the logo, the error screens and the notice, built in with .incbin
set(IMG ${CMAKE_CURRENT_SOURCE_DIR}/../../img)
file(GLOB ERROR_SCREENS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/error_screens/*.png)
set_source_files_properties(${ROOT}/src/runtime/vita_pictures.S PROPERTIES
  COMPILE_OPTIONS "-I${IMG};-I${CMAKE_CURRENT_SOURCE_DIR}"
  OBJECT_DEPENDS "${IMG}/splashlogo.png;${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt;${ERROR_SCREENS}")
target_include_directories(driv3r PRIVATE
  ${ROOT}/src/runtime ${ROOT}/src/dx ${GEN_DIR} ${HLE} ${PCRECOMP}/runtime/recomp32)
target_compile_definitions(driv3r PRIVATE
  RECOMP_RETADDR=0u RECOMP_LOCAL_REGS RECOMP_LOOKUP_INLINE RECOMP_MEM_BASE_FN HLE_ARENA=${HLE_ARENA} HLE_THREAD_STACK=0x200000)
# guest memory not volatile (values stay in registers across accesses) and the
# x87 stack as a pointer into a window (a push or pop no longer shifts all eight
# slots and their shadows): -13% of the lifted code's time in the sim; the
# guest registers and flags in one struct (one base address, not a movw/movt
# pair per global): -7% more (run 52 on the Vita: -35% in all); the guest
# memory's base a const variable, not a call at every function's entry
option(DRV_FAST_GUEST "RECOMP_MEM_PLAIN, RECOMP_FP_PTR, RECOMP_CPU_STRUCT and RECOMP_MEM_BASE_RO" ON)
if(DRV_FAST_GUEST)
  target_compile_definitions(driv3r PRIVATE RECOMP_MEM_PLAIN RECOMP_FP_PTR RECOMP_CPU_STRUCT RECOMP_MEM_BASE_RO)
  # each guest thread its own machine state through TPIDRURO, so the render can
  # run on a core of its own; the lock no longer copies registers at a handoff
  option(DRV_CPU_TLS "RECOMP_CPU_TLS: per-thread guest state" ON)
  if(DRV_CPU_TLS)
    target_compile_definitions(driv3r PRIVATE RECOMP_CPU_TLS)
  endif()
endif()
# Keep per-call tracing out of normal builds. Enable explicitly for profiling;
# even when its sampler is disabled, this adds stores to every lifted call.
option(DRV_PROFILE_BUILD "call chains and coverage for DRV_PROFILE runs (a few stores a call)" OFF)
if(DRV_PROFILE_BUILD)
  # DRV_PROFILE: [iprof] call chains, hot.txt coverage
  target_compile_definitions(driv3r PRIVATE RECOMP_SHADOW_STACK RECOMP_TOUCH)
else()
  # nor the ring of the last indirect calls (crash reports) and their count
  target_compile_definitions(driv3r PRIVATE RECOMP_NO_ICALL_TRACE)
endif()
# the Vita's Cortex-A9 with NEON, Thumb-2 for code density (the lifted code is ~70 MB)
set(VITA_CPU -mcpu=cortex-a9 -mthumb -mfpu=neon -mfloat-abi=hard)
target_compile_options(driv3r PRIVATE ${VITA_CPU} -O2 -fno-strict-aliasing)
# one section per function: a hot-first --section-ordering-file (DRV_ORDER) packs
# the code the game runs each frame together, for the I-cache and TLB
# no loop-to-memmove: the x87 stack shift in every fp_push/fp_pop (8 doubles
# and their int64 shadows) became two memmove calls through a long-branch
# veneer each (44 in the 75-line sub_0043D9D0); inline it is a few ld/st.
# No SLP vectorising: GCC 15 at -O2 copied the registers and flags between the
# globals and the locals through the stack and NEON (vldr/vst1) in every body
# GEN_EXTRA="-marm;..." (a list): more options for the lifted code only, for A/B builds
set(GEN_EXTRA "" CACHE STRING "extra compile options for the lifted code")
set_source_files_properties(${GEN_SOURCES} PROPERTIES COMPILE_OPTIONS "-w;-ffunction-sections;-fno-tree-loop-distribute-patterns;-fno-tree-slp-vectorize;-include;${ROOT}/src/runtime/gen_copy.h;${GEN_EXTRA}")
# the movies (Bink 1) through a minimal ffmpeg: the bink demuxer and decoders
# only, built with int-sized enums (vitasdk's default is short), as bink.c is
set(FFMPEG "${ROOT}/../work/deps/ffmpeg-vita" CACHE PATH "Bink-only ffmpeg for the Vita")
set_source_files_properties(${HLE}/bink.c PROPERTIES
  COMPILE_OPTIONS "-fno-short-enums;-I${FFMPEG}/include" COMPILE_DEFINITIONS HLE_WITH_FFMPEG)
# all of libpthread: libgcc decides whether threads exist from a weak
# pthread_cancel, and with it unresolved, emulated __thread variables are one
# copy shared by every thread (win32hle's machine lock is per thread)
target_link_options(driv3r PRIVATE ${VITA_CPU} -Wl,-q -Wl,--whole-archive -lpthread -Wl,--no-whole-archive)
target_link_options(driv3r PRIVATE -Wl,--no-enum-size-warning)
# DRV_ORDER=file: hot functions first (tools/vita_order.py from DRV_PROFILE runs)
set(DRV_ORDER "" CACHE FILEPATH "--section-ordering-file for the lifted code, or empty")
if(DRV_ORDER)
  # relative to the build folder: the space in "Driv3r Vita" would split the option
  file(RELATIVE_PATH DRV_ORDER_REL "${CMAKE_CURRENT_BINARY_DIR}" "${DRV_ORDER}")
  target_link_options(driv3r PRIVATE "-Wl,--section-ordering-file=${DRV_ORDER_REL}")
  set_property(TARGET driv3r APPEND PROPERTY LINK_DEPENDS "${DRV_ORDER}")
endif()
# vitaGL upstream cdbba42 with packed vertex streams fixed (attribute offsets
# past 64 KB into a buffer wrapped; see the copy's git diff), as UG2 does;
# VITAGL_LIB=vitaGL links the installed one
set(VITAGL_LIB "${ROOT}/../vitaGL/libvitaGL.a" CACHE STRING "vitaGL to link")
# and its header, whose enums differ from the installed one (VGL_TYPE_COLOR
# moved), for the files that call vitaGL only: the lifted code does not
set(VITAGL_INCLUDE "${ROOT}/../vitaGL/source" CACHE STRING "vitaGL.h to compile against")
set_property(SOURCE ${ROOT}/src/d3d9gl/d3d9gl_obj.c ${ROOT}/src/d3d9gl/d3d9gl_dev.c ${ROOT}/src/d3d9gl/draw_capture.c
  ${ROOT}/src/d3d9gl/ff.c ${ROOT}/src/d3d9gl/shader.c ${ROOT}/src/d3d9gl/gl_vita.c ${ROOT}/src/d3d9gl/glq.c ${ROOT}/src/runtime/vita_main.c ${ROOT}/src/runtime/fx.c
  APPEND PROPERTY COMPILE_OPTIONS "-I${VITAGL_INCLUDE}")
target_link_libraries(driv3r PRIVATE
  ${FFMPEG}/lib/libavformat.a ${FFMPEG}/lib/libavcodec.a ${FFMPEG}/lib/libswresample.a ${FFMPEG}/lib/libavutil.a
  ${VITAGL_LIB} vitashark SceShaccCg_stub SceShaccCgExt mathneon taihen_stub
  SceGxm_stub SceDisplay_stub SceCtrl_stub SceTouch_stub SceAudio_stub SceAppUtil_stub
  ScePower_stub SceSysmodule_stub SceKernelDmacMgr_stub SceIme_stub SceCommonDialog_stub
  SceAppMgr_stub SceRazorCapture_stub_weak stdc++ pthread z m c)   # vitaGL's shader compiler is C++

vita_create_self(eboot.bin driv3r UNSAFE)
# vita.cmake's vita_create_vpk joins its paths into one unquoted string, which
# splits at the space in "Driv3r Vita", so the two steps are spelled out here
set(SCE_SYS ${CMAKE_CURRENT_SOURCE_DIR}/sce_sys)
set(VPK_FILES icon0.png pic0.png livearea/contents/bg.png livearea/contents/startup.png
              livearea/contents/template.xml)
set(VPK_ARGS)
set(VPK_DEPS)
# the author's notice about the logo and the LiveArea pictures; also in the program
list(APPEND VPK_ARGS -a "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt=NOTICE.txt")
list(APPEND VPK_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/NOTICE.txt")
foreach(f ${VPK_FILES})
  list(APPEND VPK_ARGS -a "${SCE_SYS}/${f}=sce_sys/${f}")
  list(APPEND VPK_DEPS "${SCE_SYS}/${f}")
endforeach()
# the program list the boot prepares (d3d9gl_dev.c gl9_prep_programs): app0:shaders,
# recorded by runs of the sim or the Vita (ux0:data/driv3r_cache pairs.txt + src/)
file(GLOB_RECURSE SHIP_SHADERS CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/shaders
     ${CMAKE_CURRENT_SOURCE_DIR}/shaders/*)
foreach(f ${SHIP_SHADERS})
  list(APPEND VPK_ARGS -a "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${f}=shaders/${f}")
  list(APPEND VPK_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${f}")
endforeach()
set(SFO ${CMAKE_CURRENT_BINARY_DIR}/param.sfo)
separate_arguments(MKSFOEX_FLAGS UNIX_COMMAND "${VITA_MKSFOEX_FLAGS}")
add_custom_command(OUTPUT ${SFO}
  COMMAND ${VITA_MKSFOEX} ${MKSFOEX_FLAGS} -s APP_VER=${VITA_VERSION} -s TITLE_ID=${VITA_TITLEID}
          ${VITA_APP_NAME} ${SFO}
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/eboot.bin
  COMMENT "Generating param.sfo" VERBATIM)
add_custom_command(OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/driv3r.vpk
  COMMAND ${VITA_PACK_VPK} ${VPK_ARGS} -s ${SFO} -b ${CMAKE_CURRENT_BINARY_DIR}/eboot.bin
          ${CMAKE_CURRENT_BINARY_DIR}/driv3r.vpk
  DEPENDS ${SFO} ${VPK_DEPS}
  COMMENT "Building driv3r.vpk" VERBATIM)
add_custom_target(driv3r_vpk ALL DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/driv3r.vpk)

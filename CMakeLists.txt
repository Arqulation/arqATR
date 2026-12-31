cmake_minimum_required(VERSION 3.13)
project(arqATR C)

# A Mac builds for the other kind of Mac too: the processor asked for, not this one's (one at a time)
if(APPLE AND CMAKE_OSX_ARCHITECTURES)
	set(CMAKE_SYSTEM_PROCESSOR ${CMAKE_OSX_ARCHITECTURES})
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
if(NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_compile_options(-Wall -Wextra -Wno-unused-parameter)

# Arqulators, from the arqulators submodule (git submodule update --init): the CRC-32 and MD5, libretro.h,
# the libretro core's options and files, and retrorun, which runs any libretro core headless, for the
# comparisons with the reference emulators.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/CMakeLists.txt)
	message(FATAL_ERROR "arqATR builds with the arqulators submodule: git submodule update --init")
endif()
set(ARQULATORS_TOOLS ON)
add_subdirectory(arqulators)

# The emulator: what the consoles share, then each console from its own folder. A console's
# sources are every .c file in its folder, so adding a file there needs no change here.
file(GLOB A26_SOURCES CONFIGURE_DEPENDS src/a26/*.c)
file(GLOB A8_SOURCES CONFIGURE_DEPENDS src/a8/*.c)
file(GLOB A78_SOURCES CONFIGURE_DEPENDS src/a78/*.c)
file(GLOB LYNX_SOURCES CONFIGURE_DEPENDS src/lynx/*.c)
file(GLOB COMMON_SOURCES CONFIGURE_DEPENDS src/common/*.c)
# The 6502 recompiler, for Balanced and Fast, where there is a backend for the host
option(ARQ_ATR_JIT "Build the 6502 recompiler, where there is a backend for the CPU" ON)
option(ARQ_ATR_BLOCKS "Without the recompiler, run its blocks as prepared operations" ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
	set(JIT_BACKEND src/cpu/x64/backend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
	set(JIT_BACKEND src/cpu/a64/backend.c)
endif()
if(ARQ_ATR_JIT AND JIT_BACKEND)
	set(CPU_SOURCES src/cpu/jit.c src/cpu/trace.c ${JIT_BACKEND})
elseif(ARQ_ATR_BLOCKS)
	set(CPU_SOURCES src/cpu/jit.c src/cpu/trace.c src/cpu/ops/backend.c)
	set_source_files_properties(src/cpu/jit.c PROPERTIES COMPILE_DEFINITIONS JIT_OPS)
	if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
		# Each operation keeps a jump of its own to the next
		set_source_files_properties(src/cpu/ops/backend.c PROPERTIES COMPILE_OPTIONS "-fno-gcse;-fno-crossjumping")
	endif()
else()
	set(CPU_SOURCES src/cpu/nojit.c)
endif()
add_library(arq_atr STATIC src/atr.c ${CPU_SOURCES} ${COMMON_SOURCES} ${A26_SOURCES} ${A8_SOURCES} ${A78_SOURCES} ${LYNX_SOURCES})
target_include_directories(arq_atr PUBLIC src)
target_link_libraries(arq_atr PUBLIC m arqulators-common PRIVATE arqulators-emit)
target_compile_options(arq_atr PRIVATE -O3)

# A separate gprof-instrumented core and runner for finding CPU hot paths. Keep profiling hooks
# out of the normal library used by libretro and the standalone app.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND UNIX)
	add_library(arq_atr_profiled STATIC src/atr.c ${CPU_SOURCES} ${COMMON_SOURCES} ${A26_SOURCES} ${A8_SOURCES} ${A78_SOURCES} ${LYNX_SOURCES})
	target_include_directories(arq_atr_profiled PUBLIC src)
	target_link_libraries(arq_atr_profiled PUBLIC m arqulators-common PRIVATE arqulators-emit)
	target_compile_options(arq_atr_profiled PRIVATE -O2 -g -pg -fno-omit-frame-pointer)
	target_link_options(arq_atr_profiled INTERFACE -pg)
endif()

# atrrun, the headless runner the checks use
add_executable(atrrun tools/atrrun.c)
target_link_libraries(atrrun arq_atr)

if(TARGET arq_atr_profiled)
	add_executable(atrrun-profiled tools/atrrun.c)
	target_link_libraries(atrrun-profiled arq_atr_profiled)
	target_compile_options(atrrun-profiled PRIVATE -O2 -g -pg -fno-omit-frame-pointer)
	target_link_options(atrrun-profiled PRIVATE -pg)
endif()

# The 6502 alone against Tom Harte's SingleStepTests (tests/README.md says where they come from)
add_executable(sst tests/sst.c)
target_include_directories(sst PRIVATE src)
target_compile_options(sst PRIVATE -Wno-unused-function)

# Random programs in blocks and on the interpreter, side by side (tests/README.md)
add_executable(cputest tests/cputest.c)
target_link_libraries(cputest arq_atr)
target_compile_options(cputest PRIVATE -Wno-unused-function)

# The libretro core, with Arqulators' libretro pieces
add_library(arq_atr_libretro SHARED libretro/libretro.c)
target_link_libraries(arq_atr_libretro arq_atr arqulators-libretro)
set_target_properties(arq_atr_libretro PROPERTIES PREFIX "" C_VISIBILITY_PRESET hidden)
if(APPLE)
	# Apple's linker has no version script; it exports by name and refuses undefined names by itself
	target_link_options(arq_atr_libretro PRIVATE -Wl,-exported_symbol,_retro_*)
else()
	target_link_options(arq_atr_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# arq_atr, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by app.cmake
option(ARQ_ATR_APP "Build arq_atr, the standalone SDL2 app" OFF)
if(ARQ_ATR_APP)
	arqulators_app(arq_atr-app DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES libretro/libretro.c app/hooks.c INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_atr arqulators-libretro)
endif()

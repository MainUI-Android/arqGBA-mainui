cmake_minimum_required(VERSION 3.13)
project(arqGBA C)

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
# The core's 32-bit clocks wrap and are compared by subtracting, which needs signed overflow to wrap:
# GCC 16 otherwise drops those comparisons and games hang 128 seconds in (ratherDashing's 3DS port).
add_compile_options(-fwrapv)
# Android: libraries aligned for 16 KB memory pages, which Android 15 devices with them need to load
# them; they load on 4 KB devices as before.
if(ANDROID)
	add_link_options(-Wl,-z,max-page-size=16384)
	# Thread-local variables are emulated on Android before 10 (API 29), which has no native ones. The
	# core library's link-time optimisation compiles in the linker, which the compiler driver only
	# tells to emulate them when it links with -flto, so it's told here.
	add_link_options(-Wl,-plugin-opt=-emulated-tls)
endif()

# Arqulators, from the arqulators submodule (git submodule update --init): arqGB (the Game Boy core), the code
# generators, the CRC-32, the libretro core's helpers and RetroArch's archive reading, and the app.
if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/arqulators/CMakeLists.txt)
	message(FATAL_ERROR "arqGBA builds with the arqulators submodule: git submodule update --init")
endif()
add_subdirectory(arqulators)

set(CORE_SOURCES
	src/bios-image.c
	src/bus.c
	src/cheats.c
	src/gba.c
	src/memory.c
	src/state.c
	src/timing.c
	src/audio/audio.c
	src/audio/audio-thread.c
	src/audio/psg.c
	src/cart/actionreplay.c
	src/cart/fcd.c
	src/cart/cart.c
	src/cart/ereader.c
	src/cart/gpio.c
	src/cart/overrides.c
	src/cart/savedata.c
	src/cpu/arm.c
	src/cpu/decode.c
	src/cpu/step.c
	src/cpu/lean.c
	src/io/dma.c
	src/io/io.c
	src/io/rfu.c
	src/io/sio.c
	src/io/timer.c
	src/video/render-thread.c
	src/video/render.c
	src/video/video.c
)

option(ARQ_GBA_JIT "Build the recompiler and the block interpreter" ON)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
	list(APPEND CORE_SOURCES src/video/render-x86.c)
	set(BACKEND src/cpu/x64/backend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
	list(APPEND CORE_SOURCES src/video/render-neon.c)
	set(BACKEND src/cpu/a64/backend.c)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
	list(APPEND CORE_SOURCES src/video/render-neon.c)
	set(BACKEND src/cpu/a32/backend.c)
	# C as Thumb-2: about a tenth smaller, so more of it stays in a small in-order core's instruction
	# cache. Races in two games with busy interrupt handlers ran 4% and 7% faster on an RG353M's
	# Cortex-A55 in 32-bit. Compiled code stays ARM. ARMv6 (the 3DS) has only the first Thumb, which
	# would be slower, so it is left as it is.
	include(CheckCSourceCompiles)
	check_c_source_compiles("#if !defined(__ARM_ARCH) || __ARM_ARCH < 7 || __ARM_ARCH_PROFILE == 'M'
#error not ARMv7-A or later
#endif
int main(void) { return 0; }" ARQ_GBA_THUMB2)
	if(ARQ_GBA_THUMB2)
		add_compile_options($<$<COMPILE_LANGUAGE:C>:-mthumb>)
	endif()
endif()
if(ARQ_GBA_JIT)
	list(APPEND CORE_SOURCES src/cpu/jit.c src/cpu/ops/backend.c ${BACKEND})
	if(NOT BACKEND)
		message(STATUS "No recompiler for this CPU: the block interpreter runs games")
		add_compile_definitions(ARQ_GBA_NO_NATIVE)
	endif()
else()
	message(STATUS "No recompiler or block interpreter: every instruction runs on the exact CPU")
	list(APPEND CORE_SOURCES src/cpu/nojit.c)
endif()

add_library(arq_gba STATIC ${CORE_SOURCES})
find_package(Threads REQUIRED)
target_link_libraries(arq_gba PUBLIC Threads::Threads arqulators-arm PRIVATE arqulators-emit arqulators-common)
# Whatever a distribution's toolchain asks for, the core needs the loop vectorizer
target_compile_options(arq_gba PRIVATE -O3)
# The core is small: let the compiler inline across its files
include(CheckIPOSupported)
check_ipo_supported(RESULT ipo)
if(ipo)
	set_property(TARGET arq_gba PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
	# By itself: its size changes how the rest is inlined, which costs the recompiler's slow accesses.
	set(OPS_FLAGS -fno-lto)
endif()
# Clang takes minutes to copy every operation's jump to the next into the operations before it, and
# the copies are no faster.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
	list(APPEND OPS_FLAGS -mllvm -tail-dup-indirect-size=0)
endif()
set_source_files_properties(src/cpu/ops/backend.c PROPERTIES COMPILE_OPTIONS "${OPS_FLAGS}")
target_include_directories(arq_gba PUBLIC src)

# arqGB, the Game Boy and Game Boy Color, is Arqulators' (arqulators-gb)

# arqGB's SIMD drawing against its plain loop
add_executable(gbsimd EXCLUDE_FROM_ALL tests/gbsimd.c)
target_link_libraries(gbsimd arqulators-gb)

# Runs a Game Boy test ROM and reports what it says
add_executable(gbrun EXCLUDE_FROM_ALL tests/gbrun.c)
target_link_libraries(gbrun arqulators-gb)
# Compares arqGB's pictures with another core's, run as a black box through libretro
add_executable(gbcmp EXCLUDE_FROM_ALL tests/gbcmp.c)
target_link_libraries(gbcmp arqulators-gb ${CMAKE_DL_LIBS} m)

# The table-driven CPU against the exact one, an instruction at a time
add_executable(leancmp EXCLUDE_FROM_ALL tests/leancmp.c)
target_link_libraries(leancmp arq_gba m pthread ZLIB::ZLIB)

# The recompiler, the block interpreter and the interpreter against each other, a frame at a time
add_executable(corecmp EXCLUDE_FROM_ALL tests/corecmp.c)
target_link_libraries(corecmp arq_gba m pthread ZLIB::ZLIB)
# and on random programs, against the interpreter: the recompiler, or with ARQ_GBA_OPS set the block
# interpreter
add_executable(corefuzz EXCLUDE_FROM_ALL tests/cpufuzz.c tests/oracle-arq_gba.c tests/oracle-interpreter.c)
target_link_libraries(corefuzz arq_gba m pthread ZLIB::ZLIB)

# Loading a state keeps the code compiled from RAM, but that of the words the state holds differently
if(ARQ_GBA_JIT AND BACKEND)
	add_executable(statecode EXCLUDE_FROM_ALL tests/statecode.c)
	target_link_libraries(statecode arq_gba m pthread ZLIB::ZLIB)
endif()

# The cycle on which the BIOS starts the game, against the reference's
add_executable(bioshandoff EXCLUDE_FROM_ALL tests/bioshandoff.c)
target_link_libraries(bioshandoff arq_gba m pthread ZLIB::ZLIB)

# A state holds none of the sound handed to the frontend already
add_executable(statesound EXCLUDE_FROM_ALL tests/statesound.c)
target_link_libraries(statesound arq_gba m pthread ZLIB::ZLIB)

# Differential tests against mGBA: -DMGBA_DIR=<mGBA source tree> -DMGBA_LIB=<libmgba.a built with -DCOLOR_16_BIT>,
# from a tree with tests/mgba-oracle.patch applied (flash saves complete instantly, as in arqGBA)
if(MGBA_DIR AND MGBA_LIB)
	add_library(oracle-mgba STATIC tests/oracle-mgba.c)
	target_include_directories(oracle-mgba PRIVATE ${MGBA_DIR}/include ${MGBA_DIR}/src ${MGBA_BUILD_INCLUDE})
	# Must match how libmgba was built, or its structures won't line up
	target_compile_definitions(oracle-mgba PRIVATE BUILD_STATIC ENABLE_DIRECTORIES ENABLE_VFS ENABLE_VFS_FD
		HAVE_LOCALTIME_R HAVE_STRDUP HAVE_STRLCPY HAVE_STRNDUP M_CORE_GB M_CORE_GBA USE_PTHREADS _GNU_SOURCE COLOR_16_BIT)
	add_executable(cpufuzz tests/cpufuzz.c tests/oracle-arq_gba.c)
	target_link_libraries(cpufuzz arq_gba oracle-mgba ${MGBA_LIB} m pthread ZLIB::ZLIB)

	add_library(game-mgba STATIC tests/game-mgba.c)
	target_include_directories(game-mgba PRIVATE ${MGBA_DIR}/include ${MGBA_DIR}/src ${MGBA_BUILD_INCLUDE})
	target_compile_definitions(game-mgba PRIVATE BUILD_STATIC ENABLE_DIRECTORIES ENABLE_VFS ENABLE_VFS_FD
		HAVE_LOCALTIME_R HAVE_STRDUP HAVE_STRLCPY HAVE_STRNDUP M_CORE_GB M_CORE_GBA USE_PTHREADS _GNU_SOURCE COLOR_16_BIT)
	add_executable(gamecmp tests/gamecmp.c tests/game-arq_gba.c tests/game-ref.c tests/ref.c tests/mgba-state.c)
	target_link_libraries(gamecmp arq_gba game-mgba ${MGBA_LIB} m pthread ZLIB::ZLIB)
	add_executable(bench tests/bench.c tests/game-arq_gba.c tests/game-ref.c tests/ref.c tests/mgba-state.c)
	target_link_libraries(bench arq_gba game-mgba ${MGBA_LIB} m pthread ZLIB::ZLIB)
endif()

# The libretro core, with Arqulators' soft patches and worker threads (arqulators-libretro), and RetroArch's
# archive reading (arqulators-archive) for player 2's game in a .zip or .7z.
set(LIBRETRO_SOURCES libretro/libretro.c libretro/clock.c libretro/lcd.c libretro/options.c libretro/saves.c libretro/dolphin.c libretro/link.c libretro/games.c libretro/cht.c libretro/gbacheats.c libretro/savefiles.c libretro/dmg07.c libretro/ereader.c libretro/printer.c libretro/printout.c libretro/gb-arq_gb.c
	libretro/megaduck/laptop.c libretro/megaduck/megaduck_laptop.c libretro/megaduck/megaduck_laptop_init.c libretro/megaduck/megaduck_laptop_keyboard.c
	libretro/megaduck/megaduck_laptop_printer.c libretro/megaduck/megaduck_laptop_rtc.c libretro/megaduck/megaduck_laptop_speech.c
	libretro/megaduck/megaduck_laptop_buffer_receive.c libretro/megaduck/megaduck_laptop_buffer_send.c)
add_library(arq_gba_libretro SHARED ${LIBRETRO_SOURCES})
# RetroArch for Android lists cores by the _android ending.
if(ANDROID)
	set_target_properties(arq_gba_libretro PROPERTIES OUTPUT_NAME arq_gba_libretro_android)
endif()
target_link_libraries(arq_gba_libretro arq_gba arqulators-gb arqulators-libretro arqulators-archive m ZLIB::ZLIB)
# A toolchain file may leave C++ without an optimisation level
target_compile_options(arq_gba_libretro PRIVATE -O2)
set_target_properties(arq_gba_libretro PROPERTIES PREFIX "")
if(APPLE)
	# macOS ld64 uses *.exp files instead of GNU version scripts
	target_link_options(arq_gba_libretro PRIVATE -Wl,-exported_symbols_list,${CMAKE_CURRENT_SOURCE_DIR}/libretro/link.exp)
else()
	target_link_options(arq_gba_libretro PRIVATE -Wl,--version-script=${ARQULATORS_LINK_SCRIPT} -Wl,--no-undefined)
endif()

# Generated ROM/patch fixtures exercise the public loading API, including in-memory frontends.
if(UNIX AND NOT ANDROID)
	add_executable(patchload EXCLUDE_FROM_ALL tests/patchload.c)
	target_include_directories(patchload PRIVATE libretro)
	target_link_libraries(patchload arq_gba_libretro ZLIB::ZLIB)
	# Trigger fast-forward modes, shared L3 toggle ownership and linked control labels.
	add_executable(fastforward EXCLUDE_FROM_ALL tests/fastforward.c)
	target_include_directories(fastforward PRIVATE libretro)
	target_link_libraries(fastforward arq_gba_libretro)
endif()

# arq_gba, the standalone app: Arqulators' (arqulators/app) with the core linked in, named by
# app.cmake, with the Game Boy screens' LCD effects and netplay rules from app/.
option(ARQ_GBA_SDL "Build arq_gba, the standalone SDL2 app" OFF)
if(ARQ_GBA_SDL)
	file(GLOB HOOK_SOURCES app/*.c)
	arqulators_app(arq_gba-sdl DESCRIPTOR ${CMAKE_CURRENT_SOURCE_DIR}/app.cmake
		SOURCES ${LIBRETRO_SOURCES} ${HOOK_SOURCES} INCLUDES ${CMAKE_CURRENT_SOURCE_DIR}/libretro
		LIBS arq_gba arqulators-gb arqulators-libretro)
endif()

# gbsync: arqGB against SameBoy, an instruction at a time: -DSAMEBOY_DIR=<SameBoy source tree>
if(SAMEBOY_DIR)
	file(GLOB SAMEBOY_SOURCES ${SAMEBOY_DIR}/Core/*.c)
	add_library(sameboy-oracle STATIC EXCLUDE_FROM_ALL ${SAMEBOY_SOURCES} tests/gbsync-sameboy.c)
	target_include_directories(sameboy-oracle PRIVATE ${SAMEBOY_DIR})
	target_compile_definitions(sameboy-oracle PRIVATE GB_INTERNAL _GNU_SOURCE GB_VERSION="1.0.4")
	target_compile_options(sameboy-oracle PRIVATE -w)
	add_executable(gbsync EXCLUDE_FROM_ALL tests/gbsync.c)
	target_link_libraries(gbsync arqulators-gb sameboy-oracle m)
endif()

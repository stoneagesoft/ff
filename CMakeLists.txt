cmake_minimum_required(VERSION 3.10.2)

project(ff
    VERSION 1.0.0
    LANGUAGES C CXX)

# ff builds on its own or as a subproject of a host's build:
#   set(FF_32BIT ON CACHE BOOL "" FORCE)    # options, before the call
#   add_subdirectory(path/to/ff)
#   target_link_libraries(host PRIVATE ff::ff)
# As a subproject it leaves the host's build type alone and adds no
# install rules (FF_INSTALL is OFF); every path is ff's own
# (PROJECT_SOURCE_DIR), not the host's top-level CMAKE_SOURCE_DIR.
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(FF_TOP_LEVEL ON)
else()
    set(FF_TOP_LEVEL OFF)
endif()
option(FF_INSTALL "Generate the install rules, the CMake package and pkg-config files." ${FF_TOP_LEVEL})

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_INCLUDE_CURRENT_DIR_IN_INTERFACE ON)

# Build helpers (private; never installed). Drives compile flags,
# OS detection (FF_OS_*), and the file-glob / resource-compile macros
# used below.
include("${PROJECT_SOURCE_DIR}/cmake/ff-helpers.cmake")

# Cell width. The default build is 64-bit; FF_32BIT selects 32-bit cells
# and single-precision reals, for 32-bit targets such as microcontrollers.
# The public API is the same either way: it exchanges int64_t and double.
option(FF_32BIT "32-bit cells and single-precision reals." OFF)
if(FF_32BIT)
    add_compile_definitions(FF_32BIT=1)
endif()

# Slab size of the transient string arena, in bytes. Each slab counts
# against ff_platform::mem_limit, so a host short of memory sets a smaller
# one; empty keeps the default, FF_PAD_INIT_SIZE in src/ff_config_p.h
# (32 KiB).
set(FF_PAD_INIT_SIZE "" CACHE STRING "Bytes per transient-string slab; empty keeps the default (32 KiB).")
if(FF_PAD_INIT_SIZE)
    add_compile_definitions(FF_PAD_INIT_SIZE=${FF_PAD_INIT_SIZE})
endif()

# Slab size of the word-storage arena, in bytes. Each slab counts against
# ff_platform::mem_limit, and the first definition opens one, so a host
# short of memory sets a smaller one; empty keeps the default,
# FF_DICT_ARENA_SLAB in src/ff_config_p.h (64 KiB).
set(FF_DICT_ARENA_SLAB "" CACHE STRING "Bytes per word-storage slab; empty keeps the default (64 KiB).")
if(FF_DICT_ARENA_SLAB)
    add_compile_definitions(FF_DICT_ARENA_SLAB=${FF_DICT_ARENA_SLAB})
endif()

# How many evaluations can be in progress at once: the host's ff_eval()
# or ff_load() and every `evaluate` and `load` inside it. Each is a C
# call on the host's stack, so a host on a small stack sets a smaller
# one; empty keeps the default, FF_EVAL_DEPTH in src/ff_config_p.h (256).
set(FF_EVAL_DEPTH "" CACHE STRING "Evaluations in progress at once; empty keeps the default (256).")
if(FF_EVAL_DEPTH)
    add_compile_definitions(FF_EVAL_DEPTH=${FF_EVAL_DEPTH})
endif()

# Memory-safety mode. When ON, every word that takes an address, a
# string, an xt or a file stream (`@`, `!`, `type`, `s!`, `find`,
# `execute`, `>name`, `fgets`, …) validates it against the engine's
# tracked regions, dictionary and open streams, and raises
# FF_ERR_BAD_PTR on a miss. Enable for embeddings that take untrusted
# Forth input. See doc/md/20-design.md `## Memory safety`.
option(FF_SAFE_MEM "Validate every fetch/store/execute pointer." OFF)
if(FF_SAFE_MEM)
    add_compile_definitions(FF_SAFE_MEM=1)
endif()

# Trusted-bytecode return-stack checks. When ON, the engine elides
# the _FF_RSL underflow checks inside opcodes that the compiler emits
# in matched pairs (EXIT, XLOOP, LEAVE, I, J, …); `i` / `j` / `leave`
# misused outside a loop then go unchecked. Overflow checks always stay:
# recursion depth is up to the program. Embedder-facing FF_RSL in custom
# native words is unaffected. ~5% on loop-heavy code. FF_SAFE_MEM keeps
# the checks: code it runs isn't trusted.
option(FF_R_TRUSTED "Drop redundant return-stack underflow checks in matched-pair opcodes." OFF)
if(FF_R_TRUSTED)
    add_compile_definitions(FF_R_TRUSTED=1)
endif()

# Styled `man` entries. When ON, `man` prints its section headings and
# the names in it bold, placeholders underlined and code cyan, with ANSI
# escape codes; OFF prints plain text. For hosts whose output is a
# terminal.
option(FF_VT_COLORS "Style man entries with ANSI escape codes." OFF)
if(FF_VT_COLORS)
    add_compile_definitions(FF_VT_COLORS=1)
endif()

# What Forth code can reach outside the engine. With FF_WITH_SYSTEM OFF
# the `system` word is left out; with FF_WITH_FILES OFF the file words
# (`fopen` … `stderr`) and `load` are (the host's ff_load() stays). A host
# can also withhold them at run time through ff_platform::deny.
option(FF_WITH_SYSTEM "Include the system word." ON)
option(FF_WITH_FILES "Include the file words and load." ON)
if(NOT FF_WITH_SYSTEM)
    add_compile_definitions(FF_WITH_SYSTEM=0)
endif()
if(NOT FF_WITH_FILES)
    add_compile_definitions(FF_WITH_FILES=0)
endif()

# Translations of ff's texts: messages, `man` entries, table labels. With
# FF_WITH_TR ON every engine shows them in the language it is set to
# (ff_platform::lang, ff_set_lang()); OFF keeps English only, with no
# translated text or translation code in the library. The setting goes
# into ff_version.h, so that hosts compile against the same one.
option(FF_WITH_TR "Include the translations of ff's texts (Russian)." ON)
if(FF_WITH_TR)
    set(FF_WITH_TR_01 1)
else()
    set(FF_WITH_TR_01 0)
endif()

# Check build, for CI and translators: keep the texts of this one
# language only (ru), so that every text missing it fails to compile. The
# library it makes speaks that language alone; build it, don't ship it.
set(FF_TR_ONLY "" CACHE STRING
    "Check build: keep only this language's texts (ru); missing ones fail to compile.")
if(FF_TR_ONLY)
    string(TOUPPER "${FF_TR_ONLY}" _ff_tr_only)
    if(NOT FF_WITH_TR)
        message(FATAL_ERROR "FF_TR_ONLY needs FF_WITH_TR=ON.")
    endif()
    if(NOT _ff_tr_only STREQUAL "RU")
        message(FATAL_ERROR "FF_TR_ONLY must be ru or empty (got: ${FF_TR_ONLY}).")
    endif()
    add_compile_definitions(FF_TR_ONLY_${_ff_tr_only}=1)
endif()

# Link-time optimisation. Lets the compiler optimise across
# translation-unit boundaries — particularly useful here because
# ff_exec calls into ff_dict_lookup, ff_word_native_fn, etc.
# Typical gain: 2-5 % across the board, sometimes more for cross-
# call inlining. Free of any source-code change.
option(FF_LTO "Enable link-time optimisation (-flto / /GL)." OFF)
if(FF_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _ff_ipo_ok OUTPUT _ff_ipo_msg)
    if(_ff_ipo_ok)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
    else()
        message(WARNING "FF_LTO requested but IPO unsupported by toolchain: ${_ff_ipo_msg}")
    endif()
endif()

# Profile-guided optimisation. Two-pass build:
#   1. cmake -B build/pgo-gen -DFF_PGO=GENERATE
#      cmake --build build/pgo-gen
#      ./build/pgo-gen/ffsh < representative.ff   # populates *.profraw
#      llvm-profdata merge -output=ff.profdata build/pgo-gen/*.profraw
#   2. cmake -B build/pgo-use -DFF_PGO=USE -DFF_PGO_DATA=$(pwd)/ff.profdata
#      cmake --build build/pgo-use
# Gain on dispatch-bound code: typically 5-15 %.
set(FF_PGO "" CACHE STRING "Profile-guided optimisation: GENERATE | USE | empty.")
set_property(CACHE FF_PGO PROPERTY STRINGS "" "GENERATE" "USE")
set(FF_PGO_DATA "" CACHE FILEPATH "Path to merged .profdata file (FF_PGO=USE only).")
if(FF_PGO STREQUAL "GENERATE")
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fprofile-instr-generate)
        add_link_options(-fprofile-instr-generate)
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fprofile-generate)
        add_link_options(-fprofile-generate)
    elseif(MSVC)
        add_compile_options(/GENPROFILE)
        add_link_options(/GENPROFILE)
    else()
        message(FATAL_ERROR "FF_PGO=GENERATE: unsupported compiler ${CMAKE_C_COMPILER_ID}.")
    endif()
elseif(FF_PGO STREQUAL "USE")
    if(NOT FF_PGO_DATA)
        message(FATAL_ERROR "FF_PGO=USE requires -DFF_PGO_DATA=path/to/merged.profdata")
    endif()
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        add_compile_options(-fprofile-instr-use=${FF_PGO_DATA})
        add_link_options(-fprofile-instr-use=${FF_PGO_DATA})
    elseif(CMAKE_C_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-fprofile-use=${FF_PGO_DATA})
        add_link_options(-fprofile-use=${FF_PGO_DATA})
    elseif(MSVC)
        add_compile_options(/USEPROFILE:PGD=${FF_PGO_DATA})
        add_link_options(/USEPROFILE:PGD=${FF_PGO_DATA})
    else()
        message(FATAL_ERROR "FF_PGO=USE: unsupported compiler ${CMAKE_C_COMPILER_ID}.")
    endif()
elseif(NOT FF_PGO STREQUAL "")
    message(FATAL_ERROR "FF_PGO must be GENERATE, USE, or empty (got: ${FF_PGO}).")
endif()

# Control where the static and shared libraries are built so that on
# Windows we don't need to tinker with the path to run the executable.
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

ff_build_time(FF_BUILD_TIME)
ff_git_hash(FF_GIT_HASH)

# ff_version.h is generated and treated as a public header — installed
# alongside the hand-written headers and re-found via find_package().
set(FF_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(FF_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(FF_VERSION_PATCH ${PROJECT_VERSION_PATCH})
configure_file("${PROJECT_SOURCE_DIR}/src/ff_version.h.in" "${PROJECT_BINARY_DIR}/ff_version.h")

ff_files(ff_c_src
    "src/*.c"
)

ff_files(ff_cpp_src
    "src/*.cpp"
    "src/*.cxx"
    "src/*.cc"
)

set(ff_src ${ff_c_src} ${ff_cpp_src})

add_library(ff_obj OBJECT ${ff_src})
set_property(TARGET ff_obj PROPERTY POSITION_INDEPENDENT_CODE 1)

# Independent flags for the two library variants. WASM only ever
# produces a static archive. BUILD_SHARED_LIBS is honoured as a
# shorthand for `-DFF_BUILD_SHARED=ON` when no explicit choice is made.
if(FF_OS_WASM)
    set(_ff_default_shared OFF)
elseif(DEFINED BUILD_SHARED_LIBS)
    set(_ff_default_shared ${BUILD_SHARED_LIBS})
else()
    set(_ff_default_shared OFF)
endif()
option(FF_BUILD_STATIC "Build the static archive (libff_static.a)." ON)
option(FF_BUILD_SHARED "Build the shared library (libff.so.X)." ${_ff_default_shared})

if(NOT FF_BUILD_STATIC AND NOT FF_BUILD_SHARED)
    message(FATAL_ERROR "At least one of FF_BUILD_STATIC / FF_BUILD_SHARED must be ON.")
endif()

set(FF_INSTALL_TARGETS "")

if(FF_BUILD_STATIC)
    add_library(ff_static STATIC $<TARGET_OBJECTS:ff_obj>)
    set_property(TARGET ff_static PROPERTY POSITION_INDEPENDENT_CODE 1)
    set_property(TARGET ff_static PROPERTY OUTPUT_NAME ff_static)
    ff_target_set_version(ff_static)
    list(APPEND FF_INSTALL_TARGETS ff_static)
endif()

if(FF_BUILD_SHARED AND NOT FF_OS_WASM)
    add_library(ff_shared SHARED $<TARGET_OBJECTS:ff_obj>)
    set_property(TARGET ff_shared PROPERTY POSITION_INDEPENDENT_CODE 1)
    set_property(TARGET ff_shared PROPERTY OUTPUT_NAME ff)
    ff_target_set_version(ff_shared)
    list(APPEND FF_INSTALL_TARGETS ff_shared)
endif()

# Namespaced alias so examples / sibling subdirs can write
# `target_link_libraries(app PRIVATE ff::ff)` exactly like a downstream
# consumer that picked us up via find_package(). Prefers the shared
# variant when both are built, matching the cmake config logic in
# ff-config.cmake.in.
if(NOT TARGET ff::ff)
    if(TARGET ff_shared)
        add_library(ff::ff ALIAS ff_shared)
    elseif(TARGET ff_static)
        add_library(ff::ff ALIAS ff_static)
    endif()
endif()

set(FF_INCLUDES ${FF_INCLUDES} ${PROJECT_BINARY_DIR})

_ff(ff_obj)

if(NOT FF_OS_WASM)
    ff_precompile_headers(ff_obj)
endif()

# Public include directories and link deps the imported targets
# advertise to downstream consumers. BUILD_INTERFACE is what in-tree
# examples see; INSTALL_INTERFACE is what `find_package(ff)` exposes.
foreach(_ff_t ${FF_INSTALL_TARGETS})
    target_include_directories(${_ff_t}
        INTERFACE
            $<BUILD_INTERFACE:${PROJECT_BINARY_DIR}>
            $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/ff>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/ff/3rdparty>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    )
    target_link_libraries(${_ff_t} PUBLIC ${FF_LIB_DIRS} ${FF_LIBS})
endforeach()


################
# INSTALLATION #
################

# A subproject leaves installing to its host (FF_INSTALL is OFF there).
if(FF_INSTALL)

    # Default to /usr/local on UNIX (GNUInstallDirs gives us the right
    # subdir layout for free). The WASM build keeps its dedicated prefix.
    if(FF_OS_WASM AND CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
        set(CMAKE_INSTALL_PREFIX "/opt/ff.wasm" CACHE PATH "Installation prefix" FORCE)
    endif()

    install(TARGETS ${FF_INSTALL_TARGETS}
            EXPORT ff-targets
            ARCHIVE  DESTINATION ${CMAKE_INSTALL_LIBDIR}     COMPONENT libraries
            LIBRARY  DESTINATION ${CMAKE_INSTALL_LIBDIR}     COMPONENT libraries
            RUNTIME  DESTINATION ${CMAKE_INSTALL_BINDIR}     COMPONENT libraries
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ff)

    install(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/src/
            DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ff
            COMPONENT headers
            FILES_MATCHING
            PATTERN "*.h"
            PATTERN "*.hpp"
            PATTERN "*.hxx"
            PATTERN "words" EXCLUDE)

    install(
        FILES "${PROJECT_BINARY_DIR}/ff_version.h"
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ff
        COMPONENT headers)

    # Generated package config files. Live under
    # <prefix>/lib/cmake/ff/ so multiple packages can coexist there.
    set(FF_CMAKE_CONFIG_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/ff)

    install(EXPORT ff-targets
            FILE ff-targets.cmake
            NAMESPACE ff::
            DESTINATION ${FF_CMAKE_CONFIG_DIR}
            COMPONENT development)

    configure_package_config_file(
        "${PROJECT_SOURCE_DIR}/cmake/ff-config.cmake.in"
        "${PROJECT_BINARY_DIR}/ff-config.cmake"
        INSTALL_DESTINATION ${FF_CMAKE_CONFIG_DIR})

    write_basic_package_version_file(
        "${PROJECT_BINARY_DIR}/ff-config-version.cmake"
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion)

    install(FILES
        "${PROJECT_BINARY_DIR}/ff-config.cmake"
        "${PROJECT_BINARY_DIR}/ff-config-version.cmake"
        DESTINATION ${FF_CMAKE_CONFIG_DIR}
        COMPONENT development)

    # pkg-config support for non-CMake consumers. Generated at configure
    # time; consumers reach it via `pkg-config --cflags --libs ff`. Its paths
    # are relative to the file, so the install can be moved or made with
    # `cmake --install --prefix`, as the CMake package can. It links the
    # shared library when there is one, else the archive — which needs libm
    # in Libs: pkg-config lists Libs.private only for --static.
    file(RELATIVE_PATH FF_PC_PREFIX
         "${CMAKE_INSTALL_FULL_LIBDIR}/pkgconfig" "${CMAKE_INSTALL_PREFIX}")
    file(RELATIVE_PATH FF_PC_INCLUDEDIR
         "${CMAKE_INSTALL_FULL_LIBDIR}/pkgconfig" "${CMAKE_INSTALL_FULL_INCLUDEDIR}")
    string(REGEX REPLACE "/$" "" FF_PC_PREFIX "${FF_PC_PREFIX}")
    string(REGEX REPLACE "/$" "" FF_PC_INCLUDEDIR "${FF_PC_INCLUDEDIR}")
    set(_ff_pc_deps "")
    foreach(_ff_lib ${FF_LIBS})
        string(APPEND _ff_pc_deps " -l${_ff_lib}")
    endforeach()
    if(TARGET ff_shared)
        set(FF_PC_LIBS "-lff")
        set(FF_PC_LIBS_PRIVATE "Libs.private:${_ff_pc_deps}")
    else()
        set(FF_PC_LIBS "-lff_static${_ff_pc_deps}")
        set(FF_PC_LIBS_PRIVATE "")
    endif()
    configure_file(
        "${PROJECT_SOURCE_DIR}/cmake/ff.pc.in"
        "${PROJECT_BINARY_DIR}/ff.pc"
        @ONLY)
    install(FILES "${PROJECT_BINARY_DIR}/ff.pc"
            DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig
            COMPONENT development)

    # Documentation: install whatever the doc/ Makefile has produced
    # (Doxygen HTML tree and the timestamped PDF). Both are optional —
    # `make install` does not depend on `make pdf`.
    add_subdirectory(doc)
endif()


# Test suite. Build with -DFF_BUILD_TESTS=OFF to skip.
option(FF_BUILD_TESTS "Build ff test suite." OFF)
if(FF_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()

# Example programs (currently just the ffsh shell). Off by default
# because the standalone example tree under examples/ffsh/ is the
# canonical "embed ff via find_package" demonstration; the in-tree
# subdir build is a convenience for developers running `cmake -B
# build` and wanting an ffsh binary in one go.
option(FF_BUILD_EXAMPLES "Build the example programs under examples/." OFF)
if(FF_BUILD_EXAMPLES)
    add_subdirectory(examples/ffsh)
endif()

# libFuzzer harness. Off by default; enabling needs Clang and
# FF_SAFE_MEM, and instruments the engine for the fuzzer (see
# fuzz/ff_eval_fuzz.c for building and running it).
option(FF_BUILD_FUZZ "Build the libFuzzer harness under fuzz/." OFF)
if(FF_BUILD_FUZZ)
    add_subdirectory(fuzz)
endif()

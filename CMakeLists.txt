cmake_minimum_required(VERSION 3.21)
project(lhiew C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

option(LHIEW_WARNINGS_AS_ERRORS "Treat LHiew compiler warnings as errors" ON)
option(LHIEW_FAST_RELEASE "Use aggressive optimization in Release builds" ON)
option(LHIEW_LTO "Use link-time optimization in GCC Release builds" ON)
option(LHIEW_SANITIZERS "Enable address and undefined-behavior sanitizers" OFF)

# Share first-party policy without imposing warnings on vendored decoders.
add_library(lhiew_options INTERFACE)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(lhiew_options INTERFACE
        -Wall -Wextra -Wpedantic -Wconversion -Wsign-conversion -Wshadow
        -Wstrict-prototypes -Wmissing-prototypes -Wformat=2 -Wundef
        -Wwrite-strings -Wcast-qual -Wcast-align -Wpointer-arith -Wvla
        -Wnull-dereference -Wdouble-promotion
        $<$<BOOL:${LHIEW_WARNINGS_AS_ERRORS}>:-Werror>)
    if(LHIEW_FAST_RELEASE)
        if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
            target_compile_options(lhiew_options INTERFACE $<$<CONFIG:Release>:-Ofast>)
        else()
            # Clang 19 deprecated -Ofast; these are its documented equivalents.
            target_compile_options(lhiew_options INTERFACE
                $<$<CONFIG:Release>:-O3;-ffast-math;-fstrict-aliasing>)
        endif()
    endif()
    if(LHIEW_SANITIZERS)
        target_compile_options(lhiew_options INTERFACE
            -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
        target_link_options(lhiew_options INTERFACE
            -fsanitize=address,undefined -fno-sanitize-recover=all)
    endif()
elseif(LHIEW_SANITIZERS OR LHIEW_FAST_RELEASE)
    message(FATAL_ERROR "LHiew optimization/sanitizer options require GCC or Clang")
endif()

# FTLC defines __GNUC__, so CMake reports it as GNU and the policy above applies.
# Only its own macro identifies it.
include(CheckSymbolExists)
check_symbol_exists(__FTLC__ "" LHIEW_COMPILER_IS_FTLC)
if(LHIEW_COMPILER_IS_FTLC)
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64")
        message(FATAL_ERROR "LHiew supports the FTLC compiler on x86-64 Linux only")
    endif()
    message(STATUS "FTLC support is experimental; GCC and Clang are the supported compilers")
    if(LHIEW_SANITIZERS)
        message(FATAL_ERROR "FTLC has no AddressSanitizer; use GCC or Clang with LHIEW_SANITIZERS")
    endif()
    # It always optimizes the whole program, and ignores the flags for that.
    set(LHIEW_LTO OFF)
    # Its -Wall suggests reordering struct members to save a few bytes of padding.
    # Its C library lacks a few Linux calls, which src/ftlc.h supplies.
    target_compile_options(lhiew_options INTERFACE
        -Wno-padding -include "${CMAKE_CURRENT_SOURCE_DIR}/src/ftlc.h")
endif()

# --- Zydis submodule ---
option(ZYDIS_BUILD_TOOLS "" OFF)
option(ZYDIS_BUILD_EXAMPLES "" OFF)
set(ZYDIS_FEATURE_ENCODER ON CACHE BOOL "LHiew encodes and decodes x86 instructions" FORCE)
option(ZYDIS_BUILD_DOXYGEN "" OFF)
add_subdirectory(deps/zydis)

# --- Pinned Capstone submodule (native non-x86 decoders) ---
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_STATIC_LIBS ON CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTOOL OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_CSTEST OFF CACHE BOOL "" FORCE)
set(CAPSTONE_INSTALL OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_DIET OFF CACHE BOOL "" FORCE)
set(CAPSTONE_BUILD_MACOS_THIN ON CACHE BOOL "" FORCE)
set(CAPSTONE_ARCHITECTURE_DEFAULT OFF CACHE BOOL "" FORCE)
foreach(arch ARM ARM64 MIPS PPC SPARC SYSZ M68K RISCV BPF SH TRICORE XCORE TMS320C64X M680X MOS65XX)
    set(CAPSTONE_${arch}_SUPPORT ON CACHE BOOL "" FORCE)
endforeach()
foreach(arch X86 EVM WASM)
    set(CAPSTONE_${arch}_SUPPORT OFF CACHE BOOL "" FORCE)
endforeach()
add_subdirectory(deps/capstone)
# Third-party headers contain extensions such as the high-bit cs_mode enum.
set_property(TARGET capstone_static PROPERTY INTERFACE_SYSTEM_INCLUDE_DIRECTORIES
    "${CMAKE_CURRENT_SOURCE_DIR}/deps/capstone/include")

# --- Link-time optimization ---
# Set after the vendored targets, so it covers only LHiew's own code. Rendering
# gains most: it appends every cell through a call into append_buffer.c.
if(LHIEW_LTO AND CMAKE_C_COMPILER_ID STREQUAL "GNU")
    include(CheckIPOSupported)
    check_ipo_supported(RESULT LHIEW_LTO_SUPPORTED LANGUAGES C)
    if(LHIEW_LTO_SUPPORTED)
        set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE ON)
    else()
        message(STATUS "This GCC has no link-time optimization support; building without it")
    endif()
endif()

# --- Core library (everything except main) ---
add_library(lhiew_core STATIC
    src/types.c
    src/append_buffer.c
    src/byte_source.c
    src/terminal.c
    src/file_buffer.c
    src/file_backup.c
    src/device.c
    src/hex_edit.c
    src/block.c
    src/color_markers.c
    src/sidecar.c
    src/text_layout.c
    src/block_ops.c
    src/addressing.c
    src/analysis.c
    src/editor.c
    src/bookmarks.c
    src/macros.c
    src/config.c
    src/help.c
    src/clipboard.c
    src/input.c
    src/render.c
    src/disassembler.c
    src/assembler.c
    src/architecture.c
    src/binary.c
    src/archive.c
    src/search.c
    src/strings.c
    src/wildcard.c
    src/calc.c
    src/crypt.c
    src/names.c
    src/plugin.c
    src/xlat.c
    src/executable.c
    src/executable_pe.c
    src/executable_ne.c
    src/executable_linear.c
    src/executable_nlm.c
    src/executable_elf.c
    src/executable_macho.c
    src/executable_coff.c
    src/executable_browser.c
    src/cli.c
)

target_include_directories(lhiew_core PUBLIC include)
target_compile_definitions(lhiew_core PUBLIC _FILE_OFFSET_BITS=64)
target_link_libraries(lhiew_core PUBLIC Zydis capstone_static lhiew_options ${CMAKE_DL_LIBS})

# --- Main executable ---
add_executable(lhiew src/main.c)
target_link_libraries(lhiew PRIVATE lhiew_core)

# --- Tests ---
include(CTest)
if(NOT BUILD_TESTING)
    return()
endif()

function(lhiew_add_test name)
    add_executable(test_${name} tests/test_${name}.c)
    target_link_libraries(test_${name} PRIVATE lhiew_core)
    add_test(NAME ${name} COMMAND test_${name})
endfunction()

foreach(module append_buffer types terminal editor bookmarks macros addressing analysis config help file_buffer file_backup device hex_edit
        block block_ops color_markers render input disassembler assembler binary_fixtures architectures binary archive search strings wildcard calc crypt names xlat text_layout
        executable_pe executable_ne executable_linear executable_nlm executable_elf)
    lhiew_add_test(${module})
endforeach()

# --- Sample .so plugins for plugin SDK / loader tests ---
# FTLC can neither make nor load shared libraries.
if(NOT LHIEW_COMPILER_IS_FTLC)
    lhiew_add_test(plugin)
    add_library(test_sample_plugin MODULE tests/sample_plugin.c)
    target_include_directories(test_sample_plugin PRIVATE include)
    target_link_libraries(test_sample_plugin PRIVATE lhiew_options)
    set_target_properties(test_sample_plugin PROPERTIES PREFIX "" OUTPUT_NAME "sample_plugin")

    add_library(test_elf_only_plugin MODULE tests/sample_plugin.c)
    target_include_directories(test_elf_only_plugin PRIVATE include)
    target_link_libraries(test_elf_only_plugin PRIVATE lhiew_options)
    target_compile_definitions(test_elf_only_plugin PRIVATE SAMPLE_PLUGIN_ELF_ONLY=1)
    set_target_properties(test_elf_only_plugin PROPERTIES PREFIX "" OUTPUT_NAME "elf_inspector")

    add_library(test_bad_abi_plugin MODULE tests/sample_plugin.c)
    target_include_directories(test_bad_abi_plugin PRIVATE include)
    target_link_libraries(test_bad_abi_plugin PRIVATE lhiew_options)
    target_compile_definitions(test_bad_abi_plugin PRIVATE SAMPLE_PLUGIN_BAD_ABI=1)
    set_target_properties(test_bad_abi_plugin PROPERTIES PREFIX "" OUTPUT_NAME "bad_abi")

    add_library(test_no_symbol_plugin MODULE tests/sample_plugin.c)
    target_include_directories(test_no_symbol_plugin PRIVATE include)
    target_link_libraries(test_no_symbol_plugin PRIVATE lhiew_options)
    target_compile_definitions(test_no_symbol_plugin PRIVATE SAMPLE_PLUGIN_NO_SYMBOL=1)
    set_target_properties(test_no_symbol_plugin PROPERTIES PREFIX "" OUTPUT_NAME "no_symbol")

    add_dependencies(test_plugin test_sample_plugin test_elf_only_plugin
        test_bad_abi_plugin test_no_symbol_plugin)
    target_compile_definitions(test_plugin PRIVATE
        LHIEW_TEST_SAMPLE_PLUGIN="$<TARGET_FILE:test_sample_plugin>"
        LHIEW_TEST_ELF_PLUGIN="$<TARGET_FILE:test_elf_only_plugin>"
        LHIEW_TEST_BAD_ABI_PLUGIN="$<TARGET_FILE:test_bad_abi_plugin>"
        LHIEW_TEST_NO_SYM_PLUGIN="$<TARGET_FILE:test_no_symbol_plugin>"
        LHIEW_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
endif()
# Compile the same backend with deterministic I/O/allocation fault injection.
# The test object satisfies its symbols before the static core is searched.
add_library(hex_edit_test_backend OBJECT src/hex_edit.c)
target_link_libraries(hex_edit_test_backend PRIVATE lhiew_core)
target_compile_definitions(hex_edit_test_backend PRIVATE
    HEX_PWRITE=hex_test_pwrite HEX_FSYNC=hex_test_fsync HEX_REALLOC=hex_test_realloc
    HEX_PREAD=hex_test_pread HEX_FUTIMENS=hex_test_futimens)
target_sources(test_hex_edit PRIVATE $<TARGET_OBJECTS:hex_edit_test_backend>)
add_library(file_buffer_test_backend OBJECT src/file_buffer.c)
target_link_libraries(file_buffer_test_backend PRIVATE lhiew_core)
target_compile_definitions(file_buffer_test_backend PRIVATE FILE_PREAD=file_test_pread)
target_sources(test_file_buffer PRIVATE $<TARGET_OBJECTS:file_buffer_test_backend>)
add_library(terminal_test_backend OBJECT src/terminal.c)
target_link_libraries(terminal_test_backend PRIVATE lhiew_core)
target_compile_definitions(terminal_test_backend PRIVATE TERMINAL_WRITE=terminal_test_write
    TERMINAL_TCSETATTR=terminal_test_tcsetattr)
target_sources(test_terminal PRIVATE $<TARGET_OBJECTS:terminal_test_backend>)
target_compile_definitions(test_architectures PRIVATE
    LHIEW_ARCHITECTURE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/architecture_fixtures")
target_compile_definitions(test_binary_fixtures PRIVATE
    LHIEW_TEST_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")

if(UNIX)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME binary_fixture_integrity
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/generate.py --check)
        add_test(NAME architecture_fixture_integrity
            COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/tests/architecture_fixtures/generate.py --check)
        foreach(test terminal_resize hex_editor executable_browser search_ui job_control cli)
            add_test(NAME ${test}
                COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_${test}.py
                    $<TARGET_FILE:lhiew>)
            set_tests_properties(${test} PROPERTIES TIMEOUT 90)
        endforeach()
        set_tests_properties(terminal_resize PROPERTIES TIMEOUT 30)
        set_tests_properties(search_ui PROPERTIES TIMEOUT 60)
        if(LHIEW_COMPILER_IS_FTLC)
            set_tests_properties(cli PROPERTIES ENVIRONMENT "LHIEW_TEST_FTLC=1")
        else()
            set_tests_properties(cli PROPERTIES ENVIRONMENT
                "LHIEW_TEST_SAMPLE_PLUGIN=$<TARGET_FILE:test_sample_plugin>;LHIEW_TEST_ELF_PLUGIN=$<TARGET_FILE:test_elf_only_plugin>;LHIEW_TEST_BAD_ABI_PLUGIN=$<TARGET_FILE:test_bad_abi_plugin>")
        endif()
    endif()
endif()

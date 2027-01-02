cmake_minimum_required(VERSION 3.16)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(ymm)

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Sanitizer build (AddressSanitizer + UBSan, -O1, no LTO): binary goes to build/asan so it never replaces the release one
option(YLANG_SANITIZE "Build with -fsanitize=address,undefined (for the VM audit)" OFF)
if(YLANG_SANITIZE)
    set(YLANG_OUT_SUBDIR asan)
    set(YLANG_LTO OFF CACHE BOOL "" FORCE)
elseif(NOT YLANG_OUT_SUBDIR)
    set(YLANG_OUT_SUBDIR release) # -DYLANG_OUT_SUBDIR=dev builds into build/dev (a quick no-LTO build next to the release one)
endif()
# Add output directory for the compiled binary
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build/${YLANG_OUT_SUBDIR}")
# libylang_core sits next to ymm and is found relative to it ($ORIGIN / @loader_path),
# so the binary still runs after being copied (yenv, release downloads)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build/${YLANG_OUT_SUBDIR}")
if(WIN32)
    # the core library is static there: keep it (and replxx) next to ymm.exe, where the native-code test harness looks for them
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/build/${YLANG_OUT_SUBDIR}")
    # a Visual Studio project puts its files into a folder Release/ below these, unless the folder is given for the configuration
    foreach(kind RUNTIME LIBRARY ARCHIVE)
        set(CMAKE_${kind}_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/build/${YLANG_OUT_SUBDIR}")
    endforeach()
endif()
if(APPLE)
    set(YLANG_RPATH "@loader_path")
else()
    set(YLANG_RPATH "\$ORIGIN:\$ORIGIN/../lib")
endif()
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Use flags exactly as requested + CPU optimizations
# Off by default: binaries built with -march=native crash ("illegal instruction") on other CPUs
option(YLANG_NATIVE "Optimize for the build machine's CPU (-march=native)" OFF)
# LTO makes the link step slow; turn off for quicker dev builds. Not with cl: there every `ymm -t` would generate the code of the whole core again (minutes, not seconds)
option(YLANG_LTO "Enable link-time optimization (GCC, Clang)" ON)
# Warnings are off by default, so a newer compiler with a new warning never breaks a user's build. ON: our own code builds with
# the warnings of YLANG_WARN_FLAGS as errors (below), external code (replxx, PCRE2, yyjson) and generated programs keep -w.
option(YLANG_WARNINGS "Build our own C++ with many warnings, as errors (GCC, Clang)" OFF)
set(YLANG_NOWARN -w)
if(YLANG_WARNINGS)
    set(YLANG_NOWARN "")
endif()

if(MSVC)
    # /fp:precise: no fused multiply-add, so floats print what the Linux build prints; msvc_compat.hpp (force-included below) gives cl the GCC builtins the sources use
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /W0 /O2 /utf-8 /bigobj /Zc:__cplusplus /EHsc /fp:precise /Z7")
    add_compile_definitions(NOMINMAX _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _USE_MATH_DEFINES)
    include_directories(BEFORE include/ylang/msvc) # unistd.h
    if(CMAKE_GENERATOR MATCHES "Visual Studio")
        # such a project compiles its files one after the other unless cl is told otherwise: one process per core, 1.5 GB of memory for each
        cmake_host_system_information(RESULT mpCores QUERY NUMBER_OF_LOGICAL_CORES)
        cmake_host_system_information(RESULT mpJobs QUERY TOTAL_PHYSICAL_MEMORY)
        math(EXPR mpJobs "${mpJobs} / 1500 + 1")
        if(mpJobs GREATER mpCores)
            set(mpJobs ${mpCores})
        endif()
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} /MP${mpJobs}")
    endif()
else()
    if(YLANG_SANITIZE)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${YLANG_NOWARN} -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -fsanitize=address,undefined")
        set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -fsanitize=address,undefined")
    else()
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} ${YLANG_NOWARN} -O3")
    endif()
    # the VM runs one operation at a time: a compiler that fuses a*b+c into one fma (aarch64 GCC does by default,
    # clang on arm64 too) rounds once where the VM and the native code must round twice
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -ffp-contract=off")
    if(YLANG_LTO)
        # =auto runs the LTO link on all cores instead of one
        if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -flto=auto")
        else()
            set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -flto=thin")
        endif()
    endif()
    if(YLANG_NATIVE)
        set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -march=native -mtune=native")
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -no-pie")
    endif()
    if(NOT WIN32)
        set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -rdynamic")
    endif()
endif()
include(FetchContent)
set(FETCHCONTENT_QUIET OFF)

# 1. Thread support
find_package(Threads REQUIRED)

# 2. Setup Include Directories and Local Libraries






# ---- features a build can leave out (include/ylang/features.hpp, docs/build-flags.md). One option each, ON; -DYLANG_PRESET=mini switches off what a micro-controller cannot have.
# The preset only sets the defaults: pass a fresh build folder when you change it, or name the options.
set(YLANG_PRESET "full" CACHE STRING "full: everything; mini: without what a micro-controller cannot have (docs/build-flags.md)")
set_property(CACHE YLANG_PRESET PROPERTY STRINGS full mini)
set(YLANG_FEATURES EVENTS SERIAL REGEX JSON FILESTREAM PROCESS HASH FFI OLD_BACKEND NATIVE_TASKS)
set(YLANG_MINI_OFF EVENTS SERIAL REGEX FILESTREAM PROCESS FFI OLD_BACKEND NATIVE_TASKS)
set(YLANG_FEATURE_DEFS "")
foreach(f ${YLANG_FEATURES})
    set(def ON)
    if(YLANG_PRESET STREQUAL "mini" AND f IN_LIST YLANG_MINI_OFF)
        set(def OFF)
    endif()
    set(YLANG_WITH_${f} ${def} CACHE BOOL "Build the ${f} feature (include/ylang/features.hpp)")
    if(YLANG_WITH_${f})
        list(APPEND YLANG_FEATURE_DEFS YLANG_WITH_${f}=1)
    else()
        list(APPEND YLANG_FEATURE_DEFS YLANG_WITH_${f}=0)
    endif()
endforeach()
if(NOT YLANG_WITH_NATIVE_TASKS)
    list(APPEND YLANG_FEATURE_DEFS YLANG_NO_NATIVE_TASKS)
endif()
message(STATUS "ylang features (preset ${YLANG_PRESET}): ${YLANG_FEATURE_DEFS}")

# Replxx
find_library(REPLXX_LIBRARY NAMES replxx)
if(REPLXX_LIBRARY)
    message(STATUS "Found Replxx locally")
else()
    message(STATUS "Replxx not found locally, fetching via CMake...")
    set(REPLXX_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(
        replxx
        URL https://github.com/AmokHuginnsson/replxx/archive/refs/heads/master.zip
    )
    FetchContent_MakeAvailable(replxx)
    if(YLANG_WARNINGS)
        target_compile_options(replxx PRIVATE -w)
    endif()
    set(REPLXX_LIBRARY replxx)
endif()

# PCRE2 (the Regex engine, with JIT): a system copy when there is one, else fetched and built static like replxx
option(YLANG_STATIC_CORE "Build libylang_core as a static archive (ymm -t --static, cmake/static_app.cmake)" OFF)
if(YLANG_WITH_REGEX)
if(YLANG_STATIC_CORE)
    find_library(PCRE2_LIBRARY NAMES ${CMAKE_STATIC_LIBRARY_PREFIX}pcre2-8${CMAKE_STATIC_LIBRARY_SUFFIX}) # no static copy here: fetched below
else()
    find_library(PCRE2_LIBRARY NAMES pcre2-8)
endif()
find_path(PCRE2_INCLUDE_DIR NAMES pcre2.h)
if(PCRE2_LIBRARY AND PCRE2_INCLUDE_DIR AND NOT YLANG_FETCH_PCRE2)
    message(STATUS "Found PCRE2 locally")
    set(PCRE2_LINK ${PCRE2_LIBRARY})
else()
    message(STATUS "PCRE2 not found locally, fetching via CMake...")
    set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
    set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
    set(PCRE2_STATIC_PIC ON CACHE BOOL "" FORCE)
    set(BUILD_SHARED_LIBS_SAVED ${BUILD_SHARED_LIBS})
    set(BUILD_SHARED_LIBS OFF)
    FetchContent_Declare(
        pcre2
        URL https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.44/pcre2-10.44.tar.gz
    )
    FetchContent_MakeAvailable(pcre2)
    set(BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS_SAVED})
    set(PCRE2_LINK pcre2-8-static)
    set(PCRE2_INCLUDE_DIR ${pcre2_BINARY_DIR} ${pcre2_SOURCE_DIR}/src)
    set(PCRE2_STATIC_DEFINE PCRE2_STATIC)
endif()
endif()

# y-- standard modules (src/stdymm/*.ymm) are embedded as C++ raw strings. A long file is several rows of whole lines:
# before MSVC 14.51 (Visual Studio 2022) a string of more than 16,380 bytes is an error (C2026)
file(GLOB STD_YMM_FILES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/stdymm/*.ymm)
set(STD_YMM_INC "")
foreach(f ${STD_YMM_FILES})
    get_filename_component(fn ${f} NAME)
    file(READ ${f} body)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${f})
    while(NOT "${body}" STREQUAL "")
        string(LENGTH "${body}" n)
        if(n GREATER 12000)
            string(SUBSTRING "${body}" 0 12000 row)
            string(FIND "${row}" "\n" n REVERSE)
            if(n LESS 0)
                message(FATAL_ERROR "${f} has a line of more than 12000 bytes")
            endif()
            math(EXPR n "${n} + 1")
        endif()
        string(SUBSTRING "${body}" 0 ${n} row)
        string(SUBSTRING "${body}" ${n} -1 body)
        string(APPEND STD_YMM_INC "{\"${fn}\", R\"YMMSRC(${row})YMMSRC\"},\n")
    endwhile()
endforeach()
file(WRITE ${CMAKE_BINARY_DIR}/gen/std_ymm_data.inc.tmp "${STD_YMM_INC}")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/gen/std_ymm_data.inc.tmp ${CMAKE_BINARY_DIR}/gen/std_ymm_data.inc)
include_directories(${CMAKE_BINARY_DIR}/gen)

# Core Source files (everything except main/yrun)
set(CORE_SOURCES
    src/types.cpp
    src/errors.cpp
    src/error_runtime.cpp
    src/diagnostics.cpp
    src/reflection.cpp
    src/linter.cpp
    src/strict_check.cpp
    src/strict_sigs.cpp
    src/strict_libs.cpp
    src/strict_types.cpp
    src/strict_expr.cpp
    src/strict_calls.cpp
    src/strict_narrow.cpp
    src/strict_native.cpp
    src/strict_native_span.cpp
    src/strict_generic.cpp
    src/strict_union_copies.cpp
    src/strict_conc.cpp
    src/strict_rt.cpp
    src/slab.cpp
    src/strict_rt_files.cpp
    src/strict_rt_methods.cpp
    src/transpiler/strict_emit_types.cpp
    src/transpiler/strict_emit_analysis.cpp
    src/transpiler/strict_emit_program.cpp
    src/transpiler/strict_emit_names.cpp
    src/transpiler/strict_emit_let.cpp
    src/transpiler/strict_emit_stmt.cpp
    src/transpiler/strict_emit_expr.cpp
    src/transpiler/strict_emit_calls.cpp
    src/transpiler/strict_emit_methods.cpp
    src/transpiler/strict_emit_alias.cpp
    src/transpiler/strict_emit_rxscan.cpp
    src/transpiler/strict_emit_borrow.cpp
    src/transpiler/strict_emit_libheld.cpp
    src/transpiler/strict_emit_levels.cpp
    src/transpiler/strict_emit_value.cpp
    src/transpiler/strict_emit_nest.cpp
    src/transpiler/strict_emit_conc.cpp
    src/transpiler/strict_emit_containers.cpp
    src/transpiler/strict_emit_polish.cpp
    src/transpiler/strict_emit_lex.cpp
    src/transpiler/strict_emit_shape.cpp
    src/transpiler/strict_emit_format.cpp
    src/transpiler/strict_emit_headers.cpp
    src/transpiler/strict_share_scan.cpp
    src/explain.cpp
    src/explain_text.cpp
    src/lexer.cpp
    src/ast.cpp
    src/parser.cpp
    src/parser_extern.cpp
    src/ffi_sig.cpp
    src/objects.cpp
    src/fixed.cpp
    src/compiler.cpp
    src/assembler.cpp
    src/serialization.cpp
    src/interpreter.cpp
    src/methods.cpp
    src/methods_ext.cpp
    src/methods_ext_str.cpp
    src/methods_ext_misc.cpp
    src/methods_fixed.cpp
    src/methods_bytes.cpp
    src/stdlib/ext.cpp
    src/vm.cpp
    src/vm_ops.cpp
    src/stdlib/builtins.cpp
    src/conc.cpp
    src/features.cpp
    src/stdlib/io.cpp
    src/stdlib/math.cpp
    src/stdlib/time.cpp
    src/stdlib/lib_typed.cpp
    src/stdlib/stdlib2.cpp
    src/std_ymm.cpp
)
# what a feature adds: whole source files, left out when it is off
set(YLANG_FEATURE_SOURCES_EVENTS src/stdlib/events.cpp)
set(YLANG_FEATURE_SOURCES_SERIAL src/stdlib/serial.cpp)
set(YLANG_FEATURE_SOURCES_REGEX src/stdlib/regex.cpp src/stdlib/regex_pcre.cpp)
set(YLANG_FEATURE_SOURCES_JSON src/stdlib/json.cpp src/third_party/yyjson/yyjson.c)
set(YLANG_FEATURE_SOURCES_FILESTREAM src/stdlib/filestream.cpp)
set(YLANG_FEATURE_SOURCES_FFI src/stdlib/ffi.cpp src/ffi_call.cpp)
set(YLANG_FEATURE_SOURCES_OLD_BACKEND src/transpiler/helpers.cpp src/transpiler/analysis.cpp src/transpiler/prepass.cpp src/transpiler/expressions.cpp src/transpiler/statements.cpp src/transpiler/imports.cpp src/transpiler/classes.cpp src/transpiler/finalize.cpp)
foreach(f ${YLANG_FEATURES})
    if(YLANG_WITH_${f})
        list(APPEND CORE_SOURCES ${YLANG_FEATURE_SOURCES_${f}})
    endif()
endforeach()

# yyjson (MIT, the reader of the Json module) stays private to the core library
set_source_files_properties(src/third_party/yyjson/yyjson.c PROPERTIES COMPILE_DEFINITIONS "yyjson_api=;YYJSON_DISABLE_WRITER=1;YYJSON_DISABLE_UTILS=1;YYJSON_DISABLE_INCR_READER=1;YYJSON_DISABLE_FILE=1")
if(NOT MSVC)
    set_source_files_properties(src/third_party/yyjson/yyjson.c PROPERTIES COMPILE_OPTIONS "-fvisibility=hidden")
endif()

option(YLANG_WIN_FIBERS "Windows (MinGW): native tasks on Win32 fibers (experimental, untested until CI is green)" OFF)
# Native tasks (Linux x86-64 and arm64, macOS; include/ylang/task_platform.hpp): the task runtime and its strict glue live in libylang_core, so every native program links them
if(NOT YLANG_WITH_NATIVE_TASKS)
    # left out: the VM runs concurrency (YLANG_NO_NATIVE_TASKS, include/ylang/task_platform.hpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    enable_language(ASM)
    list(APPEND CORE_SOURCES src/task_rt.cpp src/ctx_switch_x86_64.S src/strict_task_rt.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    enable_language(ASM)
    list(APPEND CORE_SOURCES src/task_rt.cpp src/ctx_switch_aarch64.S src/strict_task_rt.cpp)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    list(APPEND CORE_SOURCES src/task_rt.cpp src/strict_task_rt.cpp) # ucontext + poll: no assembly
elseif(WIN32 AND NOT MSVC AND YLANG_WIN_FIBERS)
    list(APPEND CORE_SOURCES src/task_rt.cpp src/strict_task_rt.cpp) # fibers + WSAPoll (include/ylang/task_platform.hpp); untested until the Windows CI job is green
endif()

# Windows: static, since MinGW can't import data (globals) from a DLL without dllimport annotations
if(WIN32 OR YLANG_STATIC_CORE)
    add_library(ylang_core STATIC ${CORE_SOURCES})
else()
    add_library(ylang_core SHARED ${CORE_SOURCES})
endif()
set_target_properties(ylang_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(ylang_core PUBLIC include/ylang include src)
target_compile_definitions(ylang_core PUBLIC ${YLANG_FEATURE_DEFS}) # ymm and the programs it builds see the same features
if(replxx_SOURCE_DIR)
    target_include_directories(ylang_core SYSTEM PUBLIC ${replxx_SOURCE_DIR}/include)
endif()
if(WIN32 AND NOT MSVC AND YLANG_WIN_FIBERS)
    target_compile_definitions(ylang_core PUBLIC YS_WIN_FIBERS) # ymm and transpiled programs see the same task backend
endif()
target_include_directories(ylang_core SYSTEM PRIVATE ${PCRE2_INCLUDE_DIR})
if(PCRE2_STATIC_DEFINE)
    target_compile_definitions(ylang_core PRIVATE ${PCRE2_STATIC_DEFINE})
endif()

add_executable(ymm src/yrun.cpp)
if(MSVC)
    target_sources(ymm PRIVATE src/crash_trace.cpp)
    target_link_options(ymm PRIVATE /STACK:268435456 /DEBUG /OPT:REF /OPT:ICF) # /DEBUG: ymm.pdb for YMM_CRASH_TRACE
endif()
if(APPLE)
    # clang's VM loop has bigger frames than GCC's: 500 nested native-to-VM calls overflow macOS's default 8 MB main stack
    target_link_options(ymm PRIVATE -Wl,-stack_size,0x10000000)
endif()
if(WIN32 AND NOT MSVC)
    # the VM recurses on the C stack (nested native-to-VM calls, __display__ chains): Windows' default 1 MB main stack is too small
    target_link_options(ymm PRIVATE -Wl,--stack,268435456)
endif()
# ymm -t rebuilds transpiled_bin in this tree, whatever the caller's working directory
target_compile_definitions(ymm PRIVATE YLANG_SOURCE_DIR="${CMAKE_SOURCE_DIR}" YLANG_BUILD_DIR="${CMAKE_BINARY_DIR}" YLANG_RUNTIME_DIR="${CMAKE_RUNTIME_OUTPUT_DIRECTORY}" YLANG_CMAKE="${CMAKE_COMMAND}")
set_target_properties(ymm PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${YLANG_RPATH}")
if(MINGW)
    # self-contained .exe: no libstdc++/libgcc/winpthread DLLs needed next to it
    target_link_options(ymm PRIVATE -static)
endif()

# Include directories
target_include_directories(ymm PRIVATE include/ylang include src)

# Link libraries to the core library
if(WIN32)
    target_link_libraries(ylang_core PRIVATE
        ${REPLXX_LIBRARY}
        ${PCRE2_LINK}
    )
    target_link_libraries(ylang_core PUBLIC ws2_32)
else()
    target_link_libraries(ylang_core PRIVATE
        ${REPLXX_LIBRARY}
        ${PCRE2_LINK}
    )
    target_link_libraries(ylang_core PUBLIC
        m
        Threads::Threads
        ${CMAKE_DL_LIBS}
    )
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_link_libraries(ylang_core PUBLIC rt)
        target_link_options(ylang_core PRIVATE -Wl,-Bsymbolic-functions) # calls inside the core need no symbol lookup at the start of a program
    endif()
    # X11/XTest only power the Events module, which loads them when it is imported; without their headers it builds as a no-op
    if(YLANG_WITH_EVENTS)
        find_package(X11)
    endif()
    if(YLANG_WITH_EVENTS AND X11_FOUND AND X11_XTest_FOUND AND NOT YLANG_NO_X11) # YLANG_NO_X11: a static program that does not import Events
        target_compile_definitions(ylang_core PRIVATE YLANG_HAS_XTEST)
        target_include_directories(ylang_core PRIVATE ${X11_INCLUDE_DIR})
    elseif(YLANG_WITH_EVENTS)
        message(STATUS "X11/XTest not found: Events module will be a no-op")
    endif()
endif()

# FFI (`extern` blocks, docs/ffi.md): libffi is optional. YLANG_FFI=AUTO uses it when found, ON makes a missing libffi an error, OFF builds without.
set(YLANG_FFI "AUTO" CACHE STRING "libffi for extern blocks: AUTO, ON or OFF")
set(YLANG_HAVE_LIBFFI OFF)
if(NOT YLANG_FFI STREQUAL "OFF" AND YLANG_WITH_FFI)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(YLANG_LIBFFI QUIET libffi)
    endif()
    if(YLANG_LIBFFI_FOUND)
        target_include_directories(ylang_core PRIVATE ${YLANG_LIBFFI_INCLUDE_DIRS})
        target_link_libraries(ylang_core PUBLIC ${YLANG_LIBFFI_LINK_LIBRARIES})
        set(YLANG_HAVE_LIBFFI ON)
    else()
        find_path(YLANG_FFI_INCLUDE ffi.h PATH_SUFFIXES ffi libffi) # macOS: <SDK>/usr/include/ffi/ffi.h
        find_library(YLANG_FFI_LIB NAMES ffi libffi)
        if(YLANG_FFI_INCLUDE AND YLANG_FFI_LIB)
            target_include_directories(ylang_core PRIVATE ${YLANG_FFI_INCLUDE})
            target_link_libraries(ylang_core PUBLIC ${YLANG_FFI_LIB})
            set(YLANG_HAVE_LIBFFI ON)
        endif()
    endif()
    if(NOT YLANG_HAVE_LIBFFI AND YLANG_FFI STREQUAL "ON")
        message(FATAL_ERROR "YLANG_FFI=ON but libffi was not found (install libffi-dev / brew install libffi / vcpkg install libffi)")
    endif()
endif()
if(YLANG_HAVE_LIBFFI)
    target_compile_definitions(ylang_core PRIVATE YLANG_HAVE_FFI)
    message(STATUS "FFI: libffi found, extern blocks are enabled")
else()
    message(STATUS "FFI: libffi not found, extern blocks raise FFIError at run time (cmake -DYLANG_FFI=ON to require it)")
endif()

# Native task runtime (every other platform keeps VM tasks)
if(NOT YLANG_WITH_NATIVE_TASKS)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    add_library(ylang_task_rt STATIC src/task_rt.cpp src/ctx_switch_x86_64.S)
    target_include_directories(ylang_task_rt PUBLIC include/ylang)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64|ARM64")
    add_library(ylang_task_rt STATIC src/task_rt.cpp src/ctx_switch_aarch64.S)
    target_include_directories(ylang_task_rt PUBLIC include/ylang)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
    add_library(ylang_task_rt STATIC src/task_rt.cpp)
    target_include_directories(ylang_task_rt PUBLIC include/ylang)
elseif(WIN32 AND NOT MSVC AND YLANG_WIN_FIBERS)
    add_library(ylang_task_rt STATIC src/task_rt.cpp)
    target_include_directories(ylang_task_rt PUBLIC include/ylang)
    target_compile_definitions(ylang_task_rt PUBLIC YS_WIN_FIBERS)
    target_link_libraries(ylang_task_rt PUBLIC ws2_32)
endif()

# Link the main executable to the core library
target_link_libraries(ymm PUBLIC ylang_core ${REPLXX_LIBRARY})

if(YLANG_STATIC_CORE) # what cmake/static_app/CMakeLists.txt links besides the archive
    if(TARGET pcre2-8-static)
        set(core_pcre2 "$<TARGET_FILE:pcre2-8-static>")
    else()
        set(core_pcre2 "${PCRE2_LINK}")
    endif()
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/core_link.cmake CONTENT "set(CORE_LIB \"$<TARGET_FILE:ylang_core>\")\nset(CORE_PCRE2 \"${core_pcre2}\")\n")
endif()

# Add a permanent target for transpiled scripts to avoid CMake reconfiguration overhead
# yrun overwrites this file on every `ymm -t`; create a stub so a fresh clone configures
set(TRANSPILED_SRC "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/transpiled.cpp")
if(NOT EXISTS "${TRANSPILED_SRC}")
    file(WRITE "${TRANSPILED_SRC}" "int main() { return 0; }\n")
endif()
# EXCLUDE_FROM_ALL: a broken transpile must not break `make`; yrun builds it by name
add_executable(transpiled_bin EXCLUDE_FROM_ALL "${TRANSPILED_SRC}")
target_include_directories(transpiled_bin PRIVATE include/ylang include src)
target_link_libraries(transpiled_bin PUBLIC ylang_core)
set_target_properties(transpiled_bin PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_SYSTEM_NAME STREQUAL "Linux") # the same flags as for an installed ymm (src/yrun.cpp says why)
    target_compile_options(transpiled_bin PRIVATE --param=early-inlining-insns=60 --param=inline-unit-growth=100 -fno-stack-protector -flto=auto)
    target_link_options(transpiled_bin PRIVATE --param=early-inlining-insns=60 --param=inline-unit-growth=100 -flto=auto)
elseif (NOT MSVC AND NOT WIN32) # on Windows ylang_core is a static library of LTO objects: -fno-lto at the link would leave its symbols undefined
    target_compile_options(transpiled_bin PRIVATE -fno-stack-protector -fno-lto)
    target_link_options(transpiled_bin PRIVATE -fno-lto)
endif()
target_compile_definitions(transpiled_bin PRIVATE YLANG_NO_HEAVY_INCLUDES)
if(WIN32 AND NOT MSVC)
    target_link_options(transpiled_bin PRIVATE -Wl,--stack,268435456)
endif()
if(WIN32 AND NOT MSVC)
    foreach(t ymm transpiled_bin) # the table of a library (see below): the linker takes ylang_host() out of the static core, which exports it
        target_link_options(${t} PRIVATE -Wl,-u,ylang_host)
    endforeach()
endif()
if(MSVC)
    target_link_options(transpiled_bin PRIVATE /STACK:268435456)
    foreach(t ylang_core ymm transpiled_bin)
        target_compile_options(${t} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/FIylang/msvc_compat.hpp>) # not for yyjson.c
    endforeach()
    target_sources(ymm PRIVATE src/windows_utf8.manifest) # paths, arguments and environment are UTF-8 (Windows 10 1903 and later): a user name may hold any letter
    target_sources(transpiled_bin PRIVATE src/windows_utf8.manifest)
    foreach(t ymm transpiled_bin) # a C++ library (a DLL) takes its functions and shared variables from the program that loads it, through this table (include/ylang/library_host.hpp)
        target_link_options(${t} PRIVATE /EXPORT:ylang_host)
    endforeach()
endif()

if(YLANG_WARNINGS AND NOT MSVC)
    # not used, with the reason: -Wsign-conversion (sizes against ints everywhere, no bug found), -Wold-style-cast, -Wuseless-cast (the cast is needed on another platform),
    # -Wswitch-enum (`default:` is meant), -Wfloat-equal (the language compares floats), -Wpedantic (computed goto, __int128), -Wnull-dereference (false reports only)
    set(YLANG_WARN_FLAGS -Wall -Wextra -Wextra-semi -Wconversion -Wno-sign-conversion -Wredundant-decls -Wcast-qual -Wundef -Wnon-virtual-dtor -Woverloaded-virtual -Wsuggest-override -Werror)
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        list(APPEND YLANG_WARN_FLAGS -Wshadow=local -Wduplicated-cond -Wduplicated-branches -Wlogical-op -Wdouble-promotion)
    endif()
    set_property(SOURCE src/third_party/yyjson/yyjson.c APPEND PROPERTY COMPILE_OPTIONS -w)
    foreach(t ylang_core ymm ylang_task_rt)
        if(TARGET ${t})
            target_compile_options(${t} PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:${YLANG_WARN_FLAGS}>")
        endif()
    endforeach()
    target_compile_options(transpiled_bin PRIVATE -w)
endif()

# Use precompiled headers for massive speedup during repeated transpilation!
# <...>: found through the include folders. A plain name becomes an absolute path in the generated header, and cl cannot open one with letters such as ı or ü (C1083)
target_precompile_headers(transpiled_bin PRIVATE <ylang/objects.hpp> <ylang/vm.hpp>)

# `cmake --install`: ymm, the core library and the headers a transpiled program (ymm -t) is built against.
# ymm -t looks for <exe dir>/../include/ylang and <exe dir>/../lib first, so an installed ymm works without the source tree.
if(NOT WIN32)
    install(TARGETS ymm RUNTIME DESTINATION bin)
    install(TARGETS ylang_core LIBRARY DESTINATION lib)
    install(DIRECTORY include/ylang DESTINATION include FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h")
    # `ymm strictify` runs this tool (src/yrun.cpp looks in <bin>/../share/ymm/tools/strictify)
    install(FILES tools/strictify/strictify.ymm DESTINATION share/ymm/tools/strictify)
endif()

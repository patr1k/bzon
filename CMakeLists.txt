cmake_minimum_required(VERSION 3.16)

# include/bzon.h is the one place that holds the version.
set(BZON_VERSION "")
foreach(part MAJOR MINOR PATCH PRERELEASE)
    file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/include/bzon.h line REGEX "^#define BZON_VERSION_${part} ")
    if(NOT line MATCHES "^#define BZON_VERSION_${part} \"?([-.0-9A-Za-z]*)\"?$")
        message(FATAL_ERROR "cannot read BZON_VERSION_${part} from include/bzon.h")
    endif()
    set(BZON_VERSION_${part} "${CMAKE_MATCH_1}")
endforeach()
set(BZON_VERSION ${BZON_VERSION_MAJOR}.${BZON_VERSION_MINOR}.${BZON_VERSION_PATCH})
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS include/bzon.h)

project(bzon
    VERSION ${BZON_VERSION}
    DESCRIPTION "BZON: compact structured data with lazy reading and binary blobs"
    LANGUAGES C)

set(BZON_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(BZON_IS_TOP_LEVEL ON)
endif()

option(BZON_BUILD_TESTS "Build the libbzon test suite" ${BZON_IS_TOP_LEVEL})
set(warnings_as_errors ${BZON_IS_TOP_LEVEL})
if(MSVC)   # /W4 is not kept clean: the warnings are for information
    set(warnings_as_errors OFF)
endif()
option(BZON_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ${warnings_as_errors})
option(BZON_WITH_ZLIB "Use zlib for compressed containers and values" ON)
option(BZON_BUILD_TOOLS "Build the tools: bzonc (almanac compiler), bzon (data tool) and ibzon (browser)" ON)
option(BZON_INSTALL "Generate install rules and a CMake package" ${BZON_IS_TOP_LEVEL})
set(BZON_BZONC_EXECUTABLE "" CACHE FILEPATH
    "bzonc to run in bzon_add_almanac (for cross builds: one built for the host)")
option(BZON_BUILD_BENCHMARKS "Build bzon_bench (needs BZON_BUILD_TOOLS)" ${BZON_IS_TOP_LEVEL})
option(BZON_BUILD_FUZZERS "Instrument the library for fuzzing (libFuzzer, or the built-in driver)" OFF)
option(BZON_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(BZON_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Compiler settings shared by the library and its tests.
add_library(bzon_options INTERFACE)
target_compile_features(bzon_options INTERFACE c_std_11)
if(MSVC)
    target_compile_options(bzon_options INTERFACE /W4 /utf-8)
    target_compile_definitions(bzon_options INTERFACE _CRT_SECURE_NO_WARNINGS)
    if(BZON_WARNINGS_AS_ERRORS)
        target_compile_options(bzon_options INTERFACE /WX)
    endif()
else()
    target_compile_options(bzon_options INTERFACE
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
        -Wstrict-prototypes -Wmissing-prototypes)
    if(BZON_WARNINGS_AS_ERRORS)
        target_compile_options(bzon_options INTERFACE -Werror)
    endif()
endif()

if(MINGW)   # C99 printf formats (%zu, %llu)
    target_compile_definitions(bzon_options INTERFACE __USE_MINGW_ANSI_STDIO=1)
endif()

# Sanitizer flags on their own, for test programs that use other language settings.
add_library(bzon_sanitize INTERFACE)
if(BZON_SANITIZE AND NOT MSVC)
    target_compile_options(bzon_sanitize INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(bzon_sanitize INTERFACE -fsanitize=address,undefined)
endif()
target_link_libraries(bzon_options INTERFACE bzon_sanitize)

# Fuzzing engine: libFuzzer if the compiler has it, else fuzz/driver.c. With
# BZON_BUILD_FUZZERS, everything built with bzon_options gets coverage instrumentation.
set(BZON_FUZZ_ENGINE driver)
if(BZON_BUILD_FUZZERS)
    include(CheckCSourceCompiles)
    set(CMAKE_REQUIRED_FLAGS -fsanitize=fuzzer)
    check_c_source_compiles("#include <stddef.h>
        int LLVMFuzzerTestOneInput(const unsigned char *d, size_t n) { (void)d; (void)n; return 0; }"
        BZON_HAVE_LIBFUZZER)
    unset(CMAKE_REQUIRED_FLAGS)
    # The coverage callbacks live in fuzz/driver.c, so the check defines its own.
    set(CMAKE_REQUIRED_FLAGS -fsanitize-coverage=trace-pc-guard)
    check_c_source_compiles("#include <stdint.h>
        void __sanitizer_cov_trace_pc_guard_init(uint32_t *a, uint32_t *b) { (void)a; (void)b; }
        void __sanitizer_cov_trace_pc_guard(uint32_t *g) { (void)g; }
        int main(void) { return 0; }"
        BZON_HAVE_TRACE_PC_GUARD)
    unset(CMAKE_REQUIRED_FLAGS)
    if(BZON_HAVE_LIBFUZZER)
        set(BZON_FUZZ_ENGINE libfuzzer)
        target_compile_options(bzon_options INTERFACE -fsanitize=fuzzer-no-link)
    elseif(BZON_HAVE_TRACE_PC_GUARD)
        target_compile_options(bzon_options INTERFACE -fsanitize-coverage=trace-pc-guard)
    else()
        message(WARNING "no libFuzzer or coverage instrumentation: fuzzers will mutate blindly")
    endif()
    message(STATUS "bzon fuzzing engine: ${BZON_FUZZ_ENGINE}")
endif()

include(GNUInstallDirs)

set(BZON_SOURCES
    src/almanac.c
    src/almanac_bin.c
    src/almanac_desc.c
    src/almanac_json.c
    src/compress.c
    src/decode.c
    src/encode.c
    src/json.c
    src/reader.c
    src/status.c
    src/util.c
    src/value.c)
list(TRANSFORM BZON_SOURCES PREPEND ${PROJECT_SOURCE_DIR}/)
if(BZON_WITH_ZLIB)
    find_package(ZLIB REQUIRED)
endif()

function(bzon_configure_library target)
    target_include_directories(${target}
        PUBLIC  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
                $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(${target} PRIVATE $<BUILD_INTERFACE:bzon_options>)
    set_target_properties(${target} PROPERTIES C_EXTENSIONS OFF C_VISIBILITY_PRESET hidden)
    if(BZON_WITH_ZLIB)
        target_link_libraries(${target} PRIVATE ZLIB::ZLIB)
        # Public so that tests (and the tools) can tell which build they are testing.
        target_compile_definitions(${target} PUBLIC BZON_HAVE_ZLIB=1)
    endif()
endfunction()

add_library(bzon ${BZON_SOURCES})
add_library(bzon::bzon ALIAS bzon)
bzon_configure_library(bzon)
# The API is stable within a major version but the ABI only within a minor one
# (docs/API.md), so the minor version is part of the soname.
set_target_properties(bzon PROPERTIES
    VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})

# The tools, tests and fuzzers also use internal functions, which a shared library
# doesn't export: they link this static copy instead.
get_target_property(bzon_type bzon TYPE)
if(bzon_type STREQUAL "SHARED_LIBRARY")
    target_compile_definitions(bzon PUBLIC BZON_SHARED PRIVATE BZON_BUILDING)
    add_library(bzon_internal STATIC ${BZON_SOURCES})
    bzon_configure_library(bzon_internal)
else()
    add_library(bzon_internal ALIAS bzon)
endif()

include(${PROJECT_SOURCE_DIR}/cmake/BzonAlmanac.cmake)

if(BZON_BUILD_TOOLS)
    add_subdirectory(tools)
endif()

if(BZON_INSTALL)
    include(CMakePackageConfigHelpers)
    set(BZON_CMAKE_DIR ${CMAKE_INSTALL_LIBDIR}/cmake/bzon)
    set(install_targets bzon)
    if(BZON_BUILD_TOOLS)
        list(APPEND install_targets bzonc)
        install(TARGETS bzon_tool RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        if(TARGET ibzon)
            install(TARGETS ibzon RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
        endif()
    endif()
    install(TARGETS ${install_targets} EXPORT bzonTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES include/bzon.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DOCDIR})
    install(EXPORT bzonTargets NAMESPACE bzon:: DESTINATION ${BZON_CMAKE_DIR})
    # A static libbzon passes its zlib dependency on to the program that links it.
    if(BZON_WITH_ZLIB AND NOT BUILD_SHARED_LIBS)
        set(BZON_EXPORT_NEEDS_ZLIB ON)
    else()
        set(BZON_EXPORT_NEEDS_ZLIB OFF)
    endif()
    configure_package_config_file(cmake/bzonConfig.cmake.in
        ${PROJECT_BINARY_DIR}/bzonConfig.cmake INSTALL_DESTINATION ${BZON_CMAKE_DIR})
    write_basic_package_version_file(${PROJECT_BINARY_DIR}/bzonConfigVersion.cmake
        COMPATIBILITY SameMajorVersion)
    install(FILES ${PROJECT_BINARY_DIR}/bzonConfig.cmake ${PROJECT_BINARY_DIR}/bzonConfigVersion.cmake
                  cmake/BzonAlmanac.cmake
            DESTINATION ${BZON_CMAKE_DIR})
endif()

if(BZON_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# The benchmark embeds its almanacs with bzonc.
if(BZON_BUILD_BENCHMARKS AND BZON_BUILD_TOOLS)
    add_subdirectory(bench)
endif()

# The fuzz targets need bzonc (for their embedded almanacs) and a POSIX system.
if((BZON_BUILD_FUZZERS OR BZON_BUILD_TESTS) AND BZON_BUILD_TOOLS AND NOT WIN32)
    add_subdirectory(fuzz)
elseif(BZON_BUILD_FUZZERS)
    message(FATAL_ERROR "BZON_BUILD_FUZZERS needs BZON_BUILD_TOOLS and a POSIX system")
endif()

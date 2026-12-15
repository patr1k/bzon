cmake_minimum_required(VERSION 3.16)

project(bzon
    VERSION 0.1.0
    DESCRIPTION "BZON: compact structured data with lazy reading and binary blobs"
    LANGUAGES C)

set(BZON_IS_TOP_LEVEL OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(BZON_IS_TOP_LEVEL ON)
endif()

option(BZON_BUILD_TESTS "Build the libbzon test suite" ${BZON_IS_TOP_LEVEL})
option(BZON_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ${BZON_IS_TOP_LEVEL})
option(BZON_WITH_ZLIB "Use zlib for compressed containers and values" ON)
option(BZON_BUILD_TOOLS "Build the bzonc almanac compiler" ON)
option(BZON_INSTALL "Generate install rules and a CMake package" ${BZON_IS_TOP_LEVEL})
set(BZON_BZONC_EXECUTABLE "" CACHE FILEPATH
    "bzonc to run in bzon_add_almanac (for cross builds: one built for the host)")
option(BZON_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

if(BZON_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Compiler settings shared by the library and its tests.
add_library(bzon_options INTERFACE)
target_compile_features(bzon_options INTERFACE c_std_11)
if(MSVC)
    target_compile_options(bzon_options INTERFACE /W4)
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

# Sanitizer flags on their own, for test programs that use other language settings.
add_library(bzon_sanitize INTERFACE)
if(BZON_SANITIZE AND NOT MSVC)
    target_compile_options(bzon_sanitize INTERFACE
        -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all)
    target_link_options(bzon_sanitize INTERFACE -fsanitize=address,undefined)
endif()
target_link_libraries(bzon_options INTERFACE bzon_sanitize)

include(GNUInstallDirs)

add_library(bzon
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
add_library(bzon::bzon ALIAS bzon)
target_include_directories(bzon
    PUBLIC  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
    PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(bzon PRIVATE $<BUILD_INTERFACE:bzon_options>)
set_target_properties(bzon PROPERTIES C_EXTENSIONS OFF)
if(BZON_WITH_ZLIB)
    find_package(ZLIB REQUIRED)
    target_link_libraries(bzon PRIVATE ZLIB::ZLIB)
    # Public so that tests (and the tools) can tell which build they are testing.
    target_compile_definitions(bzon PUBLIC BZON_HAVE_ZLIB=1)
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
    endif()
    install(TARGETS ${install_targets} EXPORT bzonTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(FILES include/bzon.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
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
        COMPATIBILITY SameMinorVersion)
    install(FILES ${PROJECT_BINARY_DIR}/bzonConfig.cmake ${PROJECT_BINARY_DIR}/bzonConfigVersion.cmake
                  cmake/BzonAlmanac.cmake
            DESTINATION ${BZON_CMAKE_DIR})
endif()

if(BZON_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# bzon_add_almanac(): compile a JSON almanac into a C/C++ header as part of the build.
#
#   bzon_add_almanac(<target>
#       ALMANAC <file.almanac.json>       # relative to the current source directory
#       OUTPUT  <alm_name.h>              # relative to the current binary directory
#       [PREFIX <name>] [ENDIAN little|big]
#       [SPLIT] [NO_DATA] [NO_KEYS] [NO_ENUMS])
#
# The header (and with SPLIT its .c file) is added to <target>'s sources, and its
# directory to <target>'s include path (PUBLIC, so targets linking a library that
# carries almanacs see the headers too). <target> must also link bzon::bzon.
# Editing the JSON regenerates the header on the next build.
#
# bzonc is the bzon::bzonc target, or BZON_BZONC_EXECUTABLE if set (for cross builds,
# point it at a bzonc built for the host).

include_guard(GLOBAL)

function(bzon_add_almanac target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "SPLIT;NO_DATA;NO_KEYS;NO_ENUMS" "ALMANAC;OUTPUT;PREFIX;ENDIAN" "")
    if(ARG_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR "bzon_add_almanac: unknown arguments: ${ARG_UNPARSED_ARGUMENTS}")
    endif()
    if(NOT ARG_ALMANAC OR NOT ARG_OUTPUT)
        message(FATAL_ERROR "bzon_add_almanac: ALMANAC and OUTPUT are required")
    endif()
    if(NOT TARGET ${target})
        message(FATAL_ERROR "bzon_add_almanac: ${target} is not a target")
    endif()

    get_filename_component(almanac "${ARG_ALMANAC}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    get_filename_component(output "${ARG_OUTPUT}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_BINARY_DIR}")
    get_filename_component(outdir "${output}" DIRECTORY)
    get_filename_component(ext "${output}" LAST_EXT)

    # Ninja creates the directories of a command's outputs, but Make does not.
    file(MAKE_DIRECTORY "${outdir}")

    set(outputs "${output}")
    set(args "${almanac}" -o "${output}" --format header)
    if(ARG_PREFIX)
        list(APPEND args --prefix "${ARG_PREFIX}")
    endif()
    if(ARG_ENDIAN)
        list(APPEND args --endian "${ARG_ENDIAN}")
    endif()
    if(ARG_SPLIT)
        list(APPEND args --split)
        string(REGEX REPLACE "\\.[^./]*$" "" stem "${output}")
        if(ext STREQUAL ".hpp" OR ext STREQUAL ".hh")
            list(APPEND outputs "${stem}.cpp")
        else()
            list(APPEND outputs "${stem}.c")
        endif()
    endif()
    foreach(flag NO_DATA NO_KEYS NO_ENUMS)
        if(ARG_${flag})
            string(TOLOWER "${flag}" opt)
            string(REPLACE "_" "-" opt "${opt}")
            list(APPEND args "--${opt}")
        endif()
    endforeach()

    if(BZON_BZONC_EXECUTABLE)
        set(bzonc "${BZON_BZONC_EXECUTABLE}")
        set(bzonc_dep "${BZON_BZONC_EXECUTABLE}")
    elseif(TARGET bzon::bzonc)
        get_target_property(real bzon::bzonc ALIASED_TARGET)
        if(NOT real)
            set(real bzon::bzonc)
        endif()
        set(bzonc "$<TARGET_FILE:${real}>")
        set(bzonc_dep ${real})
    else()
        message(FATAL_ERROR "bzon_add_almanac: no bzonc: build libbzon with BZON_BUILD_TOOLS=ON "
                            "or set BZON_BZONC_EXECUTABLE")
    endif()

    file(RELATIVE_PATH shown "${CMAKE_BINARY_DIR}" "${output}")
    add_custom_command(
        OUTPUT ${outputs}
        COMMAND ${bzonc} ${args}
        DEPENDS "${almanac}" ${bzonc_dep}
        COMMENT "Compiling almanac ${shown}"
        VERBATIM)
    target_sources(${target} PRIVATE ${outputs})
    target_include_directories(${target} PUBLIC "$<BUILD_INTERFACE:${outdir}>")
endfunction()

add_library(bzon_tools_common STATIC common.c)
target_link_libraries(bzon_tools_common PUBLIC bzon_internal PRIVATE $<BUILD_INTERFACE:bzon_options>)
target_compile_definitions(bzon_tools_common PUBLIC BZON_TOOLS_VERSION="${BZON_VERSION}${BZON_VERSION_PRERELEASE}")
set_target_properties(bzon_tools_common PROPERTIES C_EXTENSIONS OFF)

# The tools use the library's internal headers: bzonc names keys from the compiled
# block layout, and `bzon inspect` shows a container's structure with offsets.
# The data tool's target is bzon_tool (the library is `bzon`); its program is `bzon`.
add_executable(bzonc bzonc.c)
add_executable(bzon_tool bzon.c)
set_target_properties(bzon_tool PROPERTIES OUTPUT_NAME bzon)
foreach(tool bzonc bzon_tool)
    target_include_directories(${tool} PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(${tool} PRIVATE bzon_tools_common bzon_internal $<BUILD_INTERFACE:bzon_options>)
    set_target_properties(${tool} PROPERTIES C_EXTENSIONS OFF)
endforeach()
add_executable(bzon::bzonc ALIAS bzonc)

# ibzon, the full-screen browser, drives the terminal through termios and maps files
# with mmap: POSIX only for now.
if(UNIX)
    add_executable(ibzon ibzon.c)
    target_include_directories(ibzon PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(ibzon PRIVATE bzon_tools_common bzon_internal $<BUILD_INTERFACE:bzon_options>)
    set_target_properties(ibzon PROPERTIES C_EXTENSIONS OFF)
endif()

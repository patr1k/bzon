add_executable(bzonc bzonc.c)
add_executable(bzon::bzonc ALIAS bzonc)
# The compiler names keys and enums from the compiled block layout (src/almanac.h).
target_include_directories(bzonc PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(bzonc PRIVATE bzon $<BUILD_INTERFACE:bzon_options>)
target_compile_definitions(bzonc PRIVATE BZONC_VERSION="${PROJECT_VERSION}")
set_target_properties(bzonc PROPERTIES C_EXTENSIONS OFF)

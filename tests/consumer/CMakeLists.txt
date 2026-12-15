# A project that uses an installed libbzon, as a game would (run by CI):
#   cmake -S tests/consumer -B <dir> -DCMAKE_PREFIX_PATH=<install prefix>
cmake_minimum_required(VERSION 3.16)
project(bzon_consumer LANGUAGES C)

find_package(bzon 1.0 REQUIRED)
add_executable(consumer main.c)
target_link_libraries(consumer PRIVATE bzon::bzon)
bzon_add_almanac(consumer ALMANAC ../data/scene.almanac.json OUTPUT gen/alm_scene.h)

enable_testing()
add_test(NAME consumer COMMAND consumer)
if(WIN32)
    set_tests_properties(consumer PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:bzon::bzon>")
endif()

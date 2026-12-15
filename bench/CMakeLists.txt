# bzon_bench: throughput and random-access latency compared with JSON
# (docs/BENCHMARKS.md). Build in Release for meaningful numbers:
#   cmake -B build-rel -DCMAKE_BUILD_TYPE=Release && cmake --build build-rel
#   build-rel/bench/bzon_bench
add_executable(bzon_bench bench.c)
# The JSON side decodes base64 with the library's own helper (src/util.h).
target_include_directories(bzon_bench PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(bzon_bench PRIVATE bzon_internal bzon_options)
set_target_properties(bzon_bench PROPERTIES C_EXTENSIONS OFF)
if(BZON_WITH_ZLIB)
    # For the size of zlib-compressed JSON, and the zlib version in the report.
    target_link_libraries(bzon_bench PRIVATE ZLIB::ZLIB)
endif()
if(UNIX)
    target_link_libraries(bzon_bench PRIVATE m)
endif()
# Copies of the sample almanacs, so that editing samples/ doesn't change the benchmark.
bzon_add_almanac(bzon_bench ALMANAC almanacs/records.almanac.json OUTPUT alm/alm_bench_employees.h)
bzon_add_almanac(bzon_bench ALMANAC almanacs/bios.almanac.json OUTPUT alm/alm_bench_bios.h)
bzon_add_almanac(bzon_bench ALMANAC almanacs/series.almanac.json OUTPUT alm/alm_bench_series.h)
bzon_add_almanac(bzon_bench ALMANAC almanacs/assets.almanac.json OUTPUT alm/alm_bench_assets.h)

if(BZON_BUILD_TESTS)
    # Generates every dataset, checks that the containers round-trip and that lookups
    # agree with JSON, and runs each benchmark briefly.
    add_test(NAME bench_smoke COMMAND bzon_bench --quick)
endif()

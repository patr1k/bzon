# Fuzz targets (fuzz/README.md). Built with libFuzzer when the compiler has it and
# BZON_BUILD_FUZZERS is on; otherwise with driver.c, a small fuzzer of our own that is
# coverage-guided when the code is built with -fsanitize-coverage=trace-pc-guard.
# Test builds run every target over a generated seed corpus plus a few thousand
# mutations, so the targets and their invariants are exercised by ctest too.

# The almanacs the container fuzzers use, embedded with bzonc.
add_library(bzon_fuzz_common STATIC fuzz_common.c)
target_link_libraries(bzon_fuzz_common PUBLIC bzon_internal PRIVATE bzon_options)
# fz_fix_crc uses the library's CRC-32 and little-endian helpers (src/util.h).
target_include_directories(bzon_fuzz_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} PRIVATE ${PROJECT_SOURCE_DIR}/src)
bzon_add_almanac(bzon_fuzz_common ALMANAC ../samples/employees.almanac.json OUTPUT alm/alm_fz_employees.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC ../samples/bios.almanac.json OUTPUT alm/alm_fz_bios.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC ../tests/data/scene.almanac.json OUTPUT alm/alm_fz_scene.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC almanacs/features.almanac.json OUTPUT alm/alm_fz_features.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC almanacs/wide.almanac.json OUTPUT alm/alm_fz_wide.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC ../tests/data/atlas.almanac.json OUTPUT alm/alm_fz_atlas.h)
bzon_add_almanac(bzon_fuzz_common ALMANAC ../tests/data/registry.almanac.json OUTPUT alm/alm_fz_registry.h)

if(NOT BZON_FUZZ_ENGINE STREQUAL "libfuzzer")
    # Not instrumented: it is the fuzzer, not the code under test.
    add_library(bzon_fuzz_driver STATIC driver.c)
    target_link_libraries(bzon_fuzz_driver PRIVATE bzon_sanitize)
endif()

set(BZON_FUZZ_TARGETS decode reader encode almanac_json bzal json_parse)
foreach(t ${BZON_FUZZ_TARGETS})
    add_executable(fuzz_${t} fuzz_${t}.c)
    target_link_libraries(fuzz_${t} PRIVATE bzon_fuzz_common bzon_options)
    if(BZON_FUZZ_ENGINE STREQUAL "libfuzzer")
        target_link_options(fuzz_${t} PRIVATE -fsanitize=fuzzer)
    else()
        target_link_libraries(fuzz_${t} PRIVATE bzon_fuzz_driver)
    endif()
endforeach()

add_executable(fuzz_make_corpus make_corpus.c)
target_link_libraries(fuzz_make_corpus PRIVATE bzon_fuzz_common bzon_options)

if(BZON_BUILD_TESTS)
    set(corpus ${CMAKE_CURRENT_BINARY_DIR}/corpus)
    add_test(NAME fuzz_corpus COMMAND fuzz_make_corpus ${PROJECT_SOURCE_DIR} ${corpus})
    set_tests_properties(fuzz_corpus PROPERTIES FIXTURES_SETUP fuzz_corpus)
    set(dirs_decode container)
    set(dirs_reader container)
    set(dirs_encode encode)
    set(dirs_almanac_json almanac_json)
    set(dirs_bzal bzal)
    set(dirs_json_parse json_parse)
    set(BZON_FUZZ_SMOKE_RUNS 3000 CACHE STRING "Mutations per fuzz target in ctest")
    foreach(t ${BZON_FUZZ_TARGETS})
        # A scratch copy of the seeds: libFuzzer adds new inputs to its first corpus directory.
        add_test(NAME fuzz_${t}
            COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_BINARY_DIR}
                    $<TARGET_FILE:fuzz_${t}> -runs=${BZON_FUZZ_SMOKE_RUNS} -seed=1 ${corpus}/${dirs_${t}})
        set_tests_properties(fuzz_${t} PROPERTIES FIXTURES_REQUIRED fuzz_corpus)
    endforeach()
endif()

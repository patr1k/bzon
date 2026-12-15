function(bzon_add_test name)
    add_executable(${name} ${name}.c)
    # Tests may use the library's internal headers (block layout, lookup helpers).
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/src)
    target_link_libraries(${name} PRIVATE bzon bzon_options)
    target_compile_definitions(${name} PRIVATE BZON_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_test(NAME ${name} COMMAND ${name})
endfunction()

bzon_add_test(test_almanac)
bzon_add_test(test_json)
bzon_add_test(test_almanac_json)
bzon_add_test(test_encode)
bzon_add_test(test_decode)

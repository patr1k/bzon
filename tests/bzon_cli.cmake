# Command-line behaviour of bzon: -DBZON=... -DBZONC=... -DEDIT=<bytes_edit> -DSRC=... -DWORK=...
# -DZLIB=ON|OFF (whether this build has zlib)
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(A "${SRC}/samples/employees.almanac.json")
set(J "${SRC}/samples/employees.json")

# run(<exit code> <stdout regex> <stderr regex> args...)
function(run code out_re err_re)
    execute_process(COMMAND "${BZON}" ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc STREQUAL code)
        message(FATAL_ERROR "bzon ${ARGN}: exit ${rc}, expected ${code}\nstdout: ${out}\nstderr: ${err}")
    endif()
    if(NOT out MATCHES "${out_re}")
        message(FATAL_ERROR "bzon ${ARGN}: stdout does not match '${out_re}':\n${out}")
    endif()
    if(NOT err MATCHES "${err_re}")
        message(FATAL_ERROR "bzon ${ARGN}: stderr does not match '${err_re}':\n${err}")
    endif()
endfunction()

function(same a b)
    file(READ "${a}" x HEX)
    file(READ "${b}" y HEX)
    if(NOT x STREQUAL y)
        message(FATAL_ERROR "${a} and ${b} differ")
    endif()
endfunction()

function(edit)
    execute_process(COMMAND "${EDIT}" ${ARGN} RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR "bytes_edit ${ARGN} failed")
    endif()
endfunction()

# Round trips: JSON -> BZON -> JSON -> BZON gives the same bytes, plain and compressed.
run(0 "^$" "^$" encode -a "${A}" "${J}" -o "${WORK}/e.bzon")
run(0 "^$" "^$" decode -a "${A}" "${WORK}/e.bzon" -o "${WORK}/e.json")
run(0 "^$" "^$" encode -a "${A}" "${WORK}/e.json" -o "${WORK}/e2.bzon")
same("${WORK}/e.bzon" "${WORK}/e2.bzon")
run(0 "^$" "^$" decode -a "${A}" "${WORK}/e.bzon" -o "${WORK}/pretty.json" --pretty)
run(0 "^$" "^$" encode -a "${A}" "${WORK}/pretty.json" -o "${WORK}/e3.bzon")
same("${WORK}/e.bzon" "${WORK}/e3.bzon")
if(ZLIB)
    run(0 "^$" "^$" encode -a "${A}" "${J}" -o "${WORK}/z.bzon" -z --level 9)
    run(0 "^$" "^$" decode -a "${A}" "${WORK}/z.bzon" -o "${WORK}/z.json")
    same("${WORK}/e.json" "${WORK}/z.json")
    run(0 "valid \\(" "^$" validate -a "${A}" "${WORK}/z.bzon" --utf8)
else()
    run(1 "^$" "employees\\.json: error: this build has no zlib" encode -a "${A}" "${J}" -o "${WORK}/z.bzon" -z)
    file(COPY_FILE "${WORK}/e.bzon" "${WORK}/z.bzon")
endif()

# stdin and stdout; a .bzal almanac works like the JSON one.
execute_process(COMMAND "${BZON}" decode -a "${A}" - INPUT_FILE "${WORK}/e.bzon"
                OUTPUT_FILE "${WORK}/stdin.json" RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "decode from stdin failed")
endif()
same("${WORK}/e.json" "${WORK}/stdin.json")
execute_process(COMMAND "${BZONC}" "${A}" -o "${WORK}/e.bzal" RESULT_VARIABLE rc)
run(0 "^$" "^$" decode -a "${WORK}/e.bzal" "${WORK}/e.bzon" -o "${WORK}/bzal.json")
same("${WORK}/e.json" "${WORK}/bzal.json")

# get
run(0 "^\"Jodi Reyes\"\n$" "^$" get -a "${A}" "${WORK}/e.bzon" /0/employee/name)
run(0 "^Jodi Reyes$" "^$" get -a "${A}" "${WORK}/z.bzon" /0/employee/name --raw)
run(0 "^\"In Progress\"\n$" "^$" get -a "${A}" "${WORK}/e.bzon" /0/employee/projects/0/tasks/0/status)
run(0 "^{\n  \"id\": \"D086\",\n" "^$" get -a "${A}" "${WORK}/e.bzon" /0/employee/department --pretty)
run(1 "^$" "/0/nope: no such value" get -a "${A}" "${WORK}/e.bzon" /0/nope)
run(1 "^$" "/99: no such value" get -a "${A}" "${WORK}/e.bzon" /99)
run(2 "^$" "--raw needs a string or blob" get -a "${A}" "${WORK}/e.bzon" /0 --raw)

# inspect
run(0 "header     version 1, almanac 0x2abb, flags 0x10: W=2 I=1, CRC-32\nschema     0xa6a811b0 \\(matches\\)\nchecksum   0x[0-9a-f]+ \\(matches\\).*\n +42 +10  /0/employee/name +string, 10 bytes \"Jodi Reyes\" \\(key 3\\)\n.*\\.\\.\\. 4 more elements\n\nvalid\n$"
    "^$" inspect -a "${A}" "${WORK}/e.bzon" --items 2)
if(ZLIB)
    # The inflated data section is the stored container without its header and CRC-32.
    file(SIZE "${WORK}/e.bzon" stored_size)
    math(EXPR data_size "${stored_size} - 14")
    run(0 "zlib stream of [0-9]+ bytes, inflating to ${data_size}" "^$" inspect -a "${A}" "${WORK}/z.bzon" --depth 0)
endif()

# Corruption: a CRC mismatch; and, without a checksum, a bad length found by validation.
file(COPY_FILE "${WORK}/e.bzon" "${WORK}/bad.bzon")
edit("${WORK}/bad.bzon" set 44 0x41)
run(1 "^$" "CRC-32 does not match" validate -a "${A}" "${WORK}/bad.bzon")
run(1 "does NOT match" "" inspect -a "${A}" "${WORK}/bad.bzon")
run(0 "^$" "^$" encode -a "${A}" "${J}" -o "${WORK}/nocrc.bzon" --no-checksum)
edit("${WORK}/nocrc.bzon" set 40 0xff)
run(1 "^$" "malformed container: .* \\(at /0/employee, byte [0-9]+\\)" validate -a "${A}" "${WORK}/nocrc.bzon")
run(1 "^$" "malformed container" decode -a "${A}" "${WORK}/nocrc.bzon")
run(1 "\ninvalid: malformed container" "" inspect -a "${A}" "${WORK}/nocrc.bzon")
edit("${WORK}/nocrc.bzon" truncate 3)
run(1 "^$" "shorter than its header" validate -a "${A}" "${WORK}/nocrc.bzon")
run(1 "^$" "almanac" validate -a "${SRC}/samples/bios.almanac.json" "${WORK}/e.bzon")

# A changed almanac with the same $id is caught by the fingerprint.
file(READ "${A}" text)
string(REPLACE "\"u16\"" "\"s16\"" text "${text}")
file(WRITE "${WORK}/edited.almanac.json" "${text}")
run(1 "^$" "almanac 0x2abb has changed since the container was written"
    validate -a "${WORK}/edited.almanac.json" "${WORK}/e.bzon")
run(1 "does NOT match the given almanac" "has changed" inspect -a "${WORK}/edited.almanac.json" "${WORK}/e.bzon")
# A file in the draft format.
file(COPY_FILE "${WORK}/e.bzon" "${WORK}/v0.bzon")
edit("${WORK}/v0.bzon" set 2 0)
run(1 "^$" "unknown format version 0" validate -a "${A}" "${WORK}/v0.bzon")
run(1 "version 0, but this tool reads version 1" "^$" inspect -a "${A}" "${WORK}/v0.bzon")

# The limit on inflated data, when writing and when reading.
if(ZLIB)
    run(1 "^$" "exceeds max_uncompressed_size" encode -a "${A}" "${J}" -o "${WORK}/big.bzon" -z --max-size 1K)
    run(0 "^$" "^$" encode -a "${A}" "${J}" -o "${WORK}/big.bzon" -z --max-size 1M)
    run(1 "^$" "exceeds max_uncompressed_size" validate -a "${A}" "${WORK}/big.bzon" --max-size 1K)
    run(1 "" "exceeds max_uncompressed_size" inspect -a "${A}" "${WORK}/big.bzon" --max-size 1K)
    run(0 "valid" "^$" validate -a "${A}" "${WORK}/big.bzon" --max-size 1M)
endif()
foreach(bad 0 x 1X 1KB -1 99999999999G)
    run(2 "" "--max-size needs a size" validate -a "${A}" "${WORK}/e.bzon" --max-size ${bad})
endforeach()

# Encoding errors point into the JSON.
run(1 "^$" "bad_doc\\.json:3:54: error: expected string, got integer \\(at /0/employee/department/name\\)"
    encode -a "${A}" "${SRC}/tests/data/bad_doc.json" -o "${WORK}/x.bzon")
if(EXISTS "${WORK}/x.bzon")
    message(FATAL_ERROR "output written despite the error")
endif()

file(WRITE "${WORK}/atlas_bad.json" "{\"stats\": {\"a/b\": 70000}}")
# Maps: keys come back sorted, a pointer segment names a key, and inspect lists entries.
set(MA "${SRC}/tests/data/atlas.almanac.json")
run(0 "^$" "^$" encode -a "${MA}" "${SRC}/tests/data/atlas.json" -o "${WORK}/m.bzon")
run(0 "^{\"stats\":{\"\":7,\"HP\":65535,\"hp\":100,\"hp2\":1,\"mp\":30},\"textures\":{\"empty\":\"\",\"noise~1\":"
    "^$" decode -a "${MA}" "${WORK}/m.bzon")
run(0 "^$" "^$" decode -a "${MA}" "${WORK}/m.bzon" -o "${WORK}/m.json")
run(0 "^$" "^$" encode -a "${MA}" "${WORK}/m.json" -o "${WORK}/m2.bzon")
same("${WORK}/m.bzon" "${WORK}/m2.bzon")
run(0 "valid \\(" "^$" validate -a "${MA}" "${WORK}/m.bzon" --utf8)
run(0 "^100\n$" "^$" get -a "${MA}" "${WORK}/m.bzon" /stats/hp)
run(0 "^7\n$" "^$" get -a "${MA}" "${WORK}/m.bzon" /stats/)
run(0 "^{\"x\":-5,\"tags\":\\[\"player\",\"animated\"\\]}\n$" "^$" get -a "${MA}" "${WORK}/m.bzon" /sprites/hero)
run(0 "^\"x\"\n$" "^$" get -a "${MA}" "${WORK}/m.bzon" /labels/a)
run(0 "^.PNG" "^$" get -a "${MA}" "${WORK}/m.bzon" /textures/ui~1button --raw)
run(1 "^$" "/stats/nope: no such value" get -a "${MA}" "${WORK}/m.bzon" /stats/nope)
run(0 " /stats +map, 5 entries, packed values \\(key 1\\)\n.* /stats/HP +u16 65535\n.* /textures +map, 3 entries, value table \\(key 2\\)\n.* /textures/ui~1button +blob,.* /sprites/hero/x +s16 -5 \\(key 5\\)\n.* /tree/r/k/deep +map, 0 entries, value table\n.*\nvalid\n$"
    "^$" inspect -a "${MA}" "${WORK}/m.bzon")
run(0 "\\.\\.\\. 3 more entries\n" "^$" inspect -a "${MA}" "${WORK}/m.bzon" --items 2)
run(1 "^$" "atlas_bad\\.json:1:[0-9]+: error: 70000 does not fit in u16 \\(at /stats/a~1b\\)"
    encode -a "${MA}" "${WORK}/atlas_bad.json" -o "${WORK}/x.bzon")

# Maps with integer and enum keys: numeric order, keys as text in JSON and in pointers.
set(RA "${SRC}/tests/data/registry.almanac.json")
run(0 "^$" "^$" encode -a "${RA}" "${SRC}/tests/data/registry.json" -o "${WORK}/r.bzon")
run(0 "^{\"entities\":{\"0\":{\"name\":\"zero\"},\"7\":{\"name\":\"hero\"},\"300\":.*\"offsets\":{\"-128\":\"min\",\"-1\":\"neg\",\"0\":\"zero\",\"5\":\"five\",\"127\":\"max\"},\"resist\":{\"fire\":1.5,\"poison\":0.5}"
    "^$" decode -a "${RA}" "${WORK}/r.bzon")
run(0 "^$" "^$" decode -a "${RA}" "${WORK}/r.bzon" -o "${WORK}/r.json")
run(0 "^$" "^$" encode -a "${RA}" "${WORK}/r.json" -o "${WORK}/r2.bzon")
same("${WORK}/r.bzon" "${WORK}/r2.bzon")
run(0 "valid \\(" "^$" validate -a "${RA}" "${WORK}/r.bzon" --utf8)
run(0 "^\"bat\"\n$" "^$" get -a "${RA}" "${WORK}/r.bzon" /entities/300/name)
run(0 "^\"min\"\n$" "^$" get -a "${RA}" "${WORK}/r.bzon" /offsets/-128)
run(0 "^0.5\n$" "^$" get -a "${RA}" "${WORK}/r.bzon" /resist/poison)
run(0 "^false\n$" "^$" get -a "${RA}" "${WORK}/r.bzon" /big/18446744073709551615/-1)
run(1 "^$" "/entities/0300: no such value" get -a "${RA}" "${WORK}/r.bzon" /entities/0300)
run(1 "^$" "/resist/ice: no such value" get -a "${RA}" "${WORK}/r.bzon" /resist/ice)
run(0 " /entities +map, 4 entries, u32 keys, value table \\(key 1\\)\n.* /entities/300/hp +u16 7 \\(key 3\\)\n.* /offsets +map, 5 entries, s8 keys, value table \\(key 4\\)\n.* /offsets/-128 +string, 3 bytes \"min\"\n.* /resist +map, 2 entries, enum keys, packed values \\(key 5\\)\n.* /resist/poison +f32 0.5\n.* /names +map, 2 entries, packed values \\(key 10\\)\n.*\nvalid\n$"
    "^$" inspect -a "${RA}" "${WORK}/r.bzon")
file(WRITE "${WORK}/reg_bad.json" "{\"entities\": {\"7\": {\"name\": \"a\"}, \"007\": {\"name\": \"b\"}}}")
run(1 "^$" "reg_bad\\.json:1:[0-9]+: error: map key is not an unsigned integer in plain decimal \\(like \"42\"\\) \\(at /entities/007\\)"
    encode -a "${RA}" "${WORK}/reg_bad.json" -o "${WORK}/x.bzon")

# Usage errors.
run(2 "" "unknown command frob" frob)
run(2 "" "needs -a ALMANAC" decode "${WORK}/e.bzon")
run(2 "" "encode needs -o FILE" encode -a "${A}" "${J}")
run(2 "" "--raw applies to get" decode -a "${A}" "${WORK}/e.bzon" --raw)
run(2 "" "apply to encode" decode -a "${A}" "${WORK}/e.bzon" -z)
run(2 "" "--level needs a number" encode -a "${A}" "${J}" -o "${WORK}/x" --level 11)
run(2 "" "get needs an input file and a JSON pointer" get -a "${A}" "${WORK}/e.bzon")

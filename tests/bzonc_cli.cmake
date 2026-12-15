# Command-line behaviour of bzonc: -DBZONC=... -DSRC=<source dir> -DWORK=<dir>
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
set(D "${SRC}/tests/data")
set(S "${SRC}/samples")

# run(<expected exit code> <stdout regex> <stderr regex> args...)
function(run code out_re err_re)
    execute_process(COMMAND "${BZONC}" ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    if(NOT rc STREQUAL code)
        message(FATAL_ERROR "bzonc ${ARGN}: exit ${rc}, expected ${code}\nstdout: ${out}\nstderr: ${err}")
    endif()
    if(NOT out MATCHES "${out_re}")
        message(FATAL_ERROR "bzonc ${ARGN}: stdout does not match '${out_re}':\n${out}")
    endif()
    if(NOT err MATCHES "${err_re}")
        message(FATAL_ERROR "bzonc ${ARGN}: stderr does not match '${err_re}':\n${err}")
    endif()
endfunction()

function(same a b)
    file(READ "${a}" x HEX)
    file(READ "${b}" y HEX)
    if(NOT x STREQUAL y)
        message(FATAL_ERROR "${a} and ${b} differ")
    endif()
endfunction()

# Almanac IDs (SPEC 4.6).
run(0 "^0x6d93\n$" "^$" --id "game/scene-v1")

# --check: silent on success; file:line:column on errors; exit 1.
run(0 "^$" "^$" "${D}/scene.almanac.json" --check)
run(1 "^$" "bad\\.almanac\\.json:5:20: error: unknown type \"u33\".* \\(at /properties/x/type\\)" "${D}/bad.almanac.json" --check)
run(1 "^$" "cannot open" "${D}/missing.almanac.json" --check)

# --dump
run(0 "id        0x6d93\nschema    0x9feb1d32 \\(fingerprint\\)\n.*\\$defs/vec3  array, fixed 12 bytes\n.*    3  #/\\$defs/node/mesh +string, nullable\n"
    "^$" "${D}/scene.almanac.json" --dump)

# Usage errors: exit 2.
run(2 "" "nothing to do" "${D}/scene.almanac.json")
run(2 "" "unknown option --frobnicate" "${D}/scene.almanac.json" --frobnicate)
run(2 "" "cannot tell the format" "${D}/scene.almanac.json" -o "${WORK}/x.txt")
run(2 "" "apply to header output" "${D}/scene.almanac.json" -o "${WORK}/x.bzal" --split)
run(2 "" "--endian applies" "${D}/scene.almanac.json" -o "${WORK}/x.json" --endian big)
run(2 "" "unknown --endian" "${D}/scene.almanac.json" -o "${WORK}/x.bzal" --endian middle)
run(2 "" "cannot be combined" "${D}/scene.almanac.json" -o "${WORK}/x.h" --split --no-data)
run(2 "" "needs a value" "${D}/scene.almanac.json" -o)

# Name collisions name both sources, and write nothing.
run(1 "" "COLLIDE_KEY_A_B comes from both /properties/a/properties/b and /properties/a_b"
    "${D}/collide.almanac.json" -o "${WORK}/collide.h")
if(EXISTS "${WORK}/collide.h")
    message(FATAL_ERROR "a header was written despite the error")
endif()
run(1 "" "enums at /properties/job/properties/status and /properties/task/properties/status would both be named"
    "${D}/enum_conflict.almanac.json" -o "${WORK}/conflict.h")

# .bzal and JSON round trips; output from a .bzal input equals output from the JSON.
run(0 "^$" "^$" "${S}/employees.almanac.json" -o "${WORK}/e.bzal")
run(0 "^$" "^$" "${S}/employees.almanac.json" -o "${WORK}/e1.json")
run(0 "^$" "^$" "${WORK}/e.bzal" -o "${WORK}/e2.json")
same("${WORK}/e1.json" "${WORK}/e2.json")
run(0 "^$" "^$" "${WORK}/e1.json" -o "${WORK}/e3.json")
same("${WORK}/e1.json" "${WORK}/e3.json")
run(0 "^$" "^$" "${WORK}/e.bzal" -o "${WORK}/alm_e.h")
run(0 "^$" "^$" "${S}/employees.almanac.json" -o "${WORK}/alm_e2.h" --prefix alm_e)
file(READ "${WORK}/alm_e.h" a)
file(READ "${WORK}/alm_e2.h" b)
string(REPLACE "employees.almanac.json" "e.bzal" b "${b}")
string(REPLACE "alm_e2.h" "alm_e.h" b "${b}")
if(NOT a STREQUAL b)
    message(FATAL_ERROR "headers from .bzal and JSON input differ")
endif()
# A big-endian .bzal is written, but this (little-endian) library refuses to load it.
run(0 "^$" "^$" "${S}/employees.almanac.json" -o "${WORK}/be.bzal" --endian big)
run(1 "" "different byte order" "${WORK}/be.bzal" --check)
# Explicit --format, and the depfile.
run(0 "^$" "^$" "${D}/scene.almanac.json" -o "${WORK}/scene.inc" --format header --prefix scene
    --depfile "${WORK}/scene.d")
file(READ "${WORK}/scene.d" dep)
if(NOT dep STREQUAL "${WORK}/scene.inc: ${D}/scene.almanac.json\n")
    message(FATAL_ERROR "unexpected depfile: ${dep}")
endif()
run(0 "^$" "^$" "${D}/scene.almanac.json" -o "${WORK}/s.h" --split --depfile "${WORK}/s.d")
file(READ "${WORK}/s.d" dep)
if(NOT dep STREQUAL "${WORK}/s.h ${WORK}/s.c: ${D}/scene.almanac.json\n")
    message(FATAL_ERROR "unexpected depfile: ${dep}")
endif()

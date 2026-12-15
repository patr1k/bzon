# Run bzonc and compare its output files with tests/golden.
#   -DBZONC=... -DINPUT=... -DOUTPUT=<file name> -DWORK=<dir> -DGOLDEN=<dir>
#   -DARGS=<;-list> -DFILES=<;-list of file names to compare>
# Set the environment variable BZON_UPDATE_GOLDEN=1 to rewrite the golden files.
file(MAKE_DIRECTORY "${WORK}")
execute_process(COMMAND "${BZONC}" "${INPUT}" -o "${WORK}/${OUTPUT}" ${ARGS}
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "bzonc failed (${rc}): ${err}")
endif()
foreach(f ${FILES})
    if(DEFINED ENV{BZON_UPDATE_GOLDEN})
        file(COPY "${WORK}/${f}" DESTINATION "${GOLDEN}")
        message(STATUS "updated ${GOLDEN}/${f}")
        continue()
    endif()
    file(READ "${WORK}/${f}" got)
    file(READ "${GOLDEN}/${f}" want)
    if(NOT got STREQUAL want)
        message(FATAL_ERROR "${f} differs from the golden file:\n  diff -u ${GOLDEN}/${f} ${WORK}/${f}\n"
                            "If the change is intended, rerun with BZON_UPDATE_GOLDEN=1.")
    endif()
endforeach()

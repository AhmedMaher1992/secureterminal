# Skip bookkeeping for the QtTest suites (see tests/CMakeLists.txt).
#   MODE=reset   remove the per-test result files of the previous run
#   MODE=report  print every SKIP line (suite::function() reason) and write Testing/skip-summary.txt
# Every QtTest also writes its plain-text result to ${LOG_DIR}/qtest/<test>.txt.
cmake_minimum_required(VERSION 3.25)

if(MODE STREQUAL "reset")
    file(REMOVE_RECURSE "${LOG_DIR}/qtest")
    file(MAKE_DIRECTORY "${LOG_DIR}/qtest")
    file(REMOVE "${LOG_DIR}/skip-summary.txt")
    return()
endif()

file(GLOB results "${LOG_DIR}/qtest/*.txt")
list(FILTER results EXCLUDE REGEX "\.console\.txt$")
list(SORT results)
set(lines "")
set(suites 0)
foreach(f IN LISTS results)
    file(STRINGS "${f}" skips REGEX "^SKIP   : ")
    if(skips)
        get_filename_component(test "${f}" NAME_WE)
        math(EXPR suites "${suites} + 1")
        foreach(s IN LISTS skips)
            string(REGEX REPLACE "^SKIP   : " "" s "${s}")
            string(APPEND lines "  ${test}: ${s}\n")
        endforeach()
    endif()
endforeach()

list(LENGTH results ran)
if(lines STREQUAL "")
    set(text "Skip summary: no skips in ${ran} QtTest suites.\n")
else()
    set(text "Skip summary: ${suites} of ${ran} QtTest suites skipped something:\n${lines}")
endif()
file(WRITE "${LOG_DIR}/skip-summary.txt" "${text}")
message("${text}")

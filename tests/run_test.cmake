# Runs one CTest entry and keeps its complete output on disk, whatever happens to the process.
#
#   cmake -DEXE=<path> -DNAME=<test> -DLOG_DIR=<build>/Testing [-DQTEST=ON] [-DARGS=a|b] -P run_test.cmake
#
# The child's stdout and stderr go straight to <LOG_DIR>/qtest/<NAME>.console.txt through the file handle the child
# writes to, so the log survives a crash, an abort or a kill of this wrapper. QtTest suites additionally write their
# own plain-text result to <LOG_DIR>/qtest/<NAME>.txt (read by skip_summary.cmake). The console log ends with the exit
# code, or with the crash/timeout reason. When the run fails, both files are copied to
# <LOG_DIR>/qtest-failures/<NAME>-<time>-<random>/, which the next ctest run does not clear.
#
# ST_TEST_TIMEOUT (seconds, set per test from its CTest TIMEOUT) lets the wrapper stop the child itself, 20 s before
# CTest would kill the wrapper, so even a hung test leaves a log with the reason.
cmake_minimum_required(VERSION 3.25)

if(NOT EXE OR NOT NAME OR NOT LOG_DIR)
    message(FATAL_ERROR "run_test.cmake: EXE, NAME and LOG_DIR are required")
endif()

set(out_dir "${LOG_DIR}/qtest")
if(DEFINED ENV{ST_TEST_LOG_DIR})
    # Stress runs give each repetition its own directory so parallel copies of one suite do not share files.
    set(out_dir "$ENV{ST_TEST_LOG_DIR}")
endif()
file(MAKE_DIRECTORY "${out_dir}")
set(console "${out_dir}/${NAME}.console.txt")
set(result "${out_dir}/${NAME}.txt")

set(cmd "${EXE}")
if(QTEST)
    list(APPEND cmd -o -,txt -o "${result},txt")
endif()
if(ARGS)
    string(REPLACE "|" ";" ARGS "${ARGS}")
    list(APPEND cmd ${ARGS})
endif()

set(timeout_args "")
if(DEFINED ENV{ST_TEST_TIMEOUT} AND "$ENV{ST_TEST_TIMEOUT}" GREATER 60)
    math(EXPR limit "$ENV{ST_TEST_TIMEOUT} - 20")
    set(timeout_args TIMEOUT ${limit})
endif()

string(TIMESTAMP started "%Y-%m-%d %H:%M:%S")
file(WRITE "${console}" "")
execute_process(COMMAND ${cmd}
    OUTPUT_FILE "${console}"
    ERROR_FILE "${console}"
    RESULT_VARIABLE rc
    ${timeout_args})
string(TIMESTAMP finished "%Y-%m-%d %H:%M:%S")
file(APPEND "${console}" "\n[run_test] ${NAME}: started ${started}, finished ${finished}, result: ${rc}\n")

# Echo the captured output for CTest (its pass/fail/skip regular expressions and --output-on-failure read it).
execute_process(COMMAND "${CMAKE_COMMAND}" -E cat "${console}")

if(NOT rc STREQUAL "0")
    string(TIMESTAMP stamp "%Y%m%d-%H%M%S")
    string(RANDOM LENGTH 6 ALPHABET "0123456789abcdef" tag)
    set(keep "${LOG_DIR}/qtest-failures/${NAME}-${stamp}-${tag}")
    file(MAKE_DIRECTORY "${keep}")
    file(COPY "${console}" DESTINATION "${keep}")
    if(EXISTS "${result}")
        file(COPY "${result}" DESTINATION "${keep}")
    endif()
    message(FATAL_ERROR "[run_test] ${NAME} failed (${rc}); logs kept in ${keep}")
endif()

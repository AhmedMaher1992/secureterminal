# Standalone replay runner: always built, runs under CTest.
add_executable(fuzz_parser_replay fuzz_parser.cpp)
target_compile_definitions(fuzz_parser_replay PRIVATE ST_FUZZ_STANDALONE)
target_link_libraries(fuzz_parser_replay PRIVATE st_termcore)
st_apply_compiler_settings(fuzz_parser_replay)
st_add_wrapped_test(fuzz_parser_replay fuzz_parser_replay)

# libFuzzer target (Clang only; not built or run by default).
if(ST_ENABLE_LIBFUZZER)
    if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        message(FATAL_ERROR "ST_ENABLE_LIBFUZZER requires Clang")
    endif()
    add_executable(fuzz_parser fuzz_parser.cpp)
    target_link_libraries(fuzz_parser PRIVATE st_termcore)
    target_compile_options(fuzz_parser PRIVATE -fsanitize=fuzzer,address)
    target_link_options(fuzz_parser PRIVATE -fsanitize=fuzzer,address)
endif()

# Phase 10 protocol fuzzers. The replay runners are always built and run under CTest (a short deterministic campaign);
# `--seconds N` runs a timed random campaign. ST_ENABLE_MSVC_FUZZER builds coverage-guided libFuzzer targets with MSVC's
# /fsanitize=fuzzer on top of an ASan build (use the "fuzz" preset; the targets are fuzz_<name>).
foreach(f IN ITEMS telnet)
    add_executable(fuzz_${f}_replay fuzz_${f}.cpp)
    target_compile_definitions(fuzz_${f}_replay PRIVATE ST_FUZZ_STANDALONE)
    target_link_libraries(fuzz_${f}_replay PRIVATE st_conn_core)
    st_apply_compiler_settings(fuzz_${f}_replay)
    st_add_wrapped_test(fuzz_${f}_replay fuzz_${f}_replay)
    if(ST_ENABLE_MSVC_FUZZER)
        add_executable(fuzz_${f} fuzz_${f}.cpp)
        target_link_libraries(fuzz_${f} PRIVATE st_conn_core)
        st_apply_compiler_settings(fuzz_${f})  # ASan comes from ST_ENABLE_ASAN (the whole build)
        target_compile_options(fuzz_${f} PRIVATE /fsanitize=fuzzer)
        target_link_options(fuzz_${f} PRIVATE /INCREMENTAL:NO)
    endif()
endforeach()

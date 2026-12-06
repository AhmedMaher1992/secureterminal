# Standalone replay runner: always built, runs under CTest.
add_executable(fuzz_parser_replay fuzz_parser.cpp)
target_compile_definitions(fuzz_parser_replay PRIVATE ST_FUZZ_STANDALONE)
target_link_libraries(fuzz_parser_replay PRIVATE st_termcore)
st_apply_compiler_settings(fuzz_parser_replay)
add_test(NAME fuzz_parser_replay COMMAND fuzz_parser_replay)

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

add_executable(bench_terminal bench_terminal.cpp)
target_link_libraries(bench_terminal PRIVATE st_ui st_termcore Qt6::Widgets)
st_apply_compiler_settings(bench_terminal)

add_executable(bench_workspace bench_workspace.cpp)
target_link_libraries(bench_workspace PRIVATE st_ui st_sessions st_workspace Qt6::Widgets psapi)
st_apply_compiler_settings(bench_workspace)

add_executable(bench_productivity bench_productivity.cpp)
target_link_libraries(bench_productivity PRIVATE st_ui st_sessions st_workspace Qt6::Widgets psapi)
st_apply_compiler_settings(bench_productivity)

add_executable(bench_sessions bench_sessions.cpp)
target_link_libraries(bench_sessions PRIVATE st_ui st_sessions Qt6::Widgets)
st_apply_compiler_settings(bench_sessions)

if(WIN32)
    add_executable(bench_localshell bench_localshell.cpp)
    target_link_libraries(bench_localshell PRIVATE st_shell st_terminal Qt6::Core)
    st_apply_compiler_settings(bench_localshell)
endif()

# Keeps the benchmark building and running in CI at reduced sizes.
st_add_wrapped_test(bench_terminal_smoke bench_terminal ARGS --quick --only=ADEG)
if(WIN32)
    get_target_property(_qt_core_loc Qt6::Core IMPORTED_LOCATION_RELEASE)
    if(_qt_core_loc)
        get_filename_component(_qt_bin "${_qt_core_loc}" DIRECTORY)
        set_tests_properties(bench_terminal_smoke PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin}")
        if(ST_HAVE_SSH)
            get_target_property(_ssh_dll_b ssh IMPORTED_LOCATION_RELEASE)
            get_filename_component(_ssh_bin_b "${_ssh_dll_b}" DIRECTORY)
            set_property(TEST bench_terminal_smoke APPEND PROPERTY
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_b}")
        endif()
    endif()
endif()

if(ST_HAVE_SSH)
    add_executable(bench_forwarding bench_forwarding.cpp)
    target_include_directories(bench_forwarding PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../unit)
    target_compile_definitions(bench_forwarding PRIVATE ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/../ssh/test_server.py")
    target_link_libraries(bench_forwarding PRIVATE st_forwarding st_sftp st_ssh st_ui Qt6::Core Qt6::Test psapi ws2_32)
    st_apply_compiler_settings(bench_forwarding)
endif()

# Phase 11: macro wait steps during an output flood (raw TCP pane against a loopback flood peer).
add_executable(bench_macros bench_macros.cpp)
target_include_directories(bench_macros PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../unit)
target_link_libraries(bench_macros PRIVATE st_ui st_sessions st_conn st_workspace Qt6::Widgets Qt6::Test ws2_32)
st_apply_compiler_settings(bench_macros)

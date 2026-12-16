cmake_minimum_required(VERSION 3.25)

# Qt platform of the UI suites (Phase 12): offscreen by default, so they need no desktop. Configure with
# -DST_UI_TEST_QPA=windows to run every UI suite on the real Windows platform (windows open on the desktop).
set(ST_UI_TEST_QPA "offscreen" CACHE STRING "QT_QPA_PLATFORM for the UI test suites (offscreen or windows)")

# Registers a CTest entry that runs through run_test.cmake (see that file): the entry always leaves its complete
# output on disk, also when it fails, crashes or hangs. QTEST adds QtTest's console and file reporters.
function(st_add_wrapped_test name target)
    cmake_parse_arguments(W "QTEST" "" "ARGS" ${ARGN})
    set(_qtest OFF)
    if(W_QTEST)
        set(_qtest ON)
    endif()
    string(REPLACE ";" "|" _args "${W_ARGS}")  # run_test.cmake splits on "|": a ";" would split the -D argument
    add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} "-DEXE=$<TARGET_FILE:${target}>" -DNAME=${name}
             "-DLOG_DIR=${CMAKE_BINARY_DIR}/Testing" -DQTEST=${_qtest} "-DARGS=${_args}"
             -P "${PROJECT_SOURCE_DIR}/tests/run_test.cmake")
endfunction()

# Each test is a standalone QtTest executable registered with CTest.
function(st_add_test name)
    add_executable(${name} unit/${name}.cpp unit/first_show.cpp)
    target_link_libraries(${name} PRIVATE ${ARGN} Qt6::Test Qt6::Gui)  # Qt6::Gui for unit/first_show.cpp (Phase 12)
    target_include_directories(${name} PRIVATE unit)
    st_apply_compiler_settings(${name})
    # run_test.cmake keeps the full console output in Testing/qtest/<name>.console.txt and the QtTest result in
    # Testing/qtest/<name>.txt (for the skip summary), and copies both to Testing/qtest-failures/ when the run fails or
    # crashes. The output is echoed to the console for ctest and its regexes.
    st_add_wrapped_test(${name} ${name} QTEST)
    # A QtTest whose initTestCase() skips ran nothing: report it as Skipped, not Passed. The summary test below
    # lists every skip with its reason at the end of the run.
    set_tests_properties(${name} PROPERTIES
        SKIP_REGULAR_EXPRESSION "SKIP   : [A-Za-z0-9_]+::initTestCase\\(\\)"
        FIXTURES_REQUIRED st_skip_summary)
    if(WIN32)
        # Resolve Qt DLLs without deploying them next to each test binary.
        get_target_property(_qt_core_loc Qt6::Core IMPORTED_LOCATION_RELEASE)
        if(_qt_core_loc)
            get_filename_component(_qt_bin "${_qt_core_loc}" DIRECTORY)
            set_tests_properties(${name} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_qt_bin}")
        endif()
    endif()
endfunction()

st_add_test(test_redaction st_common)
st_add_test(test_logger st_common)
st_add_test(test_settings st_app)
st_add_test(test_transport st_terminal)
st_add_test(test_recorder st_terminal)
st_add_test(test_secret_prompt st_terminal)
st_add_test(test_layering Qt6::Core)
target_compile_definitions(test_layering PRIVATE ST_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
st_add_test(test_soak_judge Qt6::Core)
target_include_directories(test_soak_judge PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
st_add_test(test_sshconfig st_ssh_core st_security)
st_add_test(test_hostkeys st_security)
st_add_test(test_portability st_sessions)
set_tests_properties(test_portability PROPERTIES TIMEOUT 900)

# Persistence (SQLite) and saved sessions. No network and no UI.
st_add_test(test_storage st_storage)
st_add_test(test_migrations st_sessions)
st_add_test(test_sessions st_sessions)
st_add_test(test_sessions_security st_sessions)
if(WIN32)
    st_add_test(test_credentials_windows st_sessions)
endif()
st_add_test(test_session_ui st_ui st_sessions)
st_add_test(test_workspace_model st_workspace)
st_add_test(test_sftp_pure st_sftp_core)
st_add_test(test_forwarding_pure st_forwarding_core)
st_add_test(test_openssh_config st_sshimport)
st_add_test(test_workspace_ui st_ui st_sessions st_workspace)
target_link_libraries(test_workspace_ui PRIVATE ws2_32)
set_tests_properties(test_workspace_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${ST_UI_TEST_QPA}" TIMEOUT 600)

set_tests_properties(test_session_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=${ST_UI_TEST_QPA}")
if(ST_HAVE_SSH AND WIN32)
    get_target_property(_ui_ssh_dll ssh IMPORTED_LOCATION_RELEASE)
    get_filename_component(_ui_ssh_bin "${_ui_ssh_dll}" DIRECTORY)
    set_property(TEST test_session_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ui_ssh_bin}")
    set_property(TEST test_workspace_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ui_ssh_bin}")
endif()
set_tests_properties(test_storage PROPERTIES TIMEOUT 300)

# SSH transport tests need libssh. Integration tests start local servers (a scriptable Python/asyncssh
# test double and Git for Windows' OpenSSH server) and skip themselves when those are unavailable.
if(ST_HAVE_SSH)
    get_target_property(_ssh_dll ssh IMPORTED_LOCATION_RELEASE)
    get_filename_component(_ssh_bin "${_ssh_dll}" DIRECTORY)
    foreach(t IN ITEMS sshlib ssh_integration ssh_realworld sshdialogs)
        st_add_test(test_${t} st_ssh st_ui)
        target_compile_definitions(test_${t} PRIVATE
            ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
            ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
        set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    endforeach()
    set_tests_properties(test_ssh_integration test_ssh_realworld PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)

    # SFTP (Phase 6): service integration tests against the asyncssh SFTP test server (no external machine needed).
    st_add_test(test_sftp_service st_sftp st_ssh st_platform_windows)
    target_compile_definitions(test_sftp_service PRIVATE ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py")
    target_link_libraries(test_sftp_service PRIVATE psapi)
    set_property(TEST test_sftp_service APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_sftp_service PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE)

    if(ST_BUILD_PUBLIC_SSH_SMOKE)
        st_add_test(test_public_sftp st_sftp st_ssh st_terminal st_termcore)
        target_compile_definitions(test_public_sftp PRIVATE
            ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py")
        target_link_libraries(test_public_sftp PRIVATE psapi)
        set_property(TEST test_public_sftp APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
        set_tests_properties(test_public_sftp PROPERTIES TIMEOUT 120 RUN_SERIAL TRUE)
    endif()


    st_add_test(test_sftp_ui st_ui st_sftp st_sessions st_ssh)
    target_compile_definitions(test_sftp_ui PRIVATE ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py")
    target_link_libraries(test_sftp_ui PRIVATE psapi)
    set_property(TEST test_sftp_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_sftp_ui PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE)
    # Forwarding and jump hosts (Phase 7): ForwardingService / JumpTunnel against local asyncssh servers.
    # Real Linux OpenSSH in Docker (tests/ssh/docker): SFTP, forwarding and a two-container ProxyJump chain.
    # Skips itself when Docker is not running.
    st_add_test(test_ssh_docker st_forwarding st_sftp st_ssh st_ui)
    target_compile_definitions(test_ssh_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_ssh_docker PRIVATE psapi ws2_32)
    set_property(TEST test_ssh_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_ssh_docker PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

    # Phase 9: SSH agent on Windows (fake named-pipe agent, fake Pageant window, in-process bridge).
    st_add_test(test_agent st_ssh)
    target_compile_definitions(test_agent PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker"
        ST_FAKE_AGENT_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/fake_agent.py")
    target_link_libraries(test_agent PRIVATE psapi ws2_32 user32)
    set_property(TEST test_agent APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin}")
    set_tests_properties(test_agent PROPERTIES TIMEOUT 600)
    st_add_test(test_agent_docker st_ui st_sessions st_ssh)
    target_compile_definitions(test_agent_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker"
        ST_FAKE_AGENT_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/fake_agent.py")
    target_link_libraries(test_agent_docker PRIVATE psapi ws2_32)
    set_property(TEST test_agent_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_agent_docker PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

    # Phase 12 part 4: key generation and the authorized_keys upload.
    st_add_test(test_keygen st_ui st_ssh st_platform_windows)
    set_property(TEST test_keygen APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_keygen PROPERTIES TIMEOUT 600)
    st_add_test(test_keys_docker st_sftp st_ssh st_platform_windows)
    target_compile_definitions(test_keys_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_keys_docker PRIVATE psapi ws2_32)
    set_property(TEST test_keys_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_keys_docker PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

    # Phase 12 part 5: editing remote files (launcher without a shell, private folder; then against Docker).
    add_executable(st_argv_probe unit/argv_probe.cpp)
    st_apply_compiler_settings(st_argv_probe)
    target_link_libraries(st_argv_probe PRIVATE shell32)
    st_add_test(test_editor_launcher st_ui st_platform_windows)
    target_compile_definitions(test_editor_launcher PRIVATE ST_ARGV_PROBE="$<TARGET_FILE:st_argv_probe>")
    add_dependencies(test_editor_launcher st_argv_probe)
    set_property(TEST test_editor_launcher APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    st_add_test(test_remote_edit_docker st_ui st_sessions st_sftp st_ssh st_app st_conn st_xfer)
    target_compile_definitions(test_remote_edit_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_remote_edit_docker PRIVATE psapi ws2_32)
    set_property(TEST test_remote_edit_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}" "QTEST_FUNCTION_TIMEOUT=set:600000")
    set_tests_properties(test_remote_edit_docker PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)

    # Phase 9: SFTP resume against Docker.
    st_add_test(test_sftp_resume_docker st_ui st_sessions st_sftp st_ssh)
    target_compile_definitions(test_sftp_resume_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_sftp_resume_docker PRIVATE psapi ws2_32)
    set_property(TEST test_sftp_resume_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}" "QTEST_FUNCTION_TIMEOUT=set:900000")
    set_tests_properties(test_sftp_resume_docker PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)

    # Phase 9: environment, startup command and logon actions against Docker.
    st_add_test(test_session_behaviour_docker st_ui st_sessions st_ssh)
    target_compile_definitions(test_session_behaviour_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_session_behaviour_docker PRIVATE psapi ws2_32)
    set_property(TEST test_session_behaviour_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_session_behaviour_docker PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)

    # Phase 9: automatic reconnect against Docker (stop/start, pause, host-key change, auth failure, 10-pane storm,
    # SFTP and forwarding). Skips itself when Docker is not running.
    st_add_test(test_reconnect_docker st_forwarding st_sftp st_ssh st_ui st_sessions)
    target_compile_definitions(test_reconnect_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_reconnect_docker PRIVATE psapi ws2_32)
    set_property(TEST test_reconnect_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}" "QTEST_FUNCTION_TIMEOUT=set:900000")
    set_tests_properties(test_reconnect_docker PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE)

    foreach(t IN ITEMS forwarding_service jump_hosts forwarding_ui)
        st_add_test(test_${t} st_forwarding st_sftp st_ssh st_ui)
        target_compile_definitions(test_${t} PRIVATE ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py")
        target_link_libraries(test_${t} PRIVATE psapi ws2_32)
        set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION
            "PATH=path_list_prepend:${_ssh_bin}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
        set_tests_properties(test_${t} PROPERTIES TIMEOUT 1500 RUN_SERIAL TRUE)
    endforeach()
endif()

# Phase 10 connection layer (raw TCP, Telnet, serial transports) against in-test peers.
st_add_test(test_conn st_conn)
# Phase 10 part 5: X/Y/ZMODEM engines.
st_add_test(test_xfer st_xfer)
set_tests_properties(test_conn PROPERTIES TIMEOUT 300)
# Phase 10 part 3: Telnet protocol, transport against the Python test double, and real telnetd in Docker.
st_add_test(test_telnet st_conn)
target_compile_definitions(test_telnet PRIVATE ST_TELNET_DOUBLE="${CMAKE_CURRENT_SOURCE_DIR}/telnet/telnet_double.py")
set_tests_properties(test_telnet PROPERTIES TIMEOUT 300)
if(ST_HAVE_SSH)
    st_add_test(test_telnet_docker st_conn st_ssh st_ui)
    target_compile_definitions(test_telnet_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_telnet_docker PRIVATE psapi ws2_32)
    get_target_property(_ssh_dll_tn ssh IMPORTED_LOCATION_RELEASE)
    get_filename_component(_ssh_bin_tn "${_ssh_dll_tn}" DIRECTORY)
    set_property(TEST test_telnet_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin_tn}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    set_tests_properties(test_telnet_docker PROPERTIES TIMEOUT 900 RUN_SERIAL TRUE)
endif()
# Phase 10 part 5: X/Y/ZMODEM against lrzsz in the Linux test container, over SSH and Telnet.
if(ST_HAVE_SSH)
    st_add_test(test_xfer_docker st_ui st_sessions st_conn st_xfer st_ssh)
    target_compile_definitions(test_xfer_docker PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    target_link_libraries(test_xfer_docker PRIVATE psapi ws2_32)
    # Single functions run longer than QtTest's default 300 s (1 GiB both ways; stop-and-wait X/YMODEM).
    set_property(TEST test_xfer_docker APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin_tn}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}" "QTEST_FUNCTION_TIMEOUT=set:1800000")
    set_tests_properties(test_xfer_docker PROPERTIES TIMEOUT 2400 RUN_SERIAL TRUE)
endif()
# Phase 10 part 4: serial transport against the in-process overlapped double (no COM port needed).
st_add_test(test_serial st_ui st_sessions st_conn st_app)
set_property(TEST test_serial APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
set_tests_properties(test_serial PROPERTIES TIMEOUT 300)
if(ST_HAVE_SSH)
    get_target_property(_ssh_dll_ser ssh IMPORTED_LOCATION_RELEASE)
    get_filename_component(_ssh_bin_ser "${_ssh_dll_ser}" DIRECTORY)
    set_property(TEST test_serial APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_ser}")
endif()
st_add_test(test_conn_ui st_ui st_sessions st_conn)
set_property(TEST test_conn_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
set_tests_properties(test_conn_ui PROPERTIES TIMEOUT 300)
# Phase 10 part 5: X/Y/ZMODEM in the application (raw TCP panes against loopback peers running an engine).
st_add_test(test_xfer_ui st_ui st_sessions st_conn st_xfer st_app)
set_property(TEST test_xfer_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
set_tests_properties(test_xfer_ui PROPERTIES TIMEOUT 600)
if(ST_HAVE_SSH)
    get_target_property(_ssh_dll_conn ssh IMPORTED_LOCATION_RELEASE)
    get_filename_component(_ssh_bin_conn "${_ssh_dll_conn}" DIRECTORY)
    set_property(TEST test_conn_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_xfer_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
endif()
# Phase 10 part 6: macros and buttons as data (no UI), the runner and recorder (no connection), and the application
# (raw TCP panes against loopback peers).
st_add_test(test_macros st_sessions)
st_add_test(test_macro_runner st_ui st_sessions)
st_add_test(test_macro_ui st_ui st_sessions st_conn st_xfer st_app)
set_property(TEST test_macro_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
set_tests_properties(test_macro_ui PROPERTIES TIMEOUT 300)
if(ST_HAVE_SSH)
    set_property(TEST test_macro_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_macro_runner APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
endif()
# Phase 12 part 1: the literal prefilter of regular-expression waits.
st_add_test(test_authorized_keys st_ssh_core)
st_add_test(test_output_matcher st_ui)
if(ST_HAVE_SSH)
    set_property(TEST test_output_matcher APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
endif()

# Terminal engine: pure C++, linked against st_termcore only.
foreach(t IN ITEMS parser terminal unicode altscreen scrollback resize selection input corpus fuzz)
    st_add_test(test_${t} st_termcore)
endforeach()
# Real-program captures (tests/corpus/real) replayed by test_corpus.
target_compile_definitions(test_corpus PRIVATE ST_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/corpus")

# Qt-layer tests (session, key mapping, rendering). Rendering runs on the
# offscreen platform so it needs no desktop.
st_add_test(test_terminal_search st_ui)
# Phase 8b: shortcut customisation, command palette and find bar UI.
foreach(t IN ITEMS shortcuts palette_findbar profiles_ui)
    st_add_test(test_${t} st_ui)
    set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    if(ST_HAVE_SSH)
        get_target_property(_ssh_dll_p8 ssh IMPORTED_LOCATION_RELEASE)
        get_filename_component(_ssh_bin_p8 "${_ssh_dll_p8}" DIRECTORY)
        set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_p8}")
    endif()
endforeach()
set_property(TEST test_terminal_search APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")

foreach(t IN ITEMS session keymapper renderer view reconnect logon highlight)
    st_add_test(test_${t} st_ui)
    set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
    if(ST_HAVE_SSH)
        get_target_property(_ssh_dll_ui ssh IMPORTED_LOCATION_RELEASE)
        get_filename_component(_ssh_bin_ui "${_ssh_dll_ui}" DIRECTORY)
        set_property(TEST test_${t} APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_ui}")
    endif()
endforeach()

# Windows local-shell tests (ConPTY). They launch real shells and need no desktop.
if(WIN32)
    st_add_test(test_winhandle st_platform_windows)
    st_add_test(test_virtual_drag st_platform_windows)
    st_add_test(test_shellconfig st_shell shell32)
    st_add_test(test_conpty st_shell)
    st_add_test(test_localshell st_shell)
    set_tests_properties(test_conpty test_localshell PROPERTIES TIMEOUT 1200 RUN_SERIAL TRUE)
endif()

add_subdirectory(performance)
add_subdirectory(fuzz)

# Skip summary: clears the record before the first test and prints every QtTest SKIP line (test, function, reason)
# after the last one. ctest itself lists skipped tests under "The following tests did not run".
add_test(NAME skip_summary_reset COMMAND ${CMAKE_COMMAND} -DMODE=reset -DLOG_DIR=${CMAKE_BINARY_DIR}/Testing
         -P ${CMAKE_CURRENT_SOURCE_DIR}/skip_summary.cmake)
add_test(NAME skip_summary COMMAND ${CMAKE_COMMAND} -DMODE=report -DLOG_DIR=${CMAKE_BINARY_DIR}/Testing
         -P ${CMAKE_CURRENT_SOURCE_DIR}/skip_summary.cmake)
set_tests_properties(skip_summary_reset PROPERTIES FIXTURES_SETUP st_skip_summary)
set_tests_properties(skip_summary PROPERTIES FIXTURES_CLEANUP st_skip_summary)

# Pass each test's CTest timeout to run_test.cmake so it stops a hung child itself (and keeps its log) before CTest
# kills the wrapper. Tests without a TIMEOUT use CTest's default of 1500 s.
foreach(_dir IN ITEMS "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_CURRENT_SOURCE_DIR}/fuzz" "${CMAKE_CURRENT_SOURCE_DIR}/performance")
    get_property(_tests DIRECTORY "${_dir}" PROPERTY TESTS)
    foreach(_t IN LISTS _tests)
        get_test_property(${_t} TIMEOUT _to DIRECTORY "${_dir}")
        if(NOT _to)
            set(_to 1500)
        endif()
        set_property(TEST ${_t} DIRECTORY "${_dir}" APPEND PROPERTY ENVIRONMENT_MODIFICATION "ST_TEST_TIMEOUT=set:${_to}")
    endforeach()
endforeach()

# Phase 11: the one version number reaches the executable (--version prints it to redirected standard output).
st_add_wrapped_test(securet_version securet ARGS --version)
set_tests_properties(securet_version PROPERTIES PASS_REGULAR_EXPRESSION "SecureTerminal ${ST_VERSION_FULL} .commit [0-9a-f]+")

# Phase 11 part 3: Options, About and the settings that moved into settings.ini.
st_add_test(test_options_ui st_ui st_sessions st_app)
target_compile_definitions(test_options_ui PRIVATE ST_TEST_NOTICES="${PROJECT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt")
set_property(TEST test_options_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
if(ST_HAVE_SSH)
    set_property(TEST test_options_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
endif()

# Phase 11 part 7: every menu path and shortcut in the user documentation exists in the application.
st_add_test(test_user_docs st_ui st_sessions st_app)
target_compile_definitions(test_user_docs PRIVATE ST_DOCS_DIR="${PROJECT_SOURCE_DIR}" ST_BINARY_DIR="${CMAKE_BINARY_DIR}")
set_property(TEST test_user_docs APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
if(ST_HAVE_SSH)
    set_property(TEST test_user_docs APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
endif()

# Phase 12 part 2: the catalogue of every dialog, dock and bar (test-only), the screenshot gallery that drives the real
# application on the Windows platform (tools/gallery.ps1), and the automated dialog checks at 100 % and 150 %.
if(ST_HAVE_SSH)
    add_library(st_gallery_catalog STATIC gallery/Catalog.cpp gallery/Catalog.h)
    target_include_directories(st_gallery_catalog PUBLIC gallery unit)
    target_link_libraries(st_gallery_catalog PUBLIC st_ui st_sessions st_app st_conn st_xfer st_ssh Qt6::Test)
    target_compile_definitions(st_gallery_catalog PUBLIC
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    st_apply_compiler_settings(st_gallery_catalog)
    # Phase 13 part 3.1: the UI Automation walker (test-only, its own process) and the gallery's --uia mode.
    add_executable(st_uia_walk uia/uia_walk.cpp)
    st_apply_compiler_settings(st_uia_walk)
    target_link_libraries(st_uia_walk PRIVATE ole32 oleaut32 uiautomationcore)
    add_executable(st_gallery gallery/gallery_main.cpp unit/first_show.cpp)
    target_link_libraries(st_gallery PRIVATE st_gallery_catalog st_platform_windows)
    target_compile_definitions(st_gallery PRIVATE ST_UIA_WALK="$<TARGET_FILE:st_uia_walk>")
    add_dependencies(st_gallery st_uia_walk)
    # About > Third-Party Notices reads the file next to the program (both are in the same folder here).
    add_custom_command(TARGET st_gallery_catalog POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:st_gallery>"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt" "$<TARGET_FILE_DIR:st_gallery>")
    st_apply_compiler_settings(st_gallery)

    get_target_property(_qt_core_p12 Qt6::Core IMPORTED_LOCATION_RELEASE)
    get_filename_component(_qt_bin_p12 "${_qt_core_p12}" DIRECTORY)
    st_add_test(test_dialog_checks st_gallery_catalog)
    st_add_wrapped_test(test_dialog_checks_150 test_dialog_checks QTEST)
    foreach(_t test_dialog_checks test_dialog_checks_150)
        set_tests_properties(${_t} PROPERTIES TIMEOUT 900
            SKIP_REGULAR_EXPRESSION "SKIP   : [A-Za-z0-9_]+::initTestCase\(\)" FIXTURES_REQUIRED st_skip_summary)
        set_property(TEST ${_t} APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}"
            "PATH=path_list_prepend:${_ssh_bin_conn}" "PATH=path_list_prepend:${_qt_bin_p12}")
    endforeach()
    set_property(TEST test_dialog_checks_150 APPEND PROPERTY ENVIRONMENT_MODIFICATION "ST_DIALOG_SCALE=set:1.5")
endif()

# Phase 12 part 2.4: what rc1 showed badly on a real display (tab titles, first start, padding, scroll bar colours).
st_add_test(test_tab_title st_ui)
# Phase 15: several windows, moving, cloning, marks on tabs.
st_add_test(test_windows_ui st_ui st_sessions st_app st_conn st_xfer)
set_tests_properties(test_windows_ui PROPERTIES TIMEOUT 600)
set_property(TEST test_windows_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 15: snapshots, auto sessions, connect bar, recent list, notification area.
st_add_test(test_startup_ui st_ui st_sessions st_app st_conn st_xfer)
target_link_libraries(test_startup_ui PRIVATE ws2_32)
set_tests_properties(test_startup_ui PROPERTIES TIMEOUT 600)
set_property(TEST test_startup_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 15: imports from other programs, credential sets, several sessions at once, Active Sessions.
st_add_test(test_textimport st_sessions st_textimport st_platform_windows)
target_link_libraries(test_textimport PRIVATE advapi32)
st_add_test(test_session_sets st_sessions)
st_add_test(test_manager_ui st_ui st_sessions st_app st_conn st_xfer)
set_tests_properties(test_manager_ui PROPERTIES TIMEOUT 600)
set_property(TEST test_manager_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 15: locking (what is refused, what is hidden, the password).
st_add_test(test_lock st_ui st_sessions st_app st_conn st_xfer st_platform_windows)
set_tests_properties(test_lock PROPERTIES TIMEOUT 600)
set_property(TEST test_lock APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 16: the send queue (alone, and in panes with real connections).
st_add_test(test_send_queue st_ui st_sessions st_app st_conn st_xfer)
set_tests_properties(test_send_queue PROPERTIES TIMEOUT 600)
set_property(TEST test_send_queue APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 16 part 4: commands.
st_add_test(test_commands st_ui st_sessions st_app st_conn st_xfer st_storage st_platform_windows)
set_tests_properties(test_commands PROPERTIES TIMEOUT 600)
set_property(TEST test_commands APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 16 part 5: text files in and out, anti-idle.
st_add_test(test_text_files st_ui st_sessions st_app st_conn st_xfer st_storage st_platform_windows)
set_tests_properties(test_text_files PROPERTIES TIMEOUT 900)
set_property(TEST test_text_files APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
st_add_test(test_scratchpad st_ui st_sessions st_app st_platform_windows)
set_tests_properties(test_scratchpad PROPERTIES TIMEOUT 600)
set_property(TEST test_scratchpad APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
# Phase 15: marks and themes (readable dock buttons and arrows in both colour schemes).
st_add_test(test_theme_ui st_ui st_sessions st_app st_conn st_xfer)
target_include_directories(test_theme_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
set_property(TEST test_theme_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
st_add_test(test_first_run_ui st_ui st_sessions st_app st_conn st_xfer)
set_property(TEST test_first_run_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
if(ST_HAVE_SSH)
    set_property(TEST test_first_run_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_tab_title APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_theme_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_windows_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_startup_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_manager_ui APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_lock APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_scratchpad APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_send_queue APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_commands APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    set_property(TEST test_text_files APPEND PROPERTY ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_ssh_bin_conn}")
    # Phase 16: questions that open on their own while something is locked (SSH, SFTP, forwarding, transfers, logon).
    st_add_test(test_lock_questions st_ui st_sessions st_app st_conn st_xfer st_ssh st_sftp st_forwarding)
    target_compile_definitions(test_lock_questions PRIVATE ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py")
    set_tests_properties(test_lock_questions PROPERTIES TIMEOUT 900)
    set_property(TEST test_lock_questions APPEND PROPERTY ENVIRONMENT_MODIFICATION
        "PATH=path_list_prepend:${_ssh_bin_conn}" "QT_QPA_PLATFORM=set:${ST_UI_TEST_QPA}")
endif()

# Phase 12 part 3.1: crash records of the real application (diagnostics-only crash switch).
if(WIN32)
    st_add_test(test_crash_handler)
    get_target_property(_qt_core_crash Qt6::Core IMPORTED_LOCATION_RELEASE)
    get_filename_component(_qt_plugins_crash "${_qt_core_crash}/../../plugins" ABSOLUTE)
    # The build tree deploys only the windows platform plugin; the offscreen one comes from Qt's own folder.
    target_compile_definitions(test_crash_handler PRIVATE ST_SECURET_EXE="$<TARGET_FILE:securet>" ST_QT_PLUGINS="${_qt_plugins_crash}")
    add_dependencies(test_crash_handler securet)
    set_tests_properties(test_crash_handler PROPERTIES TIMEOUT 600)
    # Phase 13: the first tab when its shell cannot be started, and shell names with ".exe" (runs securet.exe).
    st_add_test(test_startup)
    target_compile_definitions(test_startup PRIVATE ST_SECURET_EXE="$<TARGET_FILE:securet>" ST_QT_PLUGINS="${_qt_plugins_crash}")
    add_dependencies(test_startup securet)
    set_tests_properties(test_startup PROPERTIES TIMEOUT 600)
endif()

# Phase 12 part 3.2: soak tool (60 minutes, 12 panes, Docker; not a CTest entry).
if(ST_HAVE_SSH AND WIN32)
    add_executable(st_soak soak/soak_main.cpp unit/first_show.cpp)
    target_include_directories(st_soak PRIVATE unit)
    target_link_libraries(st_soak PRIVATE st_ui st_sessions st_app st_conn st_xfer st_ssh Qt6::Test psapi dbghelp)
    target_compile_definitions(st_soak PRIVATE
        ST_SSH_TEST_SERVER_SCRIPT="${CMAKE_CURRENT_SOURCE_DIR}/ssh/test_server.py"
        ST_SSH_DOCKER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/ssh/docker")
    st_apply_compiler_settings(st_soak)
endif()

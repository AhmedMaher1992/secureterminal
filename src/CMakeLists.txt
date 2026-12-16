set(ST_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_library(st_common STATIC common/Logger.cpp common/Redaction.cpp)
target_include_directories(st_common PUBLIC ${ST_SRC_DIR})
find_package(Threads REQUIRED)
target_link_libraries(st_common PUBLIC Threads::Threads)
st_apply_compiler_settings(st_common)

add_library(st_security STATIC security/HostKeyStore.cpp security/HostKeyStore.h security/SecureString.h security/Sha1.cpp security/Sha1.h
    security/CredentialStore.h security/CredentialStore.cpp security/InMemoryCredentialStore.cpp
    security/InMemoryCredentialStore.h security/PasswordLock.cpp security/PasswordLock.h)
target_include_directories(st_security PUBLIC ${ST_SRC_DIR})
st_apply_compiler_settings(st_security)

add_library(st_platform STATIC platform/ProcessHardening.cpp)
target_include_directories(st_platform PUBLIC ${ST_SRC_DIR})
st_apply_compiler_settings(st_platform)

# Terminal engine: pure C++20, no Qt, no transport/UI dependencies.
add_library(st_termcore STATIC
    terminal/core/Cell.h
    terminal/core/Harness.cpp
    terminal/core/Harness.h
    terminal/core/Input.cpp
    terminal/core/Input.h
    terminal/core/LineSource.h
    terminal/core/Modes.h
    terminal/core/Parser.cpp
    terminal/core/Parser.h
    terminal/core/Screen.cpp
    terminal/core/Screen.h
    terminal/core/Scrollback.cpp
    terminal/core/Scrollback.h
    terminal/core/Selection.cpp
    terminal/core/Selection.h
    terminal/core/Terminal.cpp
    terminal/core/Terminal.h
    terminal/core/TerminalCsi.cpp
    terminal/core/TerminalReflow.cpp
    terminal/core/Unicode.cpp
    terminal/core/Unicode.h)
target_include_directories(st_termcore PUBLIC ${ST_SRC_DIR})
st_apply_compiler_settings(st_termcore)

add_library(st_terminal STATIC
    terminal/LogFileName.cpp
    terminal/LogFileName.h
    terminal/LoopbackTransport.cpp
    terminal/LoopbackTransport.h
    terminal/SecretPrompt.cpp
    terminal/SecretPrompt.h
    terminal/TerminalRecorder.cpp
    terminal/TerminalRecorder.h
    terminal/TerminalSession.cpp
    terminal/TerminalSession.h
    terminal/TerminalTransport.cpp
    terminal/TerminalTransport.h
    terminal/TerminalTypes.h)
target_include_directories(st_terminal PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_terminal PUBLIC st_termcore st_common Qt6::Core)
st_apply_compiler_settings(st_terminal)

# Windows platform layer (no Qt): RAII handles, errors, ConPTY session.
add_library(st_platform_windows STATIC
    platform/windows/ConPtyApi.cpp
    platform/windows/ConPtyApi.h
    platform/windows/ConPtySession.cpp
    platform/windows/ConPtySession.h
    platform/windows/WinError.cpp
    platform/windows/CrashHandler.cpp
    platform/windows/CrashHandler.h
    platform/windows/EditorLauncher.cpp
    platform/windows/EditorLauncher.h
    platform/windows/PrivateFile.cpp
    platform/windows/BlockingIo.cpp
    platform/windows/BlockingIo.h
    platform/windows/PrivateFile.h
    platform/windows/PuttyRegistry.cpp
    platform/windows/PuttyRegistry.h
    platform/windows/SlowHash.cpp
    platform/windows/SlowHash.h
    platform/windows/WindowsCredentialStore.cpp
    platform/windows/WindowsCredentialStore.h
    platform/windows/WinError.h
    platform/windows/WinHandle.h
    platform/windows/VirtualFileDrag.cpp
    platform/windows/VirtualFileDrag.h)
target_include_directories(st_platform_windows PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_platform_windows PUBLIC st_common st_security advapi32 bcrypt ole32 shell32 shlwapi uuid)
st_apply_compiler_settings(st_platform_windows)

# Local shells: portable command-line/environment/discovery logic plus the Qt transport.
add_library(st_shell STATIC
    shell/CommandLine.cpp
    shell/CommandLine.h
    shell/EnvironmentBlock.cpp
    shell/EnvironmentBlock.h
    shell/LocalShellConfig.h
    shell/LocalShellTransport.cpp
    shell/LocalShellTransport.h
    shell/ShellDiscovery.cpp
    shell/ShellDiscovery.h
    shell/WorkingDirectory.cpp
    shell/WorkingDirectory.h)
target_include_directories(st_shell PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_shell PUBLIC st_terminal st_platform_windows st_common Qt6::Core advapi32)
st_apply_compiler_settings(st_shell)

# SSH: configuration, URI parsing and error model have no external dependencies; the transport
# itself needs libssh and Winsock.
add_library(st_ssh_core STATIC
    ssh/agent/AgentProtocol.cpp
    ssh/agent/AgentProtocol.h
    ssh/AuthorizedKeys.cpp
    ssh/AuthorizedKeys.h
    ssh/Reconnect.cpp
    ssh/Reconnect.h
    ssh/SshConfig.cpp
    ssh/SshConfig.h
    ssh/SshTypes.cpp
    ssh/SshTypes.h
    ssh/SshUri.cpp
    ssh/SshUri.h)
target_include_directories(st_ssh_core PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_ssh_core PUBLIC st_security)
st_apply_compiler_settings(st_ssh_core)

# Winsock helpers (connect with timeout over IPv4/IPv6, non-blocking I/O, wakeable poll). No libssh: used by SSH,
# forwarding, Telnet and raw TCP alike.
add_library(st_net STATIC ssh/net/Net.h ssh/net/SocketWin.cpp)
target_include_directories(st_net PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_net PUBLIC st_ssh_core ws2_32)
st_apply_compiler_settings(st_net)

# Phase 10 file transfers. The engines (XMODEM, YMODEM, ZMODEM) and their disk side are standard C++ only and fuzzable;
# st_xfer adds the worker thread that runs one transfer.
add_library(st_xfer_core STATIC
    xfer/Crc.cpp
    xfer/Crc.h
    xfer/Engine.h
    xfer/FileHeader.cpp
    xfer/FileHeader.h
    xfer/TransferFiles.cpp
    xfer/TransferFiles.h
    xfer/Xmodem.cpp
    xfer/Zmodem.cpp
    xfer/Zmodem.h)
target_include_directories(st_xfer_core PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_xfer_core PUBLIC st_sftp_core)
st_apply_compiler_settings(st_xfer_core)

add_library(st_xfer STATIC
    xfer/TransferWorker.cpp
    xfer/TransferWorker.h)
target_include_directories(st_xfer PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_xfer PUBLIC st_xfer_core st_common Qt6::Core PRIVATE st_sftp_localfiles)  # systemLocalFiles()
st_apply_compiler_settings(st_xfer)

# Phase 10 connections. The core (configs, newline mapping, the Telnet state machine) is standard C++ only and fuzzable;
# st_conn adds the Qt transports, the TCP device and the Win32 serial port.
add_library(st_conn_core STATIC
    conn/ConnConfig.cpp
    conn/ConnConfig.h
    conn/LineMapping.cpp
    conn/LineMapping.h
    conn/TelnetProtocol.cpp
    conn/TelnetProtocol.h)
target_include_directories(st_conn_core PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_conn_core PUBLIC st_ssh_core)
st_apply_compiler_settings(st_conn_core)

add_library(st_conn STATIC
    conn/RawTcpTransport.cpp
    conn/RawTcpTransport.h
    conn/SerialDevice.cpp
    conn/SerialDevice.h
    conn/SerialPort.h
    conn/SerialPorts.cpp
    conn/SerialPorts.h
    conn/SerialTransport.cpp
    conn/SerialTransport.h
    conn/StreamDevice.h
    conn/StreamTransport.cpp
    conn/StreamTransport.h
    conn/TcpDevice.cpp
    conn/TcpDevice.h
    conn/TelnetTransport.cpp
    conn/TelnetTransport.h
    conn/WinSerialPort.cpp
    conn/WinSerialPort.h)
target_include_directories(st_conn PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_conn PUBLIC st_conn_core st_net st_terminal st_common Qt6::Core setupapi advapi32)
st_apply_compiler_settings(st_conn)

if(ST_HAVE_SSH)
    add_library(st_ssh STATIC
        ssh/JumpTunnel.cpp
        ssh/JumpTunnel.h
        ssh/KeyGen.cpp
        ssh/KeyGen.h
        ssh/agent/AgentBridge.cpp
        ssh/agent/AgentBridge.h
        ssh/agent/ForwardedAgent.cpp
        ssh/agent/ForwardedAgent.h
        ssh/agent/WindowsAgent.cpp
        ssh/agent/WindowsAgent.h
        ssh/QtInteraction.cpp
        ssh/QtInteraction.h
        ssh/SshConnection.cpp
        ssh/SshConnection.h
        ssh/SshHandshake.cpp
        ssh/SshHandshake.h
        ssh/SshInteraction.h
        ssh/SshSession.cpp
        ssh/SshSession.h
        ssh/SshTransport.cpp
        ssh/SshTransport.h)
    target_include_directories(st_ssh PUBLIC ${ST_SRC_DIR})
    target_link_libraries(st_ssh PUBLIC st_net st_ssh_core st_security st_terminal st_common Qt6::Core ssh ws2_32)
    st_apply_compiler_settings(st_ssh)
endif()

# SFTP (Phase 6). The pure part (paths, value types, transfer scheduling) has no libssh dependency.
add_library(st_sftp_core STATIC
    sftp/LocalFiles.h
    sftp/SftpPath.cpp
    sftp/SftpPath.h
    sftp/SftpTransferManager.cpp
    sftp/SftpTransferManager.h
    sftp/SftpTypes.cpp
    sftp/SftpTypes.h)
target_include_directories(st_sftp_core PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_sftp_core PUBLIC st_ssh_core)
st_apply_compiler_settings(st_sftp_core)

# The Windows side of sftp/LocalFiles.h (Phase 15): access rights of downloaded files. The only place where the SFTP
# layer and the platform meet.
add_library(st_sftp_localfiles STATIC platform/windows/SftpLocalFiles.cpp)
target_include_directories(st_sftp_localfiles PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_sftp_localfiles PUBLIC st_sftp_core PRIVATE st_platform_windows)
st_apply_compiler_settings(st_sftp_localfiles)

if(ST_HAVE_SSH)
    add_library(st_sftp STATIC
        sftp/SftpConnection.cpp
        sftp/SftpConnection.h
        sftp/SftpDirectoryModel.cpp
        sftp/SftpDirectoryModel.h
        sftp/SftpService.cpp
        sftp/SftpService.h
        sftp/SftpSession.cpp
        sftp/SftpSession.h
        sftp/SftpTransferModel.cpp
        sftp/SftpTransferModel.h)
    target_include_directories(st_sftp PUBLIC ${ST_SRC_DIR})
    target_link_libraries(st_sftp PUBLIC st_sftp_core st_ssh st_security st_common Qt6::Core ws2_32)
    target_link_libraries(st_sftp PRIVATE st_sftp_localfiles)  # systemLocalFiles()
    st_apply_compiler_settings(st_sftp)
endif()
# Forwarding (Phase 7). The pure part (rules, state machine, SOCKS5 parser) has no libssh dependency.
add_library(st_forwarding_core STATIC
    forwarding/ForwardTypes.cpp
    forwarding/ForwardTypes.h
    forwarding/Socks5.cpp
    forwarding/Socks5.h)
target_include_directories(st_forwarding_core PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_forwarding_core PUBLIC st_ssh_core)
st_apply_compiler_settings(st_forwarding_core)

if(ST_HAVE_SSH)
    add_library(st_forwarding STATIC
        forwarding/ForwardingConnection.cpp
        forwarding/ForwardingConnection.h
        forwarding/ForwardingService.cpp
        forwarding/ForwardingService.h)
    target_include_directories(st_forwarding PUBLIC ${ST_SRC_DIR})
    target_link_libraries(st_forwarding PUBLIC st_forwarding_core st_ssh st_security st_common Qt6::Core ws2_32)
    st_apply_compiler_settings(st_forwarding)
endif()
# OpenSSH configuration import (Phase 7): pure parser and import model, never executes anything.
add_library(st_sshimport STATIC
    sshimport/OpenSshConfig.cpp
    sshimport/OpenSshConfig.h)
target_include_directories(st_sshimport PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_sshimport PUBLIC st_forwarding_core st_ssh_core)
st_apply_compiler_settings(st_sshimport)

# Delimited text (CSV) for the session import (Phase 15): standard C++ only, fuzzed.
add_library(st_textimport STATIC
    textimport/DelimitedText.cpp
    textimport/DelimitedText.h)
target_include_directories(st_textimport PUBLIC ${ST_SRC_DIR})
st_apply_compiler_settings(st_textimport)

# Persistence: SQLite wrapper and migrations (no knowledge of sessions).
add_library(st_storage STATIC
    storage/Database.cpp
    storage/Database.h
    storage/Migrations.cpp
    storage/Migrations.h)
target_include_directories(st_storage PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_storage PUBLIC sqlite3)
st_apply_compiler_settings(st_storage)

# Saved sessions: domain model, validation, repositories, SessionManager and SessionLauncher (no widgets).
add_library(st_sessions STATIC
    sessions/Model.cpp
    sessions/MacroRepository.cpp
    sessions/Escapes.cpp
    sessions/Escapes.h
    sessions/Model.h
    sessions/Portability.cpp
    sessions/Portability.h
    sessions/Pattern.cpp
    sessions/Pattern.h
    sessions/Repositories.cpp
    sessions/Repositories.h
    sessions/Result.h
    sessions/Schema.cpp
    sessions/Schema.h
    sessions/SessionLauncher.cpp
    sessions/SessionLauncher.h
    sessions/SshImport.cpp
    sessions/SshImport.h
    sessions/SessionManager.cpp
    sessions/SessionManager.h
    sessions/SessionRepository.cpp
    sessions/StartupRepository.cpp
    sessions/CredentialSets.cpp
    sessions/BulkEdit.cpp
    sessions/BulkEdit.h
    sessions/OtherImports.cpp
    sessions/OtherImports.h
    sessions/SecureCrtImport.cpp
    sessions/SecureCrtImport.h
    sessions/ManagerInternal.h
    sessions/Validation.cpp
    sessions/Validation.h)
target_include_directories(st_sessions PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_sessions PUBLIC st_storage st_security st_ssh_core st_conn_core st_forwarding_core st_sshimport st_textimport st_shell st_platform_windows st_common Qt6::Core)
st_apply_compiler_settings(st_sessions)

add_library(st_app STATIC
    app/AppPaths.cpp
    app/AppPaths.h
    app/Options.cpp
    app/Options.h
    app/Settings.cpp
    app/Settings.h)
target_include_directories(st_app PUBLIC ${ST_SRC_DIR} ${ST_GENERATED_DIR})  # app/Version.h is generated
target_link_libraries(st_app PUBLIC st_common Qt6::Core)
st_apply_compiler_settings(st_app)

add_library(st_workspace STATIC
    workspace/WorkspaceModel.cpp
    workspace/WorkspaceModel.h
    workspace/WorkspaceState.cpp
    workspace/WorkspaceState.h)
target_include_directories(st_workspace PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_workspace PUBLIC Qt6::Core)
st_apply_compiler_settings(st_workspace)

add_library(st_ui STATIC
    ui/MainWindow.cpp
    ui/MainWindow.h
    ui/ActiveTerminal.cpp
    ui/ActiveTerminal.h
    ui/ShortcutRegistry.cpp
    ui/ShortcutEditorDialog.cpp
    ui/CommandPalette.cpp
    ui/CommandPalette.h
    ui/ShortcutEditorDialog.h
    ui/ShortcutRegistry.h
    ui/WorkspaceController.cpp
    ui/WorkspaceController.h
    ui/WorkspaceView.cpp
    ui/TabTitle.cpp
    ui/DialogRules.cpp
    ui/ThemeColors.cpp
    ui/AppStyle.cpp
    ui/AppStyle.h
    ui/TabMarks.cpp
    ui/TabMarks.h
    ui/WorkspaceDrag.cpp
    ui/WorkspaceDrag.h
    ui/WorkspaceTabBar.cpp
    ui/WorkspaceTabBar.h
    ui/ConnectBar.cpp
    ui/ConnectBar.h
    ui/Scratchpad.cpp
    ui/ScratchpadRecovery.cpp
    ui/ScratchpadRecovery.h
    ui/Scratchpad.h
    ui/CommandPanel.cpp
    ui/CommandPanel.h
    ui/CommandHistory.cpp
    ui/CommandHistory.h
    ui/CommandWindow.cpp
    ui/CommandWindow.h
    ui/SendQueue.cpp
    ui/SendQueue.h
    ui/SendPacingEditor.cpp
    ui/AntiIdleEditor.cpp
    ui/AntiIdleEditor.h
    ui/TextFileIo.cpp
    ui/TextFileIo.h
    ui/TextFileDialogs.cpp
    ui/TextFileDialogs.h
    ui/SendPacingEditor.h
    ui/Question.cpp
    ui/Question.h
    ui/DialogParent.h
    ui/LockService.cpp
    ui/LockService.h
    ui/LockWidgets.cpp
    ui/LockWidgets.h
    ui/ActiveSessionsPanel.cpp
    ui/ActiveSessionsPanel.h
    ui/BulkEditDialog.cpp
    ui/BulkEditDialog.h
    ui/CredentialSetsDialog.cpp
    ui/CredentialSetsDialog.h
    ui/DelimitedImportDialog.cpp
    ui/DelimitedImportDialog.h
    ui/SnapshotDialogs.cpp
    ui/SnapshotDialogs.h
    ui/AutoStartDialog.cpp
    ui/AutoStartDialog.h
    ui/TrayController.cpp
    ui/TrayController.h
    ui/WindowManager.cpp
    ui/WindowManager.h
    ui/DialogParent.h
    ui/WorkspaceView.h
    ui/TerminalDemos.cpp
    ui/TerminalDemos.h
    ui/SessionBrowser.cpp
    ui/SessionBrowser.h
    ui/SessionImportDialog.cpp
    ui/SessionImportDialog.h
    ui/SessionEditorDialog.cpp
    ui/SessionEditorDialog.h
    ui/ProfilesDialog.cpp
    ui/ProfilesDialog.h
    ui/LogonRunner.cpp
    ui/LogonRunner.h
    ui/MacroRunner.cpp
    ui/AboutDialog.cpp
    ui/AboutDialog.h
    ui/OptionsDialog.cpp
    ui/OptionsDialog.h
    ui/Preferences.cpp
    ui/Preferences.h
    ui/OutputMatcher.cpp
    ui/OutputMatcher.h
    ui/SecretBytes.h
    ui/MacroRunner.h
    ui/MacroRecorder.cpp
    ui/MacroRecorder.h
    ui/MacroDialogs.cpp
    ui/MacroDialogs.h
    ui/ButtonBar.cpp
    ui/ButtonBar.h
    ui/ReconnectScheduler.cpp
    ui/ReconnectScheduler.h
    ui/TerminalTransfer.cpp
    ui/TerminalTransfer.h
    ui/OpenSshImportDialog.cpp
    ui/OpenSshImportDialog.h
    ui/terminal/Highlighter.cpp
    ui/terminal/Highlighter.h
    ui/terminal/KeyMapper.cpp
    ui/terminal/KeyMapper.h
    ui/terminal/PainterRenderer.cpp
    ui/terminal/PainterRenderer.h
    ui/terminal/TerminalFont.cpp
    ui/terminal/TerminalFont.h
    ui/terminal/TerminalPalette.cpp
    ui/terminal/TerminalPalette.h
    ui/terminal/TerminalSearchProvider.cpp
    ui/terminal/TerminalSearchProvider.h
    ui/terminal/TerminalRenderer.h
    ui/terminal/TerminalView.cpp ui/terminal/TerminalAccessible.cpp ui/terminal/TerminalAccessible.h
    ui/terminal/TerminalView.h)
target_include_directories(st_ui PUBLIC ${ST_SRC_DIR})
target_link_libraries(st_ui PUBLIC st_shell st_terminal st_termcore st_app st_common st_ssh_core st_security st_sessions st_workspace st_conn st_xfer Qt6::Widgets)
if(ST_HAVE_SSH)
    target_sources(st_ui PRIVATE ui/SshDialogs.cpp ui/SshDialogs.h ui/SftpBrowser.cpp ui/SftpBrowser.h ui/SftpController.cpp ui/SftpController.h
        ui/ForwardingView.cpp ui/ForwardingView.h ui/ForwardingController.cpp ui/ForwardingController.h
        ui/KeyGenDialog.cpp ui/KeyGenDialog.h ui/RemoteEditor.cpp ui/RemoteEditor.h
        ui/UnsavedEdits.cpp ui/UnsavedEdits.h)
    target_link_libraries(st_ui PUBLIC st_sftp st_forwarding)
    target_link_libraries(st_ui PUBLIC st_ssh)
    target_compile_definitions(st_ui PUBLIC ST_HAVE_SSH)
    # The mbedTLS version inside ssh.dll, for Help > About (its headers are installed next to libssh's).
    get_target_property(_st_ssh_includes ssh INTERFACE_INCLUDE_DIRECTORIES)
    foreach(_dir IN LISTS _st_ssh_includes)
        if(EXISTS "${_dir}/mbedtls/build_info.h")
            file(STRINGS "${_dir}/mbedtls/build_info.h" _st_mbed REGEX "#define MBEDTLS_VERSION_STRING ")
            string(REGEX MATCH "\"([0-9.]+)\"" _st_mbed_match "${_st_mbed}")
            if(CMAKE_MATCH_1)
                target_compile_definitions(st_ui PRIVATE ST_MBEDTLS_VERSION="${CMAKE_MATCH_1}")
            endif()
        endif()
    endforeach()
endif()
st_apply_compiler_settings(st_ui)

# Windows resources (Phase 11): icon, version resource and the application manifest, generated from one version number.
set(ST_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/app/resources/securet.ico")
configure_file(app/resources/securet.rc.in "${ST_GENERATED_DIR}/securet.rc" @ONLY)
configure_file(app/resources/securet.manifest.in "${ST_GENERATED_DIR}/securet.manifest" @ONLY)
qt_add_executable(securet WIN32 app/main.cpp "${ST_GENERATED_DIR}/securet.rc" "${ST_GENERATED_DIR}/securet.manifest")
if(MSVC)
    # Our manifest is the only one: the linker's default (which also says asInvoker) is not merged in.
    target_link_options(securet PRIVATE /MANIFESTUAC:NO)
endif()
target_link_libraries(securet PRIVATE st_ui st_app st_common st_platform st_ssh_core st_sessions st_platform_windows Qt6::Widgets)
st_apply_compiler_settings(securet)

if(ST_HAVE_SSH)
    add_custom_command(TARGET securet POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:ssh>" "$<TARGET_FILE_DIR:securet>"
        COMMENT "Copying ssh.dll next to securet")
endif()
# The notices travel with the executable (Help > About shows them), in the build tree as in the installation.
add_custom_command(TARGET securet POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PROJECT_SOURCE_DIR}/THIRD-PARTY-NOTICES.txt" "$<TARGET_FILE_DIR:securet>"
    COMMENT "Copying THIRD-PARTY-NOTICES.txt next to securet")

# Copy Qt runtime DLLs/plugins next to the executable so it runs from the build tree.
if(WIN32)
    find_program(ST_WINDEPLOYQT windeployqt HINTS "${Qt6_DIR}/../../../bin")
    if(ST_WINDEPLOYQT)
        add_custom_command(TARGET securet POST_BUILD
            COMMAND "${ST_WINDEPLOYQT}" --no-translations --no-system-d3d-compiler
                    --no-opengl-sw "$<TARGET_FILE:securet>"
            COMMENT "Deploying Qt runtime for $<CONFIG>")
    else()
        message(WARNING "windeployqt not found; the executable needs Qt on PATH to run")
    endif()
endif()

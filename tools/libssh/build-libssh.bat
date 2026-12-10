@echo off
rem Builds the SSH dependencies for SecureTerminal on Windows: mbedTLS 3.6.x and libssh 0.11.x
rem (shared ssh.dll, mbedTLS linked statically into it).
rem
rem Usage (from a shell where the MSVC environment is loaded, i.e. `cl` works):
rem     tools\libssh\build-libssh.bat [DEPS_DIR]
rem DEPS_DIR defaults to %ST_DEPS% or D:\toolchain\deps. Expected layout before running:
rem     DEPS_DIR\src\mbedtls-3.6.2\   (https://github.com/Mbed-TLS/mbedtls/releases)
rem     DEPS_DIR\src\libssh-0.11.1\   (https://www.libssh.org/files/0.11/)
rem Result: DEPS_DIR\install  -> set LIBSSH_ROOT (or CMAKE_PREFIX_PATH) to this directory.
rem
rem Why the extra steps (see docs/ssh/building.md): libssh's mbedTLS backend on Windows needs
rem MBEDTLS_THREADING_ALT (otherwise ssh_init() fails inside DllMain), and the static mbedTLS
rem libraries need bcrypt.lib at link time.
rem Phase 11: both are compiled with Control Flow Guard and ssh.dll is linked /guard:cf /CETCOMPAT (the ssh.dll built
rem before Phase 11 lacks CET compatibility; rebuild with this script to get it).
setlocal
if not "%~1"=="" set ST_DEPS=%~1
if "%ST_DEPS%"=="" set ST_DEPS=D:\toolchain\deps
set SRC=%ST_DEPS%\src
set INSTALL=%ST_DEPS%\install
set ALT=%~dp0
if "%ALT:~-1%"=="\" set ALT=%ALT:~0,-1%

where cl >nul 2>&1 || (echo MSVC environment not loaded: run vcvars64.bat first & exit /b 1)
where python >nul 2>&1 || (echo python is needed for mbedTLS scripts\config.py & exit /b 1)

set MBED_SRC=%SRC%\mbedtls-3.6.2
set SSH_SRC=%SRC%\libssh-0.11.1
if not exist "%MBED_SRC%" (echo missing %MBED_SRC% & exit /b 1)
if not exist "%SSH_SRC%" (echo missing %SSH_SRC% & exit /b 1)

echo == mbedTLS: enable MBEDTLS_THREADING_C / MBEDTLS_THREADING_ALT
python "%MBED_SRC%\scripts\config.py" -f "%MBED_SRC%\include\mbedtls\mbedtls_config.h" set MBEDTLS_THREADING_C || exit /b 1
python "%MBED_SRC%\scripts\config.py" -f "%MBED_SRC%\include\mbedtls\mbedtls_config.h" set MBEDTLS_THREADING_ALT || exit /b 1

echo == mbedTLS: build and install
if exist "%ST_DEPS%\b-mbed" rmdir /s /q "%ST_DEPS%\b-mbed"
cmake -S "%MBED_SRC%" -B "%ST_DEPS%\b-mbed" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="%INSTALL%" ^
    -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DUSE_STATIC_MBEDTLS_LIBRARY=ON ^
    -DCMAKE_C_FLAGS="/I\"%ALT%\" /guard:cf" || exit /b 1
cmake --build "%ST_DEPS%\b-mbed" || exit /b 1
cmake --install "%ST_DEPS%\b-mbed" || exit /b 1

echo == libssh: build and install
if exist "%ST_DEPS%\b-libssh" rmdir /s /q "%ST_DEPS%\b-libssh"
cmake -S "%SSH_SRC%" -B "%ST_DEPS%\b-libssh" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="%INSTALL%" ^
    -DCMAKE_PREFIX_PATH="%INSTALL%" -DWITH_MBEDTLS=ON -DWITH_ZLIB=OFF -DWITH_SFTP=ON -DWITH_SERVER=OFF -DWITH_EXAMPLES=OFF ^
    -DWITH_GSSAPI=OFF -DBUILD_SHARED_LIBS=ON -DBUILD_STATIC_LIB=OFF -DUNIT_TESTING=OFF -DCLIENT_TESTING=OFF -DSERVER_TESTING=OFF ^
    -DCMAKE_C_FLAGS="/I\"%ALT%\" /guard:cf" -DCMAKE_SHARED_LINKER_FLAGS="bcrypt.lib /guard:cf /CETCOMPAT" -DCMAKE_EXE_LINKER_FLAGS=bcrypt.lib || exit /b 1
cmake --build "%ST_DEPS%\b-libssh" || exit /b 1
cmake --install "%ST_DEPS%\b-libssh"
rem (a "failed to create symbolic link compile_commands.json" message without admin rights is harmless)

if not exist "%INSTALL%\bin\ssh.dll" (echo libssh install failed & exit /b 1)
echo == done: %INSTALL%
exit /b 0

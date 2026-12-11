@echo off
rem Builds the SSH dependencies for SecureTerminal on Windows: mbedTLS 3.6.2 and libssh 0.11.1
rem (shared ssh.dll, mbedTLS linked statically into it), hardened with Control Flow Guard and CET shadow-stack
rem compatibility.
rem
rem Usage (from a shell where the MSVC environment is loaded, i.e. `cl` works; CMake, Ninja and Python on PATH):
rem     tools\libssh\build-libssh.bat [ARCHIVES_DIR] [OUT_DIR]
rem ARCHIVES_DIR  folder with the release archives libssh-0.11.1.tar.xz and mbedtls-3.6.2.tar.bz2
rem               (default %ST_DEPS_ARCHIVES%, else D:\toolchain\deps\src). Nothing in it is changed.
rem OUT_DIR       build root (default %ST_DEPS_OUT%, else D:\toolchain\deps-cet). Created if needed:
rem                 OUT_DIR\src      fresh unpacked copies of both archives (the mbedTLS copy gets its threading options)
rem                 OUT_DIR\b-mbed, OUT_DIR\b-libssh   build trees
rem                 OUT_DIR\install  the result: set LIBSSH_ROOT (or CMAKE_PREFIX_PATH) to this folder
rem
rem Phase 12: the archives are checked against the SHA-256 values below before anything is unpacked (the same values as
rem in THIRD-PARTY-NOTICES.txt), and the build works on its own unpacked copies, so the archive folder (and any source
rem tree unpacked next to it) stays as it is.
rem
rem Why the extra steps (see docs/ssh/building.md): libssh's mbedTLS backend on Windows needs MBEDTLS_THREADING_ALT
rem (otherwise ssh_init() fails inside DllMain), and the static mbedTLS libraries need bcrypt.lib at link time.
rem Hardening: both are compiled with /guard:cf; ssh.dll is linked /guard:cf /CETCOMPAT (plus the MSVC defaults
rem /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT). tools\hardening-report.ps1 shows the result.
setlocal
set LIBSSH_ARCHIVE=libssh-0.11.1.tar.xz
set LIBSSH_SHA256=14b7dcc72e91e08151c58b981a7b570ab2663f630e7d2837645d5a9c612c1b79
set MBED_ARCHIVE=mbedtls-3.6.2.tar.bz2
set MBED_SHA256=8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca

set ARCHIVES=%~1
if "%ARCHIVES%"=="" set ARCHIVES=%ST_DEPS_ARCHIVES%
if "%ARCHIVES%"=="" set ARCHIVES=D:\toolchain\deps\src
set OUT=%~2
if "%OUT%"=="" set OUT=%ST_DEPS_OUT%
if "%OUT%"=="" set OUT=D:\toolchain\deps-cet
set SRC=%OUT%\src
set INSTALL=%OUT%\install
set ALT=%~dp0
if "%ALT:~-1%"=="\" set ALT=%ALT:~0,-1%

where cl >nul 2>&1 || (echo MSVC environment not loaded: run vcvars64.bat first & exit /b 1)
where python >nul 2>&1 || (echo python is needed for mbedTLS scripts\config.py & exit /b 1)
rem Phase 13: the archives are unpacked with Python's tarfile (filter "data": no links, nothing outside the target). The
rem first CI runs on GitHub's Windows runners hung at this step with tar (Git's GNU tar reads "D:\..." as host:file).
set UNPACK=python -c "import sys, tarfile; tarfile.open(sys.argv[1]).extractall(sys.argv[2], filter='data')"

echo == checking the archives in %ARCHIVES%
call :checkhash "%ARCHIVES%\%LIBSSH_ARCHIVE%" %LIBSSH_SHA256% || exit /b 1
call :checkhash "%ARCHIVES%\%MBED_ARCHIVE%" %MBED_SHA256% || exit /b 1

echo == unpacking into %SRC%
if not exist "%SRC%" mkdir "%SRC%" || exit /b 1
set MBED_SRC=%SRC%\mbedtls-3.6.2
set SSH_SRC=%SRC%\libssh-0.11.1
if exist "%MBED_SRC%" rmdir /s /q "%MBED_SRC%"
if exist "%SSH_SRC%" rmdir /s /q "%SSH_SRC%"
echo   %MBED_ARCHIVE%
%UNPACK% "%ARCHIVES%\%MBED_ARCHIVE%" "%SRC%" || exit /b 1
echo   %LIBSSH_ARCHIVE%
%UNPACK% "%ARCHIVES%\%LIBSSH_ARCHIVE%" "%SRC%" || exit /b 1
echo   unpacked
if not exist "%MBED_SRC%\include\mbedtls\mbedtls_config.h" (echo unexpected layout of %MBED_ARCHIVE% & exit /b 1)
if not exist "%SSH_SRC%\CMakeLists.txt" (echo unexpected layout of %LIBSSH_ARCHIVE% & exit /b 1)

echo == mbedTLS: enable MBEDTLS_THREADING_C / MBEDTLS_THREADING_ALT (in the unpacked copy)
python "%MBED_SRC%\scripts\config.py" -f "%MBED_SRC%\include\mbedtls\mbedtls_config.h" set MBEDTLS_THREADING_C || exit /b 1
python "%MBED_SRC%\scripts\config.py" -f "%MBED_SRC%\include\mbedtls\mbedtls_config.h" set MBEDTLS_THREADING_ALT || exit /b 1

echo == mbedTLS: build and install
if exist "%OUT%\b-mbed" rmdir /s /q "%OUT%\b-mbed"
cmake -S "%MBED_SRC%" -B "%OUT%\b-mbed" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="%INSTALL%" ^
    -DENABLE_TESTING=OFF -DENABLE_PROGRAMS=OFF -DUSE_SHARED_MBEDTLS_LIBRARY=OFF -DUSE_STATIC_MBEDTLS_LIBRARY=ON ^
    -DCMAKE_C_FLAGS="/I\"%ALT%\" /guard:cf" || exit /b 1
cmake --build "%OUT%\b-mbed" || exit /b 1
cmake --install "%OUT%\b-mbed" || exit /b 1

echo == libssh: build and install
if exist "%OUT%\b-libssh" rmdir /s /q "%OUT%\b-libssh"
cmake -S "%SSH_SRC%" -B "%OUT%\b-libssh" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="%INSTALL%" ^
    -DCMAKE_PREFIX_PATH="%INSTALL%" -DWITH_MBEDTLS=ON -DWITH_ZLIB=OFF -DWITH_SFTP=ON -DWITH_SERVER=OFF -DWITH_EXAMPLES=OFF ^
    -DWITH_GSSAPI=OFF -DBUILD_SHARED_LIBS=ON -DBUILD_STATIC_LIB=OFF -DUNIT_TESTING=OFF -DCLIENT_TESTING=OFF -DSERVER_TESTING=OFF ^
    -DCMAKE_C_FLAGS="/I\"%ALT%\" /guard:cf" -DCMAKE_SHARED_LINKER_FLAGS="bcrypt.lib /guard:cf /CETCOMPAT" -DCMAKE_EXE_LINKER_FLAGS=bcrypt.lib || exit /b 1
cmake --build "%OUT%\b-libssh" || exit /b 1
cmake --install "%OUT%\b-libssh"
rem (a "failed to create symbolic link compile_commands.json" message without admin rights is harmless)

if not exist "%INSTALL%\bin\ssh.dll" (echo libssh install failed & exit /b 1)
echo == done: %INSTALL%
exit /b 0

rem ---- :checkhash <file> <expected sha256>: certutil prints the hash on the line without a colon.
:checkhash
if not exist "%~1" (echo missing %~1 & exit /b 1)
set "GOT="
for /f "delims=" %%h in ('certutil -hashfile "%~1" SHA256 ^| findstr /v ":"') do if not defined GOT set "GOT=%%h"
set "GOT=%GOT: =%"
if /i not "%GOT%"=="%~2" (
    echo SHA-256 mismatch for %~1
    echo   expected %~2
    echo   found    %GOT%
    exit /b 1
)
echo   %~nx1 SHA-256 ok
exit /b 0

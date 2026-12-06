# Building the SSH dependencies

The SSH transport needs **libssh 0.11.x** (shared `ssh.dll`) built against **mbedTLS 3.6.x**. If libssh is not found,
CMake prints a warning and builds the application without SSH (`ST_HAVE_SSH` off; Quick Connect then shows a message).
Disable explicitly with `-DST_ENABLE_SSH=OFF`.

## Build libssh (Windows, MSVC)

1. Download and unpack into `DEPS\src`: mbedTLS 3.6.2 (<https://github.com/Mbed-TLS/mbedtls/releases>) and libssh 0.11.1
   (<https://www.libssh.org/files/0.11/>). Verify the published signatures/hashes.
2. From a shell with the MSVC environment loaded (CMake, Ninja and Python on PATH):

   ```bat
   tools\libssh\build-libssh.bat DEPS
   ```

   The script enables `MBEDTLS_THREADING_C` and `MBEDTLS_THREADING_ALT` in the mbedTLS source tree, builds and installs
   mbedTLS, then builds libssh with `tools\libssh\threading_alt.h` on the include path and `bcrypt.lib` linked, and
   installs everything to `DEPS\install`.
3. Point CMake at it: `set LIBSSH_ROOT=DEPS\install` (the presets add it to `CMAKE_PREFIX_PATH`) or pass
   `-DCMAKE_PREFIX_PATH=DEPS\install`.

CMake copies `ssh.dll` next to `securet.exe` after the build; tests get its directory on `PATH` through CTest.

## Why the extra steps

* libssh's mbedTLS backend only initializes when mbedTLS delegates locking to libssh (`MBEDTLS_THREADING_ALT`). Without
  it `ssh_init()` fails inside `DllMain` and loading `ssh.dll` fails with error 1114 / exit code `0xC0000142`.
* `threading_alt.h` must define a pointer-sized mutex. mbedTLS's own "dummy types" header uses an `int`, which libssh's
  callbacks would overwrite.
* Static mbedTLS needs `bcrypt.lib` (`BCryptGenRandom`) when linking `ssh.dll`.
* libssh2 was rejected partly because Ed25519 needs OpenSSL there, and OpenSSL needs Perl and NASM to build on Windows.

## Licensing

libssh is LGPL-2.1-or-later and mbedTLS is Apache-2.0 OR GPL-2.0-or-later. SecureTerminal links libssh **dynamically**
(`ssh.dll`), so users can replace it; ship the library's license text and the source or an offer for it with any binary
distribution. Do not link libssh statically into a closed-source release without legal review.

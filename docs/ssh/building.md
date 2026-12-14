# Building the SSH dependencies

The SSH transport needs **libssh 0.11.x** (shared `ssh.dll`) built against **mbedTLS 3.6.x**. If libssh is not found,
CMake prints a warning and builds the application without SSH (`ST_HAVE_SSH` off; Quick Connect then shows a message).
Disable explicitly with `-DST_ENABLE_SSH=OFF`.

## Build libssh (Windows, MSVC)

1. Download the release archives into one folder, `ARCHIVES`: `mbedtls-3.6.2.tar.bz2`
   (<https://github.com/Mbed-TLS/mbedtls/releases>) and `libssh-0.11.1.tar.xz` (<https://www.libssh.org/files/0.11/>).
   Verify the published signatures/hashes (libssh: `libssh-0.11.1.tar.xz.asc` with the libssh release key, fingerprint
   `88A2 28D8 9B07 C2C7 7D0C 7809 03D5 DF8C FDD3 E8E7`; `gpg --verify` reported a good signature on 2026-12-14). The script checks both archives against the SHA-256 values it contains (the
   same as in `THIRD-PARTY-NOTICES.txt`) and stops on a mismatch.
2. From a shell with the MSVC environment loaded (CMake, Ninja, Python and `tar` on PATH):

   ```bat
   tools\libssh\build-libssh.bat ARCHIVES OUT
   ```

   (defaults: `D:\toolchain\deps\src` and `D:\toolchain\deps-cet`). The script unpacks fresh copies of both archives into
   `OUT\src` (nothing in `ARCHIVES` is changed), enables `MBEDTLS_THREADING_C` and `MBEDTLS_THREADING_ALT` in that
   mbedTLS copy, builds and installs mbedTLS, then builds libssh with `tools\libssh\threading_alt.h` on the include path
   and `bcrypt.lib` linked, and installs everything to `OUT\install`. Both are compiled with Control Flow Guard
   (`/guard:cf`) and `ssh.dll` is linked `/guard:cf /CETCOMPAT`; `tools\hardening-report.ps1 -Root OUT\install\bin`
   shows the result.
3. Point CMake at it: `set LIBSSH_ROOT=OUT\install` (the presets add it to `CMAKE_PREFIX_PATH`) or pass
   `-DCMAKE_PREFIX_PATH=OUT\install`.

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

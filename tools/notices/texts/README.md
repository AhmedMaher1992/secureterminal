# Licence texts used by make_notices.py

Verbatim licence texts of the components SecureTerminal ships, copied here so `THIRD-PARTY-NOTICES.txt` can be
regenerated anywhere (Phase 11). Where each file came from:

| File | Source | SHA-256 |
|---|---|---|
| `LGPL-3.0.txt` | FSF text, as installed by Git for Windows (`mingw64/share/licenses/libunistring/LICENSE.LIB`) | `a853c2ffec17057872340eee242ae4d96cbf2b520ae27d903e1b2fef1a5f9d1c` |
| `GPL-3.0.txt` | FSF text, as installed by Git for Windows (`usr/share/licenses/libassuan/COPYING`) | `fc82ca8b6fdb18d4e3e85cfd8ab58d1bcd3f1b29abe782895abd91d64763f8e7` |
| `LGPL-2.1.txt` | `COPYING` of the libssh 0.11.1 release archive | `1656186e951db1c010a8485481fa94587f7e53a26d24976bef97945ad0c4df5a` |
| `libssh-BSD.txt` | `BSD` of the libssh 0.11.1 release archive | `0f87c329551cd784a501fc72c7a936c5dbeb527d20e0f87e4d30015edea3cf5d` |
| `Apache-2.0-mbedtls.txt` | `LICENSE` of the Mbed TLS 3.6.2 release archive | `9b405ef4c89342f5eae1dd828882f931747f71001cfba7d114801039b52ad09b` |
| `FTL-jdk.md`, `Libpng-jdk.md`, `Unicode-jdk.md`, `HarfBuzz-jdk.md` | `legal/` notices of the local JDK 21.0.13 (same licence texts; the generator strips the JDK's Markdown framing) | `553e804b...`, `f73afb39...`, `6f72f10d...`, `5ec7cba7...` |
| `CC0-1.0.txt`, `X11.txt`, `HPND.txt`, `Imlib2.txt` | `https://raw.githubusercontent.com/spdx/license-list-data/v3.25.0/text/<id>.txt`, downloaded 2026-12-09 with the user's approval | `a2010f34...`, `e1963c99...`, `4d9ae4a3...`, `19d21c44...` |
| `MIT-open-group.txt` | same tag, downloaded 2026-12-10 with the user's approval | `8e06c2e84fe9275766d1c22a5f194cd264f9664c568c3bdf1356624a65a4cfc4` |

Full hashes: `Get-FileHash -Algorithm SHA256 tools/notices/texts/*`.

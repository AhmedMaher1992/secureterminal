#!/usr/bin/env python3
"""Builds THIRD-PARTY-NOTICES.txt (Phase 11) from the licence texts on the build machine.

Every component SecureTerminal ships is listed with its version, licence and copyright lines; full licence texts follow.
Qt's bundled components (PCRE2, zlib, libpng, FreeType, HarfBuzz, ...) and their copyright lines come from Qt's own SBOM
(qtbase-<version>.spdx.json), limited to the Qt modules and plugins that the install tree contains. The licence texts
are vendored in tools/notices/texts (see SOURCES and its README.md); nothing is downloaded. The output is deterministic.

Usage: python -I tools/notices/make_notices.py --qt-sbom <qtbase spdx.json> --out THIRD-PARTY-NOTICES.txt
       [--text NAME=PATH ...] (to point at other copies of the licence texts)
"""
import argparse
import json
import re

# Licence texts, vendored in tools/notices/texts (provenance and SHA-256 in its README.md).
SOURCES = {
    'LGPL-3.0': 'tools/notices/texts/LGPL-3.0.txt',
    'GPL-3.0': 'tools/notices/texts/GPL-3.0.txt',
    'LGPL-2.1': 'tools/notices/texts/LGPL-2.1.txt',
    'libssh-BSD': 'tools/notices/texts/libssh-BSD.txt',
    'Apache-2.0': 'tools/notices/texts/Apache-2.0-mbedtls.txt',
    'FTL': 'tools/notices/texts/FTL-jdk.md',
    'Libpng': 'tools/notices/texts/Libpng-jdk.md',
    'Unicode': 'tools/notices/texts/Unicode-jdk.md',
    'HarfBuzz': 'tools/notices/texts/HarfBuzz-jdk.md',
    'CC0-1.0': 'tools/notices/texts/CC0-1.0.txt',
    'X11': 'tools/notices/texts/X11.txt',
    'HPND': 'tools/notices/texts/HPND.txt',
    'Imlib2': 'tools/notices/texts/Imlib2.txt',
    'MIT-open-group': 'tools/notices/texts/MIT-open-group.txt',
}

# Short permissive licences, as published by SPDX (the copyright lines of each component are listed with it).
MIT = """Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE."""

BSD2 = """Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
   disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
   disclaimer in the documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."""

BSD3 = """Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
   disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
   disclaimer in the documentation and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote
   products derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."""

ZLIB = """This software is provided 'as-is', without any express or implied warranty. In no event will the authors be held
liable for any damages arising from the use of this software.

Permission is granted to anyone to use this software for any purpose, including commercial applications, and to alter
it and redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim that you wrote the original software. If
   you use this software in a product, an acknowledgment in the product documentation would be appreciated but is not
   required.
2. Altered source versions must be plainly marked as such, and must not be misrepresented as being the original
   software.
3. This notice may not be removed or altered from any source distribution."""

# Qt modules and plugins in the install tree; only their SBOM entries (and attributions) are listed.
QT_SHIPPED = ('Core', 'Gui', 'Widgets', 'QWindowsIntegrationPlugin', 'QModernWindowsStylePlugin', 'BundledPcre2', 'BundledZLIB',
              'ZlibPrivate', 'BundledLibpng', 'PngPrivate', 'BundledFreetype', 'FreetypePrivate', 'BundledHarfbuzz', 'HarfbuzzPrivate')


def read(path):
    with open(path, encoding='utf-8', errors='replace') as f:
        return f.read().replace('\r\n', '\n').strip('\n')


def md_licence(text):
    """The licence part of a JDK legal/*.md file: everything after the first fenced block opener, without fences."""
    lines = [l for l in text.split('\n') if not l.startswith('```')]
    out = '\n'.join(lines)
    out = re.sub(r'^## .*\n', '', out)  # the heading line
    return out.strip('\n')


def qt_components(sbom_path):
    d = json.load(open(sbom_path, encoding='utf-8'))
    texts = {e['licenseId']: e.get('extractedText', '') for e in d.get('hasExtractedLicensingInfos', [])}
    rows = []
    for p in d['packages']:
        name = p.get('name', '')
        base = name.split('_Attribution_')[0]
        if base not in QT_SHIPPED:
            continue
        if base in ('Core', 'Gui', 'Widgets', 'QWindowsIntegrationPlugin', 'QModernWindowsStylePlugin') and '_Attribution_' not in name:
            continue  # Qt's own modules: covered by the Qt entry (LGPL-3.0)
        lic = p.get('licenseConcluded') or p.get('licenseDeclared') or 'NOASSERTION'
        if lic == 'NOASSERTION':
            lic = p.get('licenseDeclared', 'NOASSERTION')
        rows.append({'name': name.replace('_Attribution_', ': ').replace('Bundled', ''), 'version': p.get('versionInfo', ''),
                     'licence': lic, 'copyright': (p.get('copyrightText') or '').strip()})
    # One row per component (Bundled* and *Private describe the same code).
    seen, unique = set(), []
    for r in rows:
        key = (r['name'].replace('Private', '').lower(), r['version'])
        if key in seen:
            continue
        seen.add(key)
        r['name'] = r['name'].replace('Private', '')
        unique.append(r)
    return unique, texts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--qt-sbom', required=True)
    ap.add_argument('--out', default='THIRD-PARTY-NOTICES.txt')
    ap.add_argument('--text', action='append', default=[])
    args = ap.parse_args()
    for t in args.text:
        k, v = t.split('=', 1)
        SOURCES[k] = v
    qt_rows, qt_texts = qt_components(args.qt_sbom)
    out = []
    w = out.append
    w('THIRD-PARTY NOTICES FOR SECURETERMINAL')
    w('=' * 38)
    w('')
    w('SecureTerminal itself is licensed under the MIT License (see LICENSE). It ships the components below. Each is')
    w('listed with its version, licence and copyright lines; the full licence texts follow. This file is generated by')
    w('tools/notices/make_notices.py from Qt\'s SBOM and the licence files of the components.')
    w('')
    w('HOW THE LGPL TERMS FOR QT AND LIBSSH ARE MET')
    w('-' * 44)
    w('* Qt 6.8.3 (LGPL-3.0-only) and libssh 0.11.1 (LGPL-2.1-or-later) are used as separate, dynamically linked')
    w('  libraries: Qt6Core.dll, Qt6Gui.dll, Qt6Widgets.dll, the qwindows and qmodernwindowsstyle plugins, and ssh.dll')
    w('  sit next to securet.exe in the installation folder. Nothing of them is linked statically into securet.exe.')
    w('* Qt is unmodified: the official Qt 6.8.3 binaries for MSVC 2022 x64 (qtbase package 6.8.3-0-202503201308 from')
    w('  download.qt.io), built by The Qt Company from qtbase Git commit c07c2d5a527a644d36e7853d55132ae38921682f (tag')
    w('  v6.8.3), as their SBOM records.')
    w('* libssh 0.11.1 was built from the unmodified release (libssh-0.11.1.tar.xz, SHA-256')
    w('  14b7dcc72e91e08151c58b981a7b570ab2663f630e7d2837645d5a9c612c1b79) with mbedTLS 3.6.2 (mbedtls-3.6.2.tar.bz2,')
    w('  SHA-256 8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca). The libssh archive has a good GPG')
    w('  signature by the libssh release key, fingerprint 88A2 28D8 9B07 C2C7 7D0C 7809 03D5 DF8C FDD3 E8E7, which')
    w('  libssh.org names for releases from 0.11.0 on (checked 2026-12-14); the mbedTLS hash is the one its publisher')
    w('  states. Both were built by tools/libssh/build-libssh.bat in the SecureTerminal source repository, which')
    w('  documents every option used. No source file is patched; the build sets MBEDTLS_THREADING_C and')
    w('  MBEDTLS_THREADING_ALT in mbedTLS\'s configuration header with its own scripts/config.py and adds')
    w('  tools/libssh/threading_alt.h.')
    w('* You may replace these DLLs with your own builds of the same libraries (for example a modified Qt or libssh with')
    w('  a compatible interface): the installer and the portable ZIP put them in the installation folder, which you can')
    w('  write to, and SecureTerminal loads them from there. No signature or hash check prevents that (a repair or upgrade')
    w('  of the MSI installs its own files again). The user guide (Getting started) says which files to replace. The')
    w('  complete source of SecureTerminal is available under the MIT License, so the application can also be rebuilt')
    w('  against modified libraries.')
    w('* Corresponding source: every release has SecureTerminal-<version>-third-party-sources.zip next to the installer,')
    w('  with the exact libssh and mbedTLS archives, the build script and a README (no patches). Qt 6.8.3 source:')
    w('  https://download.qt.io/archive/qt/6.8/6.8.3/submodules/qtbase-everywhere-src-6.8.3.tar.xz (all modules:')
    w('  https://download.qt.io/archive/qt/6.8/6.8.3/single/qt-everywhere-src-6.8.3.tar.xz) and Git tag v6.8.3 of')
    w('  https://code.qt.io/qt/qtbase.git. libssh 0.11.1: https://www.libssh.org/files/0.11/ ; mbedTLS 3.6.2:')
    w('  https://github.com/Mbed-TLS/mbedtls/releases/tag/mbedtls-3.6.2 (the hashes above identify the exact archives).')
    w('  Whoever distributes SecureTerminal binaries is responsible for making this corresponding source available as')
    w('  the LGPL requires (LGPL-2.1 section 6, LGPL-3.0 section 4 with GPL-3.0 section 6).')
    w('* The licence texts (LGPL-3.0, which refers to GPL-3.0, both included; LGPL-2.1) are included below and are')
    w('  installed with the application. Help > About shows the versions in use.')
    w('')
    w('COMPONENTS')
    w('-' * 10)
    w('')
    comps = [
        ('Qt', '6.8.3', 'LGPL-3.0-only', 'Copyright (C) The Qt Company Ltd. and other contributors', 'LGPL-3.0, GPL-3.0'),
        ('libssh', '0.11.1', 'LGPL-2.1-or-later (some files BSD, see below)',
         'Copyright (c) 2003-2024 by Aris Adamantiadis, Andreas Schneider and the libssh team', 'LGPL-2.1, libssh BSD'),
        ('Mbed TLS (linked into ssh.dll)', '3.6.2', 'Apache-2.0 (used under Apache-2.0; also offered under GPL-2.0-or-later)',
         'Copyright The Mbed TLS Contributors', 'Apache-2.0'),
        ('SQLite (linked into securet.exe)', '3.54.1', 'Public domain', 'The SQLite authors have dedicated the code to the public domain.', '-'),
        ('Microsoft Visual C++ runtime (msvcp140*.dll, vcruntime140*.dll, concrt140.dll)', '14.44', 'Microsoft Software License Terms for Visual Studio (Distributable Code)',
         'Copyright (c) Microsoft Corporation', 'redistributed as permitted by the Visual Studio licence; not open source'),
    ]
    for name, ver, lic, cr, texts in comps:
        w(f'{name} {ver}')
        w(f'  Licence: {lic}')
        w(f'  {cr}')
        w(f'  Licence text: {texts}')
        w('')
    w('Components bundled inside the Qt libraries above (from Qt\'s SBOM, qtbase 6.8.3):')
    w('')
    for r in qt_rows:
        w(f'{r["name"]} {r["version"]}'.rstrip())
        w(f'  Licence: {r["licence"]}')
        for line in r['copyright'].split('\n'):
            if line.strip():
                w(f'  {line.strip()}')
        w('')
    def section(title, body):
        w('')
        w('=' * 100)
        w(title)
        w('=' * 100)
        w('')
        w(body)
    section('GNU LESSER GENERAL PUBLIC LICENSE, VERSION 3 (Qt)', read(SOURCES['LGPL-3.0']))
    section('GNU GENERAL PUBLIC LICENSE, VERSION 3 (incorporated by reference into LGPL-3.0)', read(SOURCES['GPL-3.0']))
    section('GNU LESSER GENERAL PUBLIC LICENSE, VERSION 2.1 (libssh)', read(SOURCES['LGPL-2.1']))
    section('libssh: BSD licence of the files that carry it', read(SOURCES['libssh-BSD']))
    section('APACHE LICENSE, VERSION 2.0 (Mbed TLS)', read(SOURCES['Apache-2.0']))
    section('MIT LICENSE (components marked MIT; the copyright lines are listed with each component)', MIT)
    section('BSD 2-CLAUSE LICENSE (components marked BSD-2-Clause)', BSD2)
    section('BSD 3-CLAUSE LICENSE (components marked BSD-3-Clause)', BSD3)
    section('ZLIB LICENSE (components marked Zlib)', ZLIB)
    section('FREETYPE PROJECT LICENSE (FTL)', md_licence(read(SOURCES['FTL'])))
    section('LIBPNG LICENSE', md_licence(read(SOURCES['Libpng'])))
    section('UNICODE LICENSE (Unicode Character Database, CLDR data)', md_licence(read(SOURCES['Unicode'])))
    section('HARFBUZZ LICENSE (Old MIT)', md_licence(read(SOURCES['HarfBuzz'])))
    section('CREATIVE COMMONS ZERO 1.0 (CC0-1.0)', read(SOURCES['CC0-1.0']))
    section('X11 LICENSE (component marked X11)', read(SOURCES['X11']))
    section('HISTORICAL PERMISSION NOTICE AND DISCLAIMER (component marked HPND)', read(SOURCES['HPND']))
    section('IMLIB2 LICENSE (component marked Imlib2)', read(SOURCES['Imlib2']))
    section('MIT OPEN GROUP LICENSE (component marked MIT-open-group)', read(SOURCES['MIT-open-group']))
    for lic_id in sorted(qt_texts):
        if lic_id == 'LicenseRef-Qt-Commercial':
            continue  # not used: Qt is used under the LGPL
        if any(lic_id in r['licence'] for r in qt_rows):
            section(f'{lic_id} (text from Qt\'s SBOM)', qt_texts[lic_id].replace('\r\n', '\n').strip('\n'))
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        f.write('\n'.join(out) + '\n')
    print(f'{args.out}: {len(qt_rows)} Qt-bundled components, {len(out)} lines')


if __name__ == '__main__':
    main()

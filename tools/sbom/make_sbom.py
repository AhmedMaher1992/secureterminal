#!/usr/bin/env python3
"""Writes a CycloneDX 1.5 SBOM (JSON) for a staged SecureTerminal install tree (Phase 11 part 5).

Components: SecureTerminal itself, Qt 6 (one component per shipped Qt file, plus the components bundled inside those Qt
modules, taken from Qt's own SPDX SBOM), libssh (ssh.dll) with Mbed TLS inside it, SQLite (linked into securet.exe), and
the MSVC runtime DLLs. Every shipped file carries its SHA-256. The output is deterministic: the timestamp is the commit
time (SOURCE_DATE_EPOCH, or the git commit time), the serial number is derived from the version, the commit and the
file hashes. Standard library only.

Usage: python -I tools/sbom/make_sbom.py --stage <tree> --version-json <build>/securet-version.json
                                        --qt-sbom <qtbase-*.spdx.json> --out <file.cdx.json>
"""
import argparse
import datetime
import hashlib
import json
import os
import subprocess
import uuid

QT_VERSION = '6.8.3'
LIBSSH = ('libssh', '0.11.1', 'LGPL-2.1-or-later', 'pkg:generic/libssh@0.11.1?download_url=https://www.libssh.org/files/0.11/libssh-0.11.1.tar.xz',
          '14b7dcc72e91e08151c58b981a7b570ab2663f630e7d2837645d5a9c612c1b79')
MBEDTLS = ('mbedtls', '3.6.2', 'Apache-2.0', 'pkg:github/Mbed-TLS/mbedtls@mbedtls-3.6.2',
           '8b54fb9bcf4d5a7078028e0520acddefb7900b3e66fec7f7175bb5b7d85ccdca')
SQLITE = ('sqlite', '3.54.1', 'blessing', 'pkg:generic/sqlite@3.54.1')
MSVC_RUNTIME_VERSION = '14.44.35112'
QT_FILES = {
    'Qt6Core.dll': 'Core', 'Qt6Gui.dll': 'Gui', 'Qt6Widgets.dll': 'Widgets',
    'platforms/qwindows.dll': 'QWindowsIntegrationPlugin', 'styles/qmodernwindowsstyle.dll': 'QModernWindowsStylePlugin',
}
QT_BUNDLED_IN = {'Core': ('Core', 'BundledPcre2', 'BundledZLIB'), 'Gui': ('Gui', 'BundledLibpng', 'BundledFreetype', 'BundledHarfbuzz'),
                 'QWindowsIntegrationPlugin': ('QWindowsIntegrationPlugin',)}


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def commit_time(repo):
    if os.environ.get('SOURCE_DATE_EPOCH'):
        return int(os.environ['SOURCE_DATE_EPOCH'])
    try:
        return int(subprocess.run(['git', '-C', repo, 'log', '-1', '--format=%ct'], capture_output=True, text=True, check=True).stdout.strip())
    except Exception:
        return 0


def licence(expr):
    if expr in ('blessing',):
        return [{'license': {'id': 'blessing'}}]
    if ' ' in expr or expr.startswith('LicenseRef'):
        return [{'expression': expr}]
    return [{'license': {'id': expr}}]


def qt_bundled(sbom_path):
    d = json.load(open(sbom_path, encoding='utf-8'))
    out = {}
    for p in d['packages']:
        name = p.get('name', '')
        base = name.split('_Attribution_')[0]
        for module, prefixes in QT_BUNDLED_IN.items():
            if base in prefixes and (name != module):
                comp_name = name.replace('_Attribution_', '-').replace('Bundled', '').lower()
                lic = p.get('licenseConcluded') or p.get('licenseDeclared') or 'NOASSERTION'
                if lic == 'NOASSERTION':
                    continue
                out.setdefault(module, {})[comp_name] = {
                    'type': 'library', 'name': comp_name, 'version': p.get('versionInfo', 'unknown'),
                    'licenses': licence(lic),
                    'copyright': (p.get('copyrightText') or '').strip() or None,
                    'description': f'bundled in Qt {module} (from Qt\'s SBOM, qtbase {QT_VERSION})',
                }
    return {m: [dict((k, v) for k, v in c.items() if v is not None) for _, c in sorted(comps.items())] for m, comps in out.items()}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--stage', required=True)
    ap.add_argument('--version-json', required=True)
    ap.add_argument('--qt-sbom', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--repo', default='.')
    args = ap.parse_args()
    ver = json.load(open(args.version_json, encoding='utf-8'))
    files = {}
    for root, _, names in os.walk(args.stage):
        for n in names:
            full = os.path.join(root, n)
            rel = os.path.relpath(full, args.stage).replace(os.sep, '/')
            files[rel] = sha256(full)
    files = dict(sorted(files.items()))

    def hashes(rel):
        return [{'alg': 'SHA-256', 'content': files[rel]}] if rel in files else []

    def file_prop(rel):
        return [{'name': 'securet:file', 'value': rel}]

    bundled = qt_bundled(args.qt_sbom)
    components = []
    for rel, module in QT_FILES.items():
        if rel not in files:
            continue
        c = {'type': 'library', 'bom-ref': f'qt-{module.lower()}', 'supplier': {'name': 'The Qt Company'}, 'name': f'qt6-{module.lower()}',
             'version': QT_VERSION, 'licenses': [{'license': {'id': 'LGPL-3.0-only'}}],
             'purl': f'pkg:generic/qt@{QT_VERSION}#{module}', 'hashes': hashes(rel), 'properties': file_prop(rel)}
        if module in bundled:
            c['components'] = bundled[module]
        components.append(c)
    if 'ssh.dll' in files:
        n, v, lic, purl, src = LIBSSH
        mn, mv, mlic, mpurl, msrc = MBEDTLS
        components.append({'type': 'library', 'bom-ref': 'libssh', 'name': n, 'version': v, 'licenses': licence(lic), 'purl': purl,
                           'hashes': hashes('ssh.dll'), 'properties': file_prop('ssh.dll') + [{'name': 'securet:source-sha256', 'value': src}],
                           'components': [{'type': 'library', 'bom-ref': 'mbedtls', 'name': mn, 'version': mv, 'licenses': licence(mlic),
                                           'purl': mpurl, 'description': 'linked statically into ssh.dll',
                                           'properties': [{'name': 'securet:source-sha256', 'value': msrc}]}]})
    for rel in files:
        if rel.startswith(('msvcp140', 'vcruntime140')):
            components.append({'type': 'library', 'bom-ref': 'msvc-' + rel.lower(), 'supplier': {'name': 'Microsoft Corporation'},
                               'name': rel.rsplit('.', 1)[0].lower(), 'version': MSVC_RUNTIME_VERSION,
                               'licenses': [{'license': {'name': 'Microsoft Software License Terms for Visual Studio (Distributable Code)'}}],
                               'hashes': hashes(rel), 'properties': file_prop(rel)})
    other_files = [{'type': 'file', 'name': rel, 'hashes': hashes(rel)} for rel in files
                   if rel not in QT_FILES and rel != 'ssh.dll' and rel != 'securet.exe' and not rel.startswith(('msvcp140', 'vcruntime140'))]
    components.extend(other_files)
    app = {'type': 'application', 'bom-ref': 'securet', 'name': 'SecureTerminal', 'version': ver['version'],
           'licenses': [{'license': {'id': 'MIT'}}], 'purl': f'pkg:generic/secureterminal@{ver["version"]}',
           'hashes': hashes('securet.exe'), 'properties': file_prop('securet.exe') + [{'name': 'securet:commit', 'value': ver['commit']}],
           'components': [{'type': 'library', 'bom-ref': 'sqlite', 'name': SQLITE[0], 'version': SQLITE[1],
                           'licenses': licence(SQLITE[2]), 'purl': SQLITE[3], 'description': 'amalgamation linked statically into securet.exe'}]}
    seed = ver['version'] + ver['commit'] + ''.join(f'{k}={v}' for k, v in files.items())
    serial = 'urn:uuid:' + str(uuid.uuid5(uuid.NAMESPACE_URL, 'secureterminal-sbom:' + hashlib.sha256(seed.encode()).hexdigest()))
    when = datetime.datetime.fromtimestamp(commit_time(args.repo), datetime.timezone.utc).strftime('%Y-%m-%dT%H:%M:%SZ')
    bom = {
        'bomFormat': 'CycloneDX', 'specVersion': '1.5', 'serialNumber': serial, 'version': 1,
        'metadata': {'timestamp': when, 'tools': {'components': [{'type': 'application', 'name': 'tools/sbom/make_sbom.py'}]},
                     'component': app},
        'components': components,
        'dependencies': [{'ref': 'securet', 'dependsOn': [c['bom-ref'] for c in components if 'bom-ref' in c]}],
    }
    with open(args.out, 'w', encoding='utf-8', newline='\n') as f:
        json.dump(bom, f, indent=2, sort_keys=False)
        f.write('\n')
    print(f'{args.out}: {len(components)} components, {len(files)} files hashed, serial {serial}')


if __name__ == '__main__':
    main()

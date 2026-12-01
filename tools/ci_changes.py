#!/usr/bin/env python3
"""Select PR checks or compare website inputs; manual runs select all checks."""
import argparse
import os
import subprocess


WEB_FILES = {'.github/workflows/web.yml', 'tools/ota_manifest.py', 'tools/release_notes.py',
             'tools/publish_cos.py', 'tools/cos-requirements.txt', 'tools/ci_changes.py',
             'firmware/partitions.build.csv', 'firmware/board/profile.cmake'}
FIRMWARE_FILES = {
    '.gitattributes', '.gitignore', '.github/workflows/firmware.yml',
    'tests/test_check_firmware_build.py',
    'tools/build_firmware.sh', 'tools/check_firmware_build.py', 'tools/ci_changes.py',
    'tools/firmware_provenance.py', 'tools/ota_manifest.py', 'tools/package_release.py',
    'tools/project_version.cmake', 'tools/project_version.py', 'tools/release_notes.py',
    'tools/setup_bsp.sh', 'tools/setup_fonts.py',
}


def checks_for_paths(paths):
    host = any(not (path.startswith(('docs/', 'artifacts/', 'web/'))
                    or path.endswith('.md') or path == '.github/workflows/web.yml')
               for path in paths)
    web = any(path.startswith(('web/', 'docs/releases/')) or path in WEB_FILES for path in paths)
    firmware = any((path.startswith('firmware/') and not path.endswith('.md'))
                   or path in FIRMWARE_FILES for path in paths)
    return {'host': host, 'web': web, 'firmware': firmware}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    comparison = parser.add_mutually_exclusive_group()
    comparison.add_argument('--base', default='')
    comparison.add_argument('--compare', default='', help='Compare HEAD directly with a deployment successor.')
    args = parser.parse_args()
    checks = {'host': True, 'web': True, 'firmware': True}
    if args.base or args.compare:
        revisions = [f'{args.base}...HEAD'] if args.base else ['HEAD', args.compare]
        # NUL separators and disabled rename detection preserve unusual names and both rename paths.
        changed = subprocess.check_output([
            'git', 'diff', '--name-only', '--no-renames', '-z', *revisions, '--',
        ])
        checks = checks_for_paths([os.fsdecode(path) for path in changed.split(b'\0') if path])
    for name, selected in checks.items():
        print(f'{name}={str(selected).lower()}')


if __name__ == '__main__':
    main()

#!/usr/bin/env python3
import argparse
import json
import os
from pathlib import Path
import subprocess
import sys

from firmware_provenance import application_paths, source_state
from ota_manifest import OTA7, image_details, verify_table
from package_release import BOARD, BSP, git, read_provenance, sha256, verify_managed_components, verify_sdk
from project_version import ROOT, project_version


def check_image(build, expected_version):
    application, _ = application_paths(build)
    size = application.stat().st_size
    if size > OTA7.slot_bytes:
        raise ValueError(f'{application.name} is {size} bytes, exceeding the {OTA7.slot_bytes}-byte OTA slot')
    version, layout = image_details(application.read_bytes())
    if layout != OTA7 or application.stem != layout.project:
        raise ValueError(f'{application.name} must contain the {OTA7.project} application')
    if version != expected_version:
        raise ValueError(f'{application.name} version {version!r} differs from expected {expected_version!r}')
    verify_table((build / 'partition_table/partition-table.bin').read_bytes(), layout)
    return application, size


def build_report(build, expected_commit):
    source = source_state()
    if expected_commit is not None and (source['source_commit'] != expected_commit or source['source_dirty']):
        raise ValueError(f'Expected a clean checkout at {expected_commit}, found {source["source_commit"]} '
                         f'(dirty={source["source_dirty"]})')
    version = project_version()
    application, size = check_image(build, version)
    provenance = read_provenance(build, version, source)
    hashes = json.loads(provenance.read_text(encoding='utf-8'))['artifacts_sha256']
    project = json.loads((build / 'project_description.json').read_text(encoding='utf-8'))
    sdk = Path(project['idf_path']).resolve()
    if not os.environ.get('IDF_PATH') or sdk != Path(os.environ['IDF_PATH']).resolve():
        raise ValueError(f'Activate the ESP-IDF checkout used by this build: {sdk}')
    sdk_revision = (BOARD / 'esp-idf-revision.txt').read_text(encoding='utf-8').strip()
    submodules = verify_sdk(sdk, sdk_revision)
    bsp_revision = (BOARD / 'bsp-revision.txt').read_text(encoding='utf-8').strip()
    if git(BSP, 'rev-parse', 'HEAD').decode().strip() != bsp_revision:
        raise ValueError(f'Read Pico BSP must be checked out at {bsp_revision}')
    lock = ROOT / 'firmware/dependencies.lock'
    verify_managed_components(lock.read_text(encoding='utf-8'))
    return (
        f'- Application `{application.name}` · version `{version}` · release configuration\n'
        f'- Image size **{size:,} bytes** · ota_0 and ota_1 **{OTA7.slot_bytes:,} bytes each** '
        f'· free **{OTA7.slot_bytes - size:,} bytes per slot**\n'
        f'- Source commit `{source["source_commit"]}` · dirty `{source["source_dirty"]}`\n'
        f'- Source SHA-256 `{source["source_sha256"]}`\n'
        f'- ESP-IDF `{sdk_revision}` · {len(submodules)} pinned submodules · Read Pico BSP `{bsp_revision}`\n'
        f'- Dependency lock SHA-256 `{sha256(lock)}`\n'
        f'- sdkconfig SHA-256 `{hashes["sdkconfig"]}`\n'
        f'- Image SHA-256 `{hashes[application.name]}`'
    )


def main():
    parser = argparse.ArgumentParser(description='Verify a Pico Page release-profile build and report OTA headroom.')
    parser.add_argument('build', type=Path, help='ESP-IDF build directory')
    parser.add_argument('--expect-commit', help='require a clean checkout at this full Git commit')
    args = parser.parse_args()
    try:
        print(build_report(args.build, args.expect_commit))
    except (OSError, ValueError, RuntimeError, KeyError, subprocess.CalledProcessError) as error:
        sys.exit(f'Firmware build check failed: {error}')


if __name__ == '__main__':
    main()

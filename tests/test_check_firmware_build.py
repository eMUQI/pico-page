import json
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import check_firmware_build as check
from firmware_provenance import artifacts
from test_ota_manifest import image, table, LAYOUT, OTA7_LAYOUT


class FirmwareBuildCheckTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.build = Path(temporary.name)
        self.version = '0.9.0+g1234567'
        self.commit = '1234567' + '0' * 33
        self.application = self.build / f'{check.OTA7.project}.bin'
        self.application.write_bytes(image(self.version, project=check.OTA7.project))
        self.application.with_suffix('.elf').write_bytes(b'elf fixture')
        (self.build / 'sdkconfig').write_text('CONFIG_IDF_TARGET="esp32s3"\n')
        (self.build / 'project_description.json').write_text(json.dumps(dict(
            project_name=check.OTA7.project, app_bin=self.application.name,
            app_elf=self.application.with_suffix('.elf').name, idf_path=str(self.build))))
        self.partition_table = self.build / 'partition_table/partition-table.bin'
        self.partition_table.parent.mkdir()
        self.partition_table.write_bytes(table(*OTA7_LAYOUT))
        self.source = dict(source_commit=self.commit, source_dirty=False, source_sha256='a' * 64)
        self.provenance = dict(schema=1, version=self.version, build_mode='release', **self.source,
                               artifacts_sha256=artifacts(self.build)[0])
        (self.build / 'provenance.json').write_text(json.dumps(self.provenance))

    def test_development_version_and_verified_slot_headroom(self):
        with (patch.object(check, 'source_state', return_value=self.source),
              patch.object(check, 'project_version', return_value=self.version),
              patch.dict(check.os.environ, IDF_PATH=str(self.build)),
              patch.object(check, 'verify_sdk', return_value=['sdk-submodule']) as verify_sdk,
              patch.object(check, 'git', return_value=(check.BOARD / 'bsp-revision.txt').read_bytes()),
              patch.object(check, 'verify_managed_components') as verify_components):
            report = check.build_report(self.build, self.commit)
        verify_sdk.assert_called_once_with(self.build, (check.BOARD / 'esp-idf-revision.txt').read_text().strip())
        verify_components.assert_called_once_with((check.ROOT / 'firmware/dependencies.lock').read_text())
        size = self.application.stat().st_size
        for expected in (self.version, self.commit, f'{size:,} bytes', f'{check.OTA7.slot_bytes - size:,} bytes',
                         self.provenance['artifacts_sha256'][self.application.name]):
            self.assertIn(expected, report)

    def test_rejects_incompatible_images_and_partition_table(self):
        with self.assertRaisesRegex(ValueError, 'version'):
            check.check_image(self.build, '0.9.0')
        self.partition_table.write_bytes(table(*LAYOUT))
        with self.assertRaisesRegex(ValueError, 'Partition table'):
            check.check_image(self.build, self.version)
        self.application.write_bytes(image(self.version))
        with self.assertRaisesRegex(ValueError, check.OTA7.project):
            check.check_image(self.build, self.version)
        with self.application.open('r+b') as binary:
            binary.truncate(check.OTA7.slot_bytes + 1)
        with self.assertRaisesRegex(ValueError, 'exceeding'):
            check.check_image(self.build, self.version)

    def test_rejects_wrong_ci_checkout_and_stale_provenance(self):
        for commit, dirty in [('f' * 40, False), (self.commit, True)]:
            with (self.subTest(commit=commit, dirty=dirty),
                  patch.object(check, 'source_state', return_value=dict(self.source, source_dirty=dirty)),
                  self.assertRaisesRegex(ValueError, 'clean checkout')):
                check.build_report(self.build, commit)
        self.application.with_suffix('.elf').write_bytes(b'different ELF')
        with (patch.object(check, 'source_state', return_value=self.source),
              patch.object(check, 'project_version', return_value=self.version),
              self.assertRaisesRegex(ValueError, 'provenance')):
            check.build_report(self.build, self.commit)

    def test_rejects_missing_elf_even_if_omitted_from_record(self):
        elf = self.application.with_suffix('.elf')
        elf.unlink()
        del self.provenance['artifacts_sha256'][elf.name]
        (self.build / 'provenance.json').write_text(json.dumps(self.provenance))
        with (patch.object(check, 'source_state', return_value=self.source),
              patch.object(check, 'project_version', return_value=self.version),
              self.assertRaisesRegex(ValueError, 'ELF')):
            check.build_report(self.build, self.commit)


if __name__ == '__main__':
    unittest.main()

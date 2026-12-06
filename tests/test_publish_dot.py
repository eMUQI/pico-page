import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from test_ota_manifest import image, ota_manifest, OTA7_LAYOUT, table
import publish_dot


VERSION = '0.10.0'
FIRMWARE_ID = '0' * 24
NOTES = {'zh-Hans-CN': '新增\n- 阅读', 'en-US': 'Added\n- Read (https://example.org)'}
MERGED = {'name': ota_manifest.full_name(VERSION), 'size': 3, 'sha256': hashlib.sha256(b'USB').hexdigest()}
DRAFT = {'id': 'draft-id', 'firmwareId': FIRMWARE_ID, 'version': VERSION, 'status': 'RELEASED', 'state': 'draft'}


class DotReleaseTest(unittest.TestCase):
    def test_verify_full_release_and_check_github_digests(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            app = image(VERSION, ota_manifest.OTA7.project)
            name, manifest = ota_manifest.build_manifest(
                app, '## 新增\n- **阅读**', publish_dot.FIRMWARE_BASE, '2026-12-05', (1, 1),
                notes_i18n={'en': '## Added\n- [Read](https://example.org)', 'zh-Hant': '新增'})
            full = ota_manifest.build_full(image(), table(*OTA7_LAYOUT), app)
            files = {'manifest.json': json.dumps(manifest).encode(), name: app, MERGED['name']: full}
            assets = []
            for filename, data in files.items():
                (directory / filename).write_bytes(data)
                assets.append({'name': filename, 'size': len(data), 'digest': 'sha256:' + hashlib.sha256(data).hexdigest()})
            tag = 'v' + VERSION
            release = {'tag_name': tag, 'draft': False, 'prerelease': False, 'assets': assets}
            (directory / 'release.json').write_text(json.dumps(release))
            metadata, data, notes = publish_dot.verified_release(tag, directory)
            self.assertEqual((metadata['name'], data, notes), (MERGED['name'], full, NOTES))
            for override in ({'draft': True}, {'prerelease': True}, {'tag_name': 'v1.0.0'}):
                with self.subTest(override=override), self.assertRaisesRegex(ValueError, 'published, stable'):
                    (directory / 'release.json').write_text(json.dumps({**release, **override}))
                    publish_dot.verified_release(tag, directory)
            for asset in assets:
                with self.subTest(name=asset['name']), patch.dict(asset, digest=''), self.assertRaisesRegex(
                        ValueError, 'digest mismatch'):
                    (directory / 'release.json').write_text(json.dumps(release))
                    publish_dot.verified_release(tag, directory)

    def test_submit_merged_only_and_retry_completion_after_timeout(self):
        upload_url = 'https://storage.example.test/file?signature=example'
        headers = {'x-cos-acl': 'private'}
        prepared = {'uploadId': 'one-upload', 'uploads': {'merged': {'url': upload_url, 'headers': headers}}}
        responses = [{'items': [], 'totalCount': 0}, prepared, None, TimeoutError(), DRAFT, {**DRAFT, 'state': 'pending'}]
        with patch.object(publish_dot, 'request', side_effect=[
                item if isinstance(item, Exception) else json.dumps(item).encode() for item in responses]) as request:
            state = publish_dot.submit('org-key', FIRMWARE_ID, VERSION, MERGED, b'USB', NOTES)
        calls = [call.args for call in request.call_args_list]
        self.assertEqual(state, 'pending')
        self.assertEqual(json.loads(calls[1][3]), {'firmwareId': FIRMWARE_ID, 'version': VERSION, 'status': 'RELEASED',
                                                   'artifacts': {'merged': MERGED}, 'releaseNotes': NOTES})
        self.assertEqual(calls[2][:4], ('PUT', upload_url, headers, b'USB'))
        self.assertEqual(calls[3], calls[4])
        self.assertEqual(json.loads(calls[3][3]), {'uploadId': 'one-upload'})
        self.assertEqual(json.loads(calls[5][3]), {'firmwareId': FIRMWARE_ID, 'id': DRAFT['id']})
        self.assertTrue(all(call[2]['Authorization'] == 'Bearer org-key' for call in calls[:2] + calls[3:]))

    def test_failed_or_unexpected_completion_stops_before_publish(self):
        prepared = {'uploadId': 'one-upload', 'uploads': {'merged': {'url': 'https://example.test/', 'headers': {}}}}
        for completion in (RuntimeError('HTTP 400'), {**DRAFT, 'version': '1.0.0'}):
            with self.subTest(completion=completion), patch.object(publish_dot, 'request'), patch.object(
                    publish_dot, 'dot_api', side_effect=[{'items': [], 'totalCount': 0}, prepared, completion]) as api:
                with self.assertRaises((ValueError, RuntimeError)):
                    publish_dot.submit('key', FIRMWARE_ID, VERSION, MERGED, b'USB', NOTES)
                self.assertEqual([call.args[1] for call in api.call_args_list], ['', '/upload', '/upload/complete'])

    def test_rerun_checks_existing_state_and_artifacts(self):
        for state in ('pending', 'published', 'draft', 'rejected'):
            for same_image in (False, True):
                with self.subTest(state=state, same_image=same_image):
                    record = {**DRAFT, 'state': state, 'artifacts': {'merged': MERGED if same_image else {}}}
                    replies = [{'items': [{**DRAFT, 'version': '10.10.0'}], 'totalCount': 2},
                               {'items': [record], 'totalCount': 2}]
                    if state == 'draft' and same_image:
                        replies.extend([{**record, 'releaseNotes': NOTES}, {**record, 'state': 'pending'}])
                    with patch.object(publish_dot, 'dot_api', side_effect=replies) as api:
                        if not same_image or state == 'rejected':
                            with self.assertRaises(ValueError):
                                publish_dot.submit('key', FIRMWARE_ID, VERSION, MERGED, b'USB', NOTES)
                        else:
                            self.assertEqual(publish_dot.submit('key', FIRMWARE_ID, VERSION, MERGED, b'USB', NOTES),
                                             'pending' if state == 'draft' else state)
                        self.assertEqual(api.call_count, len(replies))
                        self.assertEqual(api.call_args_list[1].kwargs['query']['pageIndex'], 1)


if __name__ == '__main__':
    unittest.main()

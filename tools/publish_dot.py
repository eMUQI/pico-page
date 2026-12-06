#!/usr/bin/env python3
"""Verify a stable Pico Page GitHub Release and optionally submit its USB image to Dot."""

import argparse
import hashlib
import http.client
import json
import os
from pathlib import Path
import re
import sys
from urllib.parse import urlencode, urlsplit

import ota_manifest


API = 'https://dot.mindreset.tech/api/authV2/organization/software'
FIRMWARE_BASE = 'https://picopage.wulu.zone/firmware/'


def plain_notes(markdown):
    text = re.sub(r'^#{1,6} +', '', markdown.strip(), flags=re.MULTILINE)
    text = re.sub(r'\[([^]\n]+)\]\((https?://[^)\s]+)\)', r'\1 (\2)', text)
    text = re.sub(r'\*\*(.+?)\*\*', r'\1', text)
    return re.sub(r'`([^`\n]+)`', r'\1', text)


def verified_asset(directory, assets, name):
    matches = [asset for asset in assets if asset['name'] == name]
    if len(matches) != 1:
        raise ValueError(f'Expected exactly one GitHub asset named {name}')
    data = (directory / name).read_bytes()
    digest = hashlib.sha256(data).hexdigest()
    if matches[0].get('size') != len(data) or matches[0].get('digest') != 'sha256:' + digest:
        raise ValueError(f'GitHub asset size or digest mismatch for {name}')
    return {'name': name, 'size': len(data), 'sha256': digest}, data


def verified_release(tag, directory):
    version = tag[1:]
    if not tag.startswith('v') or '-' in version or not ota_manifest.RELEASE.fullmatch(version):
        raise ValueError('Expected a stable release tag vX.Y.Z')
    release = json.loads((directory / 'release.json').read_bytes())
    if (release.get('tag_name') != tag or release.get('draft') is not False
            or release.get('prerelease') is not False):
        raise ValueError(f'GitHub release must be published, stable and tagged {tag}')
    assets = release['assets']
    verified_asset(directory, assets, 'manifest.json')
    verified_asset(directory, assets, f'pico-page-{version}-{ota_manifest.BOARD}-release.bin')
    merged, data = verified_asset(directory, assets, ota_manifest.full_name(version))
    manifest = ota_manifest.checked_manifest(directory, FIRMWARE_BASE, expected_layout='ota7', require_full=True)
    if manifest['version'] != version:
        raise ValueError('Firmware manifest version differs from GitHub release tag')
    if 'en' not in manifest.get('notes_i18n', {}):
        raise ValueError('Dot submission requires English release notes')
    notes = {'zh-Hans-CN': plain_notes(manifest['notes']), 'en-US': plain_notes(manifest['notes_i18n']['en'])}
    return merged, data, notes


def request(method, url, headers, data, operation):
    try:
        address = urlsplit(url)
        if (address.scheme != 'https' or not address.hostname or address.username is not None
                or address.fragment):
            raise ValueError()
        path = address.path + ('?' + address.query if address.query else '')
        connection = http.client.HTTPSConnection(address.hostname, address.port, timeout=120)
        try:
            connection.request(method, path, data, headers)
            response = connection.getresponse()
            if not 200 <= response.status < 300:
                raise RuntimeError(f'{operation} returned HTTP {response.status}. Check the Dot version before retrying.')
            return response.read()
        finally:
            connection.close()
    except TimeoutError:
        raise TimeoutError(f'{operation} timed out. Check the Dot version before retrying.') from None
    except (ValueError, OSError, http.client.HTTPException):
        raise RuntimeError(f'{operation} failed. Check the Dot version before retrying.') from None


def dot_api(key, path, *, body=None, query=None):
    headers = {'Authorization': 'Bearer ' + key}
    url = API + path
    data = None
    if query:
        url += '?' + urlencode(query)
    if body is not None:
        headers['Content-Type'] = 'application/json'
        data = json.dumps(body, ensure_ascii=False).encode('utf-8')
    result = json.loads(request('GET' if body is None else 'POST', url, headers, data, 'Dot ' + (path or 'version list')))
    if not isinstance(result, dict):
        raise ValueError('Unexpected Dot API response')
    return result


def existing_version(key, firmware_id, version):
    query = {'firmwareId': firmware_id, 'channels': 'RELEASED', 'search': version, 'pageSize': 45}
    page_index = 0
    seen = 0
    while True:
        page = dot_api(key, '', query={**query, 'pageIndex': page_index})
        items, count = page['items'], page['totalCount']
        if not isinstance(items, list) or type(count) is not int or count < 0:
            raise ValueError('Invalid Dot version list')
        for item in items:
            if item['firmwareId'] != firmware_id or item['status'] != 'RELEASED':
                raise ValueError('Dot returned a version outside the requested project or channel')
            if item['version'] == version:
                return item
        seen += len(items)
        if seen >= count:
            return None
        if not items:
            raise ValueError('Incomplete Dot version list')
        page_index += 1


def submit(key, firmware_id, version, merged, data, notes):
    if not key or not re.fullmatch(r'[0-9a-fA-F]{24}', firmware_id):
        raise ValueError('Set DOT_ORG_API_KEY and the existing 24-character hexadecimal DOT_FIRMWARE_ID')
    identity = {'firmwareId': firmware_id, 'version': version, 'status': 'RELEASED'}
    record = existing_version(key, firmware_id, version)
    if record is not None:
        state = record['state']
        if state not in ('draft', 'pending', 'published'):
            raise ValueError(f'Dot version {version} is {state!r}. Review this version in Dot.')
        artifacts = record.get('artifacts') or {}
        stored = artifacts.get('merged') or {}
        if (any(stored.get(field) != merged[field] for field in ('size', 'sha256'))
                or artifacts.get('archive') or artifacts.get('ota')):
            raise ValueError(f'Dot {state} {version} has different or unverifiable artifacts. '
                             'Compare its USB image size and SHA-256 with the verified GitHub asset in Dot.')
        if state != 'draft':
            return state
        detail = dot_api(key, '/detail', query={'firmwareId': firmware_id, 'id': record['id']})
        if (any(detail.get(field) != record[field] for field in (*identity, 'id', 'state'))
                or any((detail.get('releaseNotes') or {}).get(lang) != note for lang, note in notes.items())):
            raise ValueError('Existing Dot draft identity, state or release notes differ. Review the draft in Dot.')
    else:
        prepared = dot_api(key, '/upload', body={**identity, 'artifacts': {'merged': merged}, 'releaseNotes': notes})
        upload_id, uploads = prepared['uploadId'], prepared['uploads']
        if not isinstance(upload_id, str) or not upload_id or set(uploads) != {'merged'}:
            raise ValueError('Unexpected Dot upload preparation response')
        target = uploads['merged']
        headers = target['headers']
        if not isinstance(headers, dict) or any(h.lower() in ('authorization', 'proxy-authorization') for h in headers):
            raise ValueError('Unexpected signed upload headers')
        request('PUT', target['url'], headers, data, 'Dot USB image upload')
        try:
            record = dot_api(key, '/upload/complete', body={'uploadId': upload_id})
        except TimeoutError:
            record = dot_api(key, '/upload/complete', body={'uploadId': upload_id})
    if (any(record.get(field) != value for field, value in identity.items()) or record.get('state') != 'draft'
            or not isinstance(record.get('id'), str) or not record['id']):
        raise ValueError('Dot did not identify the expected draft. Review the version in Dot.')
    submitted = dot_api(key, '/publish', body={'firmwareId': firmware_id, 'id': record['id']})
    if (any(submitted.get(field) != record[field] for field in (*identity, 'id'))
            or submitted.get('state') != 'pending'):
        raise ValueError('Unexpected Dot submission result. Check the review status in Dot.')
    return 'pending'


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tag', metavar='vX.Y.Z')
    parser.add_argument('release_dir', type=Path, help='directory with release.json, manifest.json and both images')
    parser.add_argument('--submit', action='store_true', help='submit the verified USB image for Dot stable review')
    args = parser.parse_args()
    try:
        merged, data, notes = verified_release(args.tag, args.release_dir)
        print(f"Verified {args.tag}: {merged['name']} ({merged['size']} bytes), SHA-256 {merged['sha256']}", flush=True)
        if args.submit:
            state = submit(os.environ.get('DOT_ORG_API_KEY', ''), os.environ.get('DOT_FIRMWARE_ID', ''),
                           args.tag[1:], merged, data, notes)
            print(f'Dot {args.tag}: ' + {'pending': 'pending review', 'published': 'already published'}[state])
    except (OSError, ValueError, RuntimeError) as error:
        sys.exit(str(error))
    except (KeyError, TypeError, AttributeError):
        sys.exit('Incomplete release metadata or Dot API response. Check the release and its version in Dot.')


if __name__ == '__main__':
    main()

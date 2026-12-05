#!/usr/bin/env python3
import argparse
import sys
import unicodedata

from project_version import ROOT, VERSION


NOTES_LIMIT = 8 * 1024
LEGACY_TRANSLATED_LANGUAGES = ('zh-Hant', 'en')
TRANSLATED_LANGUAGES = (*LEGACY_TRANSLATED_LANGUAGES, 'vi')
LANGUAGE_NAMES = {'zh-Hans': '简体中文', 'zh-Hant': '繁體中文', 'en': 'English', 'vi': 'Tiếng Việt'}


def validate_notes(notes, language, *, required=False):
    if not isinstance(notes, str) or '\0' in notes or (required and not notes.strip()):
        raise ValueError(f'Invalid release notes for {language}')
    if language == 'vi' and not unicodedata.is_normalized('NFC', notes):
        raise ValueError('Vietnamese release notes must use Unicode NFC')
    if len(notes.encode('utf-8')) > NOTES_LIMIT:
        raise ValueError(f'Release notes for {language} exceed 8 KiB')


def read_release_notes(version, directory=ROOT / 'docs/releases', *, require_vietnamese=False):
    if not VERSION.fullmatch(version):
        raise ValueError('Expected a release version without the v prefix')
    notes = {}
    for language in LANGUAGE_NAMES:
        folder = directory if language == 'zh-Hans' else directory / language
        try:
            body = (folder / f'{version}.md').read_text(encoding='utf-8')
        except FileNotFoundError:
            if language == 'vi' and not require_vietnamese:
                continue
            raise
        validate_notes(body, language, required=True)
        notes[language] = body
    return notes


def github_release_body(notes):
    languages = TRANSLATED_LANGUAGES if 'vi' in notes else LEGACY_TRANSLATED_LANGUAGES
    folded = ''.join(f'\n\n<details>\n<summary>{LANGUAGE_NAMES[language]}</summary>\n\n{notes[language].strip()}\n\n</details>'
                     for language in languages)
    return notes['zh-Hans'].strip() + folded


def main():
    parser = argparse.ArgumentParser(description='Print the GitHub Release body: Simplified Chinese, then folded translations.')
    parser.add_argument('version', help='release version without the v prefix')
    args = parser.parse_args()
    try:
        print(github_release_body(read_release_notes(args.version)))
    except (OSError, ValueError) as error:
        sys.exit(str(error))


if __name__ == '__main__':
    main()

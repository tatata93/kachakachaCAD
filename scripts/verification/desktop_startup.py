#!/usr/bin/env python3
"""Check an ordinary Windows GUI launch, not an offscreen self-test."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import zipfile


def subsystem(path):
    data = path.read_bytes()
    offset = struct.unpack_from('<I', data, 60)[0]
    if data[offset:offset + 4] != b'PE\0\0':
        raise ValueError('Not a Windows executable')
    return struct.unpack_from('<H', data, offset + 24 + 68)[0]


def content_digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest() if path and path.is_file() else None


def launch(exe, output, name, settings, document=None, expected_open=None):
    report = (output / (name + '.json')).resolve()
    report.unlink(missing_ok=True)
    env = dict(os.environ)
    env.update(settings, KACHACAD_STARTUP_REPORT=str(report), KACHACAD_STARTUP_EXIT='1')
    command = [str(exe)]
    if document is not None:
        command += ['--open', str(document)]
    before = content_digest(document)
    with (output / (name + '.log')).open('w', encoding='utf-8') as log:
        result = subprocess.run(command, cwd=exe.parent, env=env, stdin=subprocess.DEVNULL,
                                stdout=log, stderr=subprocess.STDOUT, timeout=30)
    if result.returncode or not report.is_file():
        raise SystemExit('Normal desktop launch failed: ' + name)
    proof = json.loads(report.read_text(encoding='utf-8'))
    if not proof.get('ready') or not proof.get('event_loop') or proof.get('platform') != 'windows':
        raise SystemExit('No visible, exposed, rendered Windows CAD window: ' + name)
    if expected_open is not None:
        if proof.get('initial_open') != expected_open:
            raise SystemExit('Wrong initial document result: ' + name + ' ' + json.dumps(proof, ensure_ascii=True))
        if not proof.get('visible_before_open') or not proof.get('exposed_before_open'):
            raise SystemExit('Document load started before presenting the desktop window: ' + name)
        if expected_open == 'opened' and document.name not in proof.get('title', ''):
            raise SystemExit('Opened window does not identify the requested document: ' + name)
    if before != content_digest(document):
        raise SystemExit('Desktop open changed the source document: ' + name)
    print('PASS normal desktop launch, ' + name, flush=True)


def document_cases(output):
    fixtures = output / 'document-fixtures'
    fixtures.mkdir(parents=True, exist_ok=True)
    sample = Path(__file__).resolve().parents[2] / 'samples' / 'v2-sample.kcd2'
    ordinary = fixtures / 'ordinary.kcd2'
    unicode_path = fixtures / '日本語 図面 é К 🚃.kcd2'
    shutil.copyfile(sample, ordinary)
    shutil.copyfile(sample, unicode_path)
    broken = fixtures / 'broken.kcd2'
    broken.write_bytes(b'not a kcd2 archive')
    future = fixtures / 'future.kcd2'
    with zipfile.ZipFile(sample) as source, zipfile.ZipFile(future, 'w') as target:
        for item in source.infolist():
            data = source.read(item)
            if item.filename == 'document.json':
                document = json.loads(data)
                document['schemaVersion'] = 999
                data = json.dumps(document, ensure_ascii=False).encode('utf-8')
            target.writestr(item, data)
    return [('ordinary', ordinary, 'opened'), ('unicode-space', unicode_path, 'opened'),
            ('missing', fixtures / 'missing.kcd2', 'failed'), ('broken', broken, 'failed'),
            ('future', future, 'failed')]


def snapshot_open(exe, output, document, expected_code):
    image = (output / '日本語 画像 é К 🚃.png').resolve()
    image.unlink(missing_ok=True)
    before = content_digest(document)
    env = dict(os.environ, QT_QPA_PLATFORM='offscreen')
    with (output / 'diagnostic-snapshot.log').open('w', encoding='utf-8') as log:
        result = subprocess.run([str(exe), '--open', str(document), '--snapshot', str(image)],
                                cwd=exe.parent, env=env, stdin=subprocess.DEVNULL,
                                stdout=log, stderr=subprocess.STDOUT, timeout=30)
    if result.returncode != expected_code or image.is_file() != (expected_code == 0):
        raise SystemExit('Diagnostic snapshot open changed its result')
    if before != content_digest(document):
        raise SystemExit('Diagnostic snapshot open changed its source')
    print('PASS diagnostic snapshot exit=' + str(expected_code), flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    parser.add_argument('--case', choices=('ordinary', 'unicode-space', 'missing', 'broken', 'future'))
    args = parser.parse_args()
    if os.name != 'nt':
        raise SystemExit('Desktop startup check requires Windows')
    exe = args.exe.resolve()
    if subsystem(exe) != 2:
        raise SystemExit('Release must use the Windows GUI subsystem, not console')
    args.output.mkdir(parents=True, exist_ok=True)
    if args.case:
        for name, document, expected in document_cases(args.output):
            if name != args.case:
                continue
            for scale in ('1', '1.25', '1.5', '2'):
                launch(exe, args.output, 'open-' + name + '-' + scale,
                       {'QT_QPA_PLATFORM': 'windows', 'QT_SCALE_FACTOR': scale}, document, expected)
            if name in ('ordinary', 'unicode-space', 'missing'):
                snapshot_open(exe, args.output, document, 0 if expected == 'opened' else 5)
    else:
        for inherited in ('windows', 'offscreen'):
            # No command-line test switches: follow the real main/event-loop path.
            launch(exe, args.output, inherited, {'QT_QPA_PLATFORM': inherited})


if __name__ == '__main__':
    main()

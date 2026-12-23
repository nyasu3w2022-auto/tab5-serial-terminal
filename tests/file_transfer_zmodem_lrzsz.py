#!/usr/bin/env python3
"""Independent lrzsz PTY interoperability; no GPL peer code linked to firmware.
Usage: python3 tests/file_transfer_zmodem_lrzsz.py [/tmp/file_transfer_zmodem_test]
"""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
exe = sys.argv[1] if len(sys.argv) > 1 else '/tmp/file_transfer_zmodem_test'
count = 0
with tempfile.TemporaryDirectory(prefix='tab5-zmodem-') as folder:
    work = Path(folder)
    for size in (0, 1, 1023, 1024, 1025, 65539):
        payload = bytes(i % 256 for i in range(size))
        source = work / 'INPUT.BIN'
        source.write_bytes(payload)
        for direction, crc in [('send', 'crc32'), ('receive', 'crc32'), ('receive', 'crc16')]:
            destination = work / f'{direction}-{crc}-{size}'
            if direction == 'send':
                destination.mkdir()
                output = destination / 'FILE.BIN'
            else:
                output = destination
            command = [exe, '--lrzsz', direction, str(source), str(destination), crc]
            try:
                subprocess.run(command, check=True, timeout=40)
                actual = output.read_bytes()
                assert actual == payload, 'payload mismatch'
            except Exception:
                log = Path('/tmp/tab5-zmodem-lrzsz.log')
                print(log.read_text(errors='replace') if log.exists() else 'No peer log', file=sys.stderr)
                raise
            count += 1
            print(f'PASS {direction} {crc} {size} bytes SHA256={hashlib.sha256(actual).hexdigest()}', flush=True)
    # rz's independent debug CRC rejection causes real ZRPOS/seek replay.
    destination = work / 'send-peer-errors'
    destination.mkdir()
    subprocess.run([exe, '--lrzsz', 'send', str(source), str(destination), 'peer-errors'],
                   check=True, timeout=40)
    actual = (destination / 'FILE.BIN').read_bytes()
    assert actual == payload, 'replayed payload mismatch'
    count += 1
    print(f'PASS send real-peer CRC rejection/replay SHA256={hashlib.sha256(actual).hexdigest()}', flush=True)
print(f'lrzsz independent PTY interoperability: {count} cases PASS')

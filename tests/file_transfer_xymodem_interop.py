#!/usr/bin/env python3
"""Private-PTY lrzsz interoperability, no shared ports or firmware dependencies.
Run: python3 tests/file_transfer_xymodem_interop.py --peer /absolute/path/peer
Results and peer logs go in --output (default /tmp/tab5-xymodem-interop).
SPDX-License-Identifier: MIT
"""
import argparse
import errno
import hashlib
import os
from pathlib import Path
import pty
import re
import select
import subprocess
import termios
import time
import tty


def raw(fd):
    tty.setraw(fd)
    mode = termios.tcgetattr(fd)
    mode[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY)
    termios.tcsetattr(fd, termios.TCSANOW, mode)


class Filter:
    def __init__(self, crc=True, corrupt=False, drop_ack=False):
        self.crc = crc
        self.corrupt = corrupt
        self.drop_ack = drop_ack
        self.buffer = bytearray()
        self.injected = False
        self.acks = 0

    def feed(self, data):
        if self.drop_ack:
            output = bytearray()
            for byte in data:
                if byte == 6:
                    self.acks += 1
                    if not self.injected:
                        self.injected = True
                        continue
                output.append(byte)
            return bytes(output)
        if not self.corrupt or self.injected:
            return data
        self.buffer.extend(data)
        output = bytearray()
        while self.buffer:
            if self.buffer[0] not in (1, 2):
                output.append(self.buffer.pop(0))
                continue
            size = (128 if self.buffer[0] == 1 else 1024) + (5 if self.crc else 4)
            if len(self.buffer) < size:
                break
            packet = self.buffer[:size]
            del self.buffer[:size]
            # Corrupt first data frame, not the YMODEM filename header.
            if packet[1] != 0:
                packet[20] ^= 1
                self.injected = True
            output.extend(packet)
            if self.injected:
                output.extend(self.buffer)
                self.buffer.clear()
                break
        return bytes(output)


def run_case(peer, root, protocol, direction, large, checksum, size,
             fault='', exact=True, number=0):
    name = f'{number:02d}-{protocol}-{direction}-{large}-{checksum}-{size}-{fault or "ok"}'
    folder = root / name
    folder.mkdir(parents=True, exist_ok=False)
    tab_dir, linux_dir = folder / 'tab', folder / 'linux'
    tab_dir.mkdir()
    linux_dir.mkdir()
    data = bytes(i % 256 for i in range(size))
    if size:
        data = data[:-1] + b'\x1a'
    source = (tab_dir if direction == 'send' else linux_dir) / 'INPUT.BIN'
    source.write_bytes(data)
    destination = (linux_dir if direction == 'send' else tab_dir) / 'OUTPUT.BIN'
    if protocol == 'y' and direction == 'send':
        # lrzsz converts an all-uppercase DOS basename to lowercase.
        destination = linux_dir / 'input.bin'
    tab_path = source if direction == 'send' else destination
    args = [peer, protocol, direction, '1024' if large else '128',
            'compat' if checksum else 'crc', str(tab_path)]
    if direction == 'receive' and exact and protocol == 'x':
        args.append(str(size))
    if direction == 'send':
        command = ['/usr/bin/rb', '-b', '-q'] if protocol == 'y' else [
            '/usr/bin/rx', '-b', '-q', *([] if checksum else ['-c']), str(destination)]
    else:
        command = ['/usr/bin/sb' if protocol == 'y' else '/usr/bin/sx', '-q',
                   *(['-k'] if large else []), str(source)]
    env = os.environ.copy()
    if fault == 'write-fail':
        env['XY_FAIL_WRITE'] = '1'
    if fault == 'finish-fail':
        env['XY_FAIL_FINISH'] = '1'
    tm, ts = pty.openpty()
    lm, ls = pty.openpty()
    raw(ts)
    raw(ls)
    for fd in (tm, lm):
        os.set_blocking(fd, False)
    tab_log = (folder / 'tab.log').open('wb')
    linux_log = (folder / 'linux.log').open('wb')
    tab = subprocess.Popen(args, stdin=ts, stdout=ts, stderr=tab_log, env=env)
    linux = subprocess.Popen(command, stdin=ls, stdout=ls, stderr=linux_log, cwd=linux_dir)
    # Hold the slave references through final ACK relay. Closing the last slave
    # on lrzsz exit can HUP/flush the PTY before its queued final ACK is relayed.
    # A separate private PTY pair per case prevents cross-agent port collisions.
    tabsend = direction == 'send'
    actual_crc = protocol == 'y' or not checksum
    tf = Filter(actual_crc, corrupt=fault == 'crc' and tabsend,
                drop_ack=fault == 'ack' and not tabsend)
    lf = Filter(actual_crc, corrupt=fault == 'crc' and not tabsend,
                drop_ack=fault == 'ack' and tabsend)
    pending = {tm: bytearray(), lm: bytearray()}
    deadline = time.monotonic() + 55
    timeout = False
    trace = (folder / 'wire.log').open('w')
    try:
        while tab.poll() is None or linux.poll() is None:
            if time.monotonic() >= deadline:
                timeout = True
                break
            readable, writable, _ = select.select([tm, lm],
                [fd for fd in (tm, lm) if pending[fd]], [], 0.05)
            for fd in readable:
                try:
                    received = os.read(fd, 65536)
                except OSError as error:
                    if error.errno in (errno.EIO, errno.EAGAIN):
                        continue
                    raise
                if not received:
                    continue
                other = lm if fd == tm else tm
                trace.write(f'{time.monotonic():.3f} {"T" if fd == tm else "L"} {received.hex()}\n')
                trace.flush()
                filtered = (tf if fd == tm else lf).feed(received)
                if protocol == 'x' and direction == 'receive' and checksum and fd == tm:
                    # Emulate a checksum-only sender ignoring initial C requests;
                    # otherwise sx follows C and this would only exercise CRC.
                    filtered = filtered.replace(b'C', b'')
                pending[other].extend(filtered)
            for fd in writable:
                try:
                    count = os.write(fd, pending[fd])
                    del pending[fd][:count]
                except OSError as error:
                    if error.errno not in (errno.EIO, errno.EAGAIN):
                        raise
        for process in (tab, linux):
            if process.poll() is None:
                process.kill()
            process.wait(timeout=5)
    finally:
        os.close(ts)
        os.close(ls)
        os.close(tm)
        os.close(lm)
        tab_log.close()
        linux_log.close()
        trace.close()
    log = (folder / 'tab.log').read_text(errors='replace')
    match = re.search(r'RESULT success=(\d) clean=(\d) saved=(\d) bytes=(\d+) retries=(\d+)', log)
    if fault in ('write-fail', 'finish-fail'):
        assert match and match[1] == '0' and match[2] == '0' and match[3] == '0', (name, log)
        assert not destination.exists(), name
        if fault == 'write-fail':
            assert int(match[4]) == 0, name
        assert (tab_dir / 'OUTPUT.BIN.tmp').exists(), name
    else:
        assert not timeout and tab.returncode == 0 and linux.returncode == 0, (
            name, timeout, tab.returncode, linux.returncode, log,
            (folder / 'linux.log').read_text(errors='replace'))
        assert match and match[1] == '1' and match[2] == '1', (name, log)
        received = destination.read_bytes()
        if protocol == 'x' and (direction == 'send' or not exact):
            assert received[:size] == data and len(received) >= size, name
            # Unknown-size XMODEM may preserve padded output, but no extra block.
            assert len(received) - size <= (1023 if large and actual_crc else 127), name
        else:
            assert hashlib.sha256(received).digest() == hashlib.sha256(data).digest(), name
        if fault in ('crc', 'ack'):
            assert tf.injected or lf.injected, name
            assert int(match[5]) > 0, (name, log)
    print(f'PASS {name}: tab={tab.returncode} lrzsz={linux.returncode} '
          f'bytes={match[4] if match else "?"} retries={match[5] if match else "?"}', flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--peer', required=True)
    parser.add_argument('--output', default='/tmp/tab5-xymodem-interop')
    args = parser.parse_args()
    root = Path(args.output).resolve()
    root.mkdir(parents=True, exist_ok=True)
    peer = str(Path(args.peer).resolve())
    cases = []
    for direction in ('send', 'receive'):
        for protocol, large, checksum in (('x', False, False), ('x', False, True),
                                          ('x', True, False), ('y', False, False), ('y', True, False)):
            cases.append((protocol, direction, large, checksum, 1025, '', True))
        cases.extend([('x', direction, False, False, 0, '', True),
                      ('y', direction, False, False, 0, '', True),
                      ('y', direction, False, False, 1, '', True),
                      ('x', direction, True, False, 32769, '', True)])
        for protocol in ('x', 'y'):
            for fault in ('crc', 'ack'):
                cases.append((protocol, direction, True, False, 1025, fault, True))
    cases.append(('x', 'send', True, True, 129, '', True))
    cases.append(('x', 'receive', False, False, 1, '', False))
    for protocol in ('x', 'y'):
        for fault in ('write-fail', 'finish-fail'):
            cases.append((protocol, 'receive', False, False, 129, fault, True))
    for index, case in enumerate(cases):
        run_case(peer, root, *case, number=index)
    print(f'All {len(cases)} isolated-PTY interoperability cases passed.', flush=True)


if __name__ == '__main__':
    main()

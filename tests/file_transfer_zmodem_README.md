# ZMODEM host validation

Recommended integrated command (replace the absolute checkout path):

```sh
python3 /absolute/path/tab5-serial-terminal/tools/run_file_transfer_tests.py --interop
```

This also runs the portable/UI/SKK/dictionary checks and the independent X/YMODEM peer cases. Install Linux lrzsz first. Individual ZMODEM alternatives below assume the repository root:

```sh
g++ -std=c++17 -Wall -Wextra -Werror -I main \
    tests/file_transfer_zmodem_test.cpp -lutil -o /tmp/file_transfer_zmodem_test
/tmp/file_transfer_zmodem_test
python3 tests/file_transfer_zmodem_lrzsz.py /tmp/file_transfer_zmodem_test

g++ -std=c++17 -Wall -Wextra -Werror -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer -I main \
    tests/file_transfer_zmodem_test.cpp -lutil -o /tmp/file_transfer_zmodem_test_asan
ASAN_OPTIONS=detect_leaks=1 /tmp/file_transfer_zmodem_test_asan
```

The host test includes the adapter directly so that it can exercise its private BSD framing primitives. Do not additionally link `main/file_transfer_zmodem.cpp` into that test executable. Firmware builds compile the adapter once; `classic_core.inc` is an include, not a separate translation unit.

Validated with g++ 13 and Linux lrzsz `0.12.21rc` on 2026-11-25:

- Strict C++17 `-Wall -Wextra -Werror` compilation: PASS.
- Host state-machine, callback failure, CRC, bounded recovery and cancellation tests: PASS.
- AddressSanitizer, UndefinedBehaviorSanitizer and leak checks: PASS.
- Independent lrzsz interoperability: 19/19 PASS, exact bytes and SHA-256 equality, peer exit 0 and confirmed termination. Six sizes are tested: 0, 1, 1023, 1024, 1025, 65539 bytes. Each size exercises adapter send to `rz -b -e -p`, adapter receive from `sz -b -e -L 1024 -l 1024`, and adapter CRC16 receive from `sz -b -e -o -L 1024 -l 1024`. Normal runs report zero retries. The additional 65539-byte send test uses `rz --errors 10000` to inject real CRC rejections: the peer requests ZRPOS, the adapter seeks/replays, and the exact file is confirmed with nine retries.
- Simulated 300, 1200, 2400 and 9600 baud: send and receive of a 1024-byte all-control/fully escaped payload both PASS. Transport time advances the virtual monotonic clock, including 8N1 framing.

The PTY gives lrzsz a genuine raw tty on stdin. A pipe carries stdout so that lrzsz's exit-time tty flush cannot discard pending `OO`. This is an independent CLI test peer, not GPL code linked into the firmware. Failures save diagnostic wire captures and stderr to `/tmp/tab5-zmodem-*`.

Coverage includes published CRC known answers; HEX/BINARY16/BINARY32; empty and 1024-byte boundaries; all byte values; preserved 0x00/0x1A tails; estimated and unknown metadata lengths; unsafe/overlong names and overflowed size fields; bad CRC and truncated CRC32; duplicate ZDATA without double write; bad ZEOF position; exact write-before-ACK and final-save-before-ZRINIT ordering; failed begin/write/final save; saved-file post-save timeout/TX failure; sender ZRPOS replay with file seek; stale ACK and invalid/initial nonzero ZRPOS; additional file ZSKIP with saved-but-not-all-success result; missing OO and repeated ZFIN; immediate and remote cancellation; excessive errors/junk/empty subpackets/init requests; command, variable header and ASCII/resume conversion rejection; and terminal prompt bytes left unread after OO.

The host `-fstack-usage` measurement reports the largest individual adapter frame at 352 bytes (`Session::send`, nonoptimized x86-64). The 1024-byte packet, 256-byte TX scratch, receive classification table and session state are heap-allocated with `new (std::nothrow)`. This is not a measurement of ESP32-P4 task high-water mark or SD callback stack; firmware full-build and real-interface validation remain separate.

## Integration contract

`now_ms` must be monotonic. Populate `baud_rate` from the selected interface. No-progress/packet-operation deadlines use the greater of 30 seconds and three worst-case escaped 1024-byte frame times plus 10 seconds. Individual absent-byte waits remain 3 seconds, divided into callback waits of at most 100 ms. Session cleanup after confirmed file save is bounded to 10 seconds; ten errors stop further retries.

`begin_receive(remote, true, estimate, known)` receives the original bounded basename. It must apply the shared UTF-8/name policy, exclusive temporary-file creation, capacity checks and collision rules. `write_file=false` must represent any short/failed write. `finish_receive=true` must mean sync/close/final rename succeeded. The protocol does not clean up partial files; worker/store cleanup retains them as specified.

`success` means the one file and final handshake succeeded. For receive, `saved=true` remains set if later session cleanup fails; `success=false`, `clean_end=false`, and a saved/session-unconfirmed message distinguish that case. A second ZFILE produces ZSKIP and never a second begin; even a clean batch end then returns `success=false`, `saved=true`. For send, `saved` stays false because the callback has no local receive file; EOF is acknowledged by peer ZRINIT, and successful OO transmission after peer ZFIN is the strongest classic-protocol end confirmation (OO has no ACK).

No shell `rz\r` command is injected. Remote commands and attention strings are never executed. TCP, compression/RLE, variable-header and 8K packet extensions are not supported. Initial nonzero sender ZRPOS is rejected to prevent implicit crash-resume; later valid ZRPOS is serviced with `seek_file` within the same session. Receiver advertises 1024 bytes, CANOVIO OFF, CANFDX OFF, CANFC32 and ESCCTL.

The automatic HEX ZRQINIT detector is a separate parent-owned module. Replay its entire validated starting header and following buffered bytes to this worker; do not discard the first request or preemptively send ZRINIT before storage/log preparation.

See `licenses/ZMODEM-AUDIT.md` and `licenses/ZMODEM-BSD-2-Clause.txt` for pinned source provenance, dependencies intentionally excluded, and distribution notices.

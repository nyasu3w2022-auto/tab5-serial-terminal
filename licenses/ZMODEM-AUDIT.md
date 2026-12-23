# ZMODEM source and license audit

The firmware uses a low-level extraction of Synchronet `src/sbbs3/zmodem.c` and the constant definitions from `zmodem.h`, pinned to commit `1a4f7d945537498aaae578f753d27ff110cb5daf`. Both files carry the same BSD-2-Clause terms, copyright notices for Rob Swindell and Stephen Hurd, and credit to Jacques Mattheij. The notices and credit remain at the beginning of `main/vendor_zmodem/classic_core.inc` and are also reproduced in `licenses/ZMODEM-BSD-2-Clause.txt`. Binary distributions must include the latter notice in their accompanying documentation/materials.

Pinned source checksums, verified against downloaded raw sources:

- `zmodem.c`: SHA-256 `a9ae09a60b5b34d7add66a1f04c7a841a865bbc02c23ad94e2faebc3f64739fa`.
- `zmodem.h`: SHA-256 `d9167ce9b2472984eb8e7d41c86d1182b8281da6dae8fd8e323f86372bf4c976`.

`tests/file_transfer_zmodem_vendor.py` reproduces the extraction from those exact inputs and rejects other checksums. It retains the source comments and substantial upstream framing, escaping, header CRC and subpacket CRC control flow. Local modifications replace the platform state/callback layer, check each received CRC byte before unsigned shifts, initialize the subpacket-send result, enforce classic fixed headers, and remove low-level offset mutation. The adapter never invokes upstream `zmodem_recv_data(..., ack=TRUE)` or `zmodem_recv_file_frame()`; those upper layers were not copied. Received data is validated, written through the storage callback, and acknowledged only after that write succeeds. `finish_receive` must succeed before ZRINIT acknowledges EOF.

No Synchronet `src/hash/crc16.c/.h`, `crc32.c/.h`, tables, update macros, bulk CRC helpers, or other LGPL components are copied, included or linked. The two local CRC update functions are independently written bitwise polynomial division, using the standard CCITT direct-input polynomial `0x1021` and IEEE reflected polynomial `0xEDB88320`. Known-answer tests check `123456789` against CRC16 `0x31C3` and CRC32 `0xCBF43926`. lrzsz supplies an independent on-wire CRC interoperability check.

No Synchronet `genwrap`, `dirwrap`, `filewrap`, `sexyz`, or `telnet` code is included. The extraction omits stdio file management, CRC crash-resume comparison, automatic `rz\r` shell injection, command execution, attention-string execution, TCP, variable headers, compression/RLE, and 8K packet extensions. MIT applies to the new adapter and test harness; it does not replace or relicense the BSD extraction.

Linux lrzsz `0.12.21rc` is executed as an independent child process by the host test harness. It is not linked into the host adapter or firmware. The PTY supplies raw tty stdin and a pipe preserves stdout's final OO bytes against peer tty-flush-on-exit behavior.

## Sources

[1]: https://raw.githubusercontent.com/SynchronetBBS/sbbs/1a4f7d945537498aaae578f753d27ff110cb5daf/src/sbbs3/zmodem.c "Pinned Synchronet BSD ZMODEM implementation"
[2]: https://raw.githubusercontent.com/SynchronetBBS/sbbs/1a4f7d945537498aaae578f753d27ff110cb5daf/src/sbbs3/zmodem.h "Pinned Synchronet BSD ZMODEM constants and state"

Source verification is a provenance and dependency review, not legal advice or an unconditional license-compliance guarantee.

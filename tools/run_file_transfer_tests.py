#!/usr/bin/env python3
"""Reproducible host checks; no ESP hardware is simulated by these checks.
Default: portable engines/names/UI and existing SKK/dictionary regression.
--storage: application SD/logger failure tests using isolated /sd symlink (Linux).
--interop: independent lrzsz PTY tests (install lrzsz first).
All input paths are absolute, derived from this script, not the shell cwd.
SPDX-License-Identifier: MIT
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def run(command, **kwargs):
    print("+", " ".join(map(str, command)), flush=True)
    subprocess.run(list(map(str, command)), cwd=ROOT, check=True, **kwargs)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--storage", action="store_true")
    parser.add_argument("--interop", action="store_true")
    parser.add_argument("--no-sanitizers", action="store_true")
    args = parser.parse_args()
    flags = ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread", "-g", "-I" + str(ROOT)]
    if not args.no_sanitizers:
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    env = os.environ.copy()
    # RTOS stubs deliberately preserve process-lifetime allocations, unlike
    # the deterministic portable engines. ASan/UBSan remain enabled.
    env.setdefault("ASAN_OPTIONS", "detect_leaks=0")
    with tempfile.TemporaryDirectory(prefix="tab5-transfer-tests-") as temporary:
        out = Path(temporary)

        def build(name, sources, extra=(), sanitize=True):
            exe = out / name
            chosen = flags if sanitize else [f for f in flags if not f.startswith("-fsanitize=")]
            run(["g++", *chosen, *extra, *[ROOT / s for s in sources], "-o", exe])
            return exe

        for name, sources in [
            ("core", ["main/file_transfer_autodetect.cpp", "main/file_transfer_plain.cpp", "tests/file_transfer_core_test.cpp"]),
            ("names", ["main/file_transfer_names.cpp", "tests/file_transfer_names_test.cpp"]),
            ("xymodem", ["main/file_transfer_xymodem.cpp", "tests/file_transfer_xymodem_test.cpp"]),
            ("zmodem", ["tests/file_transfer_zmodem_test.cpp"]),
            ("ime", ["main/ime_skk.cpp", "tests/ime_skk_test.cpp"]),
            ("dictionary", ["main/dictionary_transfer.cpp", "tests/dictionary_transfer_test.cpp"]),
        ]:
            run([build(name, sources, ["-lutil"] if name == "zmodem" else [])], env=env)
        run([sys.executable, ROOT / "tests/file_transfer_ui_host_test.py"])
        run([sys.executable, ROOT / "tests/serial_transport_host_test.py",
             "--sanitizer", "none" if args.no_sanitizers else "address"], env=env)
        if args.storage:
            stub = "-I" + str(ROOT / "tests/file_transfer_stubs")
            store = build("store", ["main/file_transfer_names.cpp", "main/file_transfer_store.cpp", "tests/file_transfer_store_test.cpp"],
                          [stub, "-Wl,--wrap=open,--wrap=write,--wrap=fsync,--wrap=close,--wrap=rename"])
            if os.geteuid() == 0:
                run([store], env=env)
            else:
                run(["sudo", "-n", "env", "ASAN_OPTIONS=" + env["ASAN_OPTIONS"], store])
            drain = build("log-drain", ["tests/sd_serial_log_drain_test.cpp"],
                          [stub, "-Wl,--wrap=fflush,--wrap=fsync,--wrap=fclose,--wrap=fwrite"])
            run([drain], env=env)
            state = build("log-state", ["main/sd_serial_log.cpp", "tests/sd_serial_log_state_test.cpp"], [stub])
            run([state], env=env)
        if args.interop:
            if not shutil.which("sz") or not shutil.which("rz"):
                raise SystemExit("Install Linux lrzsz before --interop")
            xy_peer = build("xy-peer", ["main/file_transfer_xymodem.cpp", "tests/file_transfer_xymodem_peer.cpp"], sanitize=False)
            run([sys.executable, ROOT / "tests/file_transfer_xymodem_interop.py", "--peer", xy_peer, "--output", out / "xy-interop"])
            z_peer = build("z-peer", ["tests/file_transfer_zmodem_test.cpp"], extra=["-lutil"], sanitize=False)
            run([sys.executable, ROOT / "tests/file_transfer_zmodem_lrzsz.py", z_peer])
    print("All selected host checks passed. Tab5 hardware acceptance is still required.", flush=True)


if __name__ == "__main__":
    main()

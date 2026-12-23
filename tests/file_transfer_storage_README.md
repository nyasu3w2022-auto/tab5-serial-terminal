# File-transfer storage host checks

Recommended integrated command (replace the absolute checkout path):

```bash
python3 /absolute/path/tab5-serial-terminal/tools/run_file_transfer_tests.py --storage
```

The integrated runner resolves source paths from itself, does not assume the shell working directory, and enables ASan/UBSan plus strict compiler warnings. The following individual commands are alternatives and assume the repository root. These test-only shims exercise application logic, not ESP-IDF/FatFs media or RTOS scheduling. Tab5 hardware acceptance remains required; the complete build result is recorded in `docs/sd_file_transfer_validation.md`.

```bash
COMMON='-std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -pthread -Itests/file_transfer_stubs -I.'
g++ $COMMON main/file_transfer_names.cpp tests/file_transfer_names_test.cpp -o /tmp/tab5-ft-names
/tmp/tab5-ft-names

g++ $COMMON main/file_transfer_names.cpp main/file_transfer_store.cpp tests/file_transfer_store_test.cpp \
  -Wl,--wrap=open,--wrap=write,--wrap=fsync,--wrap=close,--wrap=rename -o /tmp/tab5-ft-store
sudo /tmp/tab5-ft-store

g++ $COMMON tests/sd_serial_log_drain_test.cpp \
  -Wl,--wrap=fflush,--wrap=fsync,--wrap=fclose,--wrap=fwrite -o /tmp/tab5-log-drain
/tmp/tab5-log-drain

g++ $COMMON main/sd_serial_log.cpp tests/sd_serial_log_state_test.cpp -o /tmp/tab5-log-state
ASAN_OPTIONS=detect_leaks=0 /tmp/tab5-log-state
```

The store test refuses to run if `/sd` already exists, creates a temporary `/sd` symlink to a unique private `/tmp` directory, and removes that symlink and its own data on success. It needs root only to create/remove the symlink at `/`. An assertion abort can leave that private symlink behind; inspect its target and remove only that test-owned symlink/data before retrying. Never run against an actual mounted `/sd`.

Coverage includes strict UTF-8 and scalar replacement, 8.3 truncation/device names, all 99 collision slots, case-insensitive file/directory collisions, reserved RX-TEMP, retained unique temporaries, binary upload/read/seek, regular-files-only listing with five rows, cap and rounded free-space checks, short/failed write, sync/close/rename failure, nonoverwrite final recheck, lease/producer-barrier cleanup ordering, failed-begin idempotent cleanup, and logger safe-OFF flush plus transfer drain and failure ACK rules.

The logger drain test uses the actual worker helpers with deterministic single-step calls. Its controlled producer can publish a ring item before returning from send: completion cannot be acknowledged until both the queued/in-flight chunk and producer barrier are clear. It verifies that transfer rejection does not increment DROP or alter persistent enable, old errors and DROP remain visible, and every fflush/fsync/close failure prevents completion.

Hardware checks still needed: physical remove/reinsert, write protection, actual full FAT volume, SDMMC latency/timeouts, FatFs directory/file-object limits and mount integrity, sustained RX concurrent with logger drain, logger settings persistence, protocol final response only after successful store finish, and UI responsiveness. No test claims electrical power-loss atomicity of FAT rename; partials are deliberately never auto-promoted or resumed.

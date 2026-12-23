// SPDX-License-Identifier: MIT
// White-box host test of the actual worker's drain decision and I/O helpers.
// Production task is not spawned; deterministic steps avoid scheduler fakery.
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <thread>
#include <atomic>
#include "file_transfer_stubs/freertos/task.h"
#include "file_transfer_stubs/freertos/ringbuf.h"
#include "main/sd_dictionary.h"

static int lock_depth = 0, fail_flush = 0, fail_sync = 0, fail_close = 0;
static bool short_write = false;
static unsigned unmounts = 0;
bool sd_dictionary_lock(uint32_t) { ++lock_depth; return true; }
void sd_dictionary_unlock() { assert(lock_depth > 0); --lock_depth; }
esp_err_t sd_dictionary_mount_locked() { return ESP_OK; }
void sd_dictionary_unmount_locked() { assert(lock_depth); ++unmounts; }
esp_err_t sd_dictionary_get_space_info(uint64_t *total, uint64_t *free) { *total = 64ULL * 1024 * 1024; *free = 32ULL * 1024 * 1024; return ESP_OK; }
extern "C" int __real_fflush(FILE *);
extern "C" int __real_fsync(int);
extern "C" int __real_fclose(FILE *);
extern "C" size_t __real_fwrite(const void *, size_t, size_t, FILE *);
extern "C" int __wrap_fflush(FILE *fp) { if (fail_flush) { errno = fail_flush; return EOF; } return __real_fflush(fp); }
extern "C" int __wrap_fsync(int fd) { if (fail_sync) { errno = fail_sync; return -1; } return __real_fsync(fd); }
extern "C" int __wrap_fclose(FILE *fp) { const int rc = __real_fclose(fp); if (fail_close) { errno = fail_close; return EOF; } return rc; }
extern "C" size_t __wrap_fwrite(const void *p, size_t size, size_t n, FILE *fp) { return __real_fwrite(p, size, short_write ? n / 2 : n, fp); }
#include "../main/sd_serial_log.cpp"

static void reset_on()
{
    if (s_file) { fail_flush = fail_sync = fail_close = 0; (void)close_file(false); }
    s_enabled = true; s_stop_requested = false; s_stop_error_seen = false;
    s_pause_requested = false; s_pause_acknowledged = false;
    s_transfer_requested = s_transfer_acknowledged = s_transfer_failed = false;
    s_queued_bytes = s_enqueues_in_flight = 0; s_drop_seen = false;
    s_status = SD_SERIAL_LOG_ON;
    s_file = tmpfile(); assert(s_file);
}
static void write_one()
{
    size_t n = 0; void *item = xRingbufferReceiveUpTo(s_ring, &n, 0, LOG_WRITE_MAX_BYTES); assert(item && n);
    size_t sync_bytes = 0, space_bytes = 0; TickType_t sync_time = xTaskGetTickCount(), space_time = sync_time;
    assert(write_log_chunk(item, n, &sync_bytes, &space_bytes, &sync_time, &space_time));
    vRingbufferReturnItem(s_ring, item); release_queued_item(n);
}
static bool worker_finish_transfer()
{
    if (handle_transfer_suspend()) return false;
    if (!is_transfer_requested() || s_enqueues_in_flight || s_queued_bytes) return false;
    const bool success = close_file(true);
    s_transfer_acknowledged = success && !s_transfer_failed;
    s_transfer_failed = s_transfer_failed || !success;
    return s_transfer_acknowledged;
}
int main()
{
    assert(sd_serial_log_init());
    reset_on();
    const uint8_t raw[] = {0, 255, 26, 27, 'x'};
    sd_serial_log_enqueue_rx(raw, sizeof(raw));
    // API request times out because the stub task does not execute; it must
    // still close the producer gate and preserve configuration/drop/errors.
    assert(!sd_serial_log_drain_and_suspend_for_transfer(0));
    assert(sd_serial_log_is_enabled()); assert(!strcmp(sd_serial_log_status_text(), "XFR"));
    sd_serial_log_enqueue_rx(raw, sizeof(raw)); assert(s_queued_bytes == sizeof(raw)); assert(!s_drop_seen);
    assert(!worker_finish_transfer()); write_one();
    assert(worker_finish_transfer()); assert(!s_file); assert(sd_serial_log_drain_and_suspend_for_transfer(0) == false); // double lease rejected
    sd_serial_log_resume_after_transfer(); assert(!strcmp(sd_serial_log_status_text(), "ON"));
    reset_on();
    // Ring send has published bytes but producer has not returned. Worker may
    // consume them, but must not ACK until the in-flight producer exits.
    ft_test_hold_send = true; ft_test_send_visible = false;
    std::thread producer([&] { sd_serial_log_enqueue_rx(raw, sizeof(raw)); });
    while (!ft_test_send_visible) std::this_thread::yield();
    assert(!sd_serial_log_drain_and_suspend_for_transfer(0));
    write_one(); assert(s_queued_bytes == 0 && s_enqueues_in_flight == 1);
    assert(!worker_finish_transfer()); ft_test_hold_send = false; producer.join();
    assert(worker_finish_transfer()); sd_serial_log_resume_after_transfer();
    reset_on(); s_drop_seen = true;
    assert(!sd_serial_log_drain_and_suspend_for_transfer(0)); assert(!strcmp(sd_serial_log_status_text(), "XFR+DROP"));
    assert(worker_finish_transfer()); sd_serial_log_resume_after_transfer(); assert(!strcmp(sd_serial_log_status_text(), "ON+DROP"));
    for (int *fault : {&fail_flush, &fail_sync, &fail_close}) {
        reset_on(); assert(!sd_serial_log_drain_and_suspend_for_transfer(0)); *fault = EIO;
        assert(!worker_finish_transfer()); assert(s_transfer_failed && !s_transfer_acknowledged);
        assert(sd_serial_log_status() == SD_SERIAL_LOG_IO); assert(sd_serial_log_is_enabled());
        *fault = 0; sd_serial_log_resume_after_transfer();
    }
    reset_on(); (void)close_file(false); set_status(SD_SERIAL_LOG_FULL);
    assert(!sd_serial_log_drain_and_suspend_for_transfer(0));
    assert(worker_finish_transfer()); assert(!strcmp(sd_serial_log_status_text(), "FULL")); // preexisting error/no data permits read-only transfer
    sd_serial_log_resume_after_transfer();
    reset_on(); sd_serial_log_enqueue_rx(raw, sizeof(raw));
    assert(!sd_serial_log_drain_and_suspend_for_transfer(0)); set_status(SD_SERIAL_LOG_IO);
    assert(handle_transfer_suspend()); assert(!s_transfer_acknowledged && s_queued_bytes == sizeof(raw));
    sd_serial_log_resume_after_transfer(); write_one();
    // Existing safe OFF still drains the same accepted set before OFF.
    reset_on(); sd_serial_log_enqueue_rx(raw, sizeof(raw)); sd_serial_log_configure(false);
    assert(sd_serial_log_status() == SD_SERIAL_LOG_FLUSH && !s_enabled);
    assert(!drain_barrier_reached()); write_one(); assert(drain_barrier_reached());
    assert(sync_close_and_unmount_for_stop()); publish_successful_stop(); assert(sd_serial_log_status() == SD_SERIAL_LOG_OFF);
    for (int *fault : {&fail_flush, &fail_sync, &fail_close}) {
        reset_on(); sd_serial_log_configure(false); *fault = EIO;
        assert(!sync_close_and_unmount_for_stop()); publish_successful_stop();
        assert(sd_serial_log_status() == SD_SERIAL_LOG_IO && s_stop_error_seen); *fault = 0;
        assert(abandon_failed_stop()); assert(sd_serial_log_status() == SD_SERIAL_LOG_IO);
    }
    reset_on(); sd_serial_log_enqueue_rx(raw, sizeof(raw)); sd_serial_log_configure(false);
    short_write = true;
    size_t n = 0; void *item = xRingbufferReceiveUpTo(s_ring, &n, 0, LOG_WRITE_MAX_BYTES);
    size_t a = 0, b = 0; TickType_t t = 0, u = 0;
    assert(!write_log_chunk(item, n, &a, &b, &t, &u)); short_write = false;
    vRingbufferReturnItem(s_ring, item); release_queued_item(n);
    assert(s_stop_error_seen && sd_serial_log_status() == SD_SERIAL_LOG_FULL && s_drop_seen);
    assert(abandon_failed_stop()); assert(sd_serial_log_status() == SD_SERIAL_LOG_FULL);
    assert(!s_file); vRingbufferDeleteWithCaps(s_ring); s_ring = nullptr;
    puts("sd_serial_log_drain_test: PASS");
}

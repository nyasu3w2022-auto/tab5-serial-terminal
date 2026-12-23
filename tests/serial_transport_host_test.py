#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Regression-test the real serial_transport.cpp without ESP-IDF or hardware.

Run: python3 tests/serial_transport_host_test.py
Optional: --sanitizer address (ASan + UBSan), undefined, thread, or none.
Default: undefined. All generated headers and binaries live in a temporary
folder; no production files or shared test stubs are replaced or edited.

Driver pause gates and mutex-acquisition probes establish the config/claim
ordering without sleeps. Every gate, thread completion, and subprocess has a
bounded wait. The fake models driver calls and recursive mutex ownership, not
ESP scheduling, USB callbacks, or physical UART hardware.
"""

import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

HEADERS = {
    "esp_err.h": r'''
#pragma once
using esp_err_t = int;
constexpr esp_err_t ESP_OK = 0;
constexpr esp_err_t ESP_FAIL = -1;
constexpr esp_err_t ESP_ERR_INVALID_ARG = 0x102;
constexpr esp_err_t ESP_ERR_INVALID_STATE = 0x103;
constexpr esp_err_t ESP_ERR_TIMEOUT = 0x107;
inline const char *esp_err_to_name(esp_err_t) { return "host-error"; }
''',
    "esp_log.h": r'''
#pragma once
// Keep log arguments type-checked and visible to strict compiler warnings.
inline void host_log(const char *, const char *, ...)
    __attribute__((format(printf, 2, 3)));
inline void host_log(const char *, const char *, ...) {}
#define ESP_LOGI(...) host_log(__VA_ARGS__)
#define ESP_LOGW(...) host_log(__VA_ARGS__)
#define ESP_LOGE(...) host_log(__VA_ARGS__)
#define ESP_LOGD(...) host_log(__VA_ARGS__)
''',
    "freertos/FreeRTOS.h": r'''
#pragma once
#include <cstdint>
using TickType_t = uint32_t;
using BaseType_t = int;
constexpr BaseType_t pdTRUE = 1;
constexpr BaseType_t pdFALSE = 0;
constexpr TickType_t portMAX_DELAY = UINT32_MAX;
#define pdMS_TO_TICKS(ms) (static_cast<TickType_t>(ms))
''',
    "freertos/semphr.h": r'''
#pragma once
#include "FreeRTOS.h"
struct HostRecursiveMutex;
using SemaphoreHandle_t = HostRecursiveMutex *;
SemaphoreHandle_t xSemaphoreCreateRecursiveMutex();
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t, TickType_t);
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t);
''',
    "freertos/task.h": "#pragma once\n#include \"FreeRTOS.h\"\n",
    "freertos/ringbuf.h": "#pragma once\nusing RingbufHandle_t = void *;\n",
    "freertos/queue.h": "#pragma once\nusing QueueHandle_t = void *;\n",
    "m5_tab5_keyboard.h": "#pragma once\nstruct m5_tab5_key_event_t {};\n",
    "lvgl.h": "#pragma once\n#include <cstdint>\nusing lv_color_t = uint32_t;\n",
}

DRIVER = r'''
#include "serial_transport.h"
#include "usb_serial.h"
#include "porta_uart.h"
#include "mbus_uart.h"
#include "terminal.h"
#include <freertos/semphr.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

#define CHECK(condition) do { \
    if (!(condition)) { \
        std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); \
        std::abort(); \
    } \
} while (false)

// A reusable, bounded latch. Missing unlocks cannot leave a test hanging.
class Event {
public:
    void signal() {
        std::lock_guard<std::mutex> lock(mutex_);
        signaled_ = true;
        cv_.notify_all();
    }
    bool wait() {
        std::unique_lock<std::mutex> lock(mutex_);
        return cv_.wait_for(lock, 3s, [this] { return signaled_; });
    }
    void reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        signaled_ = false;
    }
private:
    std::mutex mutex_;
    std::condition_variable cv_;
    bool signaled_ = false;
};

struct HostRecursiveMutex {
    std::recursive_mutex mutex;
};
static HostRecursiveMutex tx_mutex;
static Event claim_attempt;
static std::atomic<bool> claim_was_blocked{false};
static thread_local bool watch_claim_attempt = false;

SemaphoreHandle_t xSemaphoreCreateRecursiveMutex() { return &tx_mutex; }
BaseType_t xSemaphoreTakeRecursive(SemaphoreHandle_t handle, TickType_t timeout) {
    const bool acquired = handle->mutex.try_lock();
    if (watch_claim_attempt) {
        watch_claim_attempt = false;
        claim_was_blocked = !acquired;
        claim_attempt.signal();
    }
    if (acquired) return pdTRUE;
    // A bounded substitute for portMAX_DELAY is intentional in the test fake.
    // Repeated try_lock uses sanitizer-intercepted pthread operations; some
    // libstdc++ timed mutex paths use pthread_mutex_clocklock, which older
    // TSan runtimes do not recognize as acquiring the lock.
    const auto wait = timeout == portMAX_DELAY ? 3000ms : std::chrono::milliseconds(timeout);
    const auto deadline = std::chrono::steady_clock::now() + wait;
    while (std::chrono::steady_clock::now() < deadline) {
        if (handle->mutex.try_lock()) return pdTRUE;
        std::this_thread::yield();
    }
    return pdFALSE;
}
BaseType_t xSemaphoreGiveRecursive(SemaphoreHandle_t handle) {
    handle->mutex.unlock();
    return pdTRUE;
}

int g_term_cols = TERM_LARGE_COLS;
int g_term_rows = TERM_LARGE_ROWS;

// Pause before the selected driver mutates its state. The acquired driver
// gate establishes a happens-before boundary for the test controller.
enum class DriverOp { NONE, START, STOP, BAUD };
static DriverOp paused_op = DriverOp::NONE;
static serial_if_t paused_iface = SERIAL_IF_USB;
static Event driver_entered;
static Event driver_resume;
static void driver_gate(serial_if_t iface, DriverOp op) {
    if (paused_op == op && paused_iface == iface) {
        driver_entered.signal();
        CHECK(driver_resume.wait());
    }
}

struct Port {
    bool ready = false;
    uint32_t baud = 115200;
    unsigned starts = 0;
    unsigned stops = 0;
    unsigned baud_changes = 0;
    esp_err_t start_result = ESP_OK;
    esp_err_t tx_result = ESP_OK;
    bool change_generation_on_tx = false;
    std::vector<std::vector<uint8_t>> writes;
};
static std::array<Port, 3> ports;
static int shared_ring_token;
static RingbufHandle_t shared_ring = &shared_ring_token;
static Port &port(serial_if_t iface) { return ports.at(static_cast<size_t>(iface)); }
static esp_err_t start_driver(serial_if_t iface, uint32_t baud) {
    Port &p = port(iface);
    ++p.starts;
    driver_gate(iface, DriverOp::START);
    if (p.start_result != ESP_OK) return p.start_result;
    p.baud = baud;
    p.ready = true;
    return ESP_OK;
}
static void stop_driver(serial_if_t iface) {
    Port &p = port(iface);
    ++p.stops;
    driver_gate(iface, DriverOp::STOP);
    p.ready = false;
}
static void set_baud(serial_if_t iface, uint32_t baud) {
    Port &p = port(iface);
    ++p.baud_changes;
    driver_gate(iface, DriverOp::BAUD);
    p.baud = baud;
}
static esp_err_t tx_driver(serial_if_t iface, const uint8_t *data, size_t len) {
    Port &p = port(iface);
    if (!p.ready) return ESP_ERR_INVALID_STATE;
    if (p.tx_result != ESP_OK) return p.tx_result;
    p.writes.emplace_back();
    if (len) p.writes.back().assign(data, data + len);
    if (p.change_generation_on_tx) {
        p.change_generation_on_tx = false;
        serial_transport_notify_connection_change();
    }
    return ESP_OK;
}

// These definitions implement the actual production driver header signatures.
bool usb_is_connected() { return port(SERIAL_IF_USB).ready; }
uint32_t usb_get_baud_rate() { return port(SERIAL_IF_USB).baud; }
void usb_set_baud_rate(uint32_t baud) { set_baud(SERIAL_IF_USB, baud); }
esp_err_t usb_tx(const uint8_t *data, size_t len) { return tx_driver(SERIAL_IF_USB, data, len); }
RingbufHandle_t usb_get_rx_ringbuf() { return shared_ring; }
esp_err_t usb_start_vcp_task() { return start_driver(SERIAL_IF_USB, usb_get_baud_rate()); }
void usb_stop_vcp_task() { stop_driver(SERIAL_IF_USB); }
bool usb_wait_ready(uint32_t) { return usb_is_connected(); }

esp_err_t porta_uart_start(uint32_t baud, RingbufHandle_t ring) {
    CHECK(ring == shared_ring);
    return start_driver(SERIAL_IF_PORTA, baud);
}
void porta_uart_stop() { stop_driver(SERIAL_IF_PORTA); }
void porta_uart_set_baud_rate(uint32_t baud) { set_baud(SERIAL_IF_PORTA, baud); }
uint32_t porta_uart_get_baud_rate() { return port(SERIAL_IF_PORTA).baud; }
esp_err_t porta_uart_tx(const uint8_t *data, size_t len) { return tx_driver(SERIAL_IF_PORTA, data, len); }
bool porta_uart_is_ready() { return port(SERIAL_IF_PORTA).ready; }

esp_err_t mbus_uart_start(uint32_t baud, RingbufHandle_t ring) {
    CHECK(ring == shared_ring);
    return start_driver(SERIAL_IF_MBUS, baud);
}
void mbus_uart_stop() { stop_driver(SERIAL_IF_MBUS); }
void mbus_uart_set_baud_rate(uint32_t baud) { set_baud(SERIAL_IF_MBUS, baud); }
uint32_t mbus_uart_get_baud_rate() { return port(SERIAL_IF_MBUS).baud; }
esp_err_t mbus_uart_tx(const uint8_t *data, size_t len) { return tx_driver(SERIAL_IF_MBUS, data, len); }
bool mbus_uart_is_ready() { return port(SERIAL_IF_MBUS).ready; }

static constexpr std::array<serial_if_t, 3> interfaces = {
    SERIAL_IF_USB, SERIAL_IF_PORTA, SERIAL_IF_MBUS
};
static constexpr uint8_t message[] = {0, 0x41, 0xff, 0x0a};
static unsigned driver_changes() {
    unsigned changes = 0;
    for (const Port &p : ports) changes += p.starts + p.stops + p.baud_changes;
    return changes;
}
static size_t write_count() {
    size_t count = 0;
    for (const Port &p : ports) count += p.writes.size();
    return count;
}

static void assert_config_rejected(uint32_t claimed_generation) {
    const serial_if_t iface = serial_transport_get_interface();
    const uint32_t baud = serial_transport_get_baud_rate();
    const unsigned changes = driver_changes();
    for (serial_if_t target : interfaces) {
        CHECK(serial_transport_select(target, baud + 1) == ESP_ERR_INVALID_STATE);
    }
    serial_transport_set_baud_rate(baud + 1);
    serial_transport_stop();
    CHECK(driver_changes() == changes);
    CHECK(serial_transport_get_interface() == iface);
    CHECK(serial_transport_get_baud_rate() == baud);
    CHECK(serial_transport_is_ready());
    CHECK(serial_transport_generation() == claimed_generation);
    CHECK(serial_transport_transfer_owned());
}

static void test_uninitialized() {
    uint32_t generation = 123;
    CHECK(!serial_transport_claim_transfer(&generation));
    CHECK(generation == 123);
    CHECK(!serial_transport_transfer_owned());
    serial_transport_release_transfer();
    CHECK(serial_transport_tx(message, sizeof(message)) == ESP_ERR_TIMEOUT);
    CHECK(serial_transport_transfer_tx(message, sizeof(message), 0) == ESP_ERR_TIMEOUT);
    CHECK(serial_transport_select(SERIAL_IF_PORTA, 9600) == ESP_ERR_TIMEOUT);
    serial_transport_set_baud_rate(9600);
    serial_transport_stop();
    CHECK(driver_changes() == 0);
    serial_transport_init();
    CHECK(serial_transport_get_interface() == SERIAL_IF_USB);
    CHECK(!serial_transport_claim_transfer(&generation));
}

static void test_normal_tx_and_ownership() {
    for (serial_if_t iface : interfaces) {
        CHECK(serial_transport_select(iface, 115200) == ESP_OK);
        CHECK(serial_transport_get_interface() == iface);
        CHECK(serial_transport_is_ready());
        CHECK(serial_transport_wait_ready(10));
        const size_t before = write_count();
        CHECK(serial_transport_tx(nullptr, 1) == ESP_ERR_INVALID_ARG);
        CHECK(serial_transport_tx(message, sizeof(message)) == ESP_OK);
        CHECK(write_count() == before + 1);
        CHECK(port(iface).writes.back() == std::vector<uint8_t>(message, message + sizeof(message)));
        CHECK(serial_transport_tx(nullptr, 0) == ESP_OK);
        CHECK(port(iface).writes.back().empty());
        port(iface).tx_result = ESP_FAIL;
        CHECK(serial_transport_tx(message, sizeof(message)) == ESP_FAIL);
        port(iface).tx_result = ESP_OK;

        uint32_t generation = 0;
        CHECK(serial_transport_claim_transfer(&generation));
        CHECK(generation == serial_transport_generation());
        CHECK(serial_transport_transfer_owned());
        uint32_t untouched = 123;
        CHECK(!serial_transport_claim_transfer(&untouched));
        CHECK(untouched == 123);
        const size_t claimed_writes = write_count();
        CHECK(serial_transport_tx(message, sizeof(message)) == ESP_ERR_INVALID_STATE);
        CHECK(serial_transport_tx(nullptr, 0) == ESP_ERR_INVALID_STATE);
        serial_transport_send_window_size();
        CHECK(write_count() == claimed_writes);
        assert_config_rejected(generation);
        CHECK(serial_transport_transfer_tx(nullptr, 1, generation) == ESP_ERR_INVALID_ARG);
        CHECK(serial_transport_transfer_tx(message, sizeof(message), generation + 1) == ESP_ERR_INVALID_STATE);
        CHECK(write_count() == claimed_writes);
        CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_OK);
        CHECK(port(iface).writes.back() == std::vector<uint8_t>(message, message + sizeof(message)));
        CHECK(serial_transport_transfer_tx(nullptr, 0, generation) == ESP_OK);
        port(iface).tx_result = ESP_FAIL;
        CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_FAIL);
        port(iface).tx_result = ESP_OK;

        serial_transport_release_transfer();
        CHECK(!serial_transport_transfer_owned());
        serial_transport_release_transfer(); // Release is idempotent.
        CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_ERR_INVALID_STATE);
        CHECK(serial_transport_tx(message, sizeof(message)) == ESP_OK);
        CHECK(serial_transport_claim_transfer(nullptr));
        serial_transport_release_transfer();
        serial_transport_send_window_size();
        const char *window = "\033[8;25;91t";
        CHECK(port(iface).writes.back() == std::vector<uint8_t>(window, window + std::strlen(window)));

        // Selecting the same active interface recursively sets baud only.
        const unsigned starts = port(iface).starts;
        const unsigned stops = port(iface).stops;
        const uint32_t same_generation = serial_transport_generation();
        CHECK(serial_transport_select(iface, 57600) == ESP_OK);
        CHECK(port(iface).starts == starts && port(iface).stops == stops);
        CHECK(serial_transport_get_baud_rate() == 57600);
        CHECK(serial_transport_generation() == same_generation);
        serial_transport_set_baud_rate(38400);
        CHECK(serial_transport_get_baud_rate() == 38400);
        serial_transport_stop();
        CHECK(!serial_transport_is_ready());
        CHECK(!serial_transport_claim_transfer(&generation));
        CHECK(serial_transport_generation() == same_generation + 1);
        serial_transport_stop();
        CHECK(serial_transport_generation() == same_generation + 1);
    }
    std::puts("PASS: USB/PortA/MBUS normal TX, claim/release, terminal TX and configuration rejection");
}

static void test_transfer_generation_and_chunks() {
    CHECK(serial_transport_select(SERIAL_IF_USB, 115200) == ESP_OK);
    Port &p = port(SERIAL_IF_USB);
    std::array<uint8_t, 150> payload{};
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i);
    uint32_t generation = 0;
    CHECK(serial_transport_claim_transfer(&generation));
    size_t before = p.writes.size();
    CHECK(serial_transport_transfer_tx(payload.data(), payload.size(), generation) == ESP_OK);
    CHECK(p.writes.size() == before + 3);
    CHECK(p.writes[before].size() == 64);
    CHECK(p.writes[before + 1].size() == 64);
    CHECK(p.writes[before + 2].size() == 22);
    std::vector<uint8_t> reconstructed;
    for (size_t i = before; i < p.writes.size(); ++i)
        reconstructed.insert(reconstructed.end(), p.writes[i].begin(), p.writes[i].end());
    CHECK(reconstructed == std::vector<uint8_t>(payload.begin(), payload.end()));

    // Model a callback-safe connection change while the first chunk is sent.
    before = p.writes.size();
    p.change_generation_on_tx = true;
    CHECK(serial_transport_transfer_tx(payload.data(), payload.size(), generation) == ESP_ERR_INVALID_STATE);
    CHECK(p.writes.size() == before + 1);
    CHECK(p.writes.back().size() == 64);
    CHECK(serial_transport_generation() == generation + 1);
    CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_ERR_INVALID_STATE);
    CHECK(p.writes.size() == before + 1);
    CHECK(serial_transport_transfer_owned()); // Invalidation never relinquishes ownership.
    serial_transport_release_transfer();

    CHECK(serial_transport_claim_transfer(&generation));
    p.ready = false; // Model disconnection without a generation callback.
    CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_ERR_INVALID_STATE);
    CHECK(serial_transport_transfer_tx(nullptr, 0, generation) == ESP_ERR_INVALID_STATE);
    CHECK(p.writes.size() == before + 1);
    serial_transport_release_transfer();
    CHECK(!serial_transport_claim_transfer(nullptr));
    p.ready = true;
    const uint32_t rx_generation = serial_transport_rx_error_generation();
    const uint32_t connection_generation = serial_transport_generation();
    serial_transport_notify_rx_error();
    CHECK(serial_transport_rx_error_generation() == rx_generation + 1);
    CHECK(serial_transport_generation() == connection_generation);
    std::puts("PASS: 64-byte chunking, stale generation, mid-TX invalidation, readiness, RX error generation");
}

enum class ConfigOp { SELECT, SAME_SELECT, BAUD, STOP };
static void test_config_claim_order(ConfigOp op, DriverOp pause, serial_if_t pause_iface) {
    serial_transport_release_transfer();
    serial_transport_stop();
    CHECK(serial_transport_select(SERIAL_IF_USB, 115200) == ESP_OK);
    driver_entered.reset();
    driver_resume.reset();
    claim_attempt.reset();
    claim_was_blocked = false;
    paused_op = pause;
    paused_iface = pause_iface;
    Event config_done;
    Event claim_done;
    std::atomic<bool> claim_returned{false};
    bool claimed = false;
    uint32_t generation = 0;
    esp_err_t selected = ESP_FAIL;

    std::thread config([&] {
        switch (op) {
        case ConfigOp::SELECT:
            selected = serial_transport_select(SERIAL_IF_PORTA, 57600);
            break;
        case ConfigOp::SAME_SELECT:
            selected = serial_transport_select(SERIAL_IF_USB, 57600);
            break;
        case ConfigOp::BAUD:
            serial_transport_set_baud_rate(57600);
            break;
        case ConfigOp::STOP:
            serial_transport_stop();
            break;
        }
        config_done.signal();
    });
    CHECK(driver_entered.wait());
    std::thread claimant([&] {
        watch_claim_attempt = true;
        claimed = serial_transport_claim_transfer(&generation);
        claim_returned = true;
        claim_done.signal();
    });
    CHECK(claim_attempt.wait());
    // The try-lock probe proves contention, not merely that a thread has yet
    // to be scheduled. No driver may be mid-configuration after a claim.
    const bool blocked = claim_was_blocked.load();
    const bool returned_while_paused = claim_returned.load();
    driver_resume.signal(); // Always open the gate before joining/asserting.
    CHECK(config_done.wait());
    CHECK(claim_done.wait());
    config.join();
    claimant.join();
    paused_op = DriverOp::NONE;
    CHECK(blocked);
    CHECK(!returned_while_paused);

    if (op == ConfigOp::STOP) {
        CHECK(!claimed); // Claim sees the completed stop, never old ready state.
        CHECK(!serial_transport_is_ready());
        CHECK(!serial_transport_transfer_owned());
        CHECK(serial_transport_select(SERIAL_IF_USB, 115200) == ESP_OK);
        CHECK(serial_transport_claim_transfer(&generation));
        assert_config_rejected(generation);
    } else {
        CHECK(claimed);
        CHECK(serial_transport_transfer_owned());
        CHECK(generation == serial_transport_generation());
        CHECK(serial_transport_get_interface() ==
              (op == ConfigOp::SELECT ? SERIAL_IF_PORTA : SERIAL_IF_USB));
        CHECK(serial_transport_get_baud_rate() == 57600);
        if (op == ConfigOp::SELECT || op == ConfigOp::SAME_SELECT) CHECK(selected == ESP_OK);
        assert_config_rejected(generation);
        CHECK(serial_transport_transfer_tx(message, sizeof(message), generation) == ESP_OK);
    }
    serial_transport_release_transfer();
}

int main() {
    test_uninitialized();
    test_normal_tx_and_ownership();
    test_transfer_generation_and_chunks();
    // Selection must remain atomic across BOTH old-driver stop and new-driver
    // start. Same-interface selection tests recursive set_baud acquisition.
    test_config_claim_order(ConfigOp::SELECT, DriverOp::STOP, SERIAL_IF_USB);
    test_config_claim_order(ConfigOp::SELECT, DriverOp::START, SERIAL_IF_PORTA);
    test_config_claim_order(ConfigOp::SAME_SELECT, DriverOp::BAUD, SERIAL_IF_USB);
    test_config_claim_order(ConfigOp::BAUD, DriverOp::BAUD, SERIAL_IF_USB);
    test_config_claim_order(ConfigOp::STOP, DriverOp::STOP, SERIAL_IF_USB);
    serial_transport_stop();
    std::puts("PASS: deterministic config/claim exclusion at select-stop, select-start, same-select, baud, stop");
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sanitizer", choices=("undefined", "address", "thread", "none"),
                        default="undefined")
    args = parser.parse_args()
    compiler = shlex.split(os.environ.get("CXX", "g++"))
    with tempfile.TemporaryDirectory(prefix="tab5-serial-transport-test-") as temporary:
        tmp = Path(temporary)
        for name, content in HEADERS.items():
            header = tmp / name
            header.parent.mkdir(parents=True, exist_ok=True)
            header.write_text(content.strip() + "\n", encoding="utf-8")
        driver = tmp / "driver.cpp"
        driver.write_text(DRIVER.strip() + "\n", encoding="utf-8")
        executable = tmp / "serial_transport_test"
        command = compiler + ["-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wpedantic",
                              "-pthread", "-g", "-O1", "-fno-omit-frame-pointer"]
        if args.sanitizer != "none":
            sanitizer = "address,undefined" if args.sanitizer == "address" else args.sanitizer
            command += [f"-fsanitize={sanitizer}", "-fno-sanitize-recover=all"]
        command += ["-I", str(tmp), "-I", str(ROOT / "main"),
                    str(ROOT / "main" / "serial_transport.cpp"), str(driver),
                    "-o", str(executable)]
        print("Build:", shlex.join(command), flush=True)
        subprocess.run(command, check=True, timeout=60)
        environment = os.environ.copy()
        environment.setdefault("ASAN_OPTIONS", "detect_leaks=1:halt_on_error=1")
        environment.setdefault("UBSAN_OPTIONS", "halt_on_error=1:print_stacktrace=1")
        environment.setdefault("TSAN_OPTIONS", "halt_on_error=1")
        subprocess.run([str(executable)], check=True, timeout=20, env=environment)
        print(f"PASS: serial_transport host regression ({args.sanitizer})", flush=True)


if __name__ == "__main__":
    main()

// SPDX-License-Identifier: MIT
#include "file_transfer.h"
#include "file_transfer_protocol.h"
#include "file_transfer_store.h"
#include "file_transfer_autodetect.h"
#include "serial_transport.h"
#include "usb_serial.h"
#include "terminal.h"
#include <atomic>
#include <algorithm>
#include <string.h>
#include <stdio.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

namespace {
constexpr uint32_t RX_CAPACITY = 64U * 1024U;
static uint8_t *s_rx = nullptr;
static std::atomic<uint32_t> s_head{0}, s_tail{0};
static std::atomic<bool> s_owned{false}, s_busy{false}, s_recovery{false};
static std::atomic<bool> s_cancel{false}, s_overflow{false}, s_finished{false};
static bool s_clean_end = false;
static bool s_raw_send = false;
static TaskHandle_t s_worker = nullptr;
static portMUX_TYPE s_state_mux = portMUX_INITIALIZER_UNLOCKED;
static ft_snapshot_t s_snapshot;
struct command_t { bool list = false; size_t page = 0; ft_request_t request; };
static QueueHandle_t s_commands = nullptr;
struct page_t { ft_file_t files[FT_PAGE_SIZE]; size_t count = 0; size_t page = 0; bool next = false; char error[192] = {}; };
static page_t s_page;
static bool s_page_ready = false;
static bool s_page_requested = false;
static size_t s_requested_page = 0;
static bool s_auto_enabled = false;
static ft_auto_detector_t s_detector;
static uint64_t s_candidate_last_ms = 0;
static uint64_t s_auto_retry_after = 0;
static void (*s_terminal_emit)(const uint8_t *, size_t) = nullptr;
static uint64_t clock_ms() { return (uint64_t)esp_timer_get_time() / 1000ULL; }
struct worker_context_t {
    ft_store_t store;
    ft_request_t request;
    uint32_t generation = 0;
    uint32_t rx_error_generation = 0;
    uint32_t damage_count = 0;
    uint64_t started = 0;
    bool transport_failed = false;
    uint8_t returned[4] = {};
    size_t returned_count = 0;
};
static worker_context_t s_context;

static void copy_names(worker_context_t *c)
{
    portENTER_CRITICAL(&s_state_mux);
    snprintf(s_snapshot.original_name, sizeof(s_snapshot.original_name), "%s", c->store.original_name);
    snprintf(s_snapshot.final_name, sizeof(s_snapshot.final_name), "%s", c->store.final_name);
    snprintf(s_snapshot.temporary_path, sizeof(s_snapshot.temporary_path), "%s", c->store.temporary_path);
    s_snapshot.saved = c->store.saved;
    portEXIT_CRITICAL(&s_state_mux);
}
static bool cancelled(void *ctx)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    if (s_cancel.load() || s_overflow.load()) return true;
    if (serial_transport_generation() != c->generation || !serial_transport_is_ready()) {
        c->transport_failed = true;
        return true;
    }
    return false;
}
static int read_byte(void *ctx, uint32_t timeout)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    const uint64_t deadline = clock_ms() + timeout;
    for (;;) {
        if (cancelled(ctx)) return -2;
        const uint32_t error_generation = serial_transport_rx_error_generation();
        if (error_generation != c->rx_error_generation) {
            c->rx_error_generation = error_generation;
            // Discard damaged buffered bytes; the engine must request retransmission.
            s_tail.store(s_head.load(std::memory_order_acquire), std::memory_order_release);
            if (++c->damage_count >= 10) { c->transport_failed = true; return -2; }
            return -1;
        }
        const uint32_t tail = s_tail.load(std::memory_order_relaxed);
        if (tail != s_head.load(std::memory_order_acquire)) {
            const int b = s_rx[tail & (RX_CAPACITY - 1)];
            s_tail.store(tail + 1, std::memory_order_release);
            return b;
        }
        const uint64_t now = clock_ms();
        if (now >= deadline) return -1;
        const uint32_t wait_ms = (uint32_t)std::min<uint64_t>(deadline - now, 10);
        ulTaskNotifyTake(pdTRUE, std::max<TickType_t>(1, pdMS_TO_TICKS(wait_ms)));
    }
}
static bool write_bytes(void *ctx, const uint8_t *data, size_t n)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    while (n) {
        if (cancelled(ctx)) return false;
        const size_t chunk = std::min<size_t>(n, 64);
        if (serial_transport_transfer_tx(data, chunk, c->generation) != ESP_OK) {
            c->transport_failed = true;
            return false; // Never blindly retry a partially sent Plain chunk.
        }
        data += chunk;
        n -= chunk;
    }
    return true;
}
static void return_byte(void *ctx, uint8_t byte)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    if (c->returned_count < sizeof(c->returned)) c->returned[c->returned_count++] = byte;
    else c->transport_failed = true; // Bounded: never silently lose replay bytes.
}
static int read_file(void *ctx, uint8_t *data, size_t n)
{ return (int)ft_store_read(&static_cast<worker_context_t *>(ctx)->store, data, n); }
static bool seek_file(void *ctx, uint64_t position)
{ return ft_store_seek(&static_cast<worker_context_t *>(ctx)->store, position); }
static bool begin_receive(void *ctx, const char *name, bool remote, uint64_t hint, bool known)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    const ft_protocol_t protocol = remote ? ft_protocol_t::ZMODEM : c->request.protocol;
    const bool ok = ft_store_begin_receive(&c->store, protocol, name, known, hint);
    copy_names(c);
    return ok;
}
static bool write_file(void *ctx, const uint8_t *data, size_t n)
{ return ft_store_write(&static_cast<worker_context_t *>(ctx)->store, data, n); }
static bool finish_receive(void *ctx)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    portENTER_CRITICAL(&s_state_mux);
    s_snapshot.phase = ft_phase_t::SAVING;
    portEXIT_CRITICAL(&s_state_mux);
    const bool ok = ft_store_finish(&c->store);
    copy_names(c);
    return ok;
}
static uint64_t now_ms(void *) { return clock_ms(); }
static void sleep_ms(void *, uint32_t ms) { vTaskDelay(std::max<TickType_t>(1, pdMS_TO_TICKS(ms))); }
static void progress(void *ctx, uint64_t bytes, uint64_t total, bool known, bool estimate,
                     uint32_t retries, const char *message)
{
    auto *c = static_cast<worker_context_t *>(ctx);
    portENTER_CRITICAL(&s_state_mux);
    s_snapshot.phase = ft_phase_t::TRANSFERRING;
    s_snapshot.transferred = bytes;
    s_snapshot.total = total;
    s_snapshot.total_known = known;
    s_snapshot.total_estimate = estimate;
    s_snapshot.retries = retries;
    s_snapshot.elapsed_ms = (uint32_t)std::min<uint64_t>(clock_ms() - c->started, UINT32_MAX);
    snprintf(s_snapshot.message, sizeof(s_snapshot.message), "%s", message ? message : "");
    portEXIT_CRITICAL(&s_state_mux);
}
static void worker(void *)
{
    command_t command;
    for (;;) {
        if (xQueueReceive(s_commands, &command, portMAX_DELAY) != pdTRUE) continue;
        if (command.list) {
            page_t page;
            page.page = command.page;
            int error = 0;
            if (!ft_store_list_page(page.page, page.files, &page.count, &page.next,
                                    &error, page.error, sizeof(page.error))) page.count = 0;
            portENTER_CRITICAL(&s_state_mux);
            s_page = page;
            s_page_ready = true;
            portEXIT_CRITICAL(&s_state_mux);
            continue;
        }
        auto &c = s_context;
        c.request = command.request;
        c.started = clock_ms();
        c.damage_count = 0;
        c.returned_count = 0;
        c.transport_failed = false;
        ft_store_init(&c.store);
        ft_result_t result;
        bool prepared = ft_store_begin_session(&c.store, 5000);
        if (prepared && c.request.direction == ft_direction_t::SEND)
            prepared = ft_store_open_send(&c.store, c.request.filename);
        copy_names(&c);
        if (prepared && !cancelled(&c)) {
            portENTER_CRITICAL(&s_state_mux);
            s_snapshot.phase = ft_phase_t::WAITING;
            portEXIT_CRITICAL(&s_state_mux);
            ft_io_t io;
            io.context = &c;
            io.baud_rate = serial_transport_get_baud_rate();
            io.return_byte = return_byte;
            io.read_byte = read_byte; io.write_bytes = write_bytes;
            io.read_file = read_file; io.seek_file = seek_file;
            io.begin_receive = begin_receive; io.write_file = write_file;
            io.finish_receive = finish_receive; io.cancelled = cancelled;
            io.now_ms = now_ms; io.sleep_ms = sleep_ms; io.progress = progress;
            if (c.request.protocol == ft_protocol_t::PLAIN) result = ft_run_plain(c.request, io, c.store.size);
            else if (c.request.protocol == ft_protocol_t::ZMODEM) result = ft_run_zmodem(c.request, io, c.store.size);
            else result = ft_run_xymodem(c.request, io, c.store.size);
        }
        // If transfer preparation/engine failed, best effort protocol cancellation.
        // Plain intentionally never appends CAN, Ctrl-C, Ctrl-D, or EOF markers.
        if (!result.clean_end && c.request.protocol != ft_protocol_t::PLAIN &&
            serial_transport_generation() == c.generation && serial_transport_is_ready()) {
            static const uint8_t can[] = {0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x18,0x08,0x08,0x08,0x08,0x08};
            serial_transport_transfer_tx(can, sizeof(can), c.generation);
        }
        const bool cleanup = ft_store_end_session(&c.store);
        copy_names(&c);
        s_clean_end = result.clean_end && !s_overflow.load() && !c.transport_failed;
        s_raw_send = c.request.protocol == ft_protocol_t::PLAIN;
        portENTER_CRITICAL(&s_state_mux);
        s_snapshot.transferred = result.bytes;
        s_snapshot.retries = result.retries;
        s_snapshot.saved = result.saved || c.store.saved;
        s_snapshot.elapsed_ms = (uint32_t)std::min<uint64_t>(clock_ms() - c.started, UINT32_MAX);
        s_snapshot.busy = false;
        s_snapshot.recovery = !s_clean_end;
        s_snapshot.phase = s_clean_end ? ((result.success && cleanup) ? ft_phase_t::COMPLETE : ft_phase_t::FAILED) : ft_phase_t::RECOVERY;
        const char *message = result.message;
        if (c.store.failed || !prepared || !cleanup) message = c.store.message[0] ? c.store.message : "SD preparation/cleanup failed";
        else if (s_overflow.load()) message = "Transfer RX queue overflow; peer stop required";
        else if (c.transport_failed) message = "Serial disconnected/error; peer stop required";
        else if (s_cancel.load()) message = "Cancelled; confirm peer has stopped";
        snprintf(s_snapshot.message, sizeof(s_snapshot.message), "%.*s",
                 (int)sizeof(s_snapshot.message) - 1, message);
        portEXIT_CRITICAL(&s_state_mux);
        s_busy.store(false, std::memory_order_release);
        s_finished.store(true, std::memory_order_release);
    }
}
static void emit_direct(void *, const uint8_t *data, size_t n)
{ if (s_terminal_emit) s_terminal_emit(data, n); }
struct emit_buffer_t { uint8_t data[256]; size_t length = 0; };
static void flush_buffer(emit_buffer_t *b)
{
    if (b->length && s_terminal_emit) s_terminal_emit(b->data, b->length);
    b->length = 0;
}
static void emit_buffer(void *ctx, const uint8_t *data, size_t n)
{
    auto *b = static_cast<emit_buffer_t *>(ctx);
    for (size_t i = 0; i < n; ++i) {
        b->data[b->length++] = data[i];
        if (b->length == sizeof(b->data)) flush_buffer(b);
    }
}
} // namespace

bool file_transfer_init()
{
    s_rx = (uint8_t *)heap_caps_malloc(RX_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_rx) return false; // Do not consume scarce internal RAM for optional transfer.
    s_commands = xQueueCreate(4, sizeof(command_t));
    if (!s_commands) { heap_caps_free(s_rx); s_rx = nullptr; return false; }
    nvs_handle_t handle;
    if (nvs_open("file_xfr", NVS_READONLY, &handle) == ESP_OK) {
        uint8_t enabled = 0;
        if (nvs_get_u8(handle, "auto_z", &enabled) == ESP_OK) s_auto_enabled = enabled != 0;
        nvs_close(handle);
    }
    if (xTaskCreate(worker, "file_xfr", 12288, nullptr, 5, &s_worker) != pdPASS) {
        vQueueDelete(s_commands); s_commands = nullptr;
        heap_caps_free(s_rx); s_rx = nullptr;
        return false;
    }
    return true;
}
bool file_transfer_start(const ft_request_t &request)
{
    if (!s_worker || s_owned.load() || s_busy.load() ||
        (request.protocol == ft_protocol_t::PLAIN && request.direction == ft_direction_t::RECEIVE) ||
        (request.expected_size_known && request.expected_size > FT_MAX_FILE_SIZE)) return false;
    if (request.direction == ft_direction_t::SEND && !request.filename[0]) return false;
    s_detector.flush(nullptr, emit_direct);
    uint32_t generation = 0;
    if (!serial_transport_claim_transfer(&generation)) return false;
    s_head.store(0); s_tail.store(0);
    s_context.generation = generation;
    s_context.rx_error_generation = serial_transport_rx_error_generation();
    s_cancel.store(false); s_overflow.store(false); s_finished.store(false);
    s_recovery.store(false); s_busy.store(true); s_owned.store(true);
    portENTER_CRITICAL(&s_state_mux);
    s_snapshot = ft_snapshot_t{};
    s_snapshot.protocol = request.protocol; s_snapshot.direction = request.direction;
    s_snapshot.phase = ft_phase_t::PREPARING; s_snapshot.busy = true;
    snprintf(s_snapshot.message, sizeof(s_snapshot.message), "Draining log and preparing SD...");
    portEXIT_CRITICAL(&s_state_mux);
    command_t command; command.request = request;
    if (xQueueSend(s_commands, &command, 0) != pdTRUE) {
        s_busy.store(false); s_owned.store(false);
        serial_transport_release_transfer();
        portENTER_CRITICAL(&s_state_mux);
        s_snapshot.busy = false;
        s_snapshot.phase = ft_phase_t::FAILED;
        snprintf(s_snapshot.message, sizeof(s_snapshot.message), "Worker command queue is busy");
        portEXIT_CRITICAL(&s_state_mux);
        return false;
    }
    return true;
}
void file_transfer_cancel() { if (s_busy.load()) { s_cancel.store(true); xTaskNotifyGive(s_worker); } }
bool file_transfer_owns_serial() { return s_owned.load(std::memory_order_acquire); }
bool file_transfer_is_busy() { return s_busy.load(std::memory_order_acquire); }
bool file_transfer_in_recovery() { return s_recovery.load(std::memory_order_acquire); }
void file_transfer_feed_rx(const uint8_t *data, size_t n)
{
    if (!s_owned.load() || !n || !s_rx) return;
    if (s_recovery.load()) return; // Deliberate quarantine; never feeds VT100/log.
    const uint32_t head = s_head.load(std::memory_order_relaxed);
    const uint32_t available = RX_CAPACITY - (head - s_tail.load(std::memory_order_acquire));
    if (n > available) { s_overflow.store(true); xTaskNotifyGive(s_worker); return; }
    const size_t index = head & (RX_CAPACITY - 1);
    const size_t first = std::min<size_t>(n, RX_CAPACITY - index);
    memcpy(s_rx + index, data, first);
    if (n > first) memcpy(s_rx, data + first, n - first);
    s_head.store(head + (uint32_t)n, std::memory_order_release);
    xTaskNotifyGive(s_worker);
}
void file_transfer_get_snapshot(ft_snapshot_t *snapshot)
{
    if (!snapshot) return;
    portENTER_CRITICAL(&s_state_mux);
    *snapshot = s_snapshot;
    snapshot->auto_receive = s_auto_enabled;
    portEXIT_CRITICAL(&s_state_mux);
}
bool file_transfer_get_auto_receive() { return s_auto_enabled; }
void file_transfer_set_auto_receive(bool enabled)
{
    if (s_owned.load() || enabled == s_auto_enabled) return;
    s_auto_enabled = enabled;
    if (!enabled) s_detector.flush(nullptr, emit_direct);
    nvs_handle_t handle;
    if (nvs_open("file_xfr", NVS_READWRITE, &handle) == ESP_OK) {
        const esp_err_t error = nvs_set_u8(handle, "auto_z", enabled ? 1 : 0);
        if (error != ESP_OK || nvs_commit(handle) != ESP_OK) ESP_LOGW("file_xfr", "Auto receive NVS save failed");
        nvs_close(handle);
    }
}
size_t file_transfer_auto_feed(const uint8_t *data, size_t n, bool eligible,
                              void (*emit)(const uint8_t *, size_t))
{
    s_terminal_emit = emit;
    if (!s_auto_enabled || !eligible || clock_ms() < s_auto_retry_after) {
        s_detector.flush(nullptr, emit_direct);
        emit(data, n);
        return n;
    }
    emit_buffer_t buffer;
    for (size_t i = 0; i < n; ++i) {
        if (!s_detector.pending() && data[i] != '*') {
            size_t end = i + 1;
            while (end < n && data[end] != '*') ++end;
            flush_buffer(&buffer);
            emit(data + i, end - i);
            i = end - 1;
            continue;
        }
        // Flush preceding text before '*' so DCS/Sixel state is up to date even
        // when a control-string opening and fake header share one RX chunk.
        if (data[i] == '*' || s_detector.pending()) flush_buffer(&buffer);
        const bool allow = eligible && s_auto_enabled && clock_ms() >= s_auto_retry_after &&
                           !vt100_is_processing_control_string();
        if (s_detector.feed(data[i], allow, &buffer, emit_buffer)) {
            flush_buffer(&buffer);
            uint8_t header[18]; memcpy(header, s_detector.header(), sizeof(header));
            s_detector.reset();
            ft_request_t request; request.direction = ft_direction_t::RECEIVE; request.protocol = ft_protocol_t::ZMODEM;
            if (file_transfer_start(request)) {
                file_transfer_feed_rx(header, sizeof(header));
                return i + 1;
            }
            s_auto_retry_after = clock_ms() + 5000;
            emit(header, sizeof(header));
        }
        if (s_detector.pending()) s_candidate_last_ms = clock_ms();
    }
    flush_buffer(&buffer);
    return n;
}
void file_transfer_service(void (*emit)(const uint8_t *, size_t))
{
    s_terminal_emit = emit;
    if (s_detector.pending() && clock_ms() - s_candidate_last_ms >= 250) s_detector.flush(nullptr, emit_direct);
    if (s_finished.exchange(false, std::memory_order_acq_rel)) {
        vt100_abort_control_sequence();
        if (s_clean_end) {
            serial_transport_release_transfer();
            s_owned.store(false);
            // Read returned prefix and remaining queue only after worker exit.
            if (!s_raw_send && s_context.returned_count)
                emit(s_context.returned, s_context.returned_count);
            s_context.returned_count = 0;
            uint32_t tail = s_tail.load(); const uint32_t head = s_head.load();
            while (tail != head) {
                const size_t index = tail & (RX_CAPACITY - 1);
                const size_t length = std::min<size_t>(head - tail, RX_CAPACITY - index);
                if (!s_raw_send) emit(s_rx + index, length);
                tail += (uint32_t)length;
            }
            s_tail.store(head);
        } else {
            s_recovery.store(true);
            s_tail.store(s_head.load());
        }
    }
    if (!s_owned.load() && s_page_requested && s_commands) {
        command_t command; command.list = true; command.page = s_requested_page;
        if (xQueueSend(s_commands, &command, 0) == pdTRUE) s_page_requested = false;
    }
}
void file_transfer_confirm_peer_stopped()
{
    if (!s_recovery.load() || s_busy.load()) return;
    // Called from main only: it remains the sole shared-ring consumer.
    RingbufHandle_t ring = usb_get_rx_ringbuf();
    size_t discarded = 0, n = 0;
    while (ring && discarded < 256U * 1024U) {
        void *item = xRingbufferReceiveUpTo(ring, &n, 0, 4096);
        if (!item) break;
        discarded += n; vRingbufferReturnItem(ring, item);
    }
    s_tail.store(s_head.load());
    vt100_abort_control_sequence();
    serial_transport_release_transfer();
    s_owned.store(false); s_recovery.store(false);
    s_auto_retry_after = clock_ms() + 5000;
    portENTER_CRITICAL(&s_state_mux);
    s_snapshot.recovery = false; s_snapshot.phase = ft_phase_t::FAILED;
    portEXIT_CRITICAL(&s_state_mux);
}
void file_transfer_request_page(size_t page) { s_requested_page = page; s_page_requested = true; }
bool file_transfer_take_page(ft_file_t *files, size_t *count, bool *next, size_t *page, char *error, size_t cap)
{
    portENTER_CRITICAL(&s_state_mux);
    if (!s_page_ready) { portEXIT_CRITICAL(&s_state_mux); return false; }
    if (files) memcpy(files, s_page.files, sizeof(s_page.files));
    if (count) *count = s_page.count;
    if (next) *next = s_page.next;
    if (page) *page = s_page.page;
    if (error && cap) snprintf(error, cap, "%s", s_page.error);
    s_page_ready = false;
    portEXIT_CRITICAL(&s_state_mux);
    return true;
}

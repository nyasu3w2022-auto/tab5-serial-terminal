/*
 * serial_transport.cpp — Active USB / Port A / M-Bus UART transport selection.
 *
 * SPDX-License-Identifier: MIT
 */

#include "serial_transport.h"
#include "usb_serial.h"
#include "porta_uart.h"
#include "mbus_uart.h"
#include "terminal.h"

#include <stdio.h>
#include <inttypes.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <atomic>

static const char *TAG = "serial_transport";

static serial_if_t s_active_if = SERIAL_IF_USB;
static bool        s_started   = false;
static SemaphoreHandle_t s_tx_mutex = nullptr;
static bool s_transfer_owned = false;
static std::atomic<uint32_t> s_generation{0};
static std::atomic<uint32_t> s_rx_errors{0};

// Hold the same recursive mutex across the ownership check and the entire
// configuration operation. Otherwise a transfer could claim between them.
class config_guard_t {
public:
    config_guard_t() : locked_(s_tx_mutex &&
        xSemaphoreTakeRecursive(s_tx_mutex, pdMS_TO_TICKS(1000)) == pdTRUE) {}
    ~config_guard_t() { if (locked_) xSemaphoreGiveRecursive(s_tx_mutex); }
    bool locked() const { return locked_; }
private:
    bool locked_;
};

void serial_transport_init(void)
{
    s_active_if = SERIAL_IF_USB;
    s_started = false;
    if (!s_tx_mutex) s_tx_mutex = xSemaphoreCreateRecursiveMutex();
}

static bool valid_interface(serial_if_t iface)
{
    return iface == SERIAL_IF_USB || iface == SERIAL_IF_PORTA ||
           iface == SERIAL_IF_MBUS;
}

static const char *interface_name(serial_if_t iface)
{
    switch (iface) {
    case SERIAL_IF_PORTA: return "PortA";
    case SERIAL_IF_MBUS:  return "MBUS";
    case SERIAL_IF_USB:
    default:              return "USB";
    }
}

esp_err_t serial_transport_select(serial_if_t iface, uint32_t baud)
{
    config_guard_t guard;
    if (!guard.locked()) return ESP_ERR_TIMEOUT;
    if (s_transfer_owned) return ESP_ERR_INVALID_STATE;
    if (!valid_interface(iface)) {
        ESP_LOGW(TAG, "Invalid serial interface %d; using USB", (int)iface);
        iface = SERIAL_IF_USB;
    }

    // Selecting the same interface only changes its baud rate.
    if (s_started && s_active_if == iface) {
        serial_transport_set_baud_rate(baud);
        return ESP_OK;
    }

    if (s_started) {
        serial_transport_stop();
    }

    esp_err_t err = ESP_OK;
    switch (iface) {
    case SERIAL_IF_PORTA:
        err = porta_uart_start(baud, usb_get_rx_ringbuf());
        break;
    case SERIAL_IF_MBUS:
        err = mbus_uart_start(baud, usb_get_rx_ringbuf());
        break;
    case SERIAL_IF_USB:
    default:
        usb_set_baud_rate(baud);
        err = usb_start_vcp_task();
        break;
    }

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start %s transport: %s",
                 interface_name(iface), esp_err_to_name(err));
        return err;
    }

    s_active_if = iface;
    s_started = true;
    ++s_generation;
    ESP_LOGI(TAG, "Active serial interface: %s, baud=%" PRIu32,
             serial_transport_get_name(), baud);
    return ESP_OK;
}

void serial_transport_stop(void)
{
    config_guard_t guard;
    if (!guard.locked() || !s_started || s_transfer_owned) return;
    ++s_generation;

    switch (s_active_if) {
    case SERIAL_IF_PORTA:
        porta_uart_stop();
        break;
    case SERIAL_IF_MBUS:
        mbus_uart_stop();
        break;
    case SERIAL_IF_USB:
    default:
        // usb_start_vcp_task() owns the host task for the process lifetime.
        // Disabling only closes/pauses the USB serial connection loop.
        usb_stop_vcp_task();
        break;
    }
    s_started = false;
}

void serial_transport_set_baud_rate(uint32_t baud)
{
    config_guard_t guard;
    if (!guard.locked() || s_transfer_owned) return;
    switch (s_active_if) {
    case SERIAL_IF_PORTA:
        porta_uart_set_baud_rate(baud);
        break;
    case SERIAL_IF_MBUS:
        mbus_uart_set_baud_rate(baud);
        break;
    case SERIAL_IF_USB:
    default:
        usb_set_baud_rate(baud);
        break;
    }
}

uint32_t serial_transport_get_baud_rate(void)
{
    switch (s_active_if) {
    case SERIAL_IF_PORTA: return porta_uart_get_baud_rate();
    case SERIAL_IF_MBUS:  return mbus_uart_get_baud_rate();
    case SERIAL_IF_USB:
    default:              return usb_get_baud_rate();
    }
}

static esp_err_t raw_tx(const uint8_t *data, size_t len)
{
    switch (s_active_if) {
    case SERIAL_IF_PORTA: return porta_uart_tx(data, len);
    case SERIAL_IF_MBUS: return mbus_uart_tx(data, len);
    case SERIAL_IF_USB:
    default: return usb_tx(data, len);
    }
}

esp_err_t serial_transport_tx(const uint8_t *data, size_t len)
{
    if (!data && len) return ESP_ERR_INVALID_ARG;
    if (!s_tx_mutex || xSemaphoreTakeRecursive(s_tx_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    const esp_err_t err = s_transfer_owned ? ESP_ERR_INVALID_STATE : raw_tx(data, len);
    xSemaphoreGiveRecursive(s_tx_mutex);
    return err;
}

bool serial_transport_claim_transfer(uint32_t *generation)
{
    if (!s_tx_mutex || xSemaphoreTakeRecursive(s_tx_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
        return false;
    const bool ok = !s_transfer_owned && serial_transport_is_ready();
    if (ok) {
        s_transfer_owned = true;
        if (generation) *generation = s_generation.load();
    }
    xSemaphoreGiveRecursive(s_tx_mutex);
    return ok;
}

void serial_transport_release_transfer()
{
    if (!s_tx_mutex) return;
    xSemaphoreTakeRecursive(s_tx_mutex, portMAX_DELAY);
    s_transfer_owned = false;
    xSemaphoreGiveRecursive(s_tx_mutex);
}

bool serial_transport_transfer_owned()
{
    if (!s_tx_mutex) return false;
    xSemaphoreTakeRecursive(s_tx_mutex, portMAX_DELAY);
    const bool owned = s_transfer_owned;
    xSemaphoreGiveRecursive(s_tx_mutex);
    return owned;
}

esp_err_t serial_transport_transfer_tx(const uint8_t *data, size_t len, uint32_t generation)
{
    if (!data && len) return ESP_ERR_INVALID_ARG;
    if (!s_tx_mutex || xSemaphoreTakeRecursive(s_tx_mutex, pdMS_TO_TICKS(1000)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    esp_err_t err = ESP_OK;
    if (!s_transfer_owned || generation != s_generation.load() || !serial_transport_is_ready()) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        // Small chunks bound driver waits and reduce cancellation latency at low baud.
        while (len && err == ESP_OK) {
            const size_t n = len < 64 ? len : 64;
            err = raw_tx(data, n);
            data += n;
            len -= n;
            if (generation != s_generation.load()) err = ESP_ERR_INVALID_STATE;
        }
    }
    xSemaphoreGiveRecursive(s_tx_mutex);
    return err;
}

uint32_t serial_transport_generation() { return s_generation.load(); }
void serial_transport_notify_connection_change() { ++s_generation; }
void serial_transport_notify_rx_error() { ++s_rx_errors; }
uint32_t serial_transport_rx_error_generation() { return s_rx_errors.load(); }

serial_if_t serial_transport_get_interface(void)
{
    return s_active_if;
}

bool serial_transport_is_ready(void)
{
    switch (s_active_if) {
    case SERIAL_IF_PORTA: return porta_uart_is_ready();
    case SERIAL_IF_MBUS:  return mbus_uart_is_ready();
    case SERIAL_IF_USB:
    default:              return usb_is_connected();
    }
}

const char *serial_transport_get_name(void)
{
    return interface_name(s_active_if);
}

const char *serial_transport_get_status(void)
{
    switch (s_active_if) {
    case SERIAL_IF_PORTA:
        return porta_uart_is_ready() ? "Ready" : "Error";
    case SERIAL_IF_MBUS:
        return mbus_uart_is_ready() ? "Ready" : "Error";
    case SERIAL_IF_USB:
    default:
        return usb_is_connected() ? "Connected" : "Waiting...";
    }
}

bool serial_transport_wait_ready(uint32_t timeout_ms)
{
    switch (s_active_if) {
    case SERIAL_IF_PORTA: return porta_uart_is_ready();
    case SERIAL_IF_MBUS:  return mbus_uart_is_ready();
    case SERIAL_IF_USB:
    default:              return usb_wait_ready(timeout_ms);
    }
}

void serial_transport_send_window_size(void)
{
    char winsz_seq[32];
    int len = snprintf(winsz_seq, sizeof(winsz_seq),
                       "\033[8;%d;%dt", TERM_ROWS, TERM_COLS);
    if (len <= 0 || (size_t)len >= sizeof(winsz_seq)) return;

    esp_err_t err = serial_transport_tx((const uint8_t *)winsz_seq, (size_t)len);
    if (err != ESP_OK) {
        ESP_LOGD(TAG, "Window-size notification not sent on %s: %s",
                 serial_transport_get_name(), esp_err_to_name(err));
    }
}

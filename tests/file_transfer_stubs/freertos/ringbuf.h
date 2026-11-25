#pragma once
#include "FreeRTOS.h"
#include <vector>
#include <deque>
#include <atomic>
#include <cstring>
#include <condition_variable>
struct ft_test_ring {
    std::mutex mutex;
    std::deque<std::vector<uint8_t>> queue;
    size_t bytes = 0;
    size_t capacity = 0;
};
using RingbufHandle_t = ft_test_ring *;
#define RINGBUF_TYPE_BYTEBUF 1
inline std::atomic<bool> ft_test_hold_send{false};
inline std::atomic<bool> ft_test_send_visible{false};
inline std::atomic<bool> ft_test_fail_send{false};
inline RingbufHandle_t xRingbufferCreateWithCaps(size_t size, int, int) { auto *r = new ft_test_ring; r->capacity = size; return r; }
inline void vRingbufferDeleteWithCaps(RingbufHandle_t r) { delete r; }
inline BaseType_t xRingbufferSend(RingbufHandle_t r, const void *data, size_t length, TickType_t) {
    if (ft_test_fail_send) return pdFALSE;
    {
        std::lock_guard<std::mutex> lock(r->mutex);
        if (length > r->capacity - r->bytes) return pdFALSE;
        const auto *p = static_cast<const uint8_t *>(data);
        r->queue.emplace_back(p, p + length); r->bytes += length;
    }
    ft_test_send_visible = true;
    while (ft_test_hold_send) std::this_thread::yield();
    return pdTRUE;
}
inline void *xRingbufferReceiveUpTo(RingbufHandle_t r, size_t *length, TickType_t timeout, size_t maximum) {
    {
        std::lock_guard<std::mutex> lock(r->mutex);
        if (!r->queue.empty()) {
            auto &item = r->queue.front();
            *length = item.size() < maximum ? item.size() : maximum;
            auto *out = new uint8_t[*length]; memcpy(out, item.data(), *length);
            item.erase(item.begin(), item.begin() + *length); r->bytes -= *length;
            if (item.empty()) r->queue.pop_front();
            return out;
        }
    }
    *length = 0;
    if (timeout) std::this_thread::sleep_for(std::chrono::milliseconds(timeout > 5 ? 5 : timeout));
    return nullptr;
}
inline void vRingbufferReturnItem(RingbufHandle_t, void *p) { delete[] static_cast<uint8_t *>(p); }

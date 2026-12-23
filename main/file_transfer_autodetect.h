#pragma once
// SPDX-License-Identifier: MIT
#include <stddef.h>
#include <stdint.h>

// Portable bounded parser. Caller replays rejected prefixes exactly once.
class ft_auto_detector_t {
public:
    using emit_t = void (*)(void *, const uint8_t *, size_t);
    bool feed(uint8_t byte, bool eligible, void *context, emit_t emit);
    void flush(void *context, emit_t emit);
    const uint8_t *header() const { return pending_; }
    size_t header_size() const { return size_; }
    void reset() { size_ = 0; }
    bool pending() const { return size_ != 0; }
private:
    uint8_t pending_[18] = {};
    size_t size_ = 0;
};

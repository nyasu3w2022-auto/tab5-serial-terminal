// SPDX-License-Identifier: MIT
#include "file_transfer_autodetect.h"
#include <string.h>

static int hex_digit(uint8_t b)
{
    if (b >= '0' && b <= '9') return b - '0';
    if (b >= 'a' && b <= 'f') return b - 'a' + 10;
    if (b >= 'A' && b <= 'F') return b - 'A' + 10;
    return -1;
}
static uint16_t crc_byte(uint16_t crc, uint8_t b)
{
    crc ^= (uint16_t)b << 8;
    for (unsigned i = 0; i < 8; ++i) crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    return crc;
}
void ft_auto_detector_t::flush(void *context, emit_t emit)
{
    if (size_) emit(context, pending_, size_);
    size_ = 0;
}
bool ft_auto_detector_t::feed(uint8_t byte, bool eligible, void *context, emit_t emit)
{
    if (!eligible) { flush(context, emit); emit(context, &byte, 1); return false; }
    pending_[size_++] = byte;
    static const uint8_t prefix[] = {'*', '*', 0x18, 'B'};
    while (size_) {
        bool valid = true;
        const size_t prefix_n = size_ < sizeof(prefix) ? size_ : sizeof(prefix);
        for (size_t i = 0; i < prefix_n; ++i) if (pending_[i] != prefix[i]) valid = false;
        for (size_t i = sizeof(prefix); i < size_; ++i) if (hex_digit(pending_[i]) < 0) valid = false;
        if (valid && size_ == sizeof(pending_)) {
            uint8_t bytes[7];
            for (size_t i = 0; i < 7; ++i) bytes[i] = (uint8_t)((hex_digit(pending_[4 + i * 2]) << 4) | hex_digit(pending_[5 + i * 2]));
            uint16_t crc = 0;
            for (size_t i = 0; i < 5; ++i) crc = crc_byte(crc, bytes[i]);
            if (bytes[0] == 0 && bytes[5] == (uint8_t)(crc >> 8) && bytes[6] == (uint8_t)crc) return true;
            valid = false;
        }
        if (valid) return false;
        emit(context, pending_, 1);
        --size_;
        memmove(pending_, pending_ + 1, size_);
    }
    return false;
}

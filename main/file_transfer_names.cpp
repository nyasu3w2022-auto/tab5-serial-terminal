// SPDX-License-Identifier: MIT
#include "file_transfer_names.h"
#include <stdint.h>
#include <cstdio>
#include <cstring>

namespace {
unsigned char upper(unsigned char c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }
bool scalar(const unsigned char *s, size_t n, size_t *used, uint32_t *cp)
{
    if (!n) return false;
    const unsigned char b = s[0];
    unsigned need; uint32_t value, minimum;
    if (b < 0x80) { need = 1; value = b; minimum = 0; }
    else if (b >= 0xc2 && b <= 0xdf) { need = 2; value = b & 31; minimum = 0x80; }
    else if (b >= 0xe0 && b <= 0xef) { need = 3; value = b & 15; minimum = 0x800; }
    else if (b >= 0xf0 && b <= 0xf4) { need = 4; value = b & 7; minimum = 0x10000; }
    else return false;
    if (n < need) return false;
    for (unsigned i = 1; i < need; ++i) {
        if ((s[i] & 0xc0) != 0x80) return false;
        value = (value << 6) | (s[i] & 63);
    }
    if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return false;
    *used = need; *cp = value; return true;
}
bool checked_length(const char *name, size_t capacity, size_t *length)
{
    if (!name || !capacity) return false;
    // Bound remote/display metadata; never read beyond the supplied capacity.
    if (capacity > 128) capacity = 128;
    size_t n = 0;
    while (n < capacity && name[n]) ++n;
    if (!n || n == capacity) return false;
    *length = n; return true;
}
void convert(const char *s, size_t n, char *out, size_t limit)
{
    size_t pos = 0, count = 0;
    while (pos < n && count < limit) {
        size_t used = 0; uint32_t cp = 0;
        (void)scalar(reinterpret_cast<const unsigned char *>(s + pos), n - pos, &used, &cp);
        unsigned char c = cp < 128 ? upper(static_cast<unsigned char>(cp)) : '_';
        out[count++] = ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_') ? c : '_';
        pos += used;
    }
    out[count] = 0;
}
bool reserved(const char *s)
{
    if (!strcmp(s, "CON") || !strcmp(s, "PRN") || !strcmp(s, "AUX") || !strcmp(s, "NUL")) return true;
    return strlen(s) == 4 && (!strncmp(s, "COM", 3) || !strncmp(s, "LPT", 3)) && s[3] >= '1' && s[3] <= '9';
}
}

bool ft_name_validate_basename(const char *name, size_t capacity)
{
    size_t length = 0;
    if (!checked_length(name, capacity, &length)) return false;
    if (!strcmp(name, ".") || !strcmp(name, "..")) return false;
    for (size_t pos = 0; pos < length;) {
        size_t used = 0; uint32_t cp = 0;
        if (!scalar(reinterpret_cast<const unsigned char *>(name + pos), length - pos, &used, &cp)) return false;
        if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp == '/' || cp == '\\' || cp == ':') return false;
        pos += used;
    }
    return true;
}

bool ft_name_normalize(const char *name, char output[13], size_t capacity)
{
    if (!output || !ft_name_validate_basename(name, capacity)) return false;
    const size_t length = strlen(name);
    const char *dot = strrchr(name, '.');
    // A sole leading dot is part of the stem, not an extension separator.
    if (dot == name) dot = nullptr;
    char stem[9] = {}, ext[4] = {};
    convert(name, dot ? static_cast<size_t>(dot - name) : length, stem, 8);
    if (dot) convert(dot + 1, strlen(dot + 1), ext, 3);
    if (reserved(stem)) {
        const size_t n = strlen(stem);
        memmove(stem + 1, stem, n < 7 ? n + 1 : 7);
        stem[0] = '_'; stem[8] = 0;
    }
    if (ext[0]) snprintf(output, 13, "%s.%s", stem, ext);
    else snprintf(output, 13, "%s", stem);
    return true;
}

bool ft_name_collision_candidate(const char *base, unsigned index, char output[13])
{
    if (!base || !output || index > 99) return false;
    char normalized[13] = {};
    if (!ft_name_normalize(base, normalized) || strcmp(base, normalized)) return false;
    if (!index) { memcpy(output, normalized, sizeof(normalized)); return true; }
    const char *dot = strchr(normalized, '.');
    size_t n = dot ? static_cast<size_t>(dot - normalized) : strlen(normalized);
    if (n > 6) n = 6;
    snprintf(output, 13, "%.*s%02u%s", static_cast<int>(n), normalized, index, dot ? dot : "");
    return true;
}

bool ft_name_equal_ascii_case(const char *a, const char *b)
{
    if (!a || !b) return false;
    while (*a && *b) if (upper(static_cast<unsigned char>(*a++)) != upper(static_cast<unsigned char>(*b++))) return false;
    return *a == *b;
}

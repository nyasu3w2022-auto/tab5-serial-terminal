#pragma once
// SPDX-License-Identifier: MIT
#include <stddef.h>
// Input must have a NUL within capacity (max 127 bytes). Strict UTF-8,
// basename-only validation is performed BEFORE shortening.
bool ft_name_validate_basename(const char *name, size_t capacity = 128);
bool ft_name_normalize(const char *remote_name, char output[13], size_t capacity = 128);
// index 0: base; 1..99: first max6 stem chars plus 01..99; keeps extension.
bool ft_name_collision_candidate(const char *normalized, unsigned index, char output[13]);
bool ft_name_equal_ascii_case(const char *a, const char *b);

// SPDX-License-Identifier: MIT
#include "main/file_transfer_names.h"
#include <cassert>
#include <cstdio>
#include <cstring>

static void name(const char *input, const char *expected)
{
    char out[13] = {};
    assert(ft_name_normalize(input, out));
    if (strcmp(out, expected)) fprintf(stderr, "%s -> %s expected %s\n", input, out, expected);
    assert(!strcmp(out, expected));
}
int main()
{
    name("ABCDEFGHIJK.JPEG", "ABCDEFGH.JPE");
    name("firmware_2026.bin", "FIRMWARE.BIN");
    name("a.bin", "A.BIN");
    name("FILE.TAR.GZ", "FILE_TAR.GZ");
    name(".hidden", "_HIDDEN");
    name(".x.txt", "_X.TXT");
    name("abc.", "ABC");
    name("file", "FILE");
    name("a b-_.x y", "A_B-_.X_Y");
    name("日本語資料.bin", "_____.BIN");
    name("a😀b𐀀.txt", "A_B_.TXT");
    name("CON.txt", "_CON.TXT"); name("prn", "_PRN");
    name("AUX", "_AUX"); name("nul.ext", "_NUL.EXT");
    name("COM1", "_COM1"); name("lpt9.a", "_LPT9.A");
    name("com0", "COM0"); name("lpt10", "LPT10");
    for (unsigned i = 1; i <= 9; ++i) {
        char input[10], expected[13];
        snprintf(input, sizeof(input), "COM%u.bin", i);
        snprintf(expected, sizeof(expected), "_COM%u.BIN", i); name(input, expected);
        snprintf(input, sizeof(input), "LPT%u", i);
        snprintf(expected, sizeof(expected), "_LPT%u", i); name(input, expected);
    }
    const char *bad[] = {"", ".", "..", "a/b", "a\\b", "C:FILE", "a\n", "a\x7f", "a\xc2\x80",
        "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80", "\x80", "\xe2\x82"};
    char out[13];
    for (const char *input : bad) assert(!ft_name_normalize(input, out));
    char unterminated[128]; memset(unterminated, 'a', sizeof(unterminated));
    assert(!ft_name_validate_basename(unterminated, sizeof(unterminated)));
    char hidden_bad[128] = "ABCDEFGH/unsafe";
    assert(!ft_name_normalize(hidden_bad, out)); // reject even after trim point
    char maxname[128]; memset(maxname, 'a', 127); maxname[127] = 0;
    assert(ft_name_normalize(maxname, out)); assert(!strcmp(out, "AAAAAAAA"));
    assert(!ft_name_validate_basename("abcdef", 6));
    assert(ft_name_validate_basename("abcdef", 7));
    assert(ft_name_collision_candidate("ABCDEFGH.JPE", 1, out)); assert(!strcmp(out, "ABCDEF01.JPE"));
    assert(ft_name_collision_candidate("A.BIN", 99, out)); assert(!strcmp(out, "A99.BIN"));
    assert(ft_name_collision_candidate("FILE", 3, out)); assert(!strcmp(out, "FILE03"));
    assert(ft_name_collision_candidate("_CON.TXT", 1, out)); assert(!strcmp(out, "_CON01.TXT"));
    assert(!ft_name_collision_candidate("A.BIN", 100, out));
    assert(!ft_name_collision_candidate("bad/evil", 1, out));
    assert(ft_name_equal_ascii_case("Foo.Bin", "FOO.bIN"));
    assert(!ft_name_equal_ascii_case("FOO", "FOO.BIN"));
    puts("file_transfer_names_test: PASS");
}

#ifndef TED_UTF8_H
#define TED_UTF8_H

#include <stddef.h>
#include <stdint.h>

#define UTF8_REPLACEMENT 0xFFFDu

/*
 * Decode one code point from s[0..n).
 * Returns the number of bytes consumed (>= 1) and stores the code point in *cp;
 * invalid input yields U+FFFD.
 * Returns 0 if s is a valid but truncated prefix of a sequence (need more bytes).
 */
[[nodiscard]] size_t utf8_decode(const unsigned char *s, size_t n, uint32_t *cp);

/* Encode cp into out (no NUL). Returns 1..4. Invalid code points become U+FFFD. */
size_t utf8_encode(uint32_t cp, char out[4]);

/*
 * Terminal column width of a code point:
 *   -1  control character (C0, DEL, C1): the caller decides how to show it;
 *    0  combining mark, zero-width joiner, variation selector, ...;
 *    2  East Asian wide / fullwidth, emoji with emoji presentation;
 *    1  everything else.
 * Tables are a compact approximation of Unicode 15 East Asian Width and
 * general categories Mn/Me/Cf, matching what common terminals do.
 */
[[nodiscard]] int utf8_width(uint32_t cp);

#endif

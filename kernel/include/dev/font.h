/* VoidOS — shared 8×16 bitmap glyph font
 *
 * Printable ASCII (0x20–0x7E), 8 pixels wide by 16 scanlines. The taller
 * glyph cell fixes the flat 1:1 aspect ratio of the previous 8×8 font.
 * The bitmap is derived from DejaVu Sans Mono Book; see
 * kernel/lib/font-license.txt and tools/gen_font.py.
 */
#ifndef VOID_FONT_H
#define VOID_FONT_H 1

#include <stdint.h>

#define FONT_W 8
#define FONT_H 16
#define FONT_CHAR_COUNT 95
#define FONT_FIRST 0x20
#define FONT_LAST 0x7E

/* Row-major byte mask per glyph row, MSB=left pixel. */
const uint8_t *font8x16_get(uint8_t uc);

#endif /* VOID_FONT_H */

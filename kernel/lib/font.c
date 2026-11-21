/* VoidOS — single definition of the shared 8×16 glyph table. */
#include <dev/font.h>
#include <void/types.h>

#include "font8x16.inc"

const uint8_t *font8x16_get(uint8_t uc) {
    if (uc < 0x20 || uc > 0x7E) uc = '?';
    return &font8x16[(uc - 0x20) * FONT_H];
}

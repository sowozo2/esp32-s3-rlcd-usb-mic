#pragma once
/* ST7305 400x300 1bpp reflective LCD driver (C port of Waveshare DisplayPort).
 *
 * Pins (Waveshare ESP32-S3-RLCD-4.2, landscape 400x300):
 *   MOSI=12  SCK=11  DC=5  CS=40  RST=41   (SPI3_HOST @ 10MHz)
 * No conflict with audio (I2S 9/10/16/45, I2C 13/14) or native USB (19/20).
 *
 * Framebuffer is 400*300/8 = 15000 bytes, kept in internal SRAM (no PSRAM,
 * no LVGL). Pixel packing is the ST7305 "2-col x 4-row block" landscape layout,
 * NOT a plain row-major bitmap -- use st7305_set_pixel() / the draw helpers.
 *
 * Color convention: 1 = white (bit set), 0 = black (bit clear).
 * The UI design is black background with white foreground elements.
 */
#include <stdint.h>
#include "esp_err.h"

#define ST7305_WIDTH    400
#define ST7305_HEIGHT   300
#define ST7305_FB_SIZE  (ST7305_WIDTH * ST7305_HEIGHT / 8)   /* 15000 */

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize SPI + panel and run the ST7305 init sequence.
 * Returns ESP_OK on success, or an error (does NOT abort, so a display
 * failure can never take down the audio path). */
esp_err_t st7305_init(void);

/* Fill the whole framebuffer with a color (0=black, 1=white). */
void      st7305_clear(uint8_t color);

/* Set one pixel (bounds-checked). color: 0=black, 1=white. */
void      st7305_set_pixel(int x, int y, uint8_t color);

/* Raw framebuffer access for fast batch drawing. */
uint8_t  *st7305_fb(void);

/* Push the framebuffer to the panel. Returns ESP_OK on success. */
esp_err_t st7305_flush(void);

#ifdef __cplusplus
}
#endif

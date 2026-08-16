#pragma once
/* Screen UI for the ESP32-S3-RLCD-4.2 USB microphone (400x300 1bpp ST7305).
 *
 * Layout (black background, white foreground):
 *   - Left   : vinyl disc that spins while recording
 *   - Right  : dot-matrix grid. A blob of black dots shows live voice:
 *              its SIZE tracks overall volume, its HORIZONTAL OFFSET tracks
 *              L/R direction (which mic is louder).
 *   - Below  : ON/OFF indicator
 *   - Bottom : live waveform bar
 *   - Footer : "MICROPHONE RECORDING"
 */
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Initialize UI state (does NOT touch the panel; call st7305_init() first). */
void ui_init(void);

/* Mic on/off state (drives disc spin + ON/OFF indicator). */
void ui_set_mic_on(bool on);
bool ui_get_mic_on(void);

/* Feed left/right channel peak levels (0..32767) for the dot-matrix grid.
 * Called from the capture path. left/right drive volume + direction. */
void ui_push_lr(int left, int right);

/* Render one frame into the framebuffer. Returns true if the framebuffer
 * changed (caller should then st7305_flush()). Cheap enough to call in a
 * loop; internally rate-limits the spin animation. */
bool ui_render_frame(void);

#ifdef __cplusplus
}
#endif

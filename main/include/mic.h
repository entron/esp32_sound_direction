#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct mic_config_s {
    int bclk_gpio;       // Shared BCLK pin
    int ws_gpio;         // Shared WS/LRCLK pin
    int sd_gpio;         // Shared SD pin for the stereo microphone pair
    uint32_t sample_rate_hz; // e.g., 48000
} mic_config_t;

/** Initialize one stereo I2S RX channel for a left/right INMP441 pair sharing one SD line. */
esp_err_t mic_init(const mic_config_t *cfg);

/**
 * Read up to max_frames stereo frames from both microphones.
 * Converts 32-bit I2S slots to signed 16-bit PCM.
 * Returns the number of frames produced in each output buffer, or 0 on error.
 */
size_t mic_read_pair(int16_t *left_out, int16_t *right_out, size_t max_frames);

/** Disable and delete I2S channels. Safe to call multiple times. */
void mic_deinit(void);

#ifdef __cplusplus
}
#endif

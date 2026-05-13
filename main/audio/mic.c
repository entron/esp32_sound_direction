#include "freertos/FreeRTOS.h"
#include "esp_check.h"
#include "esp_log.h"
#include "driver/i2s_common.h"
#include "driver/i2s_std.h"

#include "mic.h"

#define TAG "MIC"

// Internal I2S channel handle for synchronized stereo capture.
static i2s_chan_handle_t s_i2s_rx = NULL;

// To avoid large VLAs on the stack, cap per-call read size.
// Caller may pass larger values; we clamp to this limit.
#define MIC_INTERNAL_MAX_FRAMES 1024

static esp_err_t setup_i2s_rx_channel(int bclk_gpio,
                                      int ws_gpio,
                                      int din_gpio,
                                      uint32_t sample_rate_hz,
                                      i2s_chan_handle_t *out)
{
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    // A few medium DMA buffers keep capture continuous without pushing latency too high.
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 256;
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, NULL, out), TAG, "new_channel");

    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(sample_rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = bclk_gpio,
            .ws   = ws_gpio,
            .dout = I2S_GPIO_UNUSED,
            .din  = din_gpio,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv   = false,
            },
        },
    };
    // Keep both slot width and mask explicit so the driver captures a full 32-bit stereo frame
    // from the shared SD line even though the caller ultimately consumes 16-bit PCM samples.
    std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH;

    ESP_RETURN_ON_ERROR(i2s_channel_init_std_mode(*out, &std), TAG, "init_std");
    ESP_RETURN_ON_ERROR(i2s_channel_enable(*out), TAG, "enable");
    return ESP_OK;
}

esp_err_t mic_init(const mic_config_t *cfg)
{
    ESP_RETURN_ON_FALSE(cfg != NULL, ESP_ERR_INVALID_ARG, TAG, "cfg null");

    return setup_i2s_rx_channel(cfg->bclk_gpio, cfg->ws_gpio, cfg->sd_gpio, cfg->sample_rate_hz, &s_i2s_rx);
}

size_t mic_read_pair(int16_t *left_out, int16_t *right_out, size_t max_frames)
{
    if (!left_out || !right_out || !s_i2s_rx) return 0;
    size_t frames_req = max_frames;
    if (frames_req > MIC_INTERNAL_MAX_FRAMES) frames_req = MIC_INTERNAL_MAX_FRAMES;

    // The driver returns interleaved stereo samples as 32-bit words: L, R, L, R, ...
    static int32_t tmp_stereo[MIC_INTERNAL_MAX_FRAMES * 2];

    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(s_i2s_rx, (void *)tmp_stereo,
                                     frames_req * 2 * sizeof(int32_t), &bytes_read, portMAX_DELAY);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "i2s read err=%d", err);
        return 0;
    }

    size_t frames = bytes_read / (2 * sizeof(int32_t));
    for (size_t i = 0; i < frames; ++i) {
        // ESP-IDF delivers 32-bit slots here. INMP441 sample data is effectively carried in the
        // upper bits, so shifting by 16 keeps the top 16 bits as signed PCM output. This is a
        // compact form of "align 24-bit sample, then trim to 16-bit"; if later processing needs
        // full 24-bit precision, preserve an intermediate 24-bit-aligned value instead.
        left_out[i] = (int16_t)(tmp_stereo[(i * 2) + 0] >> 16);
        right_out[i] = (int16_t)(tmp_stereo[(i * 2) + 1] >> 16);
    }

    return frames;
}

void mic_deinit(void)
{
    if (s_i2s_rx) {
        i2s_channel_disable(s_i2s_rx);
        i2s_del_channel(s_i2s_rx);
        s_i2s_rx = NULL;
    }
}

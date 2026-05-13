// Simple INMP441 I2S microphone test for ESP32 (native ESP-IDF)
// Shared clocks: WS/LRCLK -> GPIO 32, SCK/BCLK -> GPIO 33
// Shared mic SD/DOUT -> GPIO 19
// Mic #1 L/R tied to GND -> LEFT; Mic #2 L/R tied to 3.3V -> RIGHT

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <inttypes.h>
#include <math.h>
#include "esp_log.h"
#include "esp_err.h"
#include "esp_idf_version.h"
#include "esp_system.h"
#include "driver/gpio.h"
#include "freertos/idf_additions.h"
#include "mic.h"
#include "net_logger.h"

#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
#error "This project requires ESP-IDF v6.0 or newer."
#endif

#define TAG "INMP441_DEMO"

// I2S pin mapping
// Shared clocks for both microphones
#define I2S_BCLK_PIN 33
#define I2S_WS_PIN   32   // LRCLK
#define I2S_SD_PIN   19   // Shared DOUT from both microphones

// Onboard LED (GPIO 2 on most ESP32 DevKit boards)
#define LED_GPIO 2

// Audio configuration
#define SAMPLE_RATE_HZ      16000

// RMS window (about 100 ms worth of samples)
#define RMS_WINDOW_SAMPLES  (SAMPLE_RATE_HZ / 10)

// I2S read batch size (frames per read)
#define SAMPLES_PER_READ 512

// Two-mic direction experiment configuration.
#define MIC_DISTANCE_M 0.141f
#define SPEED_OF_SOUND_MPS 343.0f
enum {
    MIC_DISTANCE_MM = 141,
    SPEED_OF_SOUND_MMPS = 343000,
    // Keep this signed: the correlation loops sweep from -lag to +lag.
    CORR_MAX_LAG_SAMPLES = ((MIC_DISTANCE_MM * SAMPLE_RATE_HZ) + SPEED_OF_SOUND_MMPS - 1) / SPEED_OF_SOUND_MMPS,
};
#define METRIC_WINDOW_MAX_SAMPLES (RMS_WINDOW_SAMPLES + SAMPLES_PER_READ)
#define RAD_TO_DEG 57.2957795f

static const char *CSV_HEADER =
    "dBSPL1,dBSPL2,level_diff_db,corr_peak,delay_samples,delay_samples_frac,delay_us,angle_deg,"
    "delay_confidence,load_core0,load_core1,min_free_heap";

typedef struct direction_metrics_s {
    float corr_peak;
    int delay_samples;
    float delay_samples_frac;
    float delay_us;
    float angle_deg;
    float delay_confidence;
} direction_metrics_t;

typedef struct system_metrics_s {
    uint32_t load_core0;
    uint32_t load_core1;
    uint32_t min_free_heap;
} system_metrics_t;

static void led_init(void) {
    gpio_config_t io_conf = {
        .pin_bit_mask = 1ULL << LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    gpio_config(&io_conf);
    gpio_set_level(LED_GPIO, 0);
}

// I2S details are encapsulated in audio/mic.c

static inline float dbfs_from_rms(float rms, float full_scale)
{
    if (rms <= 1.0f) return -120.0f;
    float norm = rms / full_scale;
    return 20.0f * log10f(norm);
}

static inline float dbspl_from_dbfs(float dbfs)
{
    return 94.0f + (dbfs + 26.0f);
}

static inline float clamp_float(float value, float min_value, float max_value)
{
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return value;
}

// Compute zero-mean normalized cross-correlation for one candidate lag.
// Positive lag shifts the right channel later; negative lag shifts the left.
static float normalized_corr_at_lag(const int16_t *left, const int16_t *right, size_t count, int lag)
{
    size_t offset_l = 0;
    size_t offset_r = 0;
    size_t pairs = count;

    if (lag > 0) {
        offset_r = (size_t)lag;
        pairs -= offset_r;
    } else if (lag < 0) {
        offset_l = (size_t)(-lag);
        pairs -= offset_l;
    }

    if (pairs < 2) {
        return 0.0f;
    }

    float sum_l = 0.0f;
    float sum_r = 0.0f;
    for (size_t i = 0; i < pairs; ++i) {
        sum_l += (float)left[offset_l + i];
        sum_r += (float)right[offset_r + i];
    }

    float mean_l = sum_l / (float)pairs;
    float mean_r = sum_r / (float)pairs;
    float cross = 0.0f;
    float energy_l = 0.0f;
    float energy_r = 0.0f;

    // Remove DC offset from the compared windows before measuring similarity.
    for (size_t i = 0; i < pairs; ++i) {
        float l = (float)left[offset_l + i] - mean_l;
        float r = (float)right[offset_r + i] - mean_r;
        cross += l * r;
        energy_l += l * l;
        energy_r += r * r;
    }

    float denom = sqrtf(energy_l * energy_r);
    if (denom <= 1.0f) {
        return 0.0f;
    }

    return cross / denom;
}

// Search the plausible lag range, refine the winning peak, and map the
// resulting time difference of arrival into a rough angle estimate.
static direction_metrics_t estimate_direction_metrics(const int16_t *left, const int16_t *right, size_t count)
{
    float corr_values[(CORR_MAX_LAG_SAMPLES * 2) + 1];
    float best_corr = -2.0f;
    int best_lag = 0;

    // Sweep the lag window and keep the strongest discrete correlation peak.
    for (int lag = -CORR_MAX_LAG_SAMPLES; lag <= CORR_MAX_LAG_SAMPLES; ++lag) {
        float corr = normalized_corr_at_lag(left, right, count, lag);
        corr_values[lag + CORR_MAX_LAG_SAMPLES] = corr;
        if (corr > best_corr) {
            best_corr = corr;
            best_lag = lag;
        }
    }

    // Compare against the best separated peak to gauge how ambiguous the match is.
    float second_corr = -2.0f;
    for (int lag = -CORR_MAX_LAG_SAMPLES; lag <= CORR_MAX_LAG_SAMPLES; ++lag) {
        if (abs(lag - best_lag) <= 1) {
            continue;
        }
        float corr = corr_values[lag + CORR_MAX_LAG_SAMPLES];
        if (corr > second_corr) {
            second_corr = corr;
        }
    }

    float delay_samples_frac = (float)best_lag;
    if (best_lag > -CORR_MAX_LAG_SAMPLES && best_lag < CORR_MAX_LAG_SAMPLES) {
        // Parabolic interpolation gives a sub-sample estimate around the peak.
        float corr_prev = corr_values[best_lag - 1 + CORR_MAX_LAG_SAMPLES];
        float corr_next = corr_values[best_lag + 1 + CORR_MAX_LAG_SAMPLES];
        float denom = corr_prev - (2.0f * best_corr) + corr_next;
        if (fabsf(denom) > 0.000001f) {
            float offset = 0.5f * (corr_prev - corr_next) / denom;
            delay_samples_frac += clamp_float(offset, -1.0f, 1.0f);
        }
    }

    float delay_seconds = delay_samples_frac / (float)SAMPLE_RATE_HZ;
    float sin_arg = (delay_seconds * SPEED_OF_SOUND_MPS) / MIC_DISTANCE_M;
    float angle_deg = asinf(clamp_float(sin_arg, -1.0f, 1.0f)) * RAD_TO_DEG;

    direction_metrics_t metrics = {
        .corr_peak = best_corr,
        .delay_samples = best_lag,
        .delay_samples_frac = delay_samples_frac,
        .delay_us = delay_seconds * 1000000.0f,
        .angle_deg = angle_deg,
        .delay_confidence = (second_corr > 0.001f) ? (best_corr / second_corr) : 0.0f,
    };
    return metrics;
}

static void publish_csv_line(const char *line)
{
    if (!line) {
        return;
    }

    puts(line);
    net_logger_send_metrics_csv(line);
}

static system_metrics_t collect_system_metrics(void)
{
    uint32_t idle_core0 = (uint32_t)ulTaskGetIdleRunTimePercentForCore(0);
    uint32_t idle_core1 = (uint32_t)ulTaskGetIdleRunTimePercentForCore(1);

    system_metrics_t metrics = {
        .load_core0 = 100U - ((idle_core0 <= 100U) ? idle_core0 : 100U),
        .load_core1 = 100U - ((idle_core1 <= 100U) ? idle_core1 : 100U),
        .min_free_heap = (uint32_t)esp_get_minimum_free_heap_size(),
    };
    return metrics;
}

static void publish_csv_metrics(const int16_t *mic1_window, const int16_t *mic2_window, size_t count,
                                float sum_squares1, float sum_squares2, float full_scale,
                                float led_threshold_dbspl)
{
    float rms1 = sqrtf(sum_squares1 / (float)count);
    float rms2 = sqrtf(sum_squares2 / (float)count);
    float dbfs1 = dbfs_from_rms(rms1, full_scale);
    float dbfs2 = dbfs_from_rms(rms2, full_scale);
    float dbspl1 = dbspl_from_dbfs(dbfs1);
    float dbspl2 = dbspl_from_dbfs(dbfs2);
    float level_diff_db = dbspl1 - dbspl2;

    // Treat louder windows as direction-worthy; otherwise output only levels.
    float dbspl_max = (dbspl1 > dbspl2) ? dbspl1 : dbspl2;
    bool direction_active = dbspl_max > led_threshold_dbspl;
    system_metrics_t system = collect_system_metrics();
    gpio_set_level(LED_GPIO, direction_active ? 1 : 0);
    char csv_line[224];
    int n = 0;

    if (direction_active) {
        // Estimate delay/angle only when the signal is strong enough to be useful.
        direction_metrics_t direction = estimate_direction_metrics(mic1_window, mic2_window, count);
        n = snprintf(csv_line, sizeof(csv_line),
                     "%.1f,%.1f,%.1f,%.3f,%d,%.2f,%.1f,%.1f,%.2f,%" PRIu32 ",%" PRIu32 ",%" PRIu32,
                     dbspl1, dbspl2, level_diff_db, direction.corr_peak, direction.delay_samples,
                     direction.delay_samples_frac, direction.delay_us, direction.angle_deg,
                     direction.delay_confidence, system.load_core0, system.load_core1, system.min_free_heap);
    } else {
        n = snprintf(csv_line, sizeof(csv_line), "%.1f,%.1f,%.1f,nan,nan,nan,nan,nan,nan,%" PRIu32 ",%" PRIu32
                     ",%" PRIu32, dbspl1, dbspl2, level_diff_db, system.load_core0, system.load_core1,
                     system.min_free_heap);
    }

    if (n > 0) {
        publish_csv_line(csv_line);
    }
}

void app_main(void) {
    led_init();

    // Drop TAG info logs so CSV stream remains text-only unless errors occur.
    esp_log_level_set(TAG, ESP_LOG_ERROR);
    esp_log_level_set("net", ESP_LOG_ERROR);
    esp_log_level_set("wifi", ESP_LOG_ERROR);

    mic_config_t micfg = {
        .bclk_gpio = I2S_BCLK_PIN,
        .ws_gpio = I2S_WS_PIN,
        .sd_gpio = I2S_SD_PIN,
        .sample_rate_hz = SAMPLE_RATE_HZ,
    };
    if (mic_init(&micfg) != ESP_OK) {
        ESP_LOGE(TAG, "Mic/I2S init failed");
        return;
    }

    ESP_LOGI(TAG, "Started. Reading two mics at %d Hz (L+R).", SAMPLE_RATE_HZ);
    ESP_LOGI(TAG, "Stereo SD=%d; Mic#1 LEFT, Mic#2 RIGHT", I2S_SD_PIN);
    ESP_LOGI(TAG, "Speak or clap near the mics; LED lights on loud sounds.");

    if (net_logger_init() != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi logging disabled");
    }

    publish_csv_line(CSV_HEADER);

    // Audio frame buffers (16-bit)
    const size_t samples_per_read = SAMPLES_PER_READ; // frames per read
    static int16_t mic1_buf[SAMPLES_PER_READ];
    static int16_t mic2_buf[SAMPLES_PER_READ];
    static int16_t mic1_window[METRIC_WINDOW_MAX_SAMPLES];
    static int16_t mic2_window[METRIC_WINDOW_MAX_SAMPLES];
    // static buffers are always present; no allocation checks needed

    // RMS accumulation
    uint32_t collected = 0;
    float sum_squares1 = 0.0f, sum_squares2 = 0.0f;

    const float full_scale = 32767.0f; // 16-bit signed max
    const float led_threshold_dbspl = 60.0f; // LED turns on above this dBSPL level

    while (1) {
        // Pull the next stereo batch from I2S. If no frames arrived, try again.
        size_t frames = mic_read_pair(mic1_buf, mic2_buf, samples_per_read);
        if (frames == 0) {
            continue;
        }

        // Keep a bounded local window for RMS and direction metrics.
        size_t metric_frames = frames;
        if ((size_t)collected + metric_frames > METRIC_WINDOW_MAX_SAMPLES) {
            metric_frames = METRIC_WINDOW_MAX_SAMPLES - (size_t)collected;
        }

        // Accumulate energy for level estimates and copy samples into the
        // analysis window used later for correlation-based direction finding.
        for (size_t i = 0; i < metric_frames; ++i) {
            float s1 = (float)mic1_buf[i];
            float s2 = (float)mic2_buf[i];
            sum_squares1 += s1 * s1;
            sum_squares2 += s2 * s2;
            mic1_window[collected + i] = mic1_buf[i];
            mic2_window[collected + i] = mic2_buf[i];
        }
        collected += metric_frames;

        // Once roughly 100 ms of audio is buffered, publish one CSV row.
        if (collected >= RMS_WINDOW_SAMPLES) {
            publish_csv_metrics(mic1_window, mic2_window, collected, sum_squares1, sum_squares2, full_scale,
                                led_threshold_dbspl);

            // Start a fresh analysis window for the next CSV interval.
            collected = 0;
            sum_squares1 = sum_squares2 = 0.0f;
        }
    }

    net_logger_deinit();
}

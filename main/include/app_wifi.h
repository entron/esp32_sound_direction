#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Initialize Wi-Fi in station mode and block until an IP address is acquired.
 *
 * @param ssid     Null-terminated SSID string.
 * @param password Null-terminated password string.
 * @return ESP_OK on success, error code otherwise.
 */
esp_err_t app_wifi_init_and_connect(const char *ssid, const char *password);

#ifdef __cplusplus
}
#endif

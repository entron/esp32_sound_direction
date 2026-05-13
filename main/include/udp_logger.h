#pragma once

#include <stdint.h>
#include "esp_err.h"

// Simple UDP log sink for ESP-IDF.
// Usage:
//   1) Call udp_logger_init("<PC_IP>", <port>) after Wi-Fi connects
//   2) Logs emitted via ESP_LOGx will be sent as UDP datagrams
//   3) Call udp_logger_deinit() to restore previous logger and free socket

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t udp_logger_init(const char *ip, uint16_t port);
void udp_logger_deinit(void);

#ifdef __cplusplus
}
#endif


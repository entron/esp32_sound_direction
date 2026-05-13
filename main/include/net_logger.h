#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Initialize optional Wi-Fi UDP log/metrics forwarding and network diagnostics. */
esp_err_t net_logger_init(void);

/** Best-effort send of one CSV metrics line over the optional Wi-Fi metrics port. */
void net_logger_send_metrics_csv(const char *line);

/** Stop optional Wi-Fi log/metrics resources. */
void net_logger_deinit(void);

#ifdef __cplusplus
}
#endif

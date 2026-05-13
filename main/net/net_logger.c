#include "net_logger.h"

#include <stdbool.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lwip/inet.h"

#ifndef ENABLE_WIFI_LOGGING
#define ENABLE_WIFI_LOGGING 0
#endif

#ifndef UDP_LOG_PORT
#define UDP_LOG_PORT 30500
#endif

#ifndef UDP_METRICS_PORT
#define UDP_METRICS_PORT 30501
#endif

#if ENABLE_WIFI_LOGGING

#include "app_wifi.h"
#include "esp_wifi.h"
#include "udp_logger.h"

static const char *TAG = "net_logger";
static bool s_logger_ready;
static TaskHandle_t s_metrics_task;
static int s_metrics_sock = -1;
static struct sockaddr_in s_metrics_dest;
static bool s_metrics_ready;

#if defined(__has_include)
#  if __has_include("secrets.h")
#    include "secrets.h"
#  endif
#endif

#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_WIFI_SSID"
#endif

#ifndef WIFI_PASSWORD
#define WIFI_PASSWORD "YOUR_WIFI_PASSWORD"
#endif

#ifndef UDP_DEST_IP
#define UDP_DEST_IP "192.168.1.123"
#endif

static void net_metrics_task(void *arg)
{
    (void)arg;

    const TickType_t period = pdMS_TO_TICKS(2000);

    for (;;) {
        wifi_ap_record_t ap = { 0 };
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            ESP_LOGI("net", "RSSI=%d dBm ch=%u", ap.rssi, ap.primary);
        }

        vTaskDelay(period);
    }
}

static bool wifi_ssid_is_placeholder(void)
{
    return strlen(WIFI_SSID) < 2 ||
           strcmp(WIFI_SSID, "YOUR_SSID") == 0 ||
           strcmp(WIFI_SSID, "YOUR_WIFI_SSID") == 0;
}

static esp_err_t metrics_socket_init(const char *ip, uint16_t port)
{
    if (!ip || port == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(&s_metrics_dest, 0, sizeof(s_metrics_dest));
    s_metrics_dest.sin_family = AF_INET;
    s_metrics_dest.sin_port = htons(port);
    s_metrics_dest.sin_addr.s_addr = inet_addr(ip);
    if (s_metrics_dest.sin_addr.s_addr == INADDR_NONE) {
        return ESP_ERR_INVALID_ARG;
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        return ESP_FAIL;
    }

    struct timeval to = { .tv_sec = 0, .tv_usec = 5000 };
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));

    // Best-effort QoS hint for metrics traffic; some APs may ignore DSCP/WMM.
    int tos = 0x48;
    (void)setsockopt(sock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));

    s_metrics_sock = sock;
    s_metrics_ready = true;
    return ESP_OK;
}

#endif

esp_err_t net_logger_init(void)
{
#if !ENABLE_WIFI_LOGGING
    return ESP_OK;
#else
    if (wifi_ssid_is_placeholder()) {
        ESP_LOGW(TAG, "Wi-Fi logging enabled but WIFI_SSID is not set");
    }

    esp_err_t err = app_wifi_init_and_connect(WIFI_SSID, WIFI_PASSWORD);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Wi-Fi init/connect failed; logging disabled");
        return err;
    }

    if (udp_logger_init(UDP_DEST_IP, UDP_LOG_PORT) != ESP_OK) {
        ESP_LOGW(TAG, "UDP logger init failed; continuing without Wi-Fi log sink");
    } else {
        s_logger_ready = true;
    }

    if (metrics_socket_init(UDP_DEST_IP, UDP_METRICS_PORT) != ESP_OK) {
        ESP_LOGW(TAG, "UDP metrics init failed; continuing without Wi-Fi monitor stream");
    }

    int8_t p_quarter_dbm = 0;
    if (esp_wifi_get_max_tx_power(&p_quarter_dbm) == ESP_OK) {
        ESP_LOGI("net", "Initial TX power limit=%.1f dBm", p_quarter_dbm / 4.0f);
    }

    if (!s_metrics_task) {
        BaseType_t task_ok = xTaskCreate(net_metrics_task, "net_metrics", 3072, NULL,
                                         tskIDLE_PRIORITY + 1, &s_metrics_task);
        if (task_ok != pdPASS) {
            s_metrics_task = NULL;
            ESP_LOGW(TAG, "Failed to start network metrics task");
        }
    }

    return ESP_OK;
#endif
}

void net_logger_send_metrics_csv(const char *line)
{
#if ENABLE_WIFI_LOGGING
    if (!s_metrics_ready || !line) {
        return;
    }

    size_t len = strlen(line);
    if (len == 0) {
        return;
    }

    (void)sendto(s_metrics_sock, line, len, 0, (struct sockaddr *)&s_metrics_dest, sizeof(s_metrics_dest));
#else
    (void)line;
#endif
}

void net_logger_deinit(void)
{
#if ENABLE_WIFI_LOGGING
    if (s_metrics_task) {
        vTaskDelete(s_metrics_task);
        s_metrics_task = NULL;
    }

    if (s_logger_ready) {
        udp_logger_deinit();
        s_logger_ready = false;
    }

    if (s_metrics_sock >= 0) {
        close(s_metrics_sock);
        s_metrics_sock = -1;
    }
    s_metrics_ready = false;
#endif
}

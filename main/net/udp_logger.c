#include "udp_logger.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "lwip/inet.h"
#include <sys/socket.h>
#include <sys/time.h>

// Keep payload modest to avoid large allocations and fragmentation
#ifndef UDP_LOGGER_BUF_SIZE
#define UDP_LOGGER_BUF_SIZE 384
#endif

static int s_sock = -1;
static struct sockaddr_in s_dest;
static bool s_enabled = false;
static vprintf_like_t s_prev_vprintf = NULL;

static int udp_logger_vprintf(const char *fmt, va_list ap)
{
    if (!s_enabled) {
        // Should not happen; fall back
        if (s_prev_vprintf) {
            return s_prev_vprintf(fmt, ap);
        }
        return 0;
    }

    char buf[UDP_LOGGER_BUF_SIZE];
    // vsnprintf consumes va_list; make a copy so we can forward to previous
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);

    // Best-effort UDP send; ignore errors
    if (s_sock >= 0) {
        (void)sendto(s_sock, buf, (n > 0 && (size_t)n < sizeof(buf)) ? (size_t)n : strnlen(buf, sizeof(buf)),
                     0, (struct sockaddr *)&s_dest, sizeof(s_dest));
    }

    int ret = 0;
    if (s_prev_vprintf) {
        ret = s_prev_vprintf(fmt, ap_copy);
    }
    va_end(ap_copy);
    return ret;
}

esp_err_t udp_logger_init(const char *ip, uint16_t port)
{
    if (!ip || port == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_enabled) {
        return ESP_OK;
    }

    memset(&s_dest, 0, sizeof(s_dest));
    s_dest.sin_family = AF_INET;
    s_dest.sin_port = htons(port);
    s_dest.sin_addr.s_addr = inet_addr(ip);
    if (s_dest.sin_addr.s_addr == INADDR_NONE) {
        return ESP_ERR_INVALID_ARG;
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (sock < 0) {
        return ESP_FAIL;
    }

    // Keep sends non-blocking-ish with a short timeout
    struct timeval to = { .tv_sec = 0, .tv_usec = 5000 };
    (void)setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &to, sizeof(to));

    // Best-effort QoS hint for log traffic (Assured Forwarding AF21: DSCP 18 -> TOS 0x48)
    int tos = 0x48;
    (void)setsockopt(sock, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));

    s_sock = sock;
    s_prev_vprintf = esp_log_set_vprintf(udp_logger_vprintf);
    s_enabled = true;
    return ESP_OK;
}

void udp_logger_deinit(void)
{
    if (!s_enabled) return;

    (void)esp_log_set_vprintf(s_prev_vprintf);
    s_prev_vprintf = NULL;
    s_enabled = false;

    if (s_sock >= 0) {
        close(s_sock);
        s_sock = -1;
    }
}

idf_component_register(
    SRCS
        "main.c"
        "audio/mic.c"
        "net/app_wifi.c"
        "net/net_logger.c"
        "net/udp_logger.c"
    INCLUDE_DIRS "include"
    REQUIRES
        esp_driver_gpio
        esp_driver_i2s
        esp_event
        esp_netif
        esp_wifi
        freertos
        lwip
        nvs_flash
)

option(ENABLE_WIFI_LOGGING "Enable Wi-Fi UDP log and metrics forwarding" OFF)
set(UDP_LOG_PORT "" CACHE STRING "Override UDP log port")
set(UDP_METRICS_PORT "" CACHE STRING "Override UDP metrics port")

if(ENABLE_WIFI_LOGGING)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ENABLE_WIFI_LOGGING=1)
endif()

if(NOT "${UDP_LOG_PORT}" STREQUAL "")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE UDP_LOG_PORT=${UDP_LOG_PORT})
endif()

if(NOT "${UDP_METRICS_PORT}" STREQUAL "")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE UDP_METRICS_PORT=${UDP_METRICS_PORT})
endif()

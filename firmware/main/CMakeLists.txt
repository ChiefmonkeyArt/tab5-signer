idf_component_register(
    SRCS app_main.cpp nvs_storage.cpp wifi.cpp camera.cpp audio.cpp ota.cpp vpn.cpp flash_guard.cpp
    INCLUDE_DIRS .
    REQUIRES t5core t5ui m5stack_tab5 nvs_flash esp_wifi esp_netif esp_event mbedtls esp_timer efuse esp_hw_support esp_video esp_driver_ppa esp_codec_dev app_update esp_wireguard lwip pthread)

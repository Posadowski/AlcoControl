idf_component_register(
    SRCS "src/ota_manager.cpp"
    INCLUDE_DIRS "include"
    REQUIRES app_core esp_wifi esp_event esp_netif nvs_flash esp_http_client esp_https_ota
             app_update esp_app_format esp_system mbedtls freertos
)

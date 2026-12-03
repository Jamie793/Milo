idf_component_register(
    SRCS "ble_config.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES log freertos bt esp_wifi esp_netif esp_event esp_timer esp_hw_support esp_app_format config_store
)

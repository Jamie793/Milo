idf_component_register(
    SRCS "astrbot.cpp" "astrbot_protocol.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES log freertos esp_timer esp_websocket_client mbedtls
)

idf_component_register(
    SRCS "stt.cpp" "stt_protocol.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_http_client mbedtls log
)

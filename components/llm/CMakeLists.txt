idf_component_register(
    SRCS "llm.cpp" "llm_protocol.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_http_client mbedtls log
)

idf_component_register(
    SRCS "config_store.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES log nvs_flash esp_hw_support
)

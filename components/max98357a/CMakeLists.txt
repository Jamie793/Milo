idf_component_register(
    SRCS "max98357a.cpp"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_i2s esp_driver_gpio
    PRIV_REQUIRES log
)

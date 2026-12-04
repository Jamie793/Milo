add_library(milo_hal STATIC
    hal_gpio.cpp
    hal_i2c.cpp
    hal_i2s.cpp
    hal_i80.cpp
    hal_log.cpp
    hal_pwm.cpp
)

target_include_directories(milo_hal
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}/include"
)

target_link_libraries(milo_hal
    PRIVATE
        idf::esp_driver_gpio
        idf::esp_driver_i2c
        idf::esp_driver_i2s
        idf::esp_driver_ledc
        idf::esp_lcd
        idf::log
)

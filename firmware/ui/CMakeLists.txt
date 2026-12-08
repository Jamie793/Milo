add_library(milo_ui STATIC
    assets/milo_font_12.cpp
    assets/milo_font_14.cpp
    assets/milo_font_18.cpp
    assets/milo_logo.cpp
    core/device/device_service.cpp
    widgets/page_chrome.cpp
    widgets/section_card.cpp
    widgets/secret_field.cpp
    widgets/status_banner.cpp
    features/home/home_view_model.cpp
    features/home/home_page.cpp
    features/config/config_view_model.cpp
    features/config/config_page.cpp
    milo_ui.cpp
)

target_include_directories(milo_ui
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}/include"
    PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
)

target_link_libraries(milo_ui
    PUBLIC
        milo_bsp
    PRIVATE
        idf::config_store
        idf::esp_app_format
        idf::esp_event
        idf::esp_netif
        idf::esp_system
        idf::esp_wifi
        idf::freertos
        idf::espressif__cjson
        idf::log
)

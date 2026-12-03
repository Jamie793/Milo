add_library(milo_bsp STATIC
    bsp_button.cpp
    bsp_mic.cpp
    bsp_speaker.cpp
)

target_include_directories(milo_bsp
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}/include"
)

target_link_libraries(milo_bsp
    PRIVATE
        milo_hal
)

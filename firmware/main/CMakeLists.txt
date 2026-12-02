idf_component_register(
    SRCS
        "main.cpp"
        "voice_assistant.cpp"
    INCLUDE_DIRS
        "."
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../hal" "${CMAKE_CURRENT_BINARY_DIR}/hal")
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../bsp" "${CMAKE_CURRENT_BINARY_DIR}/bsp")

    target_link_libraries(${COMPONENT_LIB} PRIVATE milo_bsp)
endif()

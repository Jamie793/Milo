cmake_minimum_required(VERSION 3.20)

if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(milo_app VERSION 0.1.0 LANGUAGES NONE)

# CI 防逆向开关：默认 OFF，发行版完全不编译 src/features/factory/ 且不定义 MILO_FACTORY_MODE
option(MILO_ENABLE_FACTORY_MODE "Build hidden factory provisioning UI & commands" OFF)
option(MILO_BUILD_TESTS "Build C++ unit tests for BLE framing and device models" OFF)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    set(CMAKE_CXX_STANDARD 20)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)

    # 1. 平台无关核心库（core/ble + core/device）
    set(MILO_CORE_SOURCES
        src/core/ble/ble_framer.cpp
        src/core/ble/backends/mock_ble_backend.cpp
        src/core/device/device_model.cpp
        src/core/device/device_service.cpp
        src/core/device/device_store.cpp
    )
    if (ANDROID)
        list(APPEND MILO_CORE_SOURCES src/core/ble/backends/android_ble_backend.cpp)
    endif ()
    add_library(milo_core STATIC ${MILO_CORE_SOURCES})
    target_include_directories(milo_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if (ANDROID)
        target_link_libraries(milo_core PUBLIC log)
    endif ()
    if (MILO_ENABLE_FACTORY_MODE)
        target_compile_definitions(milo_core PUBLIC MILO_FACTORY_MODE=1)
    endif ()
endif ()

# 2. HuxerUI 跨平台 App 目标（HUXERUI_LIBRARY_GRAPH_ONLY=ON 时也必须调用 huxerui_add_app 生成库依赖图）
if (NOT MILO_BUILD_TESTS)
    set(APP_SOURCE_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/widgets/secret_field.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/features/scan/scan_page.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/features/config/config_page.cpp"
    )
    if (MILO_ENABLE_FACTORY_MODE)
        list(APPEND APP_SOURCE_FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/features/factory/factory_page.cpp")
    endif ()

    huxerui_add_app(milo_app
            SOURCES
                ${APP_SOURCE_FILES}
            RESOURCES
                resources
            RESOURCE_NAMESPACE
                app
            ${HUXERUI_APP_RESOURCE_OUTPUT_ARGUMENTS}
            BUNDLE_NAME
                "Milo"
            BUNDLE_IDENTIFIER
                "com.milo.app"
    )
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        target_link_libraries(milo_app PRIVATE milo_core)
        target_include_directories(milo_app PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
        if (MILO_ENABLE_FACTORY_MODE)
            target_compile_definitions(milo_app PRIVATE MILO_FACTORY_MODE=1)
        endif ()
    endif ()
    huxerui_configure_project_app(milo_app)
endif ()

# 3. 单元测试（CTest）
if (MILO_BUILD_TESTS AND NOT HUXERUI_LIBRARY_GRAPH_ONLY)
    enable_testing()

    add_executable(ble_framer_test tests/ble_framer_test.cpp)
    target_link_libraries(ble_framer_test PRIVATE milo_core)
    add_test(NAME ble_framer_test COMMAND ble_framer_test)

    add_executable(device_model_test tests/device_model_test.cpp)
    target_link_libraries(device_model_test PRIVATE milo_core)
    add_test(NAME device_model_test COMMAND device_model_test)
endif ()

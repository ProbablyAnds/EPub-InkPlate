cmake_minimum_required(VERSION 3.16)

if (NOT DEFINED DEVICE)
# set(DEVICE "INKPLATE_5_V2")
# set(DEVICE "INKPLATE_6")
# set(DEVICE "INKPLATE_6_EXTENDED")
# set(DEVICE "INKPLATE_6_BLUETOOTH")
# set(DEVICE "INKPLATE_6_V2")
# set(DEVICE "INKPLATE_10")
# set(DEVICE "INKPLATE_10_EXTENDED")
set(DEVICE "INKPLATE_10_V2")
# set(DEVICE "INKPLATE_6FLICK")
# set(DEVICE "INKPLATE_6PLUS")
# set(DEVICE "INKPLATE_6PLUS_V2")

# set(DEBUGGING 1)
# set(REGRESSION_TEST 1)
endif()

set(APP_VERSION "3.0.0" CACHE STRING "Application version included in the build identifier")

set(IDF_TARGET esp32)

set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -O3 -Wno-ignored-qualifiers")

add_compile_definitions(
    EPUB_LOG_LEVEL=ESP_LOG_DEBUG
    DATE_TIME_RTC=1
    PNGLE_GRAYSCALE_OUTPUT=1
    PNGLE_NO_GAMMA_CORRECTION=1
)

if(DEVICE MATCHES "^INKPLATE_5_V2$")
    message("INKPLATE 5 V2 defined")
    set(DEVICE_NAME "I5V2B")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.ble")
    add_compile_definitions(
        INKPLATE_5_V2=1 
        PCAL6416=1
        BLE_KEYPAD=1)
elseif(DEVICE MATCHES "^INKPLATE_6$")
    message("INKPLATE 6 defined")
    set(DEVICE_NAME "I6")
    add_compile_definitions(
        INKPLATE_6=1 
        MCP23017=1)
elseif(DEVICE MATCHES "^INKPLATE_6_EXTENDED$")
    message("INKPLATE 6 EXTENDED defined")
    set(DEVICE_NAME "I6E")
    add_compile_definitions(
        INKPLATE_6=1
        EXTENDED_CASE=1
        MCP23017=1)
elseif(DEVICE MATCHES  "^INKPLATE_6PLUS$")
    message("INKPLATE 6PLUS defined")
    set(DEVICE_NAME "I6P")
    add_compile_definitions(
        INKPLATE_6PLUS=1 
        MCP23017=1)
elseif(DEVICE MATCHES "^INKPLATE_6PLUS_V2$")
    message("INKPLATE 6PLUS V2 defined")
    set(DEVICE_NAME "I6PV2")
    add_compile_definitions(
        INKPLATE_6PLUS_V2=1 
        PCAL6416=1)
elseif(DEVICE MATCHES "^INKPLATE_6FLICK$")
    message("INKPLATE 6FLICK defined")
    set(DEVICE_NAME "I6F")
    add_compile_definitions(
        INKPLATE_6FLICK=1 
        PCAL6416=1)
elseif(DEVICE MATCHES "^INKPLATE_10$")
    message("INKPLATE 10 defined")
    set(DEVICE_NAME "I10")
    add_compile_definitions(
        INKPLATE_10=1
        MCP23017=1)
elseif(DEVICE MATCHES "^INKPLATE_10_EXTENDED$")
    message("INKPLATE 10 EXTENDED defined")
    set(DEVICE_NAME "I10E")
    add_compile_definitions(
        INKPLATE_10=1
        EXTENDED_CASE=1
        MCP23017=1)
elseif(DEVICE MATCHES "^INKPLATE_6_V2$")
    message("INKPLATE 6 V2 defined")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.ble")
    set(DEVICE_NAME "I6V2")
    add_compile_definitions(
        INKPLATE_6_V2=1
        BLE_KEYPAD=1
        PCAL6416=1)
elseif(DEVICE MATCHES "^INKPLATE_10_V2$")
    message("INKPLATE 10 V2 defined")
    set(SDKCONFIG_DEFAULTS "sdkconfig.defaults;sdkconfig.ble")
    set(DEVICE_NAME "I10V2")
    add_compile_definitions(
        INKPLATE_10_V2=1
        DMA_ENABLE=0
        BLE_KEYPAD=1
        PCAL6416=1)

else()
    message(FATAL_ERROR "DEVICE NOT defined!!\nExample call: idf.py build -DDEVICE=INKPLATE_6 -DAPP_VERSION=3.0.0")
endif()

list(APPEND EXTRA_COMPONENT_DIRS 
    src 
    # ../ESP-IDF-InkPlate
)

set(RR_MICROLINK_ROOT "" CACHE PATH "Local MicroLink source tree for the original 6PLUS")
if(RR_MICROLINK_ROOT)
    if(NOT DEVICE STREQUAL "INKPLATE_6PLUS")
        message(FATAL_ERROR "The reader native transport requires INKPLATE_6PLUS")
    endif()
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(stage_tool "${CMAKE_CURRENT_SOURCE_DIR}/tools/stage_microlink.py")
    set(native_component "${CMAKE_CURRENT_BINARY_DIR}/rr-native/microlink")
    execute_process(COMMAND "${Python3_EXECUTABLE}" "${stage_tool}" "${RR_MICROLINK_ROOT}" "${native_component}"
                    RESULT_VARIABLE stage_status)
    if(NOT stage_status EQUAL 0)
        message(FATAL_ERROR "Could not prepare the pinned MicroLink component")
    endif()
    file(GLOB native_adapter_inputs CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/tools/microlink/*")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${stage_tool}" ${native_adapter_inputs})
    list(APPEND EXTRA_COMPONENT_DIRS "${native_component}")
    if(NOT SDKCONFIG_DEFAULTS)
        set(SDKCONFIG_DEFAULTS sdkconfig.defaults)
    endif()
    list(APPEND SDKCONFIG_DEFAULTS sdkconfig.native)
    add_compile_definitions(RR_HAS_MICROLINK=1)
endif()

# Offline builds use the already-resolved mDNS component when IDF's registry is disabled.
if("$ENV{IDF_COMPONENT_MANAGER}" STREQUAL "0" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/managed_components/espressif__mdns/CMakeLists.txt")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/managed_components/espressif__mdns")
endif()

string(TIMESTAMP THE_TIME "%Y%m%d-%H%MZ" UTC)

set(PROJECT_VER "${APP_VERSION}-${DEVICE_NAME}-${THE_TIME}") 

add_compile_definitions(
    APP_VERSION="${APP_VERSION}"
    EPUB_INKPLATE_BUILD=1)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(EPub-InkPlate)

if(RR_MICROLINK_ROOT AND (NOT CONFIG_ML_PACKET_FILTER_ENFORCE OR NOT CONFIG_ML_DERP_VERIFY_CERT OR
   NOT CONFIG_ML_CTRL_TLS_VERIFY_CERT OR NOT CONFIG_MBEDTLS_HAVE_TIME_DATE OR
   NOT CONFIG_ESP_HTTP_CLIENT_ENABLE_CUSTOM_TRANSPORT OR NOT CONFIG_ML_MAX_PEERS EQUAL 1 OR
   CONFIG_ML_ENABLE_CONFIG_HTTPD OR CONFIG_ML_SUBNET_ROUTER OR CONFIG_ML_ENABLE_CELLULAR))
    message(FATAL_ERROR "Native catalog settings differ from sdkconfig.native. Use a fresh native build directory.")
endif()

if(DEVICE STREQUAL "INKPLATE_6PLUS")
    # Build the original-board power sequence against the pinned vendor source.
    # Other boards continue to compile the upstream driver directly.
    idf_component_get_property(inkplate_driver ESP-IDF-InkPlate COMPONENT_LIB)
    idf_component_get_property(inkplate_dir ESP-IDF-InkPlate COMPONENT_DIR)
    set(power_source "${inkplate_dir}/src/drivers/eink.cpp")
    set(power_patch "${CMAKE_CURRENT_SOURCE_DIR}/patches/original-6plus-power.patch")
    set(power_copy "${CMAKE_CURRENT_BINARY_DIR}/original-6plus/eink.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${power_source}" "${power_patch}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/original-6plus")
    find_program(PATCH_EXECUTABLE patch REQUIRED)
    execute_process(COMMAND "${PATCH_EXECUTABLE}" -s -f -F 0 -o "${power_copy}" "${power_source}" "${power_patch}"
                    RESULT_VARIABLE patch_status)
    if(NOT patch_status EQUAL 0)
        message(FATAL_ERROR "Could not apply the original 6PLUS power sequence to the pinned driver")
    endif()
    get_target_property(driver_sources ${inkplate_driver} SOURCES)
    if(NOT power_source IN_LIST driver_sources)
        message(FATAL_ERROR "Original 6PLUS panel driver was not found in the vendor component")
    endif()
    list(REMOVE_ITEM driver_sources "${power_source}")
    set_property(TARGET ${inkplate_driver} PROPERTY SOURCES "${driver_sources};${power_copy}")
endif()

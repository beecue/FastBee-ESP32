set(sources "entry.cpp" "network.cpp" "management.cpp" "display.cpp" "touch.cpp" "../src/core/BoardProfile.cpp")
set(drivers esp_lcd esp_driver_gpio esp_driver_ledc esp_driver_i2c esp_mm vfs esp_wifi esp_wifi_remote
            esp_hosted esp_event esp_netif esp_http_server lwip)
if("$ENV{JC_NETWORK_STAGE}" STREQUAL "7")
    list(APPEND sources "telemetry.cpp")
    list(APPEND drivers mqtt)
endif()
idf_component_register(SRCS ${sources} INCLUDE_DIRS "../include" EMBED_TXTFILES "index.html" "app.js"
    PRIV_REQUIRES esp_app_format esp_hw_support esp_partition esp_psram esp_system
                  esp_timer heap spi_flash ${drivers})
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_definitions(${COMPONENT_LIB} PRIVATE JC_STAGE=5 JC_NETWORK_STAGE=${JC_NETWORK_STAGE}
    FASTBEE_BOARD_JC1060P470C=1 FASTBEE_BOARD_HIWONDER_P4C5_CAM=0 FASTBEE_BOARD_OSPTEK_4PRO=0
    FASTBEE_ENABLE_CAMERA=0 FASTBEE_ENABLE_AUDIO=0 FASTBEE_JC_P4_DISPLAY=0
    FASTBEE_ENABLE_SCREEN_UI=0 FASTBEE_ENABLE_SCREEN_PANEL=0)

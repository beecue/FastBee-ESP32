set(sources "entry.cpp" "display.cpp" "../src/core/BoardProfile.cpp")
set(drivers esp_lcd esp_driver_gpio esp_driver_ledc esp_mm vfs)
if(JC_STAGE STREQUAL "5")
    list(APPEND sources "touch.cpp")
    list(APPEND drivers esp_driver_i2c)
endif()
idf_component_register(SRCS ${sources} INCLUDE_DIRS "../include"
    PRIV_REQUIRES esp_app_format esp_hw_support esp_partition esp_psram esp_system
                  esp_timer heap spi_flash ${drivers})
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
# The full Arduino screen stack stays off. Only the single-owner IDF diagnostic runs.
target_compile_definitions(${COMPONENT_LIB} PRIVATE JC_STAGE=${JC_STAGE}
    FASTBEE_BOARD_JC1060P470C=1 FASTBEE_BOARD_HIWONDER_P4C5_CAM=0 FASTBEE_BOARD_OSPTEK_4PRO=0
    FASTBEE_ENABLE_CAMERA=0 FASTBEE_ENABLE_AUDIO=0 FASTBEE_JC_P4_DISPLAY=0
    FASTBEE_ENABLE_SCREEN_UI=0 FASTBEE_ENABLE_SCREEN_PANEL=0)

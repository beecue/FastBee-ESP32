# offline.py stages just the reviewed FastBee sources into this isolated IDF project.
idf_component_register(
    SRCS "startup.cpp" "../src/core/BoardProfile.cpp"
    INCLUDE_DIRS "../include"
    PRIV_REQUIRES esp_app_format esp_hw_support esp_partition esp_psram esp_system
                  esp_timer heap spi_flash)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_17)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    FASTBEE_BOARD_JC1060P470C=1 FASTBEE_BOARD_HIWONDER_P4C5_CAM=0 FASTBEE_BOARD_OSPTEK_4PRO=0
    FASTBEE_ENABLE_CAMERA=0 FASTBEE_ENABLE_AUDIO=0 FASTBEE_JC_P4_DISPLAY=0
    FASTBEE_ENABLE_SCREEN_UI=0 FASTBEE_ENABLE_SCREEN_PANEL=0)

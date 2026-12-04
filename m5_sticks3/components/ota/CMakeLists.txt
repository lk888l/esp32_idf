idf_component_register(SRCS "src/ota.cpp" "src/writer.cpp" INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "src/idf"
    PRIV_REQUIRES app_update bootloader_support nvs_flash esp_timer esp_hw_support mbedtls)

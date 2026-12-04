set(ble_ota_sources)
if(CONFIG_M5_CONNECTIVITY_BLE_ENABLED AND CONFIG_BT_NIMBLE_ENABLED)
    list(APPEND ble_ota_sources "src/service.cpp" "src/default_backend.cpp")
endif()
idf_component_register(SRCS ${ble_ota_sources} INCLUDE_DIRS "include"
                       REQUIRES ota PRIV_REQUIRES bt freertos)

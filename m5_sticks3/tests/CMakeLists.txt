cmake_minimum_required(VERSION 3.16)

project(m5_sticks3_host_tests LANGUAGES C CXX)

add_executable(app_host_tests
    host_tests.cpp
    ../components/app/src/app_manager.cpp
    ../components/app/src/button_event_bus.cpp
    ../components/mini_games/src/mini_games.cpp
)

target_compile_features(app_host_tests PRIVATE cxx_std_20)
target_compile_options(app_host_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(app_host_tests PRIVATE
    stubs
    ../components/app/include
    ../components/mini_games/include
)

add_executable(connectivity_host_tests connectivity_tests.cpp)
target_compile_features(connectivity_host_tests PRIVATE cxx_std_20)
target_compile_options(connectivity_host_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(connectivity_host_tests PRIVATE
    ../components/connectivity/include
)

enable_testing()
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(ota_backend_tests ota_backend_tests.cpp ../components/ota/src/ota.cpp)
target_compile_features(ota_backend_tests PRIVATE cxx_std_20)
target_include_directories(ota_backend_tests PRIVATE ota_stubs ../components/ota/include ../components/ota/src)
add_test(NAME ota_backend_tests COMMAND ${Python3_EXECUTABLE}
    ${CMAKE_CURRENT_SOURCE_DIR}/ota_boot_cycles.py $<TARGET_FILE:ota_backend_tests>)
add_executable(ble_ota_tests ble_ota_tests.cpp)
target_compile_features(ble_ota_tests PRIVATE cxx_std_20)
target_include_directories(ble_ota_tests PRIVATE ../components/ble_ota/src)
add_test(NAME ble_ota_tests COMMAND ble_ota_tests "${CMAKE_CURRENT_SOURCE_DIR}/ble_ota_v1.txt")
set(M5_VQF_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../esp-idf-icm42688/components/third_party/vqf")
add_executable(motion_tests motion_tests.cpp "${M5_VQF_DIR}/src/vqf.cpp")
target_compile_features(motion_tests PRIVATE cxx_std_20)
target_compile_options(motion_tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(motion_tests PRIVATE VQF_SINGLE_PRECISION)
target_include_directories(motion_tests PRIVATE bsp_stubs ../components/app_modules/include "${M5_VQF_DIR}/include")
add_test(NAME motion_tests COMMAND motion_tests)

add_executable(pc_monitor_tests pc_monitor_tests.cpp ../components/pc_monitor/src/pc_monitor_protocol.cpp)
target_compile_features(pc_monitor_tests PRIVATE cxx_std_20)
target_compile_options(pc_monitor_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(pc_monitor_tests PRIVATE ../components/pc_monitor/include)
add_test(NAME pc_monitor_tests COMMAND pc_monitor_tests)

add_executable(pc_monitor_service_tests pc_monitor_service_tests.cpp
    ../components/pc_monitor/src/pc_monitor_protocol.cpp ../components/pc_monitor/src/pc_monitor_service.cpp)
target_compile_features(pc_monitor_service_tests PRIVATE cxx_std_20)
target_compile_options(pc_monitor_service_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(pc_monitor_service_tests PRIVATE pc_monitor_stubs radio_service_stubs
    ../components/pc_monitor/include ../components/connectivity/include)
add_test(NAME pc_monitor_service_tests COMMAND pc_monitor_service_tests)
set_tests_properties(pc_monitor_service_tests PROPERTIES RESOURCE_LOCK pc_monitor_udp)
add_executable(clock_service_tests clock_service_tests.cpp ../components/clock/src/clock_service.cpp)
target_compile_features(clock_service_tests PRIVATE cxx_std_20)
target_compile_options(clock_service_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(clock_service_tests PRIVATE radio_service_stubs ../components/connectivity/include
    ../components/clock/include)
target_link_options(clock_service_tests PRIVATE -Wl,--wrap=time)
add_test(NAME clock_service_tests COMMAND clock_service_tests)
add_executable(ble_gateway_tests ble_gateway_tests.cpp ../components/connectivity/src/ble_gateway.cpp)
target_compile_features(ble_gateway_tests PRIVATE cxx_std_20)
target_compile_options(ble_gateway_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(ble_gateway_tests PRIVATE ../components/connectivity/include)
add_test(NAME ble_gateway_tests COMMAND ble_gateway_tests)

add_executable(ble_gatt_client_tests ble_gatt_client_tests.cpp
    ../components/connectivity/src/ble_gateway.cpp ../components/connectivity/src/ble_gatt_client.cpp)
target_compile_features(ble_gatt_client_tests PRIVATE cxx_std_20)
target_compile_options(ble_gatt_client_tests PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(ble_gatt_client_tests PRIVATE CONFIG_BT_NIMBLE_ENABLED=1)
target_include_directories(ble_gatt_client_tests PRIVATE gatt_stubs radio_service_stubs
    ../components/connectivity/include ../components/connectivity/src)
add_test(NAME ble_gatt_client_tests COMMAND ble_gatt_client_tests)
add_test(NAME app_host_tests COMMAND app_host_tests)
add_test(NAME connectivity_host_tests COMMAND connectivity_host_tests)

add_executable(radio_console_tests radio_console_tests.cpp
    ../components/connectivity/src/local_console_protocol.cpp)
target_compile_features(radio_console_tests PRIVATE cxx_std_20)
target_compile_options(radio_console_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(radio_console_tests PRIVATE ../components/connectivity/include)
add_test(NAME radio_console_tests COMMAND radio_console_tests)

# Use the exact SDK cJSON parser without requiring an ESP32 or copying vendor
# sources into the repository. The pure protocol tests above need no SDK.
set(M5_HOST_IDF_PATH "$ENV{IDF_PATH}" CACHE PATH "ESP-IDF source for radio service integration tests")
if(EXISTS "${M5_HOST_IDF_PATH}/components/json/cJSON/cJSON.c")
    add_library(radio_test_json STATIC "${M5_HOST_IDF_PATH}/components/json/cJSON/cJSON.c")
    target_include_directories(radio_test_json PUBLIC "${M5_HOST_IDF_PATH}/components/json/cJSON")
    foreach(test_target radio_service_tests radio_service_disabled_tests)
        add_executable(${test_target} radio_service_tests.cpp
            ../components/connectivity/src/connectivity_service.cpp
            ../components/connectivity/src/local_console_protocol.cpp
            ../components/connectivity/src/ble_gateway.cpp
            ../components/clock/src/clock_service.cpp
            ../components/connectivity/src/ble_gateway_protocol.cpp)
        target_compile_features(${test_target} PRIVATE cxx_std_20)
        target_compile_options(${test_target} PRIVATE -Wall -Wextra -Werror)
        target_include_directories(${test_target} PRIVATE radio_service_stubs ../components/connectivity/include ../components/clock/include ../components/pc_monitor/include)
        target_link_libraries(${test_target} PRIVATE radio_test_json)
        add_test(NAME ${test_target} COMMAND ${test_target})
    endforeach()
    target_compile_definitions(radio_service_disabled_tests PRIVATE M5_TEST_NO_RADIOS=1)
else()
    message(STATUS "Radio service integration tests: set M5_HOST_IDF_PATH to an ESP-IDF source tree to enable")
endif()

add_executable(ble_bond_store_tests ble_bond_store_tests.cpp)
target_compile_features(ble_bond_store_tests PRIVATE cxx_std_20)
target_compile_options(ble_bond_store_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(ble_bond_store_tests PRIVATE
    ble_bond_stubs
    ../components/connectivity/src
)
add_test(NAME ble_bond_store_tests COMMAND ble_bond_store_tests)

find_package(Threads REQUIRED)
add_executable(bsp_power_tests
    bsp_power_tests.cpp
    ../components/bsp/src/bsp_board.cpp
)
target_compile_features(bsp_power_tests PRIVATE cxx_std_20)
target_compile_options(bsp_power_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(bsp_power_tests PRIVATE bsp_stubs ../components/bsp/include)
target_link_libraries(bsp_power_tests PRIVATE Threads::Threads)
add_test(NAME bsp_power_tests COMMAND bsp_power_tests)

add_executable(audio_dsp_tests audio_dsp_tests.cpp)
target_compile_features(audio_dsp_tests PRIVATE cxx_std_20)
target_compile_options(audio_dsp_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(audio_dsp_tests PRIVATE ../components/audio/include)
add_test(NAME audio_dsp_tests COMMAND audio_dsp_tests)

add_executable(infrared_protocol_tests
    infrared_protocol_tests.cpp
    ../components/infrared/src/infrared_protocol.cpp
)
target_compile_features(infrared_protocol_tests PRIVATE cxx_std_20)
target_compile_options(infrared_protocol_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(infrared_protocol_tests PRIVATE ../components/infrared/include)
add_test(NAME infrared_protocol_tests COMMAND infrared_protocol_tests)

option(M5_HOST_SANITIZERS "Enable host AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
if(M5_HOST_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(test_target pc_monitor_tests pc_monitor_service_tests clock_service_tests ble_gateway_tests ble_gatt_client_tests app_host_tests connectivity_host_tests radio_console_tests ble_bond_store_tests
                        bsp_power_tests audio_dsp_tests infrared_protocol_tests)
        target_compile_options(${test_target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${test_target} PRIVATE -fsanitize=address,undefined)
    endforeach()
    if(TARGET radio_service_tests)
        foreach(test_target radio_service_tests radio_service_disabled_tests radio_test_json)
            target_compile_options(${test_target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
            target_link_options(${test_target} PRIVATE -fsanitize=address,undefined)
        endforeach()
    endif()
endif()

add_executable(dap_protocol_tests dap_protocol_tests.cpp)
target_compile_features(dap_protocol_tests PRIVATE cxx_std_20)
target_compile_options(dap_protocol_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(dap_protocol_tests PRIVATE ../components/debug_probe/include)
add_test(NAME dap_protocol_tests COMMAND dap_protocol_tests)

add_executable(dap_engine_tests dap_engine_tests.cpp
    ../components/debug_probe/vendor/DAP.c ../components/debug_probe/vendor/SW_DP.c
    ../components/debug_probe/vendor/JTAG_DP.c)
target_compile_features(dap_engine_tests PRIVATE cxx_std_20)
target_compile_options(dap_engine_tests PRIVATE -Wall -Wextra -Wno-unused-variable)
target_include_directories(dap_engine_tests PRIVATE dap_stubs ../components/debug_probe/include
    ../components/debug_probe/vendor ../components/debug_probe/src)
add_test(NAME dap_engine_tests COMMAND dap_engine_tests)
if(M5_HOST_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    foreach(test_target dap_protocol_tests dap_engine_tests)
        target_compile_options(${test_target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${test_target} PRIVATE -fsanitize=address,undefined)
    endforeach()
endif()
add_test(NAME ble_gateway_client_tests COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/ble_gateway_client_tests.py)
add_test(NAME dap_bridge_tests COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dap_bridge_tests.py)

add_executable(web_policy_tests web_policy_tests.cpp)
target_compile_features(web_policy_tests PRIVATE cxx_std_20)
target_compile_options(web_policy_tests PRIVATE -Wall -Wextra -Werror)
target_include_directories(web_policy_tests PRIVATE ../components/connectivity/include)
add_test(NAME web_policy_tests COMMAND web_policy_tests)
if(M5_HOST_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(web_policy_tests PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(web_policy_tests PRIVATE -fsanitize=address,undefined)
endif()

add_executable(motion_stream_tests motion_stream_tests.cpp ../components/model/src/motion_stream.cpp)
target_include_directories(motion_stream_tests PRIVATE ../components/model/include radio_service_stubs ../components/connectivity/include)
add_executable(web_pairing_tests web_pairing_tests.cpp ../components/connectivity/src/web_pairing.cpp)
target_include_directories(web_pairing_tests PRIVATE ../components/connectivity/include radio_service_stubs)
foreach(target motion_stream_tests web_pairing_tests)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
    add_test(NAME ${target} COMMAND ${target})
    if(M5_HOST_SANITIZERS AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
        target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
endforeach()

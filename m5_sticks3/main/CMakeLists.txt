idf_component_register(
    SRCS
        "main.cpp"
    INCLUDE_DIRS
        "."
    REQUIRES
        app
        app_modules
        connectivity
        esp_timer
        freertos
        ota
        sleep
)


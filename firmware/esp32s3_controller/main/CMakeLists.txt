idf_component_register(
    SRCS "main.cpp" "state_protocol.cpp" "profile_runtime.cpp" "apex_runtime.cpp"
    INCLUDE_DIRS "."
    PRIV_REQUIRES usb driver nvs_flash mbedtls littlefs esp_timer
)

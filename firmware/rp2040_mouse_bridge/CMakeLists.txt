cmake_minimum_required(VERSION 3.17)

if (NOT PICO_SDK_PATH)
    if (DEFINED ENV{PICO_SDK_PATH})
        set(PICO_SDK_PATH $ENV{PICO_SDK_PATH})
    else()
        message(FATAL_ERROR "Set PICO_SDK_PATH to a Raspberry Pi Pico SDK installation.")
    endif()
endif()

include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(rp2040_mouse_bridge C CXX ASM)
pico_sdk_init()

add_executable(rp2040_mouse_bridge
    ../common/hid_keyboard_state.c
    ../common/hid_keyboard_led_protocol.c
    ../common/pm_gamepad_link.c
    ../common/pm_gamepad_state.c
    src/aux_interfaces.c
    src/main.c
    src/mouse_protocol.c
    src/ring_buffer.c
    src/serial_generator.c
    src/usb_descriptors.c
    src/xinput_descriptors.c
    src/xinput_device.c
    src/xinput_output.c
)

pico_generate_pio_header(rp2040_mouse_bridge
    ${CMAKE_CURRENT_LIST_DIR}/src/uart_rx.pio
    ${CMAKE_CURRENT_LIST_DIR}/src/uart_tx.pio
)

target_include_directories(rp2040_mouse_bridge PRIVATE src ../common)
target_link_libraries(rp2040_mouse_bridge
    pico_stdlib
    hardware_pio
    hardware_uart
    tinyusb_device
    tinyusb_board
)

set_target_properties(rp2040_mouse_bridge PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
)
target_compile_features(rp2040_mouse_bridge PRIVATE c_std_11)
target_compile_options(rp2040_mouse_bridge PRIVATE
    -Wall -Wextra -Werror
)

# USB is reserved for the HID mouse; diagnostic output is intentionally off.
pico_enable_stdio_usb(rp2040_mouse_bridge 0)
pico_enable_stdio_uart(rp2040_mouse_bridge 0)
set(PICO_NO_PICOTOOL ON)
pico_add_extra_outputs(rp2040_mouse_bridge)

add_custom_command(TARGET rp2040_mouse_bridge POST_BUILD
    COMMAND python "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/bin_to_uf2.py"
            "$<TARGET_FILE_DIR:rp2040_mouse_bridge>/rp2040_mouse_bridge.bin"
            "$<TARGET_FILE_DIR:rp2040_mouse_bridge>/rp2040_mouse_bridge.uf2"
    COMMENT "Generating UF2 image from binary..."
)



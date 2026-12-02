cmake_minimum_required(VERSION 3.16)

set(COMPONENTS main)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(esp32s3_controller)
add_compile_definitions(PM_RELEASE_BUILD=1)

# Provision the validated Rust PMFW package into the controller's LittleFS
# image at build time. Release users receive a complete flashable bundle and
# never need the hidden profile-package upload UI.
littlefs_create_partition_image(spiffs "${CMAKE_CURRENT_LIST_DIR}/release_littlefs" DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/release_littlefs/profile-fw-rust-a.pmfw")

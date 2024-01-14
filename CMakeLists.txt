cmake_minimum_required(VERSION 3.13)

# initialize the SDK based on PICO_SDK_PATH
# note: this must happen before project()
include(pico_sdk_import.cmake)

project(sd_unlocker_project C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# initialize the Raspberry Pi Pico SDK
pico_sdk_init()

add_compile_options(-Wall -Wextra)

add_executable(sd-unlocker
    sd-unlocker.cpp
    sd.cpp
    crc.cpp
    helpers.cpp
)

# pull in common dependencies
target_link_libraries(sd-unlocker pico_stdlib hardware_spi hardware_dma)

# enable usb output, disable uart output
pico_enable_stdio_usb(sd-unlocker 1)
pico_enable_stdio_uart(sd-unlocker 0)

# create map/bin/hex file etc.
pico_add_extra_outputs(sd-unlocker)

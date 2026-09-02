set(PICO_BOARD pico2 CACHE STRING "Board type")
cmake_minimum_required(VERSION 3.27)

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(actmon_dash C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

add_executable(actmon_dash)

target_sources(actmon_dash PRIVATE
    main.c
    ui_dashboard.c
    serial_link.c
    touch_input.c
    msc_disk.c
    usb/usb_descriptors.c
    lib/SDCard/sd_diskio.c
)

add_subdirectory(./lib/Config)
add_subdirectory(./lib/QSPI_PIO)
add_subdirectory(./lib/AMOLED)
add_subdirectory(./lib/Touch)
add_subdirectory(./lib/lvgl)

pico_generate_pio_header(QSPI_PIO ${CMAKE_CURRENT_LIST_DIR}/lib/QSPI_PIO/qspi.pio
                        OUTPUT_DIR ${CMAKE_CURRENT_LIST_DIR}/lib/QSPI_PIO)

include_directories(./lib/Config)
include_directories(./lib/QSPI_PIO)
include_directories(./lib/AMOLED)
include_directories(./lib/Touch)
include_directories(./lib/lvgl)
include_directories(.)

# lib/FatFs here is headers only (ff.h/ffconf.h/diskio.h, for the types
# sd_diskio.c's disk_xxx() functions use) -- ff.c itself is deliberately
# not compiled in. USB Mass Storage forwards raw sectors straight to
# whatever host (a Mac) is reading them; it's the host's own OS that
# parses the FAT32 filesystem already on the card, so this firmware
# never needs to parse it itself the way scrolling_message (which plays
# MP3 files directly off the card) does.
include_directories(./lib/FatFs)
include_directories(./lib/SDCard)

# tusb_config.h must be visible to TinyUSB's own (INTERFACE-library)
# sources, which get compiled as part of this target -- not just to our
# own usb/*.c (same requirement the sibling cyberdeck project's
# CMakeLists.txt notes for its own hand-rolled descriptors).
include_directories(./usb)

target_link_libraries(actmon_dash PRIVATE
    Config
    QSPI_PIO
    AMOLED
    Touch
    LVGL
    pico_stdlib
    pico_unique_id
    tinyusb_device
    pico_usb_reset
    hardware_pio
    hardware_pwm
    hardware_dma
    hardware_spi
    hardware_i2c
    hardware_gpio
    hardware_adc
    hardware_watchdog
)

# pico_usb_reset defaults these to 0 for a project (like this one) that
# talks to TinyUSB directly instead of through pico_stdio_usb -- without
# them, flashing new firmware needs the BOOTSEL button held physically.
# VIA_VENDOR_INTERFACE adds the reset interface `picotool reboot -f -u`
# looks for; VIA_BAUD_RATE additionally lets a plain 1200-baud open/close
# of the CDC port trigger the same reset, with no picotool involved.
target_compile_definitions(actmon_dash PRIVATE
    PICO_ENABLE_USB_RESET_VIA_VENDOR_INTERFACE=1
    PICO_ENABLE_USB_RESET_VIA_BAUD_RATE=1
    PICO_USB_RESET_INCLUDE_DEFAULT_APP_DRIVER_CB=1
)

pico_add_extra_outputs(actmon_dash)

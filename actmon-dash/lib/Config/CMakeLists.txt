aux_source_directory(. DIR_Config_SRCS)

include_directories(../QSPI_PIO)

add_library(Config ${DIR_Config_SRCS})
target_link_libraries(Config PUBLIC QSPI_PIO pico_stdlib hardware_spi hardware_i2c hardware_pwm hardware_adc hardware_gpio hardware_dma hardware_pio)

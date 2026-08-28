aux_source_directory(. DIR_QSPI_PIO_SRCS)

add_library(QSPI_PIO ${DIR_QSPI_PIO_SRCS})
target_link_libraries(QSPI_PIO PUBLIC pico_stdlib hardware_pio hardware_gpio)

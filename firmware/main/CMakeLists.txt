idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES ltc2448
    REQUIRES driver spi_flash
)

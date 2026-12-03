# ST's RFAL v2.2.0 (ST25R3916) + ESP-IDF platform layer.
# Vendored from STMicroelectronics' RFAL package (ST MYLIBERTY license,
# see the headers); platform.h/.c are this project's glue.
file(GLOB RFAL_CORE_SRC "rfal/source/*.c")
file(GLOB RFAL_CHIP_SRC "rfal/source/st25r3916/*.c")

idf_component_register(
    SRCS ${RFAL_CORE_SRC} ${RFAL_CHIP_SRC} "port/platform.c"
    INCLUDE_DIRS "rfal/include" "rfal/source" "rfal/source/st25r3916" "port"
    REQUIRES driver freertos esp_timer
)

# RFAL is third-party upstream code: silence its warnings.
idf_component_set_property(${COMPONENT_NAME} COMPILE_OPTIONS
    "-Wno-unused-variable;-Wno-unused-but-set-variable;-Wno-missing-field-initializers;-Wno-sign-compare;-Wno-unused-function;-Wno-implicit-fallthrough"
    APPEND)

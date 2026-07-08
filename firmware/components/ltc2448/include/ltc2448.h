#pragma once

#include <stdint.h>
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief LTC2448 oversampling ratio options
 */
typedef enum {
    LTC2448_OSR_64    = 0,
    LTC2448_OSR_128   = 1,
    LTC2448_OSR_256   = 2,
    LTC2448_OSR_512   = 3,
    LTC2448_OSR_1024  = 4,
    LTC2448_OSR_2048  = 5,
    LTC2448_OSR_4096  = 6,
    LTC2448_OSR_8192  = 7,
    LTC2448_OSR_16384 = 8,
    LTC2448_OSR_32768 = 9,
    LTC2448_OSR_KEEP  = 15,
} ltc2448_osr_t;

/**
 * @brief LTC2448 speed mode
 */
typedef enum {
    LTC2448_SPEED_1X = 0,
    LTC2448_SPEED_2X = 1,
} ltc2448_speed_mode_t;

/**
 * @brief LTC2448 default pin configuration.
 *        Modify these if your wiring differs.
 */
#define LTC2448_SCK_PIN   CONFIG_LTC2448_SCK_PIN
#define LTC2448_MISO_PIN  CONFIG_LTC2448_MISO_PIN
#define LTC2448_MOSI_PIN  CONFIG_LTC2448_MOSI_PIN
#define LTC2448_CS_PIN    CONFIG_LTC2448_CS_PIN
#define LTC2448_BUSY_PIN  CONFIG_LTC2448_BUSY_PIN

#ifndef CONFIG_LTC2448_SCK_PIN
#define CONFIG_LTC2448_SCK_PIN   4
#endif
#ifndef CONFIG_LTC2448_MISO_PIN
#define CONFIG_LTC2448_MISO_PIN  5
#endif
#ifndef CONFIG_LTC2448_MOSI_PIN
#define CONFIG_LTC2448_MOSI_PIN  6
#endif
#ifndef CONFIG_LTC2448_CS_PIN
#define CONFIG_LTC2448_CS_PIN    7
#endif
#ifndef CONFIG_LTC2448_BUSY_PIN
#define CONFIG_LTC2448_BUSY_PIN  8
#endif

/**
 * @brief Initialize the LTC2448 ADC.
 *
 * Configures SPI bus (SPI3_HOST), GPIO for BUSY pin, and primes
 * the first conversion (CH0 single-ended, OSR=256, 1X mode).
 *
 * @return ESP_OK on success, otherwise error code.
 */
esp_err_t ltc2448_init(void);

/**
 * @brief Read ADC conversion result and set channel for next conversion.
 *
 * IMPORTANT: Due to the LTC2448's pipelined architecture, this function
 * returns the conversion result for the channel that was set in the
 * PREVIOUS call to ltc2448_read(). The `next_channel` parameter sets
 * the channel for the NEXT conversion.
 *
 * After ltc2448_init(), the first conversion is for CH0.
 * Call ltc2448_read(1) to get CH0 result and set CH1.
 * Call ltc2448_read(2) to get CH1 result and set CH2.
 * ...
 * Call ltc2448_read(0) to get CH15 result and set CH0 (wrap).
 *
 * @param next_channel  Channel to convert next (0-15, single-ended vs COM).
 * @return 24-bit signed ADC code (two's complement), or INT32_MIN on error.
 */
int32_t ltc2448_read(uint8_t next_channel);

/**
 * @brief Set oversampling ratio (OSR) for subsequent conversions.
 *
 * The new OSR takes effect on the NEXT conversion after this call.
 *
 * @param osr  Oversampling ratio.
 * @param speed  Speed mode (1X = no latency, 2X = double rate).
 */
void ltc2448_set_osr(ltc2448_osr_t osr, ltc2448_speed_mode_t speed);

/**
 * @brief Convert raw ADC code to microvolts.
 *
 * Uses the differential reference voltage VREF = REF+ - REF-.
 * The LTC2448 has a bipolar input range of +/- VREF/2.
 *
 * @param code       24-bit two's complement ADC code.
 * @param vref_uv    Reference voltage in microvolts.
 * @return Input voltage in microvolts.
 */
int32_t ltc2448_code_to_uv(int32_t code, uint32_t vref_uv);

#ifdef __cplusplus
}
#endif

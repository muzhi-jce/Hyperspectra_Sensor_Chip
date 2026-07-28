#include "ltc2448.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "ltc2448";

static spi_device_handle_t spi_handle;
static ltc2448_osr_t current_osr   = LTC2448_OSR_256;
static ltc2448_speed_mode_t current_speed = LTC2448_SPEED_1X;
static uint8_t last_channel = 0;
static bool initialized = false;

/* --- Internal helpers --- */

static inline uint32_t build_sdi_cmd(uint8_t channel, ltc2448_osr_t osr,
                                     ltc2448_speed_mode_t speed)
{
    uint8_t odd  = (channel >> 0) & 0x01;
    uint8_t a0   = (channel >> 1) & 0x01;
    uint8_t a1   = (channel >> 2) & 0x01;
    uint8_t a2   = (channel >> 3) & 0x01;

    uint8_t osr3 = (osr >> 3) & 0x01;
    uint8_t osr2 = (osr >> 2) & 0x01;
    uint8_t osr1 = (osr >> 1) & 0x01;
    uint8_t osr0 =  osr       & 0x01;

    uint16_t cmd16 = 0;
    cmd16 |= (1 << 12);            /* bit31: always 1 (start command) */
    cmd16 |= (0 << 11);            /* bit30: always 0 */
    cmd16 |= (1 << 10);            /* bit29: EN = 1 */
    cmd16 |= (1 <<  9);            /* bit28: SGL = 1 (single-ended, IN- = COM) */
    cmd16 |= (odd  <<  8);         /* bit27: ODD */
    cmd16 |= (a2   <<  7);         /* bit26: A2 */
    cmd16 |= (a1   <<  6);         /* bit25: A1 */
    cmd16 |= (a0   <<  5);         /* bit24: A0 */
    cmd16 |= (osr3 <<  4);         /* bit23: OSR3 */
    cmd16 |= (osr2 <<  3);         /* bit22: OSR2 */
    cmd16 |= (osr1 <<  2);         /* bit21: OSR1 */
    cmd16 |= (osr0 <<  1);         /* bit20: OSR0 */
    cmd16 |= (speed << 0);         /* bit19: TWOX */

    /* ESP32 is little-endian: SPI sends LSB-byte first.
     * LTC2448 expects bit31 first, so byte-swap the word. */
    return __builtin_bswap32(((uint32_t)cmd16) << 19);
}

static int32_t extract_result(uint32_t raw)
{
    /* LTC2448 outputs SDO on SCK falling edge. In SPI mode 1 (CPHA=1),
     * the master samples MISO on the FALLING edge, matching the LTC2448's
     * output timing.  No adjustment needed. */
    uint8_t  eoc = (raw >> 31) & 0x01;
    uint8_t  dmy = (raw >> 30) & 0x01;
    uint8_t  sig = (raw >> 29) & 0x01;
    uint32_t code24 = (raw >> 5) & 0x00FFFFFF;

    if (eoc != 0) {
        ESP_LOGW(TAG, "EOC=%d (should be 0)", eoc);
    }
    if (dmy != 0) {
        ESP_LOGW(TAG, "DMY=%d (should be 0)", dmy);
    }

    /* Status check: overrange / underrange */
    uint8_t msb = (code24 >> 23) & 0x01;
    if (sig == 1 && msb == 1) {
        ESP_LOGW(TAG, "Input overrange (> +FS)");
    } else if (sig == 0 && msb == 0) {
        ESP_LOGW(TAG, "Input underrange (< –FS)");
    }

    /* 24-bit sign-extend to int32_t */
    if (code24 & 0x00800000) {
        code24 |= 0xFF000000;
    }
    return (int32_t)code24;
}

/* --- Public API --- */

esp_err_t ltc2448_init(void)
{
    esp_err_t ret;

    /* BUSY pin: input */
    gpio_config_t busy_cfg = {
        .pin_bit_mask = (1ULL << CONFIG_LTC2448_BUSY_PIN),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&busy_cfg);
    if (ret != ESP_OK) return ret;

    /* SPI bus init */
    spi_bus_config_t bus_cfg = {
        .mosi_io_num     = CONFIG_LTC2448_MOSI_PIN,
        .miso_io_num     = CONFIG_LTC2448_MISO_PIN,
        .sclk_io_num     = CONFIG_LTC2448_SCK_PIN,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .data4_io_num    = -1,
        .data5_io_num    = -1,
        .data6_io_num    = -1,
        .data7_io_num    = -1,
        .max_transfer_sz = 4,
        .flags           = SPICOMMON_BUSFLAG_MASTER,
        .intr_flags      = ESP_INTR_FLAG_IRAM,
    };
    ret = spi_bus_initialize(SPI3_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) return ret;

    /* Device config */
    spi_device_interface_config_t dev_cfg = {
        .command_bits     = 0,
        .address_bits     = 0,
        .dummy_bits       = 0,
        .mode             = 0,             /* CPOL=0, CPHA=0: SDI latched on SCK↑, SDO output on SCK↓ */
        .clock_source     = SPI_CLK_SRC_DEFAULT,
        .clock_speed_hz   = 500 * 1000,    /* 500 kHz */
        .spics_io_num     = CONFIG_LTC2448_CS_PIN,
        .cs_ena_pretrans  = 2,             /* 2 half-cycles CS↓→SCK */
        .cs_ena_posttrans = 2,             /* 2 half-cycles SCK→CS↑ */
        .flags            = 0,
        .queue_size       = 1,
        .pre_cb           = NULL,
        .post_cb          = NULL,
    };
    ret = spi_bus_add_device(SPI3_HOST, &dev_cfg, &spi_handle);
    if (ret != ESP_OK) return ret;

    /* Wait for power-up default conversion to finish
     * (CH0-CH1 differential, OSR=256, 1X mode) */
    TickType_t start = xTaskGetTickCount();
    while (gpio_get_level(CONFIG_LTC2448_BUSY_PIN) == 1) {
        if (xTaskGetTickCount() - start > pdMS_TO_TICKS(200)) {
            ESP_LOGE(TAG, "Timeout waiting for BUSY after init");
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }

    /* Prime: read default result and set CH0 for first conversion */
    uint32_t tx = build_sdi_cmd(0, current_osr, current_speed);
    uint32_t rx = 0;
    spi_transaction_t trans = {
        .tx_buffer = &tx,
        .rx_buffer = &rx,
        .length    = 32,
    };
    ret = spi_device_transmit(spi_handle, &trans);
    if (ret != ESP_OK) return ret;
    int32_t boot_result = extract_result(__builtin_bswap32(rx));
    ESP_LOGI(TAG, "Boot conversion: %ld raw", (long)boot_result);

    last_channel = 0;
    initialized  = true;
    ESP_LOGI(TAG, "Initialized OK (channel %d pending)", last_channel);
    return ESP_OK;
}

int32_t ltc2448_read(uint8_t next_channel)
{
    if (!initialized) return INT32_MIN;
    if (next_channel > 15) next_channel = 0;

    /* Wait for current conversion to complete */
    TickType_t start = xTaskGetTickCount();
    while (gpio_get_level(CONFIG_LTC2448_BUSY_PIN) == 1) {
        if (xTaskGetTickCount() - start > pdMS_TO_TICKS(500)) {
            ESP_LOGE(TAG, "Timeout waiting for BUSY");
            return INT32_MIN;
        }
        vTaskDelay(1);
    }

    /* SPI transfer: read result, send next-channel config */
    uint32_t tx = build_sdi_cmd(next_channel, current_osr, current_speed);
    uint32_t rx = 0;
    spi_transaction_t trans = {
        .tx_buffer = &tx,
        .rx_buffer = &rx,
        .length    = 32,
    };
    esp_err_t ret = spi_device_transmit(spi_handle, &trans);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI transfer failed: %s", esp_err_to_name(ret));
        return INT32_MIN;
    }

    last_channel = next_channel;
    return extract_result(__builtin_bswap32(rx));
}

void ltc2448_set_osr(ltc2448_osr_t osr, ltc2448_speed_mode_t speed)
{
    current_osr   = (osr == LTC2448_OSR_KEEP) ? current_osr : osr;
    current_speed = speed;
    ESP_LOGI(TAG, "OSR set to %d, speed=%dX", current_osr, current_speed == 0 ? 1 : 2);
}

int32_t ltc2448_code_to_uv(int32_t code, uint32_t vref_uv)
{
    /* VIN = code / 2^24 * VREF */
    int64_t val = (int64_t)code * (int64_t)vref_uv;
    return (int32_t)(val / 16777216LL); /* 2^24 */
}

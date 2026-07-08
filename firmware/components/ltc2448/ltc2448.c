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
    uint8_t odd  = (channel >> 3) & 0x01;
    uint8_t a2   = (channel >> 2) & 0x01;
    uint8_t a1   = (channel >> 1) & 0x01;
    uint8_t a0   =  channel       & 0x01;

    uint8_t osr3 = (osr >> 3) & 0x01;
    uint8_t osr2 = (osr >> 2) & 0x01;
    uint8_t osr1 = (osr >> 1) & 0x01;
    uint8_t osr0 =  osr       & 0x01;

    uint16_t cmd16 = 0;
    cmd16 |= (1 << 12);            /* bit12: always 1 (enable command) */
    cmd16 |= (0 << 11);            /* bit11: always 0 */
    cmd16 |= (1 << 10);            /* bit10: EN = 1 */
    cmd16 |= (1 <<  9);            /* bit9:  SGL = 1 (single-ended, IN- = COM) */
    cmd16 |= (a2  <<  8);
    cmd16 |= (a1  <<  7);
    cmd16 |= (a0  <<  6);
    cmd16 |= (osr3 << 5);
    cmd16 |= (osr2 << 4);
    cmd16 |= (osr1 << 3);
    cmd16 |= (osr0 << 2);
    cmd16 |= (speed << 1);         /* bit1: TWOX */
    cmd16 |= (odd  <<  0);         /* bit0: ODD */

    return ((uint32_t)cmd16) << 19; /* 13-bit cmd placed at bits 31-19 of 32-bit word */
}

static int32_t extract_result(uint32_t raw)
{
    uint8_t  eoc = (raw >> 31) & 0x01;
    uint8_t  dmy = (raw >> 30) & 0x01;
    uint8_t  sig = (raw >> 29) & 0x01;
    uint32_t code24 = (raw >> 5) & 0x00FFFFFF;

    if (eoc != 0 || dmy != 0) {
        ESP_LOGW(TAG, "Status anomaly – EOC=%d DMY=%d", eoc, dmy);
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
        .mode             = 0,             /* CPOL=0, CPHA=0 */
        .clock_source     = SPI_CLK_SRC_DEFAULT,
        .clock_speed_hz   = 1 * 1000 * 1000, /* 1 MHz */
        .spics_io_num     = CONFIG_LTC2448_CS_PIN,
        .flags            = SPI_DEVICE_HALFDUPLEX,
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

    /* Prime: read and discard default result, set first channel */
    uint32_t tx = build_sdi_cmd(0, current_osr, current_speed);
    spi_transaction_t trans = {
        .tx_buffer = &tx,
        .rx_buffer = NULL,
        .length    = 32,
    };
    ret = spi_device_transmit(spi_handle, &trans);
    if (ret != ESP_OK) return ret;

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
    return extract_result(rx);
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

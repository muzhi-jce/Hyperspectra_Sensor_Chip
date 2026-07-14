#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "ltc2448.h"

#define TAG "main"

/* --- Lamp GPIO --- */
#ifndef CONFIG_LAMP_CTRL_PIN
#define CONFIG_LAMP_CTRL_PIN 9
#endif

/* --- Measurement constants --- */
#define NUM_CHANNELS      16
#define LAMP_DARK_SETTLE_MS   1000
#define LAMP_LIGHT_SETTLE_MS  2000
#define VREF_UV           4096000   /* 4.096 V reference (REF2940) */

/* --- Data storage --- */
static int32_t g_dark_raw[NUM_CHANNELS];
static int32_t g_light_raw[NUM_CHANNELS];
static int32_t g_sample_raw[NUM_CHANNELS];
static bool g_dark_valid  = false;
static bool g_light_valid = false;
static bool g_sample_valid = false;

/* Forward declarations */
static void lamp_on(void);
static void lamp_off(void);
static void lamp_init(void);
static int  scan_channels(int32_t *results);
static void send_data(const char *label, const int32_t *raw);
static void cmd_help(void);
static void cmd_status(void);
static void cmd_meas_ref(void);
static void cmd_meas_sample(void);
static void trim_newline(char *str);

/* ================================================================ */

static void lamp_init(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = (1ULL << CONFIG_LAMP_CTRL_PIN),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLDOWN_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg);
    lamp_off();
}

static void lamp_on(void)
{
    gpio_set_level(CONFIG_LAMP_CTRL_PIN, 1);
    ESP_LOGI(TAG, "Lamp ON");
}

static void lamp_off(void)
{
    gpio_set_level(CONFIG_LAMP_CTRL_PIN, 0);
    ESP_LOGI(TAG, "Lamp OFF");
}

/* ================================================================ */

static void trim_newline(char *str)
{
    size_t len = strlen(str);
    while (len > 0 && (str[len-1] == '\n' || str[len-1] == '\r')) {
        str[--len] = '\0';
    }
}

/* ================================================================ */

static int scan_channels(int32_t *results)
{
    /* The LTC2448 pipeline:
     *   After the previous ltc2448_read(n), channel n conversion is in
     *   progress.  We call ltc2448_read(m) to get channel n's result
     *   and set channel m for the next conversion.
     *
     *   Before entering this function, the last ltc2448_read() call
     *   would have set channel 0.  So the first read here gets CH0. */
    for (int i = 0; i < NUM_CHANNELS; i++) {
        uint8_t next = (uint8_t)((i + 1) % NUM_CHANNELS);
        int32_t code = ltc2448_read(next);
        if (code == INT32_MIN) return -1;
        results[i] = code;
    }
    return 0;
}

/* ================================================================ */

static void send_data(const char *label, const int32_t *raw)
{
    if (!raw) return;

    printf("<%s>\n", label);
    for (int i = 0; i < NUM_CHANNELS; i++) {
        char suffix = (i == NUM_CHANNELS - 1) ? '\n' : ',';
        printf("%ld%c", (long)raw[i], suffix);
    }
    fflush(stdout);
}

/* ================================================================ */

static void cmd_help(void)
{
    printf("Commands:\n");
    printf("  REF      – measure reference (dark + light)\n");
    printf("  SAMPLE   – measure sample (light on)\n");
    printf("  STATUS   – show lamp state & data validity\n");
    printf("  HELP     – this help\n");
    fflush(stdout);
}

static void cmd_status(void)
{
    printf("Lamp:       %s\n", gpio_get_level(CONFIG_LAMP_CTRL_PIN) ? "ON" : "OFF");
    printf("Dark data:  %s\n", g_dark_valid  ? "valid" : "invalid");
    printf("Light data: %s\n", g_light_valid ? "valid" : "invalid");
    printf("Sample data:%s\n", g_sample_valid ? "valid" : "invalid");
    fflush(stdout);
}

static void cmd_meas_ref(void)
{
    printf(">>> Measuring reference signal ...\n");
    fflush(stdout);

    /* Step 1: Dark measurement (lamp OFF) */
    lamp_off();
    vTaskDelay(pdMS_TO_TICKS(LAMP_DARK_SETTLE_MS));

    ESP_LOGI(TAG, "Scanning dark ...");
    if (scan_channels(g_dark_raw) != 0) {
        printf("ERROR: dark scan failed\n");
        fflush(stdout);
        return;
    }
    g_dark_valid = true;
    send_data("DARK", g_dark_raw);

    /* Step 2: Light measurement (lamp ON) */
    lamp_on();
    vTaskDelay(pdMS_TO_TICKS(LAMP_LIGHT_SETTLE_MS));

    ESP_LOGI(TAG, "Scanning light ...");
    if (scan_channels(g_light_raw) != 0) {
        printf("ERROR: light scan failed\n");
        fflush(stdout);
        return;
    }
    g_light_valid = true;
    send_data("LIGHT", g_light_raw);

    printf(">>> Reference measurement done.\n");
    fflush(stdout);
}

static void cmd_meas_sample(void)
{
    printf(">>> Measuring sample signal ...\n");
    fflush(stdout);

    lamp_on();
    vTaskDelay(pdMS_TO_TICKS(LAMP_LIGHT_SETTLE_MS));

    ESP_LOGI(TAG, "Scanning sample ...");
    if (scan_channels(g_sample_raw) != 0) {
        printf("ERROR: sample scan failed\n");
        fflush(stdout);
        return;
    }
    g_sample_valid = true;
    send_data("SAMPLE", g_sample_raw);

    printf(">>> Sample measurement done.\n");
    fflush(stdout);
}

/* ================================================================ */

void app_main(void)
{
    ESP_LOGI(TAG, "Hyperspectra sensor firmware starting ...");

    /* Initialize lamp GPIO */
    lamp_init();

    /* Initialize LTC2448 ADC */
    esp_err_t ret = ltc2448_init();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LTC2448 init failed: %s", esp_err_to_name(ret));
        printf("FATAL: ADC init failed\n");
        fflush(stdout);
        return;
    }

    /* Prime the pipeline: after init, CH0 conversion is running.
     * Do a dummy read to discard any stale data and set CH1.
     * Then scan once to prime CH0 for the next scan. */
    int32_t dummy = ltc2448_read(1);
    if (dummy == INT32_MIN) {
        printf("FATAL: ADC read failed\n");
        fflush(stdout);
        return;
    }

    printf("\n=== Hyperspectra Sensor Ready ===\n");
    cmd_help();

    /* Command loop */
    char cmd[64];
    while (1) {
        printf("> ");
        fflush(stdout);

        if (fgets(cmd, sizeof(cmd), stdin) == NULL) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        trim_newline(cmd);

        if (strlen(cmd) == 0) continue;

        if (strcmp(cmd, "REF") == 0) {
            cmd_meas_ref();
        } else if (strcmp(cmd, "SAMPLE") == 0) {
            cmd_meas_sample();
        } else if (strcmp(cmd, "STATUS") == 0 || strcmp(cmd, "STAT") == 0) {
            cmd_status();
        } else if (strcmp(cmd, "HELP") == 0 || strcmp(cmd, "?") == 0) {
            cmd_help();
        } else {
            printf("Unknown command: %s  (type HELP)\n", cmd);
            fflush(stdout);
        }
    }
}

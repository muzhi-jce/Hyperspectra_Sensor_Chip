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
#define SCAN_CH_COUNT     (NUM_CHANNELS + 1)  /* 16 ch + 1 dummy */

/* --- Data storage --- */
static int32_t g_dark_raw[NUM_CHANNELS];
static int32_t g_light_raw[NUM_CHANNELS];
static int32_t g_sample_raw[NUM_CHANNELS];
static bool g_dark_valid  = false;
static bool g_light_valid = false;
static bool g_sample_valid = false;

/* OSR state – synced with ltc2448 driver */
static uint32_t          g_osr_val = 256;
static ltc2448_speed_mode_t g_osr_speed = LTC2448_SPEED_1X;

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
static void cmd_osr(const char *args);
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
    /* Dummy read to synchronize pipeline and ensure alignment.
     * Discards the first ambiguous result (boot diff or CH0) and
     * sets CH0 for the first real conversion. */
    ltc2448_read(0);

    /* Read CH0 first, stepping CH0→CH15 */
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

static const uint32_t OSR_TABLE[] = { 64, 128, 256, 512, 1024, 2048, 4096, 8192, 16384, 32768 };
static const int OSR_TABLE_LEN = sizeof(OSR_TABLE) / sizeof(OSR_TABLE[0]);

static ltc2448_osr_t osr_val_to_enum(uint32_t val)
{
    switch (val) {
        case 64:    return LTC2448_OSR_64;
        case 128:   return LTC2448_OSR_128;
        case 256:   return LTC2448_OSR_256;
        case 512:   return LTC2448_OSR_512;
        case 1024:  return LTC2448_OSR_1024;
        case 2048:  return LTC2448_OSR_2048;
        case 4096:  return LTC2448_OSR_4096;
        case 8192:  return LTC2448_OSR_8192;
        case 16384: return LTC2448_OSR_16384;
        case 32768: return LTC2448_OSR_32768;
        default:    return LTC2448_OSR_KEEP;
    }
}

static void cmd_osr(const char *args)
{
    if (args == NULL || strlen(args) == 0) {
        float t_ch = (float)g_osr_val * 0.104f;
        if (g_osr_speed == LTC2448_SPEED_2X) t_ch *= 0.5f;
        printf("OSR: %lu (%luX)  per-channel: ~%.0f ms  full-scan: ~%.0f ms\n",
               (unsigned long)g_osr_val,
               (unsigned long)(g_osr_speed == LTC2448_SPEED_2X ? 2 : 1),
               t_ch, t_ch * SCAN_CH_COUNT);
        printf("Available: ");
        for (int i = 0; i < OSR_TABLE_LEN; i++)
            printf("%lu%s", (unsigned long)OSR_TABLE[i],
                   (i == OSR_TABLE_LEN - 1) ? "\n" : " ");
        printf("Usage: OSR <val> [1X|2X]\n");
        fflush(stdout);
        return;
    }

    char buf[32];
    strncpy(buf, args, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *token = strtok(buf, " ");
    if (token == NULL) { cmd_osr(NULL); return; }

    uint32_t val = (uint32_t)atoi(token);
    ltc2448_osr_t osr_enum = osr_val_to_enum(val);
    if (osr_enum == LTC2448_OSR_KEEP) {
        printf("Invalid OSR. Valid: ");
        for (int i = 0; i < OSR_TABLE_LEN; i++)
            printf("%lu ", (unsigned long)OSR_TABLE[i]);
        printf("\n");
        fflush(stdout);
        return;
    }

    ltc2448_speed_mode_t speed = LTC2448_SPEED_1X;
    token = strtok(NULL, " ");
    if (token != NULL) {
        if (strcmp(token, "2X") == 0 || strcmp(token, "2x") == 0)
            speed = LTC2448_SPEED_2X;
        else if (strcmp(token, "1X") != 0 && strcmp(token, "1x") != 0) {
            printf("Invalid speed (use 1X or 2X)\n");
            fflush(stdout);
            return;
        }
    }

    ltc2448_set_osr(osr_enum, speed);
    g_osr_val   = val;
    g_osr_speed = speed;

    float t_ch = (float)val * 0.104f;
    if (speed == LTC2448_SPEED_2X) t_ch *= 0.5f;
    printf("OSR set to %lu (%luX)  per-channel: ~%.0f ms  full-scan: ~%.0f ms\n",
           (unsigned long)val,
           (unsigned long)(speed == LTC2448_SPEED_2X ? 2 : 1),
           t_ch, t_ch * SCAN_CH_COUNT);
    fflush(stdout);
}

/* ================================================================ */

static void cmd_help(void)
{
    printf("Commands:\n");
    printf("  REF      – measure reference (dark + light)\n");
    printf("  SAMPLE   – measure sample (light on)\n");
    printf("  STATUS   – show lamp state & data validity\n");
    printf("  OSR      – show/set oversampling ratio (current: %lu)\n", (unsigned long)g_osr_val);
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
        lamp_off();
        return;
    }
    g_light_valid = true;
    send_data("LIGHT", g_light_raw);

    lamp_off();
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
        lamp_off();
        return;
    }
    g_sample_valid = true;
    send_data("SAMPLE", g_sample_raw);

    lamp_off();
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

    /* After init, CH0 single-ended conversion is complete.
     * scan_channels will read CH0 as results[0], CH1 as results[1], etc. */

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
        } else if (strncmp(cmd, "OSR", 3) == 0) {
            cmd_osr((strlen(cmd) > 3) ? (cmd + 4) : NULL);
        } else if (strcmp(cmd, "HELP") == 0 || strcmp(cmd, "?") == 0) {
            cmd_help();
        } else {
            printf("Unknown command: %s  (type HELP)\n", cmd);
            fflush(stdout);
        }
    }
}

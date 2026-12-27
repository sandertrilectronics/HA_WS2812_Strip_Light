#include "rd03d.h"

#include <math.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Report frame: AA FF 03 00 | 3 targets x 8 bytes | 55 CC
// Target: x(2) y(2) speed(2) resolution(2), little endian; bit 15 set = positive, value in bits 0..14
#define FRAME_LEN   30

static const char *TAG = "RD03D";

static rd03d_target_t _target = { .age_ms = -1 };
static int64_t _last_frame_us = -1;
static portMUX_TYPE _mux = portMUX_INITIALIZER_UNLOCKED;

static int16_t decode(const uint8_t *p) {
    uint16_t raw = p[0] | (p[1] << 8);
    int16_t v = raw & 0x7FFF;
    return (raw & 0x8000) ? v : -v;
}

static void parse_frame(const uint8_t *f) {
    // first target only (the module reports in single-target mode by default)
    const uint8_t *t = &f[4];
    rd03d_target_t r = {0};
    r.valid = memcmp(t, "\0\0\0\0\0\0\0\0", 8) != 0;
    if (r.valid) {
        r.x_mm = decode(&t[0]);
        r.y_mm = decode(&t[2]);
        r.speed_cms = decode(&t[4]);
        r.distance_mm = (uint16_t)sqrtf((float)r.x_mm * r.x_mm + (float)r.y_mm * r.y_mm);
    }

    taskENTER_CRITICAL(&_mux);
    _target = r;
    _last_frame_us = esp_timer_get_time();
    taskEXIT_CRITICAL(&_mux);
}

static void rd03d_task(void *arg) {
    uint8_t frame[FRAME_LEN];
    int pos = 0;
    uint8_t b;

    while (1) {
        if (uart_read_bytes(RD03D_UART_NUM, &b, 1, portMAX_DELAY) != 1) {
            continue;
        }
        // sync on the header AA FF 03 00
        static const uint8_t hdr[4] = { 0xAA, 0xFF, 0x03, 0x00 };
        if (pos < 4) {
            if (b == hdr[pos]) {
                frame[pos++] = b;
            } else {
                pos = (b == hdr[0]) ? 1 : 0;
                frame[0] = b;
            }
            continue;
        }
        frame[pos++] = b;
        if (pos == FRAME_LEN) {
            if (frame[28] == 0x55 && frame[29] == 0xCC) {
                parse_frame(frame);
            }
            pos = 0;
        }
    }
}

void rd03d_init(void) {
    uart_config_t cfg = {
        .baud_rate = RD03D_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_driver_install(RD03D_UART_NUM, 512, 0, 0, NULL, 0);
    if (err == ESP_OK) err = uart_param_config(RD03D_UART_NUM, &cfg);
    if (err == ESP_OK) err = uart_set_pin(RD03D_UART_NUM, RD03D_TX_GPIO, RD03D_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "UART init failed: %s", esp_err_to_name(err));
        return;
    }
    xTaskCreate(rd03d_task, "rd03d", 3072, NULL, 5, NULL);
    ESP_LOGI(TAG, "Radar on UART%d, RX GPIO %d, TX GPIO %d", RD03D_UART_NUM, RD03D_RX_GPIO, RD03D_TX_GPIO);
}

rd03d_target_t rd03d_get(void) {
    taskENTER_CRITICAL(&_mux);
    rd03d_target_t r = _target;
    int64_t last = _last_frame_us;
    taskEXIT_CRITICAL(&_mux);
    r.age_ms = (last < 0) ? -1 : (esp_timer_get_time() - last) / 1000;
    return r;
}

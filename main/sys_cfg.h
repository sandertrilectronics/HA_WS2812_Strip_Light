#pragma once

#include <stdbool.h>
#include "esp_system.h"

#define LED_COUNT_MIN   1
#define LED_COUNT_MAX   1000

#define RADAR_WIDTH_MAX         (2 * LED_COUNT_MAX)     // radar_width: 1..2x LED count
#define RADAR_DISTANCE_MAX_MM   8000

// On/off transition style (values are stored in the settings: only append new ones)
typedef enum {
    TRANSITION_MIDDLE_OUT = 0,  // from both ends towards the middle (off: reverse)
    TRANSITION_FADE,            // whole strip fades in/out
    TRANSITION_INSTANT,         // switch immediately
    TRANSITION_CENTER_OUT,      // from the middle towards both ends (off: reverse)
    TRANSITION_WIPE,            // sweep from first to last LED (off: reverse)
    TRANSITION_DISSOLVE,        // LEDs fade in/out in random order
    TRANSITION_TL_SINGLE,       // fluorescent tubes blinking on, off instantly:
    TRANSITION_TL_DOUBLE,       //   each tube is 1..4 LEDs and starts on its own
    TRANSITION_TL_TRIPLE,       //   (15 LEDs: single = 15 tubes, double = 8, ...)
    TRANSITION_TL_QUAD,
    TRANSITION_COUNT
} transition_t;

// Display names, indexed by transition_t (used by the web page and Home Assistant)
extern const char *transition_names[TRANSITION_COUNT];

// Define your settings structure
typedef struct {
    char ip_address[16];   // e.g., "192.168.1.100"
    char gateway[16];      // e.g., "192.168.1.1"
    char netmask[16];      // e.g., "255.255.255.0"
    bool dhcp_enable;
    int led_count;          // number of LEDs on the strip (applied after reboot)
    int transition;         // transition_t
    bool radar_enable;      // radar display on/off
    int radar_width;        // LEDs lit around the target (1..2x led_count, clamped at use)
    int radar_min_mm;       // distance mapped to the first LED
    int radar_max_mm;       // distance mapped to the last LED
    char mqtt_uri[128];     // e.g., "mqtt://broker.hivemq.com"
    char mqtt_user[64];
    char mqtt_pass[64];
    char device_name[64]; // New setting
} device_settings_t;

extern device_settings_t settings;

extern esp_err_t save_settings(const device_settings_t *settings);

extern esp_err_t load_settings(device_settings_t *settings);

extern void print_settings(const device_settings_t *settings);

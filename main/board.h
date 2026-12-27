#pragma once

#include "sdkconfig.h"

// Pin assignment per PCB, selected by the build target (idf.py set-target ...)

#if CONFIG_IDF_TARGET_ESP32C6
// PCB rev 2: ESP32-C6-WROOM-1
#define BOARD_STRIP_DATA_GPIO   11      // R40 -> Q1 level shifter (5 V) -> R3 -> J5 data
#define BOARD_STRIP_POWER_GPIO  21      // Q2 low-side switch of the strip GND, active high
#define BOARD_STATUS_LED_GPIO   0       // D3, active high (also on JP2)
#define BOARD_RADAR_RX_GPIO     6       // ESP RX  <- radar TX
#define BOARD_RADAR_TX_GPIO     5       // ESP TX  -> radar RX

#elif CONFIG_IDF_TARGET_ESP32C3
// PCB rev 1: ESP32-C3 (no strip power switch, no status LED)
#define BOARD_STRIP_DATA_GPIO   7
#define BOARD_RADAR_RX_GPIO     6
#define BOARD_RADAR_TX_GPIO     5

#else
#error "Unsupported target: use esp32c6 (PCB rev 2) or esp32c3 (PCB rev 1)"
#endif

#pragma once

#include <stdbool.h>
#include <stdint.h>

// Ai-Thinker Rd-03D 24 GHz radar on UART1
#define RD03D_UART_NUM      1
#define RD03D_RX_GPIO       6       // ESP RX  <- radar TX
#define RD03D_TX_GPIO       5       // ESP TX  -> radar RX
#define RD03D_BAUD          256000

typedef struct {
    bool valid;         // a target is currently detected
    int16_t x_mm;       // left/right of the sensor
    int16_t y_mm;       // distance in front of the sensor
    int16_t speed_cms;  // cm/s, negative = approaching
    uint16_t distance_mm;
    int64_t age_ms;     // time since the last frame from the sensor (-1 = never)
} rd03d_target_t;

void rd03d_init(void);
rd03d_target_t rd03d_get(void);

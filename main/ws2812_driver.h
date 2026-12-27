#ifndef WS2812_DRIVER_H
#define WS2812_DRIVER_H

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "board.h"

#ifdef __cplusplus
extern "C" {
#endif

//
#define DRIVER_TM1814           1

// WS2812 LED Strip Configuration
#define WS2812_GPIO_PIN         BOARD_STRIP_DATA_GPIO
#define WS2812_RMT_CHANNEL      RMT_CHANNEL_0
#define WS2812_RMT_TX_GPIO      WS2812_GPIO_PIN

// WS2812 Timing Constants (in nanoseconds)
#define WS2812_T0H_NS           350     // 0 bit high time
#define WS2812_T0L_NS           900     // 0 bit low time  
#define WS2812_T1H_NS           900     // 1 bit high time
#define WS2812_T1L_NS           350     // 1 bit low time
#define WS2812_RESET_US         280     // Reset time in microseconds

// Color macros
#define WS2812_COLOR(r, g, b)   (((uint32_t)(r) << 16) | ((uint32_t)(g) << 8) | (b))
#define WS2812_RED(color)       ((color >> 16) & 0xFF)
#define WS2812_GREEN(color)     ((color >> 8) & 0xFF)
#define WS2812_BLUE(color)      (color & 0xFF)

// Common colors
#define WS2812_COLOR_BLACK      WS2812_COLOR(0, 0, 0)
#define WS2812_COLOR_WHITE      WS2812_COLOR(255, 255, 255)
#define WS2812_COLOR_RED        WS2812_COLOR(255, 0, 0)
#define WS2812_COLOR_GREEN      WS2812_COLOR(0, 255, 0)
#define WS2812_COLOR_BLUE       WS2812_COLOR(0, 0, 255)
#define WS2812_COLOR_YELLOW     WS2812_COLOR(255, 255, 0)
#define WS2812_COLOR_CYAN       WS2812_COLOR(0, 255, 255)
#define WS2812_COLOR_MAGENTA    WS2812_COLOR(255, 0, 255)

// Animation modes
typedef enum {
    WS2812_ANIM_NONE = 0,
    WS2812_ANIM_RAINBOW,
    WS2812_ANIM_CHASE,
    WS2812_ANIM_FADE,
    WS2812_ANIM_TWINKLE,
    WS2812_ANIM_SOLID
} ws2812_animation_t;

// WS2812 Strip handle
typedef struct {
    uint32_t *pixel_buffer;
    uint16_t led_count;
    uint8_t gpio_pin;
    bool initialized;
    ws2812_animation_t current_animation;
    uint32_t animation_speed;
    uint32_t animation_color;
    uint8_t brightness;
    uint32_t animation_step;
} ws2812_strip_t;

/**
 * @brief Initialize WS2812 LED strip
 * 
 * @param strip Pointer to WS2812 strip handle
 * @param led_count Number of LEDs in the strip
 * @return ESP_OK on success
 */
esp_err_t ws2812_init(ws2812_strip_t *strip, uint16_t led_count);

/**
 * @brief Send black to the first `count` LEDs, independent of the configured length.
 *        Use at boot to switch off LEDs beyond a reduced led_count.
 */
esp_err_t ws2812_blank(ws2812_strip_t *strip, uint16_t count);

/**
 * @brief Deinitialize WS2812 LED strip and free resources
 * 
 * @param strip Pointer to WS2812 strip handle
 * @return ESP_OK on success
 */
esp_err_t ws2812_deinit(ws2812_strip_t *strip);

/**
 * @brief Set color of a single LED
 * 
 * @param strip Pointer to WS2812 strip handle
 * @param index LED index (0 to LED_COUNT-1)
 * @param color 24-bit RGB color value
 * @return ESP_OK on success
 */
esp_err_t ws2812_set_pixel(ws2812_strip_t *strip, uint16_t index, uint32_t color);

/**
 * @brief Set color of all LEDs
 * 
 * @param strip Pointer to WS2812 strip handle
 * @param color 24-bit RGB color value
 * @return ESP_OK on success
 */
esp_err_t ws2812_set_all_pixels(ws2812_strip_t *strip, uint32_t color);

/**
 * @brief Update LED strip (send data to LEDs)
 * 
 * @param strip Pointer to WS2812 strip handle
 * @return ESP_OK on success
 */
esp_err_t ws2812_update(ws2812_strip_t *strip);

/**
 * @brief Clear all LEDs (turn them off)
 * 
 * @param strip Pointer to WS2812 strip handle
 * @return ESP_OK on success
 */
esp_err_t ws2812_clear(ws2812_strip_t *strip);

/**
 * @brief Set brightness for all LEDs (0-255)
 * 
 * @param strip Pointer to WS2812 strip handle
 * @param brightness Brightness value (0-255)
 * @return ESP_OK on success
 */
esp_err_t ws2812_set_brightness(ws2812_strip_t *strip, uint8_t brightness);

/**
 * @brief Start an animation
 * 
 * @param strip Pointer to WS2812 strip handle
 * @param animation Animation type
 * @param speed Animation speed (delay in ms between updates)
 * @param color Primary color for animation
 * @return ESP_OK on success
 */
esp_err_t ws2812_start_animation(ws2812_strip_t *strip, ws2812_animation_t animation, 
                                uint32_t speed, uint32_t color);

/**
 * @brief Stop current animation
 * 
 * @param strip Pointer to WS2812 strip handle
 * @return ESP_OK on success
 */
esp_err_t ws2812_stop_animation(ws2812_strip_t *strip);

/**
 * @brief Update animation (call this periodically in a task)
 * 
 * @param strip Pointer to WS2812 strip handle
 * @return ESP_OK on success
 */
esp_err_t ws2812_update_animation(ws2812_strip_t *strip);

/**
 * @brief Create HSV color (Hue, Saturation, Value)
 * 
 * @param hue Hue (0-359)
 * @param sat Saturation (0-255)
 * @param val Value/Brightness (0-255)
 * @return 24-bit RGB color value
 */
uint32_t ws2812_hsv_to_rgb(uint16_t hue, uint8_t sat, uint8_t val);

#ifdef __cplusplus
}
#endif

#endif // WS2812_DRIVER_H
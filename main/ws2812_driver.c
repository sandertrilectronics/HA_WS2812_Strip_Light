#include "ws2812_driver.h"
#include "driver/rmt_tx.h"
#include "esp_log.h"
#include "esp_check.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>
#include <math.h>

static const char *TAG = "LED";

// RMT encoder for WS2812
typedef struct {
    rmt_encoder_t base;
    rmt_encoder_t *bytes_encoder;
    rmt_encoder_t *copy_encoder;
    int state;
    rmt_symbol_word_t reset_code;
} rmt_led_strip_encoder_t;

static rmt_channel_handle_t led_chan = NULL;
static rmt_encoder_handle_t led_encoder = NULL;

// WS2812 timing configuration (for 80MHz APB clock)
#define RMT_LED_STRIP_RESOLUTION_HZ 10000000 // 10MHz resolution, 1 tick = 0.1us (led strip needs a high resolution)

static size_t rmt_encode_led_strip(rmt_encoder_t *encoder, rmt_channel_handle_t channel, const void *primary_data, size_t data_size, rmt_encode_state_t *ret_state)
{
    rmt_led_strip_encoder_t *led_encoder = __containerof(encoder, rmt_led_strip_encoder_t, base);
    rmt_encoder_handle_t bytes_encoder = led_encoder->bytes_encoder;
    rmt_encoder_handle_t copy_encoder = led_encoder->copy_encoder;
    rmt_encode_state_t session_state = 0;
    rmt_encode_state_t state = 0;
    size_t encoded_symbols = 0;
    switch (led_encoder->state) {
        case 0: // send RGB data
            encoded_symbols += bytes_encoder->encode(bytes_encoder, channel, primary_data, data_size, &session_state);
            if (session_state & RMT_ENCODING_COMPLETE) {
                led_encoder->state = 1; // switch to next state when current encoding session finished
            }
            if (session_state & RMT_ENCODING_MEM_FULL) {
                state |= RMT_ENCODING_MEM_FULL;
                goto out; // yield if there's no free space for encoding artifacts
            }  
        // fall-through
        case 1: // send reset code
            encoded_symbols += copy_encoder->encode(copy_encoder, channel, &led_encoder->reset_code, sizeof(led_encoder->reset_code), &session_state);
            if (session_state & RMT_ENCODING_COMPLETE) {
                led_encoder->state = 0; // back to the initial encoding session
                state |= RMT_ENCODING_COMPLETE;
            }
            if (session_state & RMT_ENCODING_MEM_FULL) {
                state |= RMT_ENCODING_MEM_FULL;
                goto out; // yield if there's no free space for encoding artifacts
            }  
    }
out:
    *ret_state = state;
    return encoded_symbols;
}

static esp_err_t rmt_del_led_strip_encoder(rmt_encoder_t *encoder)
{
    rmt_led_strip_encoder_t *led_encoder = __containerof(encoder, rmt_led_strip_encoder_t, base);
    rmt_del_encoder(led_encoder->bytes_encoder);
    rmt_del_encoder(led_encoder->copy_encoder);
    free(led_encoder);
    return ESP_OK;
}

static esp_err_t rmt_led_strip_encoder_reset(rmt_encoder_t *encoder)
{
    rmt_led_strip_encoder_t *led_encoder = __containerof(encoder, rmt_led_strip_encoder_t, base);
    rmt_encoder_reset(led_encoder->bytes_encoder);
    rmt_encoder_reset(led_encoder->copy_encoder);
    led_encoder->state = 0;
    return ESP_OK;
}

static esp_err_t rmt_new_led_strip_encoder(rmt_encoder_handle_t *ret_encoder)
{
    esp_err_t ret = ESP_OK;
    rmt_led_strip_encoder_t *led_encoder = NULL;
    led_encoder = calloc(1, sizeof(rmt_led_strip_encoder_t));
    ESP_GOTO_ON_FALSE(led_encoder, ESP_ERR_NO_MEM, err, TAG, "no mem for led strip encoder");
    led_encoder->base.encode = rmt_encode_led_strip;
    led_encoder->base.del = rmt_del_led_strip_encoder;
    led_encoder->base.reset = rmt_led_strip_encoder_reset;
    // different led strip might have its own timing requirements, following parameter is for WS2812
#if DRIVER_TM1814 == 1
    rmt_bytes_encoder_config_t bytes_encoder_config = {
        .bit0 = {
            .level0 = 1,
            .duration0 = 0.4 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T0H=0.4us
            .level1 = 0,
            .duration1 = 0.8 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T0L=0.9us (period 1.3us)
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = 0.8 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T1H=0.8us
            .level1 = 0,
            .duration1 = 0.4 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T1L=0.5us (period 1.3us)
        },
        .flags.msb_first = 1 // MSB first
    };
#else
    rmt_bytes_encoder_config_t bytes_encoder_config = {
        .bit0 = {
            .level0 = 1,
            .duration0 = 0.3 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T0H=0.4us
            .level1 = 0,
            .duration1 = 0.9 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T0L=0.8us
        },
        .bit1 = {
            .level0 = 1,
            .duration0 = 0.9 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T1H=0.8us
            .level1 = 0,
            .duration1 = 0.3 * RMT_LED_STRIP_RESOLUTION_HZ / 1000000, // T1L=0.4us
        },
        .flags.msb_first = 1 // WS2812 transfer bit order: G7...G0, R7...R0, B7...B0
    };
#endif
    ESP_GOTO_ON_ERROR(rmt_new_bytes_encoder(&bytes_encoder_config, &led_encoder->bytes_encoder), err, TAG, "create bytes encoder failed");

    rmt_copy_encoder_config_t copy_encoder_config = {};
    ESP_GOTO_ON_ERROR(rmt_new_copy_encoder(&copy_encoder_config, &led_encoder->copy_encoder), err, TAG, "create copy encoder failed");

#if DRIVER_TM1814 == 1
    // TM1814 reset is a high level >= 200us on the wire (inverted by the RMT invert_out flag)
    uint32_t reset_ticks = RMT_LED_STRIP_RESOLUTION_HZ / 1000000 * 300; // reset code duration 300us
    led_encoder->reset_code = (rmt_symbol_word_t) {
        .level0 = 0,
        .duration0 = reset_ticks,
        .level1 = 1,
        .duration1 = 1000,
    };
#else
    uint32_t reset_ticks = RMT_LED_STRIP_RESOLUTION_HZ / 1000000 * 50 / 2; // reset code duration 50us
    led_encoder->reset_code = (rmt_symbol_word_t) {
        .level0 = 0,
        .duration0 = reset_ticks,
        .level1 = 0,
        .duration1 = reset_ticks,
    };
#endif
    *ret_encoder = &led_encoder->base;
    return ESP_OK;

err:

    if (led_encoder) {
        if (led_encoder->bytes_encoder) {
            rmt_del_encoder(led_encoder->bytes_encoder);
        }
        if (led_encoder->copy_encoder) {
            rmt_del_encoder(led_encoder->copy_encoder);
        }
        free(led_encoder);
    }
    return ret;
}

esp_err_t ws2812_init(ws2812_strip_t *strip, uint16_t led_count)
{
    if (!strip || led_count == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    // Initialize strip structure
    strip->led_count = led_count;
    strip->gpio_pin = WS2812_GPIO_PIN;
    strip->initialized = false;
    strip->current_animation = WS2812_ANIM_NONE;
    strip->animation_speed = 100;
    strip->animation_color = WS2812_COLOR_WHITE;
    strip->brightness = 255;
    strip->animation_step = 0;

    // Allocate pixel buffer
    strip->pixel_buffer = (uint32_t*)calloc(led_count, sizeof(uint32_t));
    if (!strip->pixel_buffer) {
        ESP_LOGE(TAG, "Failed to allocate pixel buffer");
        return ESP_ERR_NO_MEM;
    }

    // Configure RMT TX channel
    rmt_tx_channel_config_t tx_chan_config = {
        .clk_src = RMT_CLK_SRC_DEFAULT, // select source clock
        .gpio_num = WS2812_GPIO_PIN,
        .mem_block_symbols = 64, // increase the block size can make the LED less flickering
        .resolution_hz = RMT_LED_STRIP_RESOLUTION_HZ,
        .trans_queue_depth = 4, // set the number of transactions that can be pending in the background
#if DRIVER_TM1814 == 1
        .flags.invert_out = 1, // TM1814 needs an inverted signal; the output level shifter does not invert
#else
        .flags.invert_out = 0, // do not invert the output signal
#endif
    };
    
    esp_err_t ret = rmt_new_tx_channel(&tx_chan_config, &led_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create RMT TX channel: %s", esp_err_to_name(ret));
        free(strip->pixel_buffer);
        return ret;
    }

    // Create LED strip encoder
    ret = rmt_new_led_strip_encoder(&led_encoder);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create LED strip encoder: %s", esp_err_to_name(ret));
        rmt_del_channel(led_chan);
        free(strip->pixel_buffer);
        return ret;
    }

    // Enable RMT TX channel
    ret = rmt_enable(led_chan);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enable RMT channel: %s", esp_err_to_name(ret));
        rmt_del_encoder(led_encoder);
        rmt_del_channel(led_chan);
        free(strip->pixel_buffer);
        return ret;
    }

    strip->initialized = true;
    ESP_LOGI(TAG, "WS2812 LED strip initialized with %d LEDs on GPIO %d", led_count, WS2812_GPIO_PIN);

    return ESP_OK;
}

esp_err_t ws2812_deinit(ws2812_strip_t *strip)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    // Disable RMT channel
    rmt_disable(led_chan);
    
    // Delete encoder and channel
    rmt_del_encoder(led_encoder);
    rmt_del_channel(led_chan);
    
    // Free pixel buffer
    free(strip->pixel_buffer);
    strip->pixel_buffer = NULL;
    strip->initialized = false;
    
    ESP_LOGI(TAG, "WS2812 LED strip deinitialized");
    return ESP_OK;
}

esp_err_t ws2812_set_pixel(ws2812_strip_t *strip, uint16_t index, uint32_t color)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    if (index >= strip->led_count) {
        return ESP_ERR_INVALID_ARG;
    }

    // Apply brightness scaling
    uint8_t r = WS2812_RED(color);
    uint8_t g = WS2812_GREEN(color);
    uint8_t b = WS2812_BLUE(color);
    
    r = (r * strip->brightness) / 255;
    g = (g * strip->brightness) / 255;
    b = (b * strip->brightness) / 255;
    
    strip->pixel_buffer[index] = WS2812_COLOR(r, g, b);
    return ESP_OK;
}

esp_err_t ws2812_set_all_pixels(ws2812_strip_t *strip, uint32_t color)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    for (uint16_t i = 0; i < strip->led_count; i++) {
        esp_err_t ret = ws2812_set_pixel(strip, i, color);
        if (ret != ESP_OK) {
            return ret;
        }
    }
    
    return ESP_OK;
}

esp_err_t ws2812_update(ws2812_strip_t *strip)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }

    
#if DRIVER_TM1814 == 1
    int data_len = 8 + (strip->led_count * 4); // 8 bytes for command code + 4 bytes per LED
    
    uint8_t *led_strip_pixels = (uint8_t*)malloc(data_len);
    if (!led_strip_pixels) {
        return ESP_ERR_NO_MEM;
    }

    // Add command code
    led_strip_pixels[0] = 0x3F;
    led_strip_pixels[1] = 0x3F;
    led_strip_pixels[2] = 0x3F;
    led_strip_pixels[3] = 0x3F;
    led_strip_pixels[4] = 0xC0;
    led_strip_pixels[5] = 0xC0;
    led_strip_pixels[6] = 0xC0;
    led_strip_pixels[7] = 0xC0;

    // Fill the pixel buffer with GRB data
    for (uint16_t i = 0; i < strip->led_count; i++) {
        uint32_t color = strip->pixel_buffer[i];
        led_strip_pixels[8 + (i * 4) + 0] = WS2812_GREEN(color);  // G
        led_strip_pixels[8 + (i * 4) + 1] = WS2812_RED(color);    // R
        led_strip_pixels[8 + (i * 4) + 2] = 0;   // B
        led_strip_pixels[8 + (i * 4) + 3] = 0;
    }
#else
    int data_len = strip->led_count * 3; // 3 bytes per LED

    // Convert RGB to GRB format for WS2812
    uint8_t *led_strip_pixels = (uint8_t*)malloc(data_len);
    if (!led_strip_pixels) {
        return ESP_ERR_NO_MEM;
    }

    // Fill the pixel buffer with GRB data
    for (uint16_t i = 0; i < strip->led_count; i++) {
        uint32_t color = strip->pixel_buffer[i];
        led_strip_pixels[i * 3 + 0] = WS2812_GREEN(color);  // G
        led_strip_pixels[i * 3 + 1] = WS2812_RED(color);    // R
        led_strip_pixels[i * 3 + 2] = WS2812_BLUE(color);   // B
    }
#endif

    // Transmit data via RMT
    rmt_transmit_config_t tx_config = {
        .loop_count = 0, // no transfer loop
    };
    
    esp_err_t ret = rmt_transmit(led_chan, led_encoder, led_strip_pixels, data_len, &tx_config);
    if (ret == ESP_OK) {
        // rmt_transmit is asynchronous; the buffer must stay valid until the transfer is done
        ret = rmt_tx_wait_all_done(led_chan, portMAX_DELAY);
    }
    free(led_strip_pixels);
    
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to transmit RMT data: %s", esp_err_to_name(ret));
        return ret;
    }

    return ESP_OK;
}

esp_err_t ws2812_blank(ws2812_strip_t *strip, uint16_t count)
{
    if (!strip || !strip->initialized || count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    // temporarily swap in a black buffer of the requested length and send it
    uint32_t *black = (uint32_t*)calloc(count, sizeof(uint32_t));
    if (!black) {
        return ESP_ERR_NO_MEM;
    }

    uint32_t *saved_buffer = strip->pixel_buffer;
    uint16_t saved_count = strip->led_count;
    strip->pixel_buffer = black;
    strip->led_count = count;

    esp_err_t ret = ws2812_update(strip);

    strip->pixel_buffer = saved_buffer;
    strip->led_count = saved_count;
    free(black);
    return ret;
}

esp_err_t ws2812_clear(ws2812_strip_t *strip)
{
    esp_err_t ret = ws2812_set_all_pixels(strip, WS2812_COLOR_BLACK);
    if (ret != ESP_OK) {
        return ret;
    }
    
    return ws2812_update(strip);
}

esp_err_t ws2812_set_brightness(ws2812_strip_t *strip, uint8_t brightness)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    strip->brightness = brightness;
    return ESP_OK;
}

esp_err_t ws2812_start_animation(ws2812_strip_t *strip, ws2812_animation_t animation, 
                                uint32_t speed, uint32_t color)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    strip->current_animation = animation;
    strip->animation_speed = speed;
    strip->animation_color = color;
    strip->animation_step = 0;
    
    ESP_LOGI(TAG, "Started animation %d with speed %d ms", animation, (int)speed);
    return ESP_OK;
}

esp_err_t ws2812_stop_animation(ws2812_strip_t *strip)
{
    if (!strip || !strip->initialized) {
        return ESP_ERR_INVALID_STATE;
    }
    
    strip->current_animation = WS2812_ANIM_NONE;
    return ws2812_clear(strip);
}

esp_err_t ws2812_update_animation(ws2812_strip_t *strip)
{
    if (!strip || !strip->initialized || strip->current_animation == WS2812_ANIM_NONE) {
        return ESP_OK;
    }

    switch (strip->current_animation) {
        case WS2812_ANIM_SOLID:
            ws2812_set_all_pixels(strip, strip->animation_color);
            break;
            
        case WS2812_ANIM_RAINBOW:
            for (uint16_t i = 0; i < strip->led_count; i++) {
                uint16_t hue = (i * 360 / strip->led_count + strip->animation_step) % 360;
                uint32_t color = ws2812_hsv_to_rgb(hue, 255, 255);
                ws2812_set_pixel(strip, i, color);
            }
            strip->animation_step = (strip->animation_step + 5) % 360;
            break;
            
        case WS2812_ANIM_CHASE:
            ws2812_set_all_pixels(strip, WS2812_COLOR_BLACK);
            for (int i = 0; i < 5; i++) {
                uint16_t pos = (strip->animation_step + i) % strip->led_count;
                ws2812_set_pixel(strip, pos, strip->animation_color);
            }
            strip->animation_step = (strip->animation_step + 1) % strip->led_count;
            break;
            
        case WS2812_ANIM_FADE:
            {
                // Clear all pixels first
                ws2812_set_all_pixels(strip, WS2812_COLOR_BLACK);
                
                // Calculate how many pixels to light up from each end
                uint16_t middle = strip->led_count / 2;
                uint16_t progress = strip->animation_step % (middle + 10); // +10 for pause at full
                
                // Light up pixels from both ends meeting in the middle
                for (uint16_t i = 0; i < progress && i <= middle; i++) {
                    // Calculate brightness based on distance from the advancing edge
                    uint8_t brightness = 255;
                    if (i >= progress - 3) {
                        // Fade the last few pixels for smooth effect
                        brightness = 255 * (progress - i) / 4;
                        if (brightness > 255) brightness = 255;
                    }
                    
                    // Apply color with brightness
                    uint8_t r = (WS2812_RED(strip->animation_color) * brightness) / 255;
                    uint8_t g = (WS2812_GREEN(strip->animation_color) * brightness) / 255;
                    uint8_t b = (WS2812_BLUE(strip->animation_color) * brightness) / 255;
                    uint32_t color = WS2812_COLOR(r, g, b);
                    
                    // Set pixel from start (left side)
                    if (i < strip->led_count) {
                        ws2812_set_pixel(strip, i, color);
                    }
                    
                    // Set pixel from end (right side)
                    uint16_t end_pos = strip->led_count - 1 - i;
                    if (end_pos < strip->led_count && end_pos != i) {
                        ws2812_set_pixel(strip, end_pos, color);
                    }
                }
                
                strip->animation_step++;
                
                // Reset animation when complete
                if (strip->animation_step >= (middle + 20)) {
                    strip->animation_step = 0;
                }
            }
            break;
            
        case WS2812_ANIM_TWINKLE:
            if (strip->animation_step % 10 == 0) {
                ws2812_set_all_pixels(strip, WS2812_COLOR_BLACK);
                for (int i = 0; i < 10; i++) {
                    uint16_t pos = rand() % strip->led_count;
                    ws2812_set_pixel(strip, pos, strip->animation_color);
                }
            }
            strip->animation_step++;
            break;
            
        default:
            break;
    }
    
    return ws2812_update(strip);
}

uint32_t ws2812_hsv_to_rgb(uint16_t hue, uint8_t sat, uint8_t val)
{
    uint8_t r, g, b;
    
    if (sat == 0) {
        r = g = b = val;
    } else {
        int i = hue / 60;
        int f = hue % 60;
        int p = (val * (255 - sat)) / 255;
        int q = (val * (255 - (sat * f) / 60)) / 255;
        int t = (val * (255 - (sat * (60 - f)) / 60)) / 255;
        
        switch (i) {
            case 0: r = val; g = t; b = p; break;
            case 1: r = q; g = val; b = p; break;
            case 2: r = p; g = val; b = t; break;
            case 3: r = p; g = q; b = val; break;
            case 4: r = t; g = p; b = val; break;
            default: r = val; g = p; b = q; break;
        }
    }
    
    return WS2812_COLOR(r, g, b);
}
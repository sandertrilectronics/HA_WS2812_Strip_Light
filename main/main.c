#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/ledc.h"
#include "esp_log.h"
#include <math.h>
#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "lwip/err.h"
#include "lwip/sys.h"
#include "mqtt_client.h"

#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_flash_partitions.h"
#include "esp_partition.h"
#include "esp_spiffs.h"
#include "driver/gptimer.h"
#include "esp_netif.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "lwip/ip_addr.h"

#include "ha_lib.h"
#include "secret.h"
#include "sys_cfg.h"
#include "http_srv.h"
#include "ws2812_driver.h"
#include "cJSON.h"
#include "esp_random.h"
#include "rd03d.h"

/////////////////////////////////////////////////////////////////////////////
static char s_ip_addr_str[16] = "0.0.0.0";
static bool s_handle_event_got_ip_address = false;
static bool s_handle_event_got_ip_address_mqtt = false;
static bool s_handle_event_disconnected = false;
static volatile bool s_wifi_connected = false;     // has an IP address (status LED)

//-----------------------------------------------------------------------------
static void wifi_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    switch (event_id)
    {
    case WIFI_EVENT_STA_START:
        esp_wifi_connect();
        break;

    case WIFI_EVENT_STA_CONNECTED:
        printf("Connected to the AP\n");
        break;

    case WIFI_EVENT_STA_DISCONNECTED:
        printf("Disconnected. Connecting to the AP again...\n");
        esp_wifi_connect();
        s_handle_event_disconnected = true;
        s_wifi_connected = false;
        break;

    default:
        printf("Unhandled WIFI_EVENT event: %d\n", (int)event_id);
        break;
    }

    fflush(stdout);
}

//-----------------------------------------------------------------------------
static void ip_event_handler(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data)
{
    switch (event_id)
    {
    case IP_EVENT_STA_GOT_IP:
    {
        // Note, I had to disable an ARP check on LWIP:
        // menuconfig -> Component config -> LWIP -> DISABLE 'DHCP: Perform ARP check on any offered address'
        // https://www.esp32.com/viewtopic.php?t=12859
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_addr_str, sizeof(s_ip_addr_str), IPSTR, IP2STR(&event->ip_info.ip));
        s_handle_event_got_ip_address = true;
        s_handle_event_got_ip_address_mqtt = true;
        s_wifi_connected = true;
        break;
    }

    default:
        printf("Unhandled IP_EVENT event: %d\n", (int)event_id);
        break;
    }
}

static void wifi_task(void *Param)
{
    printf("Wifi & OTA task starting!\n");

    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t ota_state;
    if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK)
    {
        if (ota_state == ESP_OTA_IMG_PENDING_VERIFY)
        {
            // Validate image some how, then call:
            esp_ota_mark_app_valid_cancel_rollback();
            // If needed: esp_ota_mark_app_invalid_rollback_and_reboot();
        }
    }

    httpd_handle_t server = NULL;

    esp_netif_init();

    // Register our event handler for Wi-Fi, IP and Provisioning related events
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL);
    esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, &ip_event_handler, NULL);

    // Initialize Wi-Fi including netif with default config
    esp_netif_t *netif = esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);

    // Start Wi-Fi station
    esp_wifi_set_mode(WIFI_MODE_STA);

    if (settings.dhcp_enable == 0)
    {
        esp_netif_dhcpc_stop(netif);

        esp_netif_ip_info_t ip = {0};
        ip4addr_aton(settings.ip_address, &ip.ip);
        ip4addr_aton(settings.netmask, &ip.netmask);
        ip4addr_aton(settings.gateway, &ip.gw);

        esp_netif_set_ip_info(netif, &ip);
    }

    // build config with ssid and password
    wifi_config_t wifi_config = {0};

    // copy ssid and password
    snprintf((char *)wifi_config.sta.ssid, 32, WIFI_SSID);
    snprintf((char *)wifi_config.sta.password, 64, WIFI_PASS);

    // configure wifi
    ESP_ERROR_CHECK(esp_wifi_set_config(ESP_IF_WIFI_STA, &wifi_config));

    esp_wifi_start();

    const uint32_t task_delay_ms = 10;

    while (1)
    {
        if (s_handle_event_got_ip_address)
        {
            s_handle_event_got_ip_address = false;
            printf("Got IP Address - %s\n", s_ip_addr_str);
            if (server == NULL)
            {
                printf("Starting webserver\n");
                server = start_webserver();
            }
        }

        if (s_handle_event_disconnected)
        {
            s_handle_event_disconnected = false;

            if (server)
            {
                printf("Stopping webserver\n");
                httpd_stop(server);
                server = NULL;
            }
        }

        vTaskDelay(task_delay_ms / portTICK_PERIOD_MS);
    }
}

/////////////////////////////////////////////////////////////////////////////
// Light
//
// The MQTT callback only records the requested (target) state. The main loop
// owns the strip and moves the output towards that target, so a command is
// always applied as a whole, brightness is scaled in exactly one place
// (light_color) and every change can be faded.

#define LIGHT_MIREDS_MIN            200     // 5000 K: cold white channel only
#define LIGHT_MIREDS_MAX            625     // 1600 K: warm white channel only
#define LIGHT_TICK_MS               10
#define LIGHT_CHANGE_MS             300     // default fade for brightness / colour temperature changes
#define LIGHT_FADE_MS               500     // on/off fade (TRANSITION_FADE, or an effect interrupted mid-way)
#define LIGHT_MAX_TRANSITION_MS     60000
#define LIGHT_SEQ_SPREAD_TICKS      80      // sequence effects: time between first and last LED starting
#define LIGHT_SEQ_RAMP_TICKS        15      // sequence effects: fade time of a single LED

typedef struct {
    bool on;
    uint8_t brightness;         // 1..255, remembered while off
    uint16_t mireds;
    int32_t transition_ms;      // from Home Assistant's "transition", -1 = use default
    uint32_t seq;               // incremented on every command
} light_target_t;

static light_target_t _light_target = {
    .on = true,                 // light switches on at power-up
    .brightness = 255,
    .mireds = 400,
    .transition_ms = -1,
    .seq = 0,
};
static portMUX_TYPE _light_mux = portMUX_INITIALIZER_UNLOCKED;

static light_target_t light_get_target(void) {
    taskENTER_CRITICAL(&_light_mux);
    light_target_t t = _light_target;
    taskEXIT_CRITICAL(&_light_mux);
    return t;
}

void ha_cb_light_update(char *topic, char *data, int data_len) {
    ESP_LOGI("HA_LIB", "Light: %.*s", data_len, data);

    cJSON *root = cJSON_ParseWithLength(data, data_len);
    if (root == NULL) {
        ESP_LOGE("HA_LIB", "Failed to parse JSON");
        return;
    }

    // start from the current target, fields missing from the command stay as they are
    light_target_t t = light_get_target();
    t.transition_ms = -1;

    cJSON *item = cJSON_GetObjectItem(root, "state");
    if (cJSON_IsString(item) && (item->valuestring != NULL)) {
        if (strcmp(item->valuestring, "ON") == 0) {
            t.on = true;
        } else if (strcmp(item->valuestring, "OFF") == 0) {
            t.on = false;
        }
    }

    item = cJSON_GetObjectItem(root, "brightness");
    if (cJSON_IsNumber(item)) {
        int brightness = item->valueint;
        if (brightness <= 0) {
            t.on = false;
        } else {
            t.brightness = (brightness > 255) ? 255 : (uint8_t)brightness;
        }
    }

    item = cJSON_GetObjectItem(root, "color_temp");
    if (cJSON_IsNumber(item)) {
        int mireds = item->valueint;
        if (mireds < LIGHT_MIREDS_MIN) mireds = LIGHT_MIREDS_MIN;
        if (mireds > LIGHT_MIREDS_MAX) mireds = LIGHT_MIREDS_MAX;
        t.mireds = (uint16_t)mireds;
    }

    item = cJSON_GetObjectItem(root, "transition");
    if (cJSON_IsNumber(item) && item->valuedouble >= 0) {
        double ms = item->valuedouble * 1000.0;
        t.transition_ms = (ms > LIGHT_MAX_TRANSITION_MS) ? LIGHT_MAX_TRANSITION_MS : (int32_t)ms;
    }

    cJSON_Delete(root);

    // publish the whole command at once (callbacks all run in the MQTT task, so no lost updates)
    taskENTER_CRITICAL(&_light_mux);
    t.seq = _light_target.seq + 1;
    _light_target = t;
    taskEXIT_CRITICAL(&_light_mux);
}

ha_light_param_t ha_light = {
    .name = "",
    .device_name = "",
    .manufacturer = "Sander",
    .model = "WSL1",
    .identifiers = "WSL1",
    .sw_version = SW_VERSION_STR,
    .support_brightness = 1,
    .support_color_temp = 1,
    .support_rgb = 0,
    .min_mireds = LIGHT_MIREDS_MIN,
    .max_mireds = LIGHT_MIREDS_MAX,
    .update_mqtt = ha_cb_light_update
};

//////////////////////////////////
// Status sensors (shown under "Diagnostic" on the Home Assistant device page)

#define STATUS_INTERVAL_US      (60LL * 1000 * 1000)

enum { STATUS_IP, STATUS_FIRMWARE, STATUS_RSSI, STATUS_UPTIME, STATUS_RESET, STATUS_COUNT };

static const char *_status_names[STATUS_COUNT] = {
    [STATUS_IP]       = "IP address",
    [STATUS_FIRMWARE] = "Firmware",
    [STATUS_RSSI]     = "WiFi signal",
    [STATUS_UPTIME]   = "Uptime",
    [STATUS_RESET]    = "Last reset reason",
};

static ha_text_param_t _status_param[STATUS_COUNT] = {
    [STATUS_IP]       = { .icon = "mdi:ip-network" },
    [STATUS_FIRMWARE] = { .icon = "mdi:chip" },
    [STATUS_RSSI]     = { .unit = "dBm", .device_class = "signal_strength", .state_class = "measurement" },
    [STATUS_UPTIME]   = { .unit = "s", .device_class = "duration", .icon = "mdi:timer-outline" },
    [STATUS_RESET]    = { .icon = "mdi:restart-alert" },
};

static subscribe_buffer_t *_status_handle[STATUS_COUNT];

// register after the light, so the light keeps its existing unique_id
static void status_register(void) {
    for (int i = 0; i < STATUS_COUNT; i++) {
        ha_text_param_t *p = &_status_param[i];
        snprintf(p->name, sizeof(p->name), "%s", _status_names[i]);
        p->device_name = ha_light.device_name;
        p->manufacturer = ha_light.manufacturer;
        p->model = ha_light.model;
        p->identifiers = ha_light.identifiers;
        p->sw_version = ha_light.sw_version;
        p->diagnostic = 1;
        _status_handle[i] = ha_lib_text_register(p);
    }
}

static const char *reset_reason_str(void) {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:   return "Power on";
        case ESP_RST_EXT:       return "External reset";
        case ESP_RST_SW:        return "Software restart";
        case ESP_RST_PANIC:     return "Crash (panic)";
        case ESP_RST_INT_WDT:   return "Interrupt watchdog";
        case ESP_RST_TASK_WDT:  return "Task watchdog";
        case ESP_RST_WDT:       return "Watchdog";
        case ESP_RST_DEEPSLEEP: return "Deep sleep wake";
        case ESP_RST_BROWNOUT:  return "Brownout";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "Unknown";
    }
}

// all values are retained, so Home Assistant has them right after it restarts
static void status_publish(void) {
    char buf[32];

    if (_status_handle[STATUS_IP]) {
        ha_lib_text_sensor_update(_status_handle[STATUS_IP], s_ip_addr_str);
    }
    if (_status_handle[STATUS_FIRMWARE]) {
        ha_lib_text_sensor_update(_status_handle[STATUS_FIRMWARE], SW_VERSION_STR);
    }
    if (_status_handle[STATUS_RESET]) {
        ha_lib_text_sensor_update(_status_handle[STATUS_RESET], reset_reason_str());
    }

    wifi_ap_record_t ap;
    if (_status_handle[STATUS_RSSI] && esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        snprintf(buf, sizeof(buf), "%d", ap.rssi);
        ha_lib_text_sensor_update(_status_handle[STATUS_RSSI], buf);
    }

    if (_status_handle[STATUS_UPTIME]) {
        snprintf(buf, sizeof(buf), "%lld", esp_timer_get_time() / 1000000LL);
        ha_lib_text_sensor_update(_status_handle[STATUS_UPTIME], buf);
    }
}

//////////////////////////////////
// Configuration entities (shown under "Configuration" on the Home Assistant device page)

static volatile bool _restart_requested = false;    // set by the LED count callback, handled in the main loop

static void ha_cb_transition(char *topic, char *data, int data_len) {
    for (int i = 0; i < TRANSITION_COUNT; i++) {
        if (strlen(transition_names[i]) == data_len && memcmp(transition_names[i], data, data_len) == 0) {
            if (settings.transition != i) {
                settings.transition = i;
                save_settings(&settings);
                ESP_LOGI("HA_LIB", "Transition set to %s", transition_names[i]);
            }
            return;
        }
    }
    ESP_LOGW("HA_LIB", "Unknown transition: %.*s", data_len, data);
}

static void ha_cb_led_count(char *topic, char *data, int data_len) {
    char buf[16];
    snprintf(buf, sizeof(buf), "%.*s", data_len, data);
    int count = (int)strtof(buf, NULL);     // Home Assistant may send "30.0"

    if (count < LED_COUNT_MIN || count > LED_COUNT_MAX) {
        ESP_LOGW("HA_LIB", "Invalid LED count: %s", buf);
        return;
    }
    if (count != settings.led_count) {
        settings.led_count = count;
        save_settings(&settings);
        ESP_LOGI("HA_LIB", "LED count set to %d, restarting", count);
        _restart_requested = true;
    }
}

static ha_select_param_t _transition_param = {
    .options = transition_names,
    .option_count = TRANSITION_COUNT,
    .entity_category = HA_ENTITY_CATEGORY_CONFIG,
    .update_mqtt = ha_cb_transition,
};

static ha_number_param_t _led_count_param = {
    .min_value = LED_COUNT_MIN,
    .max_value = LED_COUNT_MAX,
    .step = 1,
    .unit = "LEDs",
    .mode = "box",
    .entity_category = HA_ENTITY_CATEGORY_CONFIG,
    .update_mqtt = ha_cb_led_count,
};

static subscribe_buffer_t *_transition_handle;
static subscribe_buffer_t *_led_count_handle;

// register after the light and status sensors, so their unique_ids stay the same
static void config_register(void) {
    snprintf(_transition_param.name, sizeof(_transition_param.name), "On/off transition");
    _transition_param.device_name = ha_light.device_name;
    _transition_param.manufacturer = ha_light.manufacturer;
    _transition_param.model = ha_light.model;
    _transition_param.identifiers = ha_light.identifiers;
    _transition_param.sw_version = ha_light.sw_version;
    _transition_handle = ha_lib_select_register(&_transition_param);

    snprintf(_led_count_param.name, sizeof(_led_count_param.name), "LED count");
    _led_count_param.device_name = ha_light.device_name;
    _led_count_param.manufacturer = ha_light.manufacturer;
    _led_count_param.model = ha_light.model;
    _led_count_param.identifiers = ha_light.identifiers;
    _led_count_param.sw_version = ha_light.sw_version;
    _led_count_handle = ha_lib_number_register(&_led_count_param);
}

// publish the current values when they changed (from Home Assistant or the web page) or when forced
static void config_publish(bool force) {
    static int published_transition = -1;
    static int published_led_count = -1;

    if (_transition_handle && (force || settings.transition != published_transition)) {
        published_transition = settings.transition;
        ha_lib_select_update(_transition_handle, transition_names[published_transition]);
    }
    if (_led_count_handle && (force || settings.led_count != published_led_count)) {
        published_led_count = settings.led_count;
        ha_lib_number_update(_led_count_handle, published_led_count);
    }
}

//////////////////////////////////
// Strip output (only touched by the main task)

static ws2812_strip_t led_strip;

static float _cur_level = 0.0f;     // current brightness 0..255 (0 = dark)
static float _cur_mireds = 400.0f;  // current colour temperature
static bool _shown_on = false;      // on/off state the output is (moving) towards

// Strip supply (PCB rev 2): switched on before anything lit is sent, and off again once the
// strip has been fully dark for STRIP_POWER_OFF_DELAY_US. Covers off, effects and radar mode.
#define STRIP_POWER_UP_MS           10
#define STRIP_POWER_OFF_DELAY_US    (1000LL * 1000)

static bool _strip_powered = false;
static bool _strip_lit = false;     // the last frame sent had a lit LED (it stays shown)
static int64_t _strip_dark_us = 0;  // when the strip went dark

static void strip_power_init(void) {
#ifdef BOARD_STRIP_POWER_GPIO
    gpio_reset_pin(BOARD_STRIP_POWER_GPIO);
    gpio_set_direction(BOARD_STRIP_POWER_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(BOARD_STRIP_POWER_GPIO, 0);
#else
    _strip_powered = true;          // always powered
#endif
}

// Send the pixel buffer to the strip; replaces ws2812_update() in this file.
static void strip_show(void) {
    bool lit = false;
    for (int i = 0; i < led_strip.led_count; i++) {
        if (led_strip.pixel_buffer[i]) { lit = true; break; }
    }
    if (!lit && _strip_lit) {
        _strip_dark_us = esp_timer_get_time();
    }
    _strip_lit = lit;
    if (lit) {
#ifdef BOARD_STRIP_POWER_GPIO
        if (!_strip_powered) {
            gpio_set_level(BOARD_STRIP_POWER_GPIO, 1);
            _strip_powered = true;
            // +1: a delay of n ticks can end just after the next tick boundary
            vTaskDelay(pdMS_TO_TICKS(STRIP_POWER_UP_MS) + 1);
            ws2812_blank(&led_strip, LED_COUNT_MAX);    // LEDs past led_count start dark too
        }
#endif
    }
    ws2812_update(&led_strip);
}

// Call every tick: switches the supply off after the strip has been dark for a while.
static void strip_power_idle(void) {
#ifdef BOARD_STRIP_POWER_GPIO
    if (_strip_powered && !_strip_lit && esp_timer_get_time() - _strip_dark_us > STRIP_POWER_OFF_DELAY_US) {
        gpio_set_level(BOARD_STRIP_POWER_GPIO, 0);
        _strip_powered = false;
    }
#endif
}

static float _from_level, _from_mireds, _to_level, _to_mireds;
static uint32_t _ease_ticks = 0, _ease_pos = 0;

// Warm/cold white mix for a colour temperature at a brightness (0..255, Home Assistant scale).
// The only place brightness is applied; the driver's own brightness stays at 255.
static uint32_t light_color(float mireds, float brightness) {
    if (brightness <= 0.0f) {
        return WS2812_COLOR_BLACK;
    }
    if (mireds < LIGHT_MIREDS_MIN) mireds = LIGHT_MIREDS_MIN;
    if (mireds > LIGHT_MIREDS_MAX) mireds = LIGHT_MIREDS_MAX;

    const float kelvin_warm = 1000000.0f / LIGHT_MIREDS_MAX;   // 1600 K
    const float kelvin_cold = 1000000.0f / LIGHT_MIREDS_MIN;   // 5000 K
    float cold = (1000000.0f / mireds - kelvin_warm) / (kelvin_cold - kelvin_warm);  // 0..1
    float warm = 1.0f - cold;

    // gamma 2.2 so the brightness slider feels linear
    float out = powf(brightness / 255.0f, 2.2f) * 255.0f;
    uint8_t ww = (uint8_t)(warm * out + 0.5f);
    uint8_t cw = (uint8_t)(cold * out + 0.5f);

    // lowest slider positions: keep at least one step lit instead of rounding to off
    if (ww == 0 && cw == 0) {
        if (warm >= cold) ww = 1; else cw = 1;
    }
    return WS2812_COLOR(ww, cw, 0);
}

//////////////////////////////////
// Radar display: the distance between radar_min_mm and radar_max_mm is mapped onto the strip
// (min = first LED, max = last LED; closer / further is held at the ends). Any detected target
// lights the strip. A window of radar_width LEDs centred on the target is lit
// (at the light's brightness / colour temperature): width 14 lights 7 LEDs before and 7 after.
// Read every tick, so the position is smoothed, and LEDs fade in and out instead of jumping.

#define RADAR_SMOOTH        0.15f   // position low-pass per tick (~65 ms time constant)
#define RADAR_FADE          0.10f   // LED brightness change per tick (100 ms full fade)
#define RADAR_HOLD_US       (500LL * 1000)  // keep the last position this long when the target drops out

static float _radar_level[LED_COUNT_MAX];   // per LED 0..1
static float _radar_pos = -1.0f;            // smoothed position in LEDs, -1 = no target

static bool radar_active(void) {
    return settings.radar_enable;
}

// Advance the radar display one tick. Returns true when the strip needs a redraw.
static bool radar_step(void) {
    static int64_t last_seen_us = 0;

    int n = led_strip.led_count;
    int width = settings.radar_width;
    if (width < 1) width = 1;
    if (width > 2 * n) width = 2 * n;

    int min = settings.radar_min_mm, max = settings.radar_max_mm;
    rd03d_target_t r = rd03d_get();
    int64_t now = esp_timer_get_time();
    // any detected target lights the strip; min/max only set where it is shown
    bool present = r.valid && r.age_ms >= 0 && r.age_ms < 1000;

    if (present) {
        int d = r.distance_mm;
        if (d < min) d = min;
        if (d > max) d = max;
        float target = (max > min) ? (float)(d - min) / (float)(max - min) * n : 0.0f;
        _radar_pos = (_radar_pos < 0.0f) ? target : _radar_pos + (target - _radar_pos) * RADAR_SMOOTH;
        last_seen_us = now;
    } else if (now - last_seen_us > RADAR_HOLD_US) {
        _radar_pos = -1.0f;
    }

    // window [lo, hi] around the target; an LED covers [i, i+1], partly covered LEDs are dimmer
    float lo = _radar_pos - width / 2.0f;
    float hi = _radar_pos + width / 2.0f;

    bool changed = false;
    for (int i = 0; i < n; i++) {
        float goal = 0.0f;
        if (_radar_pos >= 0.0f) {
            float a = (lo > i) ? lo : (float)i;
            float b = (hi < i + 1) ? hi : (float)(i + 1);
            goal = (b > a) ? (b - a) : 0.0f;
        }
        float v = _radar_level[i];
        if (v < goal)      { v += RADAR_FADE; if (v > goal) v = goal; }
        else if (v > goal) { v -= RADAR_FADE; if (v < goal) v = goal; }
        if (v != _radar_level[i]) {
            _radar_level[i] = v;
            changed = true;
        }
    }
    return changed;
}

static void light_draw(void) {
    if (!radar_active()) {
        ws2812_set_all_pixels(&led_strip, light_color(_cur_mireds, _cur_level));
    } else {
        int n = led_strip.led_count;
        uint32_t full = light_color(_cur_mireds, _cur_level);
        for (int i = 0; i < n; i++) {
            float v = _radar_level[i];
            uint32_t color = (v <= 0.0f) ? WS2812_COLOR_BLACK
                           : (v >= 1.0f) ? full
                           : light_color(_cur_mireds, _cur_level * v);
            ws2812_set_pixel(&led_strip, i, color);
        }
    }
    strip_show();
}

// Start a fade from the current output to (level, mireds); 0 ms jumps immediately.
static void light_ease_to(float level, float mireds, uint32_t ms) {
    _from_level = _cur_level;
    _from_mireds = _cur_mireds;
    _to_level = level;
    _to_mireds = mireds;
    _ease_ticks = ms / LIGHT_TICK_MS;
    _ease_pos = 0;

    if (_ease_ticks == 0) {
        _cur_level = level;
        _cur_mireds = mireds;
        light_draw();
    }
}

// Advance the running fade by one tick. Returns true while still fading.
static bool light_ease_step(void) {
    if (_ease_pos >= _ease_ticks) {
        return false;
    }
    _ease_pos++;
    float t = (float)_ease_pos / (float)_ease_ticks;
    _cur_level = _from_level + (_to_level - _from_level) * t;
    _cur_mireds = _from_mireds + (_to_mireds - _from_mireds) * t;
    light_draw();
    return _ease_pos < _ease_ticks;
}

static uint32_t rand_range(uint32_t min, uint32_t max) {
    return min + esp_random() % (max - min + 1);
}

// Sequence transitions (blocking): every LED fades in (or out) on its own, starting at a
// delay given by its position in the sequence. order[i] = position of LED i, 0..positions-1.
// The whole sequence takes about LIGHT_SEQ_SPREAD_TICKS + LIGHT_SEQ_RAMP_TICKS, whatever the length.
static void light_run_sequence(bool on, float level, float mireds, const uint16_t *order, uint16_t positions) {
    int n = led_strip.led_count;
    float delay = (positions > 1) ? (float)LIGHT_SEQ_SPREAD_TICKS / (positions - 1) : 0.0f;
    int total = (int)(delay * (positions - 1)) + LIGHT_SEQ_RAMP_TICKS;
    uint32_t full = light_color(mireds, level);

    for (int tick = 1; tick <= total; tick++) {
        for (int i = 0; i < n; i++) {
            // switching off runs the sequence backwards: the last LED to come on goes off first
            uint16_t pos = on ? order[i] : (positions - 1 - order[i]);
            float f = (tick - pos * delay) / LIGHT_SEQ_RAMP_TICKS;   // this LED's progress 0..1
            if (!on) f = 1.0f - f;

            uint32_t color;
            if (f <= 0.0f)      color = WS2812_COLOR_BLACK;
            else if (f >= 1.0f) color = full;
            else                color = light_color(mireds, level * f);
            ws2812_set_pixel(&led_strip, i, color);
        }
        strip_show();
        vTaskDelay(pdMS_TO_TICKS(LIGHT_TICK_MS));
    }
}

static void light_sequence(transition_t effect, bool on, float level, float mireds) {
    int n = led_strip.led_count;
    uint16_t *order = malloc(n * sizeof(uint16_t));
    if (!order) {
        light_ease_to(on ? level : 0.0f, mireds, 0);
        return;
    }

    uint16_t positions = n;
    uint16_t pairs = (n + 1) / 2;   // the middle LED of an odd count is its own "pair"
    for (int i = 0; i < n; i++) {
        uint16_t from_end = (i < n - 1 - i) ? i : (n - 1 - i);
        switch (effect) {
            case TRANSITION_MIDDLE_OUT: order[i] = from_end;             positions = pairs; break;
            case TRANSITION_CENTER_OUT: order[i] = pairs - 1 - from_end; positions = pairs; break;
            default:                    order[i] = i;                    break;  // wipe / dissolve
        }
    }
    if (effect == TRANSITION_DISSOLVE) {
        // random order (Fisher-Yates shuffle)
        for (int i = n - 1; i > 0; i--) {
            int j = esp_random() % (i + 1);
            uint16_t tmp = order[i]; order[i] = order[j]; order[j] = tmp;
        }
    }

    light_run_sequence(on, level, mireds, order, positions);
    free(order);
}

// Fluorescent (TL) turn-on (blocking): the strip is split into "tubes" of tube_size LEDs (the
// last one may be shorter) that each start on their own: a random wait, then one or more rounds
// of dim starter glow, a bright flash and a dark gap, after which the tube stays on.
#define TL_MAX_SEGMENTS     16

typedef struct {
    uint8_t pct;        // brightness in % of the target
    uint8_t ticks;
} tl_segment_t;

static void light_fluorescent_on(int tube_size, float level, float mireds) {
    int n = led_strip.led_count;
    if (tube_size < 1) tube_size = 1;
    if (tube_size > n) tube_size = n;
    int sections = (n + tube_size - 1) / tube_size;

    tl_segment_t (*plan)[TL_MAX_SEGMENTS] = calloc(sections, sizeof(*plan));
    uint8_t *plan_len = calloc(sections, sizeof(uint8_t));
    uint8_t *shown_pct = calloc(sections, sizeof(uint8_t));
    if (!plan || !plan_len || !shown_pct) {
        free(plan); free(plan_len); free(shown_pct);
        light_ease_to(level, mireds, 0);
        return;
    }

    // make a random start-up pattern per tube
    int total = 0;
    for (int s = 0; s < sections; s++) {
        int k = 0, len = 0;
        plan[s][k++] = (tl_segment_t){ 0, rand_range(0, 60) };                 // wait for the starter
        int blinks = rand_range(1, 4);
        for (int b = 0; b < blinks; b++) {
            plan[s][k++] = (tl_segment_t){ rand_range(5, 20),  rand_range(10, 35) };   // starter glow
            plan[s][k++] = (tl_segment_t){ rand_range(60, 100), rand_range(2, 6) };    // flash
            plan[s][k++] = (tl_segment_t){ 0,                   rand_range(3, 15) };   // dark
        }
        plan_len[s] = k;
        for (int i = 0; i < k; i++) len += plan[s][i].ticks;
        if (len > total) total = len;
    }

    // play the patterns; a tube whose pattern has ended stays fully on
    for (int tick = 0; tick <= total; tick++) {
        bool changed = (tick == 0);
        for (int s = 0; s < sections; s++) {
            uint8_t pct = 100;
            int t = tick;
            for (int i = 0; i < plan_len[s]; i++) {
                if (t < plan[s][i].ticks) { pct = plan[s][i].pct; break; }
                t -= plan[s][i].ticks;
            }
            if (pct != shown_pct[s] || tick == 0) {
                shown_pct[s] = pct;
                changed = true;
                uint32_t color = light_color(mireds, level * pct / 100.0f);
                int first = s * tube_size;
                int last = (first + tube_size < n) ? first + tube_size : n;
                for (int i = first; i < last; i++) {
                    ws2812_set_pixel(&led_strip, i, color);
                }
            }
        }
        if (changed) {
            strip_show();
        }
        vTaskDelay(pdMS_TO_TICKS(LIGHT_TICK_MS));
    }

    free(plan); free(plan_len); free(shown_pct);
}

// Start moving the output towards a new target.
static void light_apply(const light_target_t *t) {
    float level = t->on ? (float)t->brightness : 0.0f;
    uint32_t ms;

    if (t->on != _shown_on) {
        // switching on or off
        _shown_on = t->on;

        // The configured on/off transition always wins: scenes, buttons and automations often
        // send a "transition" along, which would otherwise skip the effect. Home Assistant's
        // transition time is only used as the fade duration for TRANSITION_FADE (below).

        // effects need a fully dark (on) or settled (off) strip; otherwise just fade
        bool from_dark = (_cur_level <= 0.0f);
        bool settled = (_ease_pos >= _ease_ticks);

        // radar display: effects would draw the whole strip, so just fade
        switch (radar_active() ? TRANSITION_FADE : (transition_t)settings.transition) {
            case TRANSITION_INSTANT:
                light_ease_to(level, t->mireds, 0);
                return;

            case TRANSITION_TL_SINGLE:
            case TRANSITION_TL_DOUBLE:
            case TRANSITION_TL_TRIPLE:
            case TRANSITION_TL_QUAD:
                if (t->on && from_dark) {
                    _ease_ticks = _ease_pos = 0;
                    // TL single = 1 LED per tube, double = 2, triple = 3, quad = 4
                    light_fluorescent_on(settings.transition - TRANSITION_TL_SINGLE + 1, level, t->mireds);
                    _cur_level = level;
                    _cur_mireds = t->mireds;
                    return;
                }
                if (!t->on) {
                    light_ease_to(0.0f, t->mireds, 0);     // a tube just goes out
                    return;
                }
                break;

            case TRANSITION_MIDDLE_OUT:
            case TRANSITION_CENTER_OUT:
            case TRANSITION_WIPE:
            case TRANSITION_DISSOLVE:
                if (t->on ? from_dark : settled) {
                    _ease_ticks = _ease_pos = 0;
                    light_sequence((transition_t)settings.transition, t->on,
                                   t->on ? level : _cur_level, t->on ? t->mireds : _cur_mireds);
                    _cur_level = level;
                    _cur_mireds = t->mireds;
                    return;
                }
                break;

            default:
                break;
        }
        // TRANSITION_FADE, or an effect that can't start right now
        ms = (t->transition_ms >= 0) ? (uint32_t)t->transition_ms : LIGHT_FADE_MS;
    } else {
        // brightness / colour temperature change (or repeated on/off)
        ms = (t->transition_ms >= 0) ? (uint32_t)t->transition_ms : LIGHT_CHANGE_MS;
    }

    light_ease_to(level, t->mireds, ms);
}

///////////////////////////////////////
// Status LED (PCB rev 2): fast blink = no WiFi, short flash every second = no MQTT, off = connected

#ifdef BOARD_STATUS_LED_GPIO
static void status_led_task(void *arg) {
    gpio_reset_pin(BOARD_STATUS_LED_GPIO);
    gpio_set_direction(BOARD_STATUS_LED_GPIO, GPIO_MODE_OUTPUT);

    for (uint32_t tick = 0; ; tick++) {
        int level;
        if (!s_wifi_connected)              level = tick & 1;           // 5 Hz blink
        else if (!ha_lib_mqtt_connected())  level = (tick % 10) == 0;   // 100 ms flash per second
        else                                level = 0;
        gpio_set_level(BOARD_STATUS_LED_GPIO, level);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
#endif

///////////////////////////////////////

void app_main(void)
{
    setup_log_capture();

    ESP_LOGI("SYS", "Starting, SW: " SW_VERSION_STR);

    strip_power_init();
#ifdef BOARD_STATUS_LED_GPIO
    xTaskCreate(status_led_task, "status_led", 2048, NULL, 1, NULL);
#endif

    // Initialize NVS.
    esp_err_t error = nvs_flash_init();
    if ((error == ESP_ERR_NVS_NO_FREE_PAGES) || (error == ESP_ERR_NVS_NEW_VERSION_FOUND))
    {
        // Don't bother checking return codes, it's not like we can do anything about failures here anyways
        nvs_flash_erase();
        nvs_flash_init();
    }

    // init spiffs
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true};

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK)
    {
        if (ret == ESP_FAIL)
        {
            ESP_LOGE("APP", "Failed to mount or format filesystem");
        }
        else if (ret == ESP_ERR_NOT_FOUND)
        {
            ESP_LOGE("APP", "Failed to find SPIFFS partition");
        }
        else
        {
            ESP_LOGE("APP", "Failed to initialize SPIFFS (%s)", esp_err_to_name(ret));
        }
        // continue with default settings so the light still works
    }
    else
    {
        size_t total = 0, used = 0;
        ret = esp_spiffs_info(NULL, &total, &used);
        if (ret != ESP_OK)
        {
            ESP_LOGE("APP", "Failed to get SPIFFS partition information (%s)", esp_err_to_name(ret));
        }
        else
        {
            ESP_LOGI("APP", "Partition size: total: %d, used: %d", total, used);
        }

        // init settings
        load_settings(&settings);
    }
    print_settings(&settings);

    // Initialize WS2812 LED strip (needs led_count from settings)
    esp_err_t ws_ret = ws2812_init(&led_strip, settings.led_count);
    if (ws_ret != ESP_OK) {
        ESP_LOGE("WS2812", "Failed to initialize WS2812 LED strip: %s", esp_err_to_name(ws_ret));
    }
    else {
        ESP_LOGI("WS2812", "WS2812 LED strip initialized successfully");

#ifndef BOARD_STRIP_POWER_GPIO
        // switch off any LEDs beyond the configured length (left on after reducing led_count;
        // a reboot doesn't power-cycle the strip). With the power switch, strip_show() does this.
        ws2812_blank(&led_strip, LED_COUNT_MAX);
#endif

        // power-up: switch on with the configured transition and let it finish
        light_target_t boot_target = light_get_target();
        light_apply(&boot_target);
        while (light_ease_step()) {
            vTaskDelay(pdMS_TO_TICKS(LIGHT_TICK_MS));
        }
    }

    rd03d_init();

    // create defualt event loop
    esp_event_loop_create_default();

    // Put all the wifi stuff in a separate task so that we don't have to wait for a connection
    xTaskCreate(wifi_task, "wifi_task", 4096, NULL, 0, NULL);

    // wait for connection
    while (!s_handle_event_got_ip_address_mqtt)
    {
        vTaskDelay(50);
    }

    // create names
    ha_light.device_name = settings.device_name;
    snprintf(ha_light.name, sizeof(ha_light.name), "%s Light", settings.device_name);

    // create HA components
    subscribe_buffer_t *light_handle = ha_lib_light_register(&ha_light);
    status_register();
    config_register();

    // "Visit" link on the Home Assistant device page
    char config_url[32];
    snprintf(config_url, sizeof(config_url), "http://%s", s_ip_addr_str);
    ha_lib_set_configuration_url(config_url);

    // connect to mqtt
    ha_lib_init(settings.mqtt_uri, settings.mqtt_user, settings.mqtt_pass);

    // wait for connection
    while (!ha_lib_mqtt_connected()) {
        vTaskDelay(50);
    }

    uint32_t applied_seq = light_get_target().seq;
    bool publish_pending = true;    // report the power-up state
    int64_t next_status_us = 0;     // publish status right away
    int64_t next_radar_us = 0;

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(LIGHT_TICK_MS));

        // new command from Home Assistant?
        light_target_t target = light_get_target();
        if (target.seq != applied_seq) {
            applied_seq = target.seq;
            light_apply(&target);
            publish_pending = true;
        }

        // radar display: read the sensor every tick; redraw when segments moved
        // or the mode was switched on/off from the web page
        static bool radar_was_active = false;
        bool radar_redraw = (radar_active() != radar_was_active);
        radar_was_active = radar_active();
        if (radar_was_active && radar_step()) {
            radar_redraw = true;
        }

        // move the output one tick towards the target; report once it has arrived
        bool fading = light_ease_step();
        if (radar_redraw && !fading) {
            light_draw();
        }
        strip_power_idle();
        if (publish_pending && !fading) {
            ha_lib_light_set_ct_state(light_handle, target.on, target.brightness, target.mireds);
            publish_pending = false;
        }

        // status sensors
        int64_t now_us = esp_timer_get_time();
        bool periodic = (now_us >= next_status_us);
        if (periodic) {
            next_status_us = now_us + STATUS_INTERVAL_US;
            status_publish();
        }

        // configuration entities: on change, and periodically in case the broker lost them
        config_publish(periodic);

        // radar: log the measurement once per second (only when the radar display is used)
        if (radar_active() && now_us >= next_radar_us) {
            next_radar_us = now_us + 1000000LL;
            rd03d_target_t r = rd03d_get();
            if (r.age_ms < 0 || r.age_ms > 2000) {
                ESP_LOGW("RD03D", "No data from sensor (last frame %lld ms ago)", r.age_ms);
            } 
            else if (r.valid) {
                ESP_LOGI("RD03D", "Distance %u mm (x %d mm, y %d mm, %d cm/s)",
                         r.distance_mm, r.x_mm, r.y_mm, r.speed_cms);
            }
        }

        // LED count changed from Home Assistant: applied at boot
        if (_restart_requested) {
            ha_lib_set_offline();
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
    }
}

#ifndef __HA_LIB_H__
#define __HA_LIB_H__

#include <stdint.h>

typedef enum {
    HA_COMPONENT_COVER = 0x03,
    HA_COMPONENT_SWITCH = 0x04,
    HA_COMPONENT_BUTTON = 0x05,
    HA_COMPONENT_TEXT_SENSOR = 0x06,
    HA_COMPONENT_NUMBER = 0x07,
    HA_COMPONENT_LIGHT = 0x08,
    HA_COMPONENT_SELECT = 0x09
} ha_component_type_t;

#define HA_LIB_MAX_COMPONENTS   12

// Where an entity is shown on the Home Assistant device page
typedef enum {
    HA_ENTITY_CATEGORY_NONE = 0,    // Controls / Sensors
    HA_ENTITY_CATEGORY_CONFIG,      // Configuration
    HA_ENTITY_CATEGORY_DIAGNOSTIC   // Diagnostic
} ha_entity_category_t;

typedef struct {
    char name[128];
    char *device_name;
    char *manufacturer;
    char *model;
    char *identifiers;
    char *sw_version;

    void (*update_mqtt)(char *, char *, int);
} ha_cover_param_t;

typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;

    void (*update_mqtt)(char *, char *, int);
} ha_switch_param_t;

typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;

    void (*update_mqtt)(char *, char *, int);
} ha_button_param_t;

// Read-only sensor. Optional fields may be NULL.
typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;
    const char *unit;           // e.g. "dBm"
    const char *device_class;   // e.g. "signal_strength", "duration"
    const char *state_class;    // e.g. "measurement"
    const char *icon;           // e.g. "mdi:ip-network"
    uint8_t diagnostic;         // 1 = show under "Diagnostic" on the device page
} ha_text_param_t;

typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;
    int min_value;
    int max_value;
    int step;
    const char *unit;               // optional, e.g. "LEDs"
    const char *mode;               // optional: "box" or "slider"
    uint8_t entity_category;        // ha_entity_category_t

    void (*update_mqtt)(char *, char *, int);
} ha_number_param_t;

typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;
    const char *const *options;     // option labels, as shown in Home Assistant
    uint8_t option_count;
    uint8_t entity_category;        // ha_entity_category_t

    void (*update_mqtt)(char *, char *, int);   // payload = the chosen option label
} ha_select_param_t;

typedef struct {
    char name[128];
    char *device_name;
    const char *manufacturer;
    const char *model;
    const char *identifiers;
    const char *sw_version;
    uint8_t support_brightness;
    uint8_t support_color_temp;
    uint8_t support_rgb;
    uint16_t min_mireds;
    uint16_t max_mireds;

    void (*update_mqtt)(char *, char *, int);
} ha_light_param_t;

typedef struct {
    char unique_id[64];
    void *config_struct;
    ha_component_type_t type;
} subscribe_buffer_t;

void ha_lib_init(char *mqtt_uri, char *mqtt_user, char *mqtt_pass);

uint8_t ha_lib_mqtt_connected(void);
void ha_lib_set_offline(void);  // publish "offline" before a planned reboot (LWT only fires on unclean drops)
// Link shown as "Visit" on the Home Assistant device page (e.g. "http://192.168.1.10"); call before connecting
void ha_lib_set_configuration_url(const char *url);

subscribe_buffer_t *ha_lib_cover_register(ha_cover_param_t *param);

subscribe_buffer_t *ha_lib_switch_register(ha_switch_param_t *param);

subscribe_buffer_t *ha_lib_button_register(ha_button_param_t *param);

subscribe_buffer_t *ha_lib_text_register(ha_text_param_t *param);

subscribe_buffer_t *ha_lib_number_register(ha_number_param_t *param);

subscribe_buffer_t *ha_lib_light_register(ha_light_param_t *param);

subscribe_buffer_t *ha_lib_select_register(ha_select_param_t *param);

void ha_lib_select_update(subscribe_buffer_t *select_buffer, const char *option);

void ha_lib_cover_set_state(subscribe_buffer_t *sub_buffer, char *state);

void ha_lib_cover_set_position(subscribe_buffer_t *sub_buffer, uint8_t position);

void ha_lib_switch_update(subscribe_buffer_t *sensor_buffer, const char *new_state);

void ha_lib_text_sensor_update(subscribe_buffer_t *sensor_buffer, const char *new_state);

void ha_lib_number_update(subscribe_buffer_t *number_buffer, int number);

void ha_lib_light_set_state(subscribe_buffer_t *light_buffer, const char *state);

void ha_lib_light_set_brightness(subscribe_buffer_t *light_buffer, uint8_t brightness);

void ha_lib_light_set_color_rgb(subscribe_buffer_t *light_buffer, uint8_t r, uint8_t g, uint8_t b);

void ha_lib_light_set_color_temp(subscribe_buffer_t *light_buffer, uint16_t color_temp);

void ha_lib_light_set_full_state(subscribe_buffer_t *light_buffer, const char *state, uint8_t brightness, uint8_t r, uint8_t g, uint8_t b, uint16_t color_temp);
// One retained state message for a colour-temperature light (ON with brightness + color_temp, or OFF)
void ha_lib_light_set_ct_state(subscribe_buffer_t *light_buffer, uint8_t on, uint8_t brightness, uint16_t color_temp);

#endif
#include "ha_lib.h"
#include "mqtt_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "secret.h"
#include "freertos/FreeRTOS.h"
#include "freertos/timers.h"

static uint8_t _ha_mqtt_connected = 0;
static char _ha_lib_id[32] = {0};
static char _avty_topic[64] = {0};   // "ha_lib/<mac>/availability", shared by all entities + LWT
static char _device_extra[160] = {0}; // extra device fields, e.g. ",\"configuration_url\": \"http://...\""

void ha_lib_set_configuration_url(const char *url) {
    if (url == NULL || url[0] == 0) {
        _device_extra[0] = 0;
    } else {
        snprintf(_device_extra, sizeof(_device_extra), ",\"configuration_url\": \"%s\"", url);
    }
}
static TimerHandle_t availability_timer = NULL;
static esp_mqtt_client_handle_t client = NULL;

static const char *discover_packet_cover = "{"
"\"name\": \"%s\","
"\"cmd_t\": \"cover/%s/set\","
"\"set_pos_t\": \"cover/%s/set\","
"\"stat_t\": \"cover/%s/state\","
"\"val_tpl\": \"{{ value_json.state }}\","
"\"pos_t\": \"cover/%s/state\","
"\"pos_tpl\": \"{{ value_json.position }}\","
"\"avty_t\": \"%s\","
"\"qos\": 0,"
"\"ret\": true,"
"\"pl_open\": \"OPEN\","
"\"pl_cls\": \"CLOSE\","
"\"pl_stop\": \"STOP\","
"\"stat_open\": \"open\","
"\"stat_opening\": \"opening\","
"\"stat_clsd\": \"close\","
"\"stat_closing\": \"closing\","
"\"uniq_id\": \"%s\","
"\"platform\": \"cover\","
"\"pos_clsd\": 100,"
"\"pos_open\": 0,"
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"}"
"}";

static const char *discover_packet_switch = "{"
"\"name\": \"%s\","
"\"cmd_t\": \"switch/%s/set\","
"\"stat_t\": \"switch/%s/state\","
"\"avty_t\": \"%s\","
"\"uniq_id\": \"%s\","
"\"platform\": \"switch\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"}"
"}";

static const char *discover_packet_button = "{"
"\"name\": \"%s\","
"\"unique_id\": \"%s\","
"\"cmd_t\": \"button/%s/press\","
"\"avty_t\": \"%s\","
"\"platform\": \"button\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"}"
"}";

static const char *discover_packet_text_sensor = "{"
"\"name\": \"%s\","
"\"uniq_id\": \"%s\","
"\"stat_t\": \"sensor/%s/state\","
"\"avty_t\": \"%s\","
"%s"                                // optional fields (unit, device class, ...)
"\"platform\": \"sensor\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"%s"                                // optional configuration_url
"}"
"}";

static const char *discover_packet_number = "{"
"\"name\": \"%s\","
"\"uniq_id\": \"%s\","
"\"cmd_t\": \"number/%s/set\","
"\"stat_t\": \"number/%s/state\","
"\"min\": %d,"
"\"max\": %d,"
"\"step\": %d,"
"\"avty_t\": \"%s\","
"%s"                                // optional fields (unit, mode, entity category)
"\"platform\": \"number\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"%s"                                // optional configuration_url
"}"
"}";

static const char *discover_packet_select = "{"
"\"name\": \"%s\","
"\"uniq_id\": \"%s\","
"\"cmd_t\": \"select/%s/set\","
"\"stat_t\": \"select/%s/state\","
"\"avty_t\": \"%s\","
"\"options\": [%s],"
"%s"                                // optional entity category
"\"platform\": \"select\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"%s"                                // optional configuration_url
"}"
"}";

static const char *discover_packet_light = "{"
"\"name\": \"%s\","
"\"uniq_id\": \"%s\","
"\"cmd_t\": \"light/%s/set\","
"\"stat_t\": \"light/%s/state\","
"\"avty_t\": \"%s\","
"\"brightness\": %s,"
"\"supported_color_modes\": [%s],"
"\"min_mireds\": %d,"
"\"max_mireds\": %d,"
"\"schema\": \"json\","
"\"platform\": \"light\","
"\"device\": {"
"\"name\": \"%s\","
"\"manufacturer\": \"%s\","
"\"model\": \"%s\","
"\"identifiers\": \"%s_%s\","
"\"sw_version\": \"%s\""
"%s"                                // optional configuration_url
"}"
"}";

static void _create_unique_id(char *buffer, uint16_t buffer_len, char *prepend) {
    static uint8_t increment = 0;

    // get mac address
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    // fill static setings in air quality data (aqd)
    snprintf(buffer, buffer_len, "%s_%02x%02x%02x%02x%02x%02x%02x", prepend, mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], increment);

    // randomize
    increment++;
}

static void _create_id(char *buffer, uint16_t buffer_len) {
    static uint8_t increment = 0;

    // get mac address
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);

    // fill static setings in air quality data (aqd)
    snprintf(buffer, buffer_len, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    // randomize
    increment++;
}

static void _create_discover_packet_cover(char *buffer, uint16_t buffer_len, ha_cover_param_t *param, char *unique_id) {
    snprintf(buffer, buffer_len, discover_packet_cover, 
        param->name,
        unique_id,
        unique_id,
        unique_id,
        unique_id,
        _avty_topic,
        unique_id,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version
    );
}

static void _create_discover_packet_switch(char *buffer, uint16_t buffer_len, ha_switch_param_t *param, char *unique_id) {
    snprintf(buffer, buffer_len, discover_packet_switch, 
        param->name,
        unique_id,
        unique_id,
        _avty_topic,
        unique_id,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version
    );
}

static void _create_discover_packet_button(char *buffer, uint16_t buffer_len, ha_button_param_t *param, char *unique_id) {
    snprintf(buffer, buffer_len, discover_packet_button,
        param->name,
        unique_id,
        unique_id,
        _avty_topic,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version
    );
}

static void _create_discover_packet_text_sensor(char *buffer, uint16_t buffer_len, ha_text_param_t *param, char *unique_id) {
    char extra[256] = {0};
    int len = 0;
    if (param->unit)         len += snprintf(extra + len, sizeof(extra) - len, "\"unit_of_meas\": \"%s\",", param->unit);
    if (param->device_class) len += snprintf(extra + len, sizeof(extra) - len, "\"dev_cla\": \"%s\",", param->device_class);
    if (param->state_class)  len += snprintf(extra + len, sizeof(extra) - len, "\"stat_cla\": \"%s\",", param->state_class);
    if (param->icon)         len += snprintf(extra + len, sizeof(extra) - len, "\"ic\": \"%s\",", param->icon);
    if (param->diagnostic)   len += snprintf(extra + len, sizeof(extra) - len, "\"ent_cat\": \"diagnostic\",");

    snprintf(buffer, buffer_len, discover_packet_text_sensor,
        param->name,
        unique_id,
        unique_id,
        _avty_topic,
        extra,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version,
        _device_extra
    );
}

static const char *_entity_category_field(uint8_t category) {
    switch (category) {
        case HA_ENTITY_CATEGORY_CONFIG:     return "\"ent_cat\": \"config\",";
        case HA_ENTITY_CATEGORY_DIAGNOSTIC: return "\"ent_cat\": \"diagnostic\",";
        default:                            return "";
    }
}

static void _create_discover_packet_number(char *buffer, uint16_t buffer_len, ha_number_param_t *param, char *unique_id) {
    char extra[160] = {0};
    int len = 0;
    if (param->unit) len += snprintf(extra + len, sizeof(extra) - len, "\"unit_of_meas\": \"%s\",", param->unit);
    if (param->mode) len += snprintf(extra + len, sizeof(extra) - len, "\"mode\": \"%s\",", param->mode);
    len += snprintf(extra + len, sizeof(extra) - len, "%s", _entity_category_field(param->entity_category));

    snprintf(buffer, buffer_len, discover_packet_number,
        param->name,
        unique_id,
        unique_id,
        unique_id,
        param->min_value,
        param->max_value,
        param->step,
        _avty_topic,
        extra,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version,
        _device_extra
    );
}

static void _create_discover_packet_select(char *buffer, uint16_t buffer_len, ha_select_param_t *param, char *unique_id) {
    char options[384] = {0};
    int len = 0;
    for (uint8_t i = 0; i < param->option_count && len < (int)sizeof(options); i++) {
        len += snprintf(options + len, sizeof(options) - len, "%s\"%s\"", i ? "," : "", param->options[i]);
    }

    snprintf(buffer, buffer_len, discover_packet_select,
        param->name,
        unique_id,
        unique_id,
        unique_id,
        _avty_topic,
        options,
        _entity_category_field(param->entity_category),
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version,
        _device_extra
    );
}

static void _create_discover_packet_light(char *buffer, uint16_t buffer_len, ha_light_param_t *param, char *unique_id) {
    char supported_color_modes[64] = {0};
    if (param->support_rgb) {
        strcat(supported_color_modes, "\"rgb\"");
    }
    if (param->support_color_temp) {
        if (strlen(supported_color_modes) > 0) {
            strcat(supported_color_modes, ",");
        }
        strcat(supported_color_modes, "\"color_temp\"");
    }
    snprintf(buffer, buffer_len, discover_packet_light,
        param->name,
        unique_id,
        unique_id,
        unique_id,
        _avty_topic,
        param->support_brightness ? "true" : "false",
        supported_color_modes,
        param->min_mireds,
        param->max_mireds,
        param->device_name,
        param->manufacturer,
        param->model,
        param->identifiers,
        _ha_lib_id,
        param->sw_version,
        _device_extra
    );
}

static uint8_t _subscribe_buffer_index = 0;
static subscribe_buffer_t _subscribe_buffer[HA_LIB_MAX_COMPONENTS] = {0};

static void availability_timer_callback(TimerHandle_t xTimer) {
    if (!_ha_mqtt_connected) {
        return;
    }
    
    // Device-wide availability (retained); the LWT flips this to "offline" if we drop
    esp_mqtt_client_publish(client, _avty_topic, "online", 0, 1, 1);

    _ha_mqtt_connected = 2;
}

// Handle a message on homeassistant/<component>/<_ha_lib_id>/<unique_id>/config.
// If <unique_id> is not registered by this firmware it is a leftover from an older
// version: clear the retained config so Home Assistant removes the entity (and the
// device once it has no entities left). Returns 1 if the topic was a config topic.
static uint8_t _cleanup_stale_discovery(esp_mqtt_client_handle_t client, const char *topic, int topic_len, int data_len)
{
    static const char prefix[] = "homeassistant/";
    static const char suffix[] = "/config";
    const int pre_len = sizeof(prefix) - 1;
    const int suf_len = sizeof(suffix) - 1;

    if (topic_len <= pre_len + suf_len ||
        memcmp(topic, prefix, pre_len) != 0 ||
        memcmp(topic + topic_len - suf_len, suffix, suf_len) != 0) {
        return 0;
    }

    // empty payload = already deleted (or our own delete echoing back)
    if (data_len == 0) {
        return 1;
    }

    // unique_id is the segment just before "/config"
    int end = topic_len - suf_len;
    int start = end;
    while (start > 0 && topic[start - 1] != '/') {
        start--;
    }
    int uid_len = end - start;

    for (uint8_t i = 0; i < _subscribe_buffer_index; i++) {
        if (strlen(_subscribe_buffer[i].unique_id) == uid_len &&
            memcmp(_subscribe_buffer[i].unique_id, topic + start, uid_len) == 0) {
            return 1; // still in use
        }
    }

    char stale_topic[256];
    snprintf(stale_topic, sizeof(stale_topic), "%.*s", topic_len, topic);
    ESP_LOGI("MQTT", "Removing stale discovery config: %s", stale_topic);
    esp_mqtt_client_publish(client, stale_topic, "", 0, 1, 1);
    return 1;
}

// (Re)publish discovery configs and subscribe to command topics, then
// schedule the availability publish. Called on connect and on HA birth message.
static void _publish_discovery(esp_mqtt_client_handle_t client)
{
    char buffer[256];
    char discover_packet[1024];

    // listen for Home Assistant birth message so we can re-announce after HA/broker restarts
    esp_mqtt_client_subscribe(client, "homeassistant/status", 1);

    // receive all retained discovery configs for this device, so stale ones from
    // older firmware can be removed (see _cleanup_stale_discovery)
    snprintf(buffer, sizeof(buffer), "homeassistant/+/%s/+/config", _ha_lib_id);
    esp_mqtt_client_subscribe(client, buffer, 1);

    for (uint8_t i = 0; i < _subscribe_buffer_index; i++) {
        switch (_subscribe_buffer[i].type) {
            case HA_COMPONENT_COVER:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "cover/%s/set", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);
                //snprintf(buffer, sizeof(buffer), "cover/%s/state", _subscribe_buffer[i].unique_id);
                //esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/cover/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_cover(discover_packet, sizeof(discover_packet), (ha_cover_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_SWITCH:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "switch/%s/set", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);
                //snprintf(buffer, sizeof(buffer), "switch/%s/state", _subscribe_buffer[i].unique_id);
                //esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/switch/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_switch(discover_packet, sizeof(discover_packet), (ha_switch_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_BUTTON:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "button/%s/press", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/button/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_button(discover_packet, sizeof(discover_packet), (ha_button_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_TEXT_SENSOR:
                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/sensor/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_text_sensor(discover_packet, sizeof(discover_packet), (ha_text_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_NUMBER:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "number/%s/set", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/number/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_number(discover_packet, sizeof(discover_packet), (ha_number_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_SELECT:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "select/%s/set", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/select/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_select(discover_packet, sizeof(discover_packet), (ha_select_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;

            case HA_COMPONENT_LIGHT:
                // subscribe to callbacks
                snprintf(buffer, sizeof(buffer), "light/%s/set", _subscribe_buffer[i].unique_id);
                esp_mqtt_client_subscribe(client, buffer, 1);

                // publish discover packet
                snprintf(buffer, sizeof(buffer), "homeassistant/light/%s/%s/config", _ha_lib_id, _subscribe_buffer[i].unique_id);
                _create_discover_packet_light(discover_packet, sizeof(discover_packet), (ha_light_param_t *)_subscribe_buffer[i].config_struct, _subscribe_buffer[i].unique_id);
                esp_mqtt_client_publish(client, buffer, discover_packet, 0, 1, 1);
                break;
        }
    }

    _ha_mqtt_connected = 1;
    
    // Start availability timer to publish availability status after 1 second
    if (availability_timer != NULL) {
        xTimerStart(availability_timer, 0);
    }
}

static void mqtt_event_handler(void *handler_args, esp_event_base_t base, int32_t event_id, void *event_data)
{
    ESP_LOGD("MQTT", "Event dispatched from event loop base=%s, event_id=%" PRIi32 "", base, event_id);
    esp_mqtt_event_handle_t event = event_data;
    esp_mqtt_client_handle_t client = event->client;
    char buffer[256];
    switch ((esp_mqtt_event_id_t)event_id)
    {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI("MQTT", "MQTT_EVENT_CONNECTED");
    
        _publish_discovery(client);
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGI("MQTT", "MQTT_EVENT_DISCONNECTED");
        _ha_mqtt_connected = 0;
        break;

    case MQTT_EVENT_SUBSCRIBED:
        ESP_LOGI("MQTT", "MQTT_EVENT_SUBSCRIBED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_UNSUBSCRIBED:
        ESP_LOGI("MQTT", "MQTT_EVENT_UNSUBSCRIBED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_PUBLISHED:
        ESP_LOGI("MQTT", "MQTT_EVENT_PUBLISHED, msg_id=%d", event->msg_id);
        break;
    case MQTT_EVENT_DATA:
        ESP_LOGI("MQTT", "MQTT_EVENT_DATA");
        //ESP_LOGI("MQTT", "%.*s %.*s", event->topic_len, event->topic, event->data_len, event->data);

        // continuation fragment of a message larger than the MQTT rx buffer: no topic, ignore
        // (without this, memcmp with topic_len 0 "matches" the first registered component)
        if (event->topic_len == 0) {
            break;
        }

        // stale discovery config cleanup
        if (_cleanup_stale_discovery(client, event->topic, event->topic_len, event->data_len)) {
            break;
        }

        // Home Assistant birth message: HA (or the broker) restarted, re-announce everything
        if (event->topic_len == strlen("homeassistant/status") &&
            memcmp(event->topic, "homeassistant/status", event->topic_len) == 0) {
            if (event->data_len == 6 && memcmp(event->data, "online", 6) == 0) {
                ESP_LOGI("MQTT", "Home Assistant online, republishing discovery");
                _publish_discovery(client);
            }
            break;
        }

        for (uint8_t i = 0; i < _subscribe_buffer_index; i++) {
            switch (_subscribe_buffer[i].type) {
                case HA_COMPONENT_COVER:
                    snprintf(buffer, sizeof(buffer), "cover/%s/set", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_cover_param_t *struct_cover = (ha_cover_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    snprintf(buffer, sizeof(buffer), "cover/%s/state", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_cover_param_t *struct_cover = (ha_cover_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    break;
                
                case HA_COMPONENT_SWITCH:
                    snprintf(buffer, sizeof(buffer), "switch/%s/set", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_switch_param_t *struct_cover = (ha_switch_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    snprintf(buffer, sizeof(buffer), "switch/%s/state", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_switch_param_t *struct_cover = (ha_switch_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    break;
                
                case HA_COMPONENT_BUTTON:
                    snprintf(buffer, sizeof(buffer), "button/%s/press", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_button_param_t *struct_cover = (ha_button_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    break;
                
                case HA_COMPONENT_SELECT:
                    snprintf(buffer, sizeof(buffer), "select/%s/set", _subscribe_buffer[i].unique_id);
                    if (event->topic_len == strlen(buffer) && memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_select_param_t *struct_select = (ha_select_param_t *)_subscribe_buffer[i].config_struct;
                        struct_select->update_mqtt(event->topic, event->data, event->data_len);
                    }
                    break;

                case HA_COMPONENT_NUMBER:
                    snprintf(buffer, sizeof(buffer), "number/%s/set", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_number_param_t *struct_cover = (ha_number_param_t *)_subscribe_buffer[i].config_struct;
                        struct_cover->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    break;

                case HA_COMPONENT_LIGHT:
                    snprintf(buffer, sizeof(buffer), "light/%s/set", _subscribe_buffer[i].unique_id);
                    if (memcmp(event->topic, buffer, event->topic_len) == 0) {
                        ha_light_param_t *struct_light = (ha_light_param_t *)_subscribe_buffer[i].config_struct;
                        struct_light->update_mqtt(event->topic, event->data, event->data_len);
                        break;
                    }

                    break;

                default:
                    break;
            }
        }
        break;
    case MQTT_EVENT_ERROR:
        ESP_LOGI("MQTT", "MQTT_EVENT_ERROR");
        if (event->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT)
        {
            ESP_LOGI("MQTT", "Last errno string (%s)", strerror(event->error_handle->esp_transport_sock_errno));
        }
        break;
    default:
        ESP_LOGI("MQTT", "Other event id:%d", event->event_id);
        break;
    }
}

void ha_lib_init(char *mqtt_uri, char *mqtt_user, char *mqtt_pass) {
    // create device id + availability topic (needed for the LWT below)
    _create_id(_ha_lib_id, sizeof(_ha_lib_id));
    snprintf(_avty_topic, sizeof(_avty_topic), "ha_lib/%s/availability", _ha_lib_id);

    // configure client; broker publishes retained "offline" if we disappear
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = mqtt_uri,
        .credentials.username = mqtt_user,
        .credentials.authentication.password = mqtt_pass,
        .session.last_will.topic = _avty_topic,
        .session.last_will.msg = "offline",
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
    };
    client = esp_mqtt_client_init(&mqtt_cfg);
    
    // create availability timer (one-shot, 1 second)
    availability_timer = xTimerCreate(
        "availability_timer",
        pdMS_TO_TICKS(1000),  // 1 second
        pdFALSE,              // one-shot timer
        NULL,                 // timer ID
        availability_timer_callback
    );
    
    // start mqtt client
    esp_mqtt_client_register_event(client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);
    esp_mqtt_client_start(client);
}

uint8_t ha_lib_mqtt_connected(void) {
    return (_ha_mqtt_connected == 2) ? 1 : 0;
}

void ha_lib_set_offline(void) {
    if (client == NULL || !_ha_mqtt_connected) {
        return;
    }
    esp_mqtt_client_publish(client, _avty_topic, "offline", 0, 1, 1);
}

subscribe_buffer_t *ha_lib_cover_register(ha_cover_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "cover");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_COVER;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

// For Switch
subscribe_buffer_t *ha_lib_switch_register(ha_switch_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "switch");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_SWITCH;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

// For Button
subscribe_buffer_t *ha_lib_button_register(ha_button_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "button");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_BUTTON;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

//
subscribe_buffer_t *ha_lib_text_register(ha_text_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "text");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_TEXT_SENSOR;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

subscribe_buffer_t *ha_lib_number_register(ha_number_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "number");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_NUMBER;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

subscribe_buffer_t *ha_lib_select_register(ha_select_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "select");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_SELECT;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

void ha_lib_select_update(subscribe_buffer_t *select_buffer, const char *option) {
    char topic[128];
    snprintf(topic, sizeof(topic), "select/%s/state", select_buffer->unique_id);
    esp_mqtt_client_publish(client, topic, option, 0, 1, 1);
}

subscribe_buffer_t *ha_lib_light_register(ha_light_param_t *param) {
    if (_subscribe_buffer_index >= HA_LIB_MAX_COMPONENTS)
        return NULL;

    _create_unique_id(_subscribe_buffer[_subscribe_buffer_index].unique_id, sizeof(_subscribe_buffer[_subscribe_buffer_index].unique_id), "light");
    _subscribe_buffer[_subscribe_buffer_index].type = HA_COMPONENT_LIGHT;
    _subscribe_buffer[_subscribe_buffer_index].config_struct = (void *)param;
    subscribe_buffer_t *ptr = &_subscribe_buffer[_subscribe_buffer_index];
    _subscribe_buffer_index++;

    return ptr;
}

void ha_lib_cover_set_state(subscribe_buffer_t *sub_buffer, char *state) {
    char buffer_topic[128];
    char buffer_msg[128];
    snprintf(buffer_topic, sizeof(buffer_topic), "cover/%s/state", sub_buffer->unique_id);
    snprintf(buffer_msg, sizeof(buffer_msg), "{\"state\":\"%s\"}", state);
    esp_mqtt_client_publish(client, (const char *)buffer_topic, (const char *)buffer_msg, 0, 1, 0);
}

void ha_lib_cover_set_position(subscribe_buffer_t *sub_buffer, uint8_t position) {
    char buffer_topic[128];
    char buffer_msg[128];
    snprintf(buffer_topic, sizeof(buffer_topic), "cover/%s/state", sub_buffer->unique_id);
    snprintf(buffer_msg, sizeof(buffer_msg), "{\"position\":%d}", position);
    esp_mqtt_client_publish(client, (const char *)buffer_topic, (const char *)buffer_msg, 0, 1, 0);
}

void ha_lib_switch_update(subscribe_buffer_t *sensor_buffer, const char *new_state) {
    char topic[128];
    snprintf(topic, sizeof(topic), "switch/%s/state", sensor_buffer->unique_id);
    esp_mqtt_client_publish(client, topic, new_state, 0, 1, 0);
}

void ha_lib_button_press(subscribe_buffer_t *button_buffer) {
    char topic[128];
    snprintf(topic, sizeof(topic), "button/%s/press", button_buffer->unique_id);
    esp_mqtt_client_publish(client, topic, "pressed", 0, 1, 0);
}

void ha_lib_text_sensor_update(subscribe_buffer_t *sensor_buffer, const char *new_state) {
    char topic[128];
    snprintf(topic, sizeof(topic), "sensor/%s/state", sensor_buffer->unique_id);
    esp_mqtt_client_publish(client, topic, new_state, 0, 1, 1);
}

void ha_lib_number_update(subscribe_buffer_t *number_buffer, int number) {
    char topic[128];
    char num_buf[128];
    snprintf(topic, sizeof(topic), "number/%s/state", number_buffer->unique_id);
    snprintf(num_buf, sizeof(num_buf), "%d", number);
    esp_mqtt_client_publish(client, topic, num_buf, 0, 1, 1);
}

void ha_lib_light_set_state(subscribe_buffer_t *light_buffer, const char *state) {
    char topic[128];
    char msg_buf[256];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    snprintf(msg_buf, sizeof(msg_buf), "{\"state\":\"%s\"}", state);
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 0);
}

void ha_lib_light_set_brightness(subscribe_buffer_t *light_buffer, uint8_t brightness) {
    char topic[128];
    char msg_buf[256];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    snprintf(msg_buf, sizeof(msg_buf), "{\"state\":\"ON\",\"brightness\":%d}", brightness);
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 0);
}

void ha_lib_light_set_color_rgb(subscribe_buffer_t *light_buffer, uint8_t r, uint8_t g, uint8_t b) {
    char topic[128];
    char msg_buf[256];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    snprintf(msg_buf, sizeof(msg_buf), "{\"state\":\"ON\",\"color\":{\"r\":%d,\"g\":%d,\"b\":%d}}", r, g, b);
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 0);
}

void ha_lib_light_set_color_temp(subscribe_buffer_t *light_buffer, uint16_t color_temp) {
    char topic[128];
    char msg_buf[256];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    snprintf(msg_buf, sizeof(msg_buf), "{\"state\":\"ON\",\"color_temp\":%d}", color_temp);
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 0);
}

void ha_lib_light_set_ct_state(subscribe_buffer_t *light_buffer, uint8_t on, uint8_t brightness, uint16_t color_temp) {
    char topic[128];
    char msg_buf[160];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    if (on) {
        snprintf(msg_buf, sizeof(msg_buf),
            "{\"state\":\"ON\",\"brightness\":%d,\"color_mode\":\"color_temp\",\"color_temp\":%d}",
            brightness, color_temp);
    } else {
        snprintf(msg_buf, sizeof(msg_buf), "{\"state\":\"OFF\"}");
    }
    // retained, so Home Assistant gets the real state back after it or the broker restarts
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 1);
}

void ha_lib_light_set_full_state(subscribe_buffer_t *light_buffer, const char *state, uint8_t brightness, uint8_t r, uint8_t g, uint8_t b, uint16_t color_temp) {
    char topic[128];
    char msg_buf[512];
    snprintf(topic, sizeof(topic), "light/%s/state", light_buffer->unique_id);
    snprintf(msg_buf, sizeof(msg_buf), 
        "{\"state\":\"%s\",\"brightness\":%d,\"color\":{\"r\":%d,\"g\":%d,\"b\":%d},\"color_temp\":%d}", 
        state, brightness, r, g, b, color_temp);
    esp_mqtt_client_publish(client, topic, msg_buf, 0, 1, 0);
}
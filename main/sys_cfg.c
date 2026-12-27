#include "sys_cfg.h"
#include "esp_log.h"
#include "esp_spiffs.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include <string.h>

#define SETTINGS_FILE_PATH "/spiffs/settings.json"

static const char *TAG = "settings";

const char *transition_names[TRANSITION_COUNT] = {
    [TRANSITION_MIDDLE_OUT] = "Middle-out",
    [TRANSITION_FADE]       = "Fade",
    [TRANSITION_INSTANT]    = "Instant",
    [TRANSITION_CENTER_OUT] = "Center-out",
    [TRANSITION_WIPE]       = "Wipe",
    [TRANSITION_DISSOLVE]   = "Dissolve",
    [TRANSITION_TL_SINGLE]  = "TL single",
    [TRANSITION_TL_DOUBLE]  = "TL double",
    [TRANSITION_TL_TRIPLE]  = "TL triple",
    [TRANSITION_TL_QUAD]    = "TL quad",
};

// Default settings
device_settings_t settings = {
    .ip_address = "192.168.1.100",
    .gateway = "192.168.1.1",
    .netmask = "255.255.255.0",
    .dhcp_enable = true,
    .led_count = 15,
    .transition = TRANSITION_MIDDLE_OUT,
    .radar_enable = false,
    .radar_width = 4,
    .radar_min_mm = 300,
    .radar_max_mm = 3000,
    .mqtt_uri = "mqtt://broker.hivemq.com",
    .mqtt_user = "user",
    .mqtt_pass = "pass",
    .device_name = "WS2812 Light"
};

// Save settings to JSON file (takes pointer to settings)
esp_err_t save_settings(const device_settings_t *settings) {
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        ESP_LOGE(TAG, "Failed to create cJSON object");
        return ESP_FAIL;
    }

    cJSON_AddStringToObject(root, "ip_address", settings->ip_address);
    cJSON_AddStringToObject(root, "gateway", settings->gateway);
    cJSON_AddStringToObject(root, "netmask", settings->netmask);
    cJSON_AddBoolToObject(root, "dhcp_enable", settings->dhcp_enable);
    cJSON_AddNumberToObject(root, "led_count", settings->led_count);
    cJSON_AddNumberToObject(root, "transition", settings->transition);
    cJSON_AddBoolToObject(root, "radar_enable", settings->radar_enable);
    cJSON_AddNumberToObject(root, "radar_width", settings->radar_width);
    cJSON_AddNumberToObject(root, "radar_min_mm", settings->radar_min_mm);
    cJSON_AddNumberToObject(root, "radar_max_mm", settings->radar_max_mm);
    cJSON_AddStringToObject(root, "mqtt_uri", settings->mqtt_uri);
    cJSON_AddStringToObject(root, "mqtt_user", settings->mqtt_user);
    cJSON_AddStringToObject(root, "mqtt_pass", settings->mqtt_pass);
    cJSON_AddStringToObject(root, "device_name", settings->device_name);

    char *json_str = cJSON_PrintUnformatted(root);
    if (!json_str) {
        ESP_LOGE(TAG, "Failed to print JSON");
        cJSON_Delete(root);
        return ESP_FAIL;
    }

    FILE *f = fopen(SETTINGS_FILE_PATH, "w");
    if (!f) {
        ESP_LOGE(TAG, "Failed to open settings file for writing");
        free(json_str);
        cJSON_Delete(root);
        return ESP_FAIL;
    }
    fwrite(json_str, 1, strlen(json_str), f);
    fclose(f);
    free(json_str);
    cJSON_Delete(root);
    ESP_LOGI(TAG, "Settings saved");
    return ESP_OK;
}

// Load settings from JSON file (fills the provided settings struct)
esp_err_t load_settings(device_settings_t *settings) {
    FILE *f = fopen(SETTINGS_FILE_PATH, "r");
    if (!f) {
        ESP_LOGW(TAG, "Settings file not found, using defaults");
        return ESP_FAIL;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    char *json_str = malloc(size + 1);
    if (!json_str) {
        ESP_LOGE(TAG, "Failed to allocate memory for JSON");
        fclose(f);
        return ESP_FAIL;
    }

    fread(json_str, 1, size, f);
    json_str[size] = '\0';
    fclose(f);

    cJSON *root = cJSON_Parse(json_str);
    free(json_str);
    if (!root) {
        ESP_LOGE(TAG, "Failed to parse JSON");
        return ESP_FAIL;
    }

    cJSON *temp;

    temp = cJSON_GetObjectItemCaseSensitive(root, "ip_address");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->ip_address, temp->valuestring, sizeof(settings->ip_address));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "gateway");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->gateway, temp->valuestring, sizeof(settings->gateway));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "netmask");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->netmask, temp->valuestring, sizeof(settings->netmask));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "dhcp_enable");
    if (cJSON_IsBool(temp)) {
        settings->dhcp_enable = cJSON_IsTrue(temp);
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "led_count");
    if (cJSON_IsNumber(temp) && temp->valueint >= LED_COUNT_MIN && temp->valueint <= LED_COUNT_MAX) {
        settings->led_count = temp->valueint;
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "transition");
    if (cJSON_IsNumber(temp) && temp->valueint >= 0 && temp->valueint < TRANSITION_COUNT) {
        settings->transition = temp->valueint;
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "radar_enable");
    if (cJSON_IsBool(temp)) {
        settings->radar_enable = cJSON_IsTrue(temp);
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "radar_width");
    if (cJSON_IsNumber(temp) && temp->valueint >= 1 && temp->valueint <= RADAR_WIDTH_MAX) {
        settings->radar_width = temp->valueint;
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "radar_min_mm");
    if (cJSON_IsNumber(temp) && temp->valueint >= 0 && temp->valueint <= RADAR_DISTANCE_MAX_MM) {
        settings->radar_min_mm = temp->valueint;
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "radar_max_mm");
    if (cJSON_IsNumber(temp) && temp->valueint >= 0 && temp->valueint <= RADAR_DISTANCE_MAX_MM) {
        settings->radar_max_mm = temp->valueint;
    }
    temp = cJSON_GetObjectItemCaseSensitive(root, "mqtt_uri");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->mqtt_uri, temp->valuestring, sizeof(settings->mqtt_uri));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "mqtt_user");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->mqtt_user, temp->valuestring, sizeof(settings->mqtt_user));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "mqtt_pass");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->mqtt_pass, temp->valuestring, sizeof(settings->mqtt_pass));
    }

    temp = cJSON_GetObjectItemCaseSensitive(root, "device_name");
    if (cJSON_IsString(temp) && (temp->valuestring != NULL)) {
        strncpy(settings->device_name, temp->valuestring, sizeof(settings->device_name));
    }

    cJSON_Delete(root);
    ESP_LOGI(TAG, "Settings loaded");
    return ESP_OK;
}

void print_settings(const device_settings_t *settings) {
    ESP_LOGI("Settings", "Device Settings:");
    ESP_LOGI("Settings", "  IP Address   : %s", settings->ip_address);
    ESP_LOGI("Settings", "  Gateway      : %s", settings->gateway);
    ESP_LOGI("Settings", "  Netmask      : %s", settings->netmask);
    ESP_LOGI("Settings", "  DHCP Enable  : %s", settings->dhcp_enable ? "true" : "false");
    ESP_LOGI("Settings", "  LED Count    : %d", settings->led_count);
    ESP_LOGI("Settings", "  Transition   : %s", transition_names[settings->transition]);
    ESP_LOGI("Settings", "  Radar enable : %s", settings->radar_enable ? "true" : "false");
    ESP_LOGI("Settings", "  Radar width  : %d LEDs", settings->radar_width);
    ESP_LOGI("Settings", "  Radar range  : %d - %d mm", settings->radar_min_mm, settings->radar_max_mm);
    ESP_LOGI("Settings", "  MQTT URI     : %s", settings->mqtt_uri);
    ESP_LOGI("Settings", "  MQTT User    : %s", settings->mqtt_user);
    ESP_LOGI("Settings", "  MQTT Pass    : %s", settings->mqtt_pass);
    ESP_LOGI("Settings", "  Device Name  : %s", settings->device_name);
}

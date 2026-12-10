#include <string.h>
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "sensor_data.h" // Include your struct definition

#define ESP_WIFI_SSID "Fitotoldo_Control"
#define ESP_WIFI_PASS "perufarming123"
#define ESP_MAX_STA_CONN 4

extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[]   asm("_binary_index_html_end");

static const char *TAG = "fitotoldo_ap";

void wifi_init_softap(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid = ESP_WIFI_SSID,
            .ssid_len = strlen(ESP_WIFI_SSID),
            .channel = 1,
            .password = ESP_WIFI_PASS,
            .max_connection = ESP_MAX_STA_CONN,
            .authmode = WIFI_AUTH_WPA2_PSK,
        },
    };
    if (strlen(ESP_WIFI_PASS) == 0)
    {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi SoftAP started. SSID:%s password:%s",
             ESP_WIFI_SSID, ESP_WIFI_PASS);
}

/* Handler for root page (serves HTML dashboard) */
esp_err_t root_get_handler(httpd_req_t *req)
{
    size_t html_len = index_html_end - index_html_start;
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html_start, html_len);
    return ESP_OK;
}

// Inside wifi.c

static esp_err_t telemetry_handler(httpd_req_t *req) {
    // Pulls the live values updated by your DHT11 task
    int temperature = g_sensor_data.temperature;
    int humidity = g_sensor_data.humidity;

    char json_buffer[128];
    snprintf(json_buffer, sizeof(json_buffer), 
             "{\"temperature\":%d, \"humidity\":%d}", 
             temperature, humidity);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_buffer, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static httpd_uri_t telemetry_uri = {
    .uri = "/api/telemetry",
    .method = HTTP_GET,
    .handler = telemetry_handler,
    .user_ctx = NULL};

/* Handler for live sensor data JSON endpoint */
esp_err_t data_get_handler(httpd_req_t *req)
{
    char json_buffer[100];
    snprintf(json_buffer, sizeof(json_buffer),
             "{\"temperature\":%d,\"humidity\":%d,\"pwm\":%d,\"power\":%.2f}",
             g_sensor_data.temperature,
             g_sensor_data.humidity,
             g_sensor_data.pwm_duty,
             g_sensor_data.power);

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, json_buffer, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static httpd_uri_t root = {
    .uri = "/",
    .method = HTTP_GET,
    .handler = root_get_handler,
    .user_ctx = NULL};

httpd_handle_t start_webserver(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;

    if (httpd_start(&server, &config) == ESP_OK)
    {
        httpd_register_uri_handler(server, &root);
        httpd_register_uri_handler(server, &telemetry_uri); // <-- Add this line here
        return server;
    }
    return NULL;
}
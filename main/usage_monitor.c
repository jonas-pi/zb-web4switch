/*
 * Reasonix usage monitor — WiFi + HTTP + LCD only.
 */

#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_timer.h"
#include "cJSON.h"
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE
#include "esp_coexist.h"
#endif
#include "board_config.h"
#include "lcd_display.h"

static const char *TAG = "USAGE_MON";

#define WIFI_MAX_RETRY  0  /* 0 = retry forever */

static int s_retry_num = 0;
static char s_ip_addr[16] = "0.0.0.0";

static void print_ip_banner(const char *ip)
{
    printf("\n===== ESP32 IP: %s =====\n\n", ip);
    fflush(stdout);
    ESP_LOGI(TAG, "===== ESP32 IP: %s =====", ip);
}

static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
        lcd_display_set_wifi_connected(false);
        lcd_display_set_ip("0.0.0.0");
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *disc = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "WiFi disconnected, reason=%d", disc->reason);
        lcd_display_set_wifi_connected(false);
        lcd_display_set_ip("0.0.0.0");
        if (WIFI_MAX_RETRY == 0 || s_retry_num < WIFI_MAX_RETRY) {
            esp_wifi_connect();
            s_retry_num++;
            ESP_LOGI(TAG, "WiFi reconnecting (%d)...", s_retry_num);
        } else {
            ESP_LOGE(TAG, "WiFi connect failed");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        snprintf(s_ip_addr, sizeof(s_ip_addr), IPSTR, IP2STR(&event->ip_info.ip));
        s_retry_num = 0;
        lcd_display_set_ip(s_ip_addr);
        lcd_display_set_wifi_connected(true);
        print_ip_banner(s_ip_addr);
    }
}

static esp_err_t wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    esp_event_handler_instance_t id_any, id_gotip;
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, &id_any));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler, NULL, &id_gotip));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, BOARD_WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, BOARD_WIFI_PASS, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    wifi_config.sta.pmf_cfg.capable = true;
    wifi_config.sta.pmf_cfg.required = false;
    wifi_config.sta.scan_method = WIFI_FAST_SCAN;
    wifi_config.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
#if CONFIG_ESP_COEX_SW_COEXIST_ENABLE
    esp_coex_preference_set(ESP_COEX_PREFER_WIFI);
    ESP_LOGI(TAG, "Coexist preference: WiFi");
#endif
    ESP_LOGI(TAG, "WiFi-only mode (802.15.4/Zigbee disabled)");
    ESP_LOGI(TAG, "WiFi connecting to \"%s\"...", BOARD_WIFI_SSID);
    return ESP_OK;
}

static void json_copy_str(cJSON *obj, const char *key, char *dst, size_t dst_len)
{
    cJSON *item = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsString(item) && item->valuestring) {
        strncpy(dst, item->valuestring, dst_len - 1);
        dst[dst_len - 1] = '\0';
    }
}

static double json_get_number(cJSON *obj, const char *key, double fallback)
{
    cJSON *item = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsNumber(item)) {
        return item->valuedouble;
    }
    return fallback;
}

static esp_err_t api_usage_get(httpd_req_t *r)
{
    lcd_reasonix_stats_t stats = {0};
    char buf[384];
    if (!lcd_display_get_reasonix_stats(&stats)) {
        snprintf(buf, sizeof(buf), "{\"valid\":false,\"ip\":\"%s\"}", s_ip_addr);
        httpd_resp_set_type(r, "application/json");
        httpd_resp_sendstr(r, buf);
        return ESP_OK;
    }
    snprintf(buf, sizeof(buf),
        "{\"valid\":true,\"ip\":\"%s\",\"balance\":%.6f,\"balanceCurrency\":\"%s\","
        "\"sessionCost\":%.6f,\"todayCost\":%.6f,"
        "\"promptTokens\":%lu,\"completionTokens\":%lu,"
        "\"cacheHitPct\":%.4f,\"model\":\"%s\",\"updatedMs\":%lld}",
        s_ip_addr, stats.balance, stats.balance_currency,
        stats.session_cost, stats.today_cost,
        (unsigned long)stats.prompt_tokens, (unsigned long)stats.completion_tokens,
        stats.cache_hit_pct, stats.model, (long long)stats.updated_ms);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, buf);
    return ESP_OK;
}

static esp_err_t api_usage_post(httpd_req_t *r)
{
    char body[512];
    int total = 0;
    while (total < (int)sizeof(body) - 1) {
        int ret = httpd_req_recv(r, body + total, sizeof(body) - 1 - total);
        if (ret <= 0) {
            break;
        }
        total += ret;
    }
    body[total] = '\0';

    cJSON *root = cJSON_Parse(body);
    if (!root) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "invalid json");
        return ESP_FAIL;
    }

    lcd_reasonix_stats_t stats = {0};
    stats.balance = json_get_number(root, "balance", -1.0);
    json_copy_str(root, "balanceCurrency", stats.balance_currency, sizeof(stats.balance_currency));
    stats.session_cost = json_get_number(root, "sessionCost", 0.0);
    stats.today_cost = json_get_number(root, "todayCost", 0.0);
    json_copy_str(root, "costCurrency", stats.cost_currency, sizeof(stats.cost_currency));
    if (stats.cost_currency[0] == '\0') {
        strncpy(stats.cost_currency, "USD", sizeof(stats.cost_currency) - 1);
    }
    stats.prompt_tokens = (uint32_t)json_get_number(root, "promptTokens", 0.0);
    stats.completion_tokens = (uint32_t)json_get_number(root, "completionTokens", 0.0);
    stats.cache_hit_pct = (float)json_get_number(root, "cacheHitPct", -1.0);
    json_copy_str(root, "model", stats.model, sizeof(stats.model));
    stats.updated_ms = (int64_t)(esp_timer_get_time() / 1000);
    stats.valid = true;

    lcd_display_set_reasonix_stats(&stats);
    cJSON_Delete(root);

    ESP_LOGI(TAG, "Usage sync: sess=$%.4f day=$%.4f in=%lu out=%lu model=%s",
             stats.session_cost, stats.today_cost,
             (unsigned long)stats.prompt_tokens, (unsigned long)stats.completion_tokens,
             stats.model[0] ? stats.model : "-");

    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, "{\"ok\":true}");
    return ESP_OK;
}

static esp_err_t root_get(httpd_req_t *r)
{
    const char *html =
        "<!DOCTYPE html><html><head><meta charset='UTF-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>Reasonix Monitor</title></head><body>"
        "<h1>Reasonix Usage Monitor</h1>"
        "<p>POST JSON to <code>/api/usage</code></p>"
        "<p>GET <a href='/api/usage'>/api/usage</a></p>"
        "</body></html>";
    httpd_resp_set_type(r, "text/html;charset=utf-8");
    httpd_resp_sendstr(r, html);
    return ESP_OK;
}

static void start_httpd(void)
{
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.max_uri_handlers = 4;
    ESP_ERROR_CHECK(httpd_start(&server, &config));
    httpd_register_uri_handler(server, &(httpd_uri_t){.uri = "/", .method = HTTP_GET, .handler = root_get});
    httpd_register_uri_handler(server, &(httpd_uri_t){.uri = "/api/usage", .method = HTTP_GET, .handler = api_usage_get});
    httpd_register_uri_handler(server, &(httpd_uri_t){.uri = "/api/usage", .method = HTTP_POST, .handler = api_usage_post});
    ESP_LOGI(TAG, "HTTP server on port 80");
}

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    lcd_display_init();
    lcd_display_start_task();

    wifi_init_sta();

    vTaskDelay(pdMS_TO_TICKS(500));
    start_httpd();

    ESP_LOGI(TAG, "Reasonix usage monitor ready");
}

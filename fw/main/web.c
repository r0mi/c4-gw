/* GET /status for bring-up counters, POST /update for OTA (token protected). */
#include <string.h>
#include "gateway.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "web";

static esp_err_t status_get(httpd_req_t *req)
{
    wifi_ap_record_t ap;
    char buf[800];
    const gw_stats_t *s = &gw_stats;
    int rssi = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.rssi : 0;
    unsigned ch = (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) ? ap.primary : 0;
    snprintf(buf, sizeof(buf),
             "{\"fw\":\"%s\",\"uptime_s\":%lu,\"free_heap\":%lu,"
             "\"panel_req\":%lu,\"panel_bad_crc\":%lu,\"panel_no_reply\":%lu,\"panel_late\":%lu,"
             "\"max_panel_latency_ms\":%lu,\"tcp_req\":%lu,\"tcp_retry\":%lu,\"tcp_no_reply\":%lu,"
             "\"unit_ok\":%lu,\"unit_timeout\":%lu,\"unit_bad\":%lu,\"max_unit_reply_ms\":%lu,"
             "\"mode\":\"%s\",\"bypass_events\":%lu,\"wifi_rssi\":%d,\"wifi_ch\":%u}\n",
             esp_app_get_description()->version, (unsigned long)(esp_timer_get_time() / 1000000),
             (unsigned long)esp_get_free_heap_size(),
             (unsigned long)s->panel_req, (unsigned long)s->panel_bad_crc,
             (unsigned long)s->panel_no_reply, (unsigned long)s->panel_late,
             (unsigned long)s->max_panel_latency_ms, (unsigned long)s->tcp_req,
             (unsigned long)s->tcp_retry, (unsigned long)s->tcp_no_reply, (unsigned long)s->unit_ok,
             (unsigned long)s->unit_timeout, (unsigned long)s->unit_bad,
             (unsigned long)s->max_unit_reply_ms, gateway_relaying() ? "gateway" : "bypass",
             (unsigned long)s->bypass_events, rssi, ch);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static void restart_later(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(500));
    gateway_bypass();                /* hand the panel back to the unit before rebooting */
    esp_restart();
}

static esp_err_t update_post(httpd_req_t *req)
{
    char tok[64] = {0};
    if (httpd_req_get_hdr_value_str(req, "X-OTA-Token", tok, sizeof(tok)) != ESP_OK
        || strcmp(tok, CONFIG_C4GW_OTA_TOKEN) != 0) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "bad token");
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    esp_ota_handle_t h;
    if (!part || esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota begin");
    }
    char buf[1024];
    int remaining = req->content_len;
    while (remaining > 0) {
        int r = httpd_req_recv(req, buf, remaining < (int)sizeof(buf) ? remaining : (int)sizeof(buf));
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0 || esp_ota_write(h, buf, r) != ESP_OK) {
            esp_ota_abort(h);
            return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "ota write");
        }
        remaining -= r;
    }
    if (esp_ota_end(h) != ESP_OK || esp_ota_set_boot_partition(part) != ESP_OK) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "image invalid");
    }
    ESP_LOGI(TAG, "OTA written to %s, rebooting", part->label);
    httpd_resp_sendstr(req, "OK, rebooting\n");
    xTaskCreate(restart_later, "reboot", 2048, NULL, 5, NULL);
    return ESP_OK;
}

void web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.recv_wait_timeout = 15;
    httpd_handle_t srv;
    if (httpd_start(&srv, &cfg) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return;
    }
    const httpd_uri_t st = { .uri = "/status", .method = HTTP_GET, .handler = status_get };
    const httpd_uri_t root = { .uri = "/", .method = HTTP_GET, .handler = status_get };
    const httpd_uri_t up = { .uri = "/update", .method = HTTP_POST, .handler = update_post };
    httpd_register_uri_handler(srv, &st);
    httpd_register_uri_handler(srv, &root);
    httpd_register_uri_handler(srv, &up);
}

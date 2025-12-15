#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <sys/param.h>

#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

#include "esp_system.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_spiffs.h"
#include "esp_https_server.h"
#include "esp_timer.h"
#include "driver/gpio.h"
#include "esp_phy.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"

#include "webpage.h"

#define WIFI_SSID       "XIAO-Logger"
#define WIFI_PASSWORD   "ChangeMe123"
#define MAX_STA_CONN    4
#define LOG_FILE_PATH   "/spiffs/logs.csv"

// Battery monitoring configuration
// For XIAO ESP32C6, battery voltage is typically on ADC1 Channel 0 (GPIO0)
// Adjust these based on your board's voltage divider
#define BATTERY_ADC_UNIT        ADC_UNIT_1
#define BATTERY_ADC_CHANNEL     ADC_CHANNEL_0  // GPIO0
#define BATTERY_ADC_ATTEN       ADC_ATTEN_DB_12 // Measures up to ~3.3V
#define VOLTAGE_DIVIDER_RATIO   2.0  // Adjust based on your board (typical: 2.0 for 1:1 divider)

static const char *TAG = "XIAO-LOGGER";

// ADC handles for battery monitoring
static adc_oneshot_unit_handle_t adc_handle = NULL;
static adc_cali_handle_t adc_cali_handle = NULL;
static portMUX_TYPE battery_lock = portMUX_INITIALIZER_UNLOCKED;
static float s_battery_voltage = 0.0f;
static int s_battery_percentage = 0;
static char s_battery_status[16] = "unknown";
static esp_timer_handle_t battery_timer = NULL;

// Embedded cert/key from cert.pem and key.pem (via CMake EMBED_TXTFILES)
extern const uint8_t cert_pem_start[] asm("_binary_cert_pem_start");
extern const uint8_t cert_pem_end[]   asm("_binary_cert_pem_end");
extern const uint8_t key_pem_start[]  asm("_binary_key_pem_start");
extern const uint8_t key_pem_end[]    asm("_binary_key_pem_end");

// -------- Battery Monitoring ----------

static void init_battery_monitor(void)
{
    // Configure ADC
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = BATTERY_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ESP_ERROR_CHECK(adc_oneshot_new_unit(&init_config, &adc_handle));

    // Configure ADC channel
    adc_oneshot_chan_cfg_t config = {
        .atten = BATTERY_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    ESP_ERROR_CHECK(adc_oneshot_config_channel(adc_handle, BATTERY_ADC_CHANNEL, &config));

    // Initialize ADC calibration
    adc_cali_curve_fitting_config_t cali_config = {
        .unit_id = BATTERY_ADC_UNIT,
        .atten = BATTERY_ADC_ATTEN,
        .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    esp_err_t ret = adc_cali_create_scheme_curve_fitting(&cali_config, &adc_cali_handle);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "Battery monitor initialized with calibration");
    } else {
        ESP_LOGW(TAG, "Battery monitor initialized without calibration");
    }
}

static float read_battery_voltage(void)
{
    if (adc_handle == NULL) {
        return 0.0f;
    }

    int raw_value = 0;
    esp_err_t err = adc_oneshot_read(adc_handle, BATTERY_ADC_CHANNEL, &raw_value);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Battery ADC read failed: %s", esp_err_to_name(err));
        return 0.0f;
    }

    if (adc_cali_handle != NULL) {
        int voltage_mv = 0;
        err = adc_cali_raw_to_voltage(adc_cali_handle, raw_value, &voltage_mv);
        if (err == ESP_OK) {
            float battery_voltage = (voltage_mv / 1000.0f) * VOLTAGE_DIVIDER_RATIO;
            return battery_voltage;
        }
        ESP_LOGW(TAG, "ADC calibration conversion failed: %s", esp_err_to_name(err));
    } else {
        // Rough estimate without calibration: 3.3V / 4095 counts
        float voltage = (raw_value / 4095.0f) * 3.3f * VOLTAGE_DIVIDER_RATIO;
        return voltage;
    }

    // Fallback using raw count if calibration failed
    float voltage = (raw_value / 4095.0f) * 3.3f * VOLTAGE_DIVIDER_RATIO;
    return voltage;
}

static int get_battery_percentage(float voltage)
{
    // LiPo battery voltage to percentage (approximate)
    // 4.2V = 100%, 3.7V = 50%, 3.3V = 10%, 3.0V = 0%
    if (voltage >= 4.2f) return 100;
    if (voltage <= 3.0f) return 0;
    
    // Linear approximation
    int percentage = (int)((voltage - 3.0f) / (4.2f - 3.0f) * 100.0f);
    return percentage;
}

static void set_battery_snapshot(float voltage, int percentage)
{
    const char *status = (percentage > 20) ? "good" : (percentage > 10 ? "low" : "critical");

    taskENTER_CRITICAL(&battery_lock);
    s_battery_voltage = voltage;
    s_battery_percentage = percentage;
    strncpy(s_battery_status, status, sizeof(s_battery_status));
    s_battery_status[sizeof(s_battery_status) - 1] = '\0';
    taskEXIT_CRITICAL(&battery_lock);
}

static void battery_timer_callback(void *arg)
{
    float voltage = read_battery_voltage();
    int percentage = get_battery_percentage(voltage);
    set_battery_snapshot(voltage, percentage);
}

static void get_battery_snapshot(float *voltage, int *percentage, char *status_buf, size_t status_len)
{
    taskENTER_CRITICAL(&battery_lock);
    if (voltage) {
        *voltage = s_battery_voltage;
    }
    if (percentage) {
        *percentage = s_battery_percentage;
    }
    if (status_buf && status_len) {
        strncpy(status_buf, s_battery_status, status_len);
        status_buf[status_len - 1] = '\0';
    }
    taskEXIT_CRITICAL(&battery_lock);
}

// -------- HTTP handlers ----------

static esp_err_t handle_root(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, index_html, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static esp_err_t handle_favicon(httpd_req_t *req)
{
    // Just say "no content" so the browser stops asking
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_send(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_scan(httpd_req_t *req)
{
    wifi_scan_config_t scan_conf = { 0 };

    esp_err_t err = esp_wifi_scan_start(&scan_conf, true);  // block until done

    httpd_resp_set_type(req, "application/json");

    // If scan failed, still return valid JSON so JS doesn't choke
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Scan start failed: %s", esp_err_to_name(err));
        const char *resp = "{\"ok\":false,\"error\":\"scan_start_failed\"}";
        httpd_resp_send(req, resp, strlen(resp));
        return ESP_OK;
    }

    uint16_t ap_num = 0;
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&ap_num));
    if (ap_num > 50) ap_num = 50;

    wifi_ap_record_t ap_records[50];
    ESP_ERROR_CHECK(esp_wifi_scan_get_ap_records(&ap_num, ap_records));

    httpd_resp_sendstr_chunk(req, "{\"ok\":true,\"aps\":[");
    bool first = true;
    char buf[256];

    for (int i = 0; i < ap_num; i++) {
        const char *auth =
            (ap_records[i].authmode == WIFI_AUTH_OPEN) ? "OPEN" : "SECURED";

        int n = snprintf(
            buf, sizeof(buf),
            "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":\"%s\"}",
            first ? "" : ",",
            (char *)ap_records[i].ssid,
            ap_records[i].rssi,
            auth
        );
        if (n < 0) {
            continue;
        }
        if (n >= (int)sizeof(buf)) {
            n = sizeof(buf) - 1;
        }

        httpd_resp_send_chunk(req, buf, n);
        first = false;
    }

    httpd_resp_sendstr_chunk(req, "]}");
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_save(httpd_req_t *req)
{
    char buf[512];
    int len = httpd_req_recv(req, buf, sizeof(buf) - 1);
    if (len <= 0) {
        return ESP_FAIL;
    }
    buf[len] = 0;

    // naive JSON parsing: {"ssid":"...","rssi":-70,"auth":"...","lat":12.3,"lon":34.5}
    char ssid[64] = {0};
    char auth[32] = {0};
    int rssi = 0;
    double lat = 0.0, lon = 0.0;

    sscanf(buf,
           "{\"ssid\":\"%63[^\"]\",\"rssi\":%d,\"auth\":\"%31[^\"]\",\"lat\":%lf,\"lon\":%lf",
           ssid, &rssi, auth, &lat, &lon);

    // timestamp in ms
    uint64_t now_us = esp_timer_get_time();
    uint32_t time_ms = (uint32_t)(now_us / 1000ULL);

    FILE *f = fopen(LOG_FILE_PATH, "a");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open log file");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "FS error");
        return ESP_FAIL;
    }

    fprintf(f, "%lu,%s,%d,%s,%.5f,%.5f\n",
            (unsigned long)time_ms,
            ssid,
            rssi,
            auth,
            lat,
            lon);
    fclose(f);

    httpd_resp_sendstr(req, "OK");
    return ESP_OK;
}

static esp_err_t handle_data(httpd_req_t *req)
{
    FILE *f = fopen(LOG_FILE_PATH, "r");
    httpd_resp_set_type(req, "application/json");

    if (f == NULL) {
        httpd_resp_send(req, "[]", HTTPD_RESP_USE_STRLEN);
        return ESP_OK;
    }

    httpd_resp_sendstr_chunk(req, "[");
    bool first = true;

    char line[256];
    char buf[256];

    while (fgets(line, sizeof(line), f) != NULL) {
        char time_str[32] = {0};
        char ssid[64] = {0};
        char auth[32] = {0};
        int rssi = 0;
        double lat = 0.0, lon = 0.0;

        // CSV: time,ssid,rssi,auth,lat,lon
        int parsed = sscanf(line, "%31[^,],%63[^,],%d,%31[^,],%lf,%lf",
                            time_str, ssid, &rssi, auth, &lat, &lon);
        if (parsed < 6) {
            continue;
        }

        int n = snprintf(
            buf, sizeof(buf),
            "%s{\"time\":\"%s\",\"ssid\":\"%s\",\"rssi\":%d,"
            "\"auth\":\"%s\",\"lat\":%.5f,\"lon\":%.5f}",
            first ? "" : ",",
            time_str, ssid, rssi, auth, lat, lon
        );
        if (n < 0) {
            continue;
        }
        if (n >= (int)sizeof(buf)) {
            n = sizeof(buf) - 1;
        }

        httpd_resp_send_chunk(req, buf, n);
        first = false;
    }

    fclose(f);

    httpd_resp_sendstr_chunk(req, "]");
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_download(httpd_req_t *req)
{
    FILE *f = fopen(LOG_FILE_PATH, "r");
    httpd_resp_set_type(req, "text/csv");

    if (f == NULL) {
        const char *header = "time,ssid,rssi,auth,lat,lon\n";
        httpd_resp_send(req, header, strlen(header));
        return ESP_OK;
    }

    char line[256];
    while (fgets(line, sizeof(line), f) != NULL) {
        httpd_resp_send_chunk(req, line, strlen(line));
    }
    fclose(f);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

static esp_err_t handle_clear(httpd_req_t *req)
{
    remove(LOG_FILE_PATH);
    httpd_resp_sendstr(req, "Cleared");
    return ESP_OK;
}

static esp_err_t handle_battery(httpd_req_t *req)
{
    float voltage = 0.0f;
    int percentage = 0;
    char status[16] = "unknown";
    get_battery_snapshot(&voltage, &percentage, status, sizeof(status));

    if (status[0] == '\0') {
        strcpy(status, "unknown");
    }
    
    char buf[128];
    snprintf(buf, sizeof(buf), 
             "{\"voltage\":%.2f,\"percentage\":%d,\"status\":\"%s\"}",
             voltage, percentage, status);
    
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}

// -------- HTTPS server setup ----------

static httpd_handle_t start_https_server(void)
{
    httpd_ssl_config_t conf = HTTPD_SSL_CONFIG_DEFAULT();

    conf.servercert    = cert_pem_start;
    conf.servercert_len = cert_pem_end - cert_pem_start;
    conf.prvtkey_pem   = key_pem_start;
    conf.prvtkey_len   = key_pem_end - key_pem_start;
    // conf.cacert_pem / cacert_len left as default (no client auth)

    httpd_handle_t server = NULL;
    esp_err_t ret = httpd_ssl_start(&server, &conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start HTTPS server: %s", esp_err_to_name(ret));
        return NULL;
    }

    httpd_uri_t root_uri = {
        .uri       = "/",
        .method    = HTTP_GET,
        .handler   = handle_root,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &root_uri);

    httpd_uri_t favicon_uri = {
        .uri       = "/favicon.ico",
        .method    = HTTP_GET,
        .handler   = handle_favicon,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &favicon_uri);

    httpd_uri_t scan_uri = {
        .uri       = "/scan",
        .method    = HTTP_GET,
        .handler   = handle_scan,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &scan_uri);

    httpd_uri_t save_uri = {
        .uri       = "/save",
        .method    = HTTP_POST,
        .handler   = handle_save,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &save_uri);

    httpd_uri_t data_uri = {
        .uri       = "/data",
        .method    = HTTP_GET,
        .handler   = handle_data,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &data_uri);

    httpd_uri_t dl_uri = {
        .uri       = "/download",
        .method    = HTTP_GET,
        .handler   = handle_download,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &dl_uri);

    httpd_uri_t clear_uri = {
        .uri       = "/clear",
        .method    = HTTP_GET,
        .handler   = handle_clear,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &clear_uri);

    httpd_uri_t battery_uri = {
        .uri       = "/battery",
        .method    = HTTP_GET,
        .handler   = handle_battery,
        .user_ctx  = NULL
    };
    httpd_register_uri_handler(server, &battery_uri);

    ESP_LOGI(TAG, "HTTPS server started");
    return server;
}

// -------- FS init (SPIFFS) ----------

static void init_fs(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = NULL,
        .max_files = 5,
        .format_if_mount_failed = true
    };
    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to mount SPIFFS: %s", esp_err_to_name(ret));
    } else {
        size_t total = 0, used = 0;
        esp_spiffs_info(NULL, &total, &used);
        ESP_LOGI(TAG, "SPIFFS total=%d, used=%d", (int)total, (int)used);
    }
}

// -------- WiFi AP init ----------

static void init_wifi_ap(void)
{
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    // Configure external antenna for ESP32-C6 using PHY layer API
    // GPIO3 is typically used for antenna switching on ESP32-C6
    esp_phy_ant_gpio_config_t ant_gpio_config = {
        .gpio_cfg = {
            {.gpio_select = 1, .gpio_num = 14}  // GPIO14 for external antenna control
        }
    };
    ESP_ERROR_CHECK(esp_phy_set_ant_gpio(&ant_gpio_config));
    
    esp_phy_ant_config_t ant_config = {
        .rx_ant_mode = ESP_PHY_ANT_MODE_ANT1,  // Use external antenna for RX
        .tx_ant_mode = ESP_PHY_ANT_MODE_ANT1,  // Use external antenna for TX
        .rx_ant_default = ESP_PHY_ANT_ANT1,    // Default to external
        .enabled_ant0 = 0,                      // Disable internal antenna (ANT0)
        .enabled_ant1 = 1                       // Enable external antenna (ANT1)
    };
    ESP_ERROR_CHECK(esp_phy_set_ant(&ant_config));
    ESP_LOGI(TAG, "External antenna configured: TX=ANT1, RX=ANT1, GPIO14");
    
    // Verify antenna configuration
    esp_phy_ant_config_t verify_config;
    ESP_ERROR_CHECK(esp_phy_get_ant(&verify_config));
    ESP_LOGI(TAG, "Antenna verification: RX_mode=%d, TX_mode=%d, RX_default=%d, ANT0=%d, ANT1=%d",
             verify_config.rx_ant_mode, verify_config.tx_ant_mode, 
             verify_config.rx_ant_default, verify_config.enabled_ant0, verify_config.enabled_ant1);
    
    if (verify_config.tx_ant_mode == ESP_PHY_ANT_MODE_ANT1 && 
        verify_config.rx_ant_mode == ESP_PHY_ANT_MODE_ANT1) {
        ESP_LOGI(TAG, "✓ EXTERNAL ANTENNA ACTIVE AND VERIFIED");
    } else {
        ESP_LOGW(TAG, "⚠ Antenna configuration may not be correct!");
    }

    // AP + STA mode so we can scan while acting as AP
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));

    wifi_config_t ap_config = { 0 };
    strncpy((char *)ap_config.ap.ssid, WIFI_SSID, sizeof(ap_config.ap.ssid));
    strncpy((char *)ap_config.ap.password, WIFI_PASSWORD, sizeof(ap_config.ap.password));
    ap_config.ap.ssid_len = strlen(WIFI_SSID);
    ap_config.ap.max_connection = MAX_STA_CONN;
    ap_config.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
    if (strlen(WIFI_PASSWORD) == 0) {
        ap_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "WiFi AP started. SSID: %s", WIFI_SSID);
}

// -------- app_main ----------

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();
    esp_netif_create_default_wifi_sta();   // for APSTA mode

    // Initialize battery monitoring
    init_battery_monitor();
    battery_timer_callback(NULL);  // Capture initial reading
    float voltage = 0.0f;
    int percentage = 0;
    get_battery_snapshot(&voltage, &percentage, NULL, 0);
    ESP_LOGI(TAG, "Battery: %.2fV (%d%%)", voltage, percentage);

    const esp_timer_create_args_t battery_timer_args = {
        .callback = &battery_timer_callback,
        .name = "battery_tmr",
    };
    ESP_ERROR_CHECK(esp_timer_create(&battery_timer_args, &battery_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(battery_timer, 30000000ULL));  // 30s

    init_wifi_ap();
    init_fs();

    start_https_server();
}

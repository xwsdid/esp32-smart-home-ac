/**
 * @file  http_app.c
 * @brief HTTP 数据上报 + 命令轮询 — AC 控制器
 */
#include "http_app.h"
#include <string.h>
#include <stdlib.h>

#if PROTO_ENABLE_HTTP

/* 前置声明 (定义在 main.c) */
extern void ac_apply_state(const ac_state_t *target);

static const char b64_tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int base64_encode(const uint8_t *src, int slen, char *dst, int dlen) {
    int i, j = 0;
    for (i = 0; i < slen; i += 3) {
        int a = src[i], b = (i+1 < slen) ? src[i+1] : 0, c = (i+2 < slen) ? src[i+2] : 0;
        uint32_t t = ((uint32_t)a << 16) | ((uint32_t)b << 8) | c;
        if (j < dlen) dst[j++] = b64_tbl[(t >> 18) & 0x3F];
        if (j < dlen) dst[j++] = b64_tbl[(t >> 12) & 0x3F];
        if (j < dlen) dst[j++] = (i+1 < slen) ? b64_tbl[(t >> 6) & 0x3F] : '=';
        if (j < dlen) dst[j++] = (i+2 < slen) ? b64_tbl[t & 0x3F] : '=';
    }
    if (j < dlen) dst[j] = '\0';
    return j;
}

static int base64_decode(const char *src, int slen, uint8_t *dst, int dlen) {
    int j = 0, pads = 0;
    for (int i = 0; i < slen; i += 4) {
        int v[4] = {-1,-1,-1,-1};
        for (int k = 0; k < 4 && i+k < slen; k++) {
            char c = src[i+k];
            if (c == '=') { pads++; continue; }
            pads = 0;
            char *p = strchr(b64_tbl, c);
            if (p) { v[k] = (int)(p - b64_tbl); }
        }
        if (v[0] >= 0) {
            uint32_t t = ((uint32_t)v[0] << 18) | ((v[1] >= 0 ? (uint32_t)v[1] : 0) << 12);
            if (v[2] >= 0) t |= ((v[2] >= 0 ? (uint32_t)v[2] : 0) << 6);
            if (v[2] >= 0) t |= (uint32_t)(v[3] >= 0 ? v[3] : 0);
            if (j < dlen) dst[j++] = (uint8_t)(t >> 16);
            if (v[2] >= 0 && j < dlen) dst[j++] = (uint8_t)(t >> 8);
            if (v[3] >= 0 && j < dlen) dst[j++] = (uint8_t)t;
        }
    }
    return j;
}

static void build_sensor_url(char *buf, size_t size) {
    snprintf(buf, size, "%s/api/http/sensor", g_pairing_config.http_url);
}

/* 通用 HTTP ACK 发送 */
static void send_http_ack_raw(const char *ack_json)
{
    int ack_len = strlen(ack_json);
    uint8_t ack_iv[AES_IV_LEN], ack_ct[256], ack_tag[AES_TAG_LEN];
    size_t ack_ct_len = 0;
    esp_fill_random(ack_iv, sizeof(ack_iv));
    if (!crypto_aes_encrypt((uint8_t *)ack_json, ack_len,
                           ack_iv, sizeof(ack_iv),
                           ack_ct, &ack_ct_len,
                           ack_tag, sizeof(ack_tag))) return;
    uint8_t *ack_pkt = malloc(AES_IV_LEN + AES_TAG_LEN + ack_ct_len);
    if (!ack_pkt) return;
    memcpy(ack_pkt, ack_iv, AES_IV_LEN);
    memcpy(ack_pkt + AES_IV_LEN, ack_tag, AES_TAG_LEN);
    memcpy(ack_pkt + AES_IV_LEN + AES_TAG_LEN, ack_ct, ack_ct_len);
    int ack_pkt_len = AES_IV_LEN + AES_TAG_LEN + (int)ack_ct_len;
    int b64_max = (ack_pkt_len + 2) / 3 * 4 + 4;
    char *b64 = malloc(b64_max);
    if (!b64) { free(ack_pkt); return; }
    base64_encode(ack_pkt, ack_pkt_len, b64, b64_max);
    free(ack_pkt);
    char *body = malloc(b64_max + 256);
    if (!body) { free(b64); return; }
    int body_len = snprintf(body, b64_max + 256,
        "{\"deviceId\":\"%s\",\"topic\":\"dayu/ack\","
        "\"payloadBase64\":\"%s\",\"crypto\":\"%s\"}",
        DEVICE_ID(), b64, crypto_get_mode() ? "sm4" : "aes");
    free(b64);
    char ack_url[256];
    build_sensor_url(ack_url, sizeof(ack_url));
    esp_http_client_config_t ack_cfg = {
        .url = ack_url, .timeout_ms = 3000,
        .cert_pem = s_mqtt_ca_cert,
    };
    esp_http_client_handle_t ack_cli = esp_http_client_init(&ack_cfg);
    esp_http_client_set_method(ack_cli, HTTP_METHOD_POST);
    esp_http_client_set_header(ack_cli, "Content-Type", "application/json");
    esp_http_client_set_post_field(ack_cli, body, body_len);
    esp_err_t ack_err = esp_http_client_perform(ack_cli);
    ESP_LOGI(TAG_HTTP, "HTTP ACK POST %s (status=%d)",
             ack_err == ESP_OK ? "OK" : "FAIL",
             ack_err == ESP_OK ? esp_http_client_get_status_code(ack_cli) : 0);
    esp_http_client_cleanup(ack_cli);
    free(body);
}

/* 解析并执行大禹下发的指令 */
static void process_cmd(const char *plain)
{
    ESP_LOGI(TAG_HTTP, "HTTP解密成功 [%s]: %s",
             crypto_get_mode()?"SM4":"AES", plain);
    ESP_LOGI(TAG_HTTP, "[CMD] crypto=%s epoch=%d keySource=%s",
             crypto_get_mode() ? "SM4" : "AES",
             key_layer_get_epoch(),
             key_layer_get_epoch() > 0 ? "dynamic" : "static");

    /* ---- proto 切换 ---- */
    if (strstr(plain, "\"cmd\":\"proto\"")) {
        const char *val = strstr(plain, "\"val\":\"http\"") ? "http" : "mqtt";
        g_proto_mode = (val[0] == 'h') ? PROTO_MODE_HTTP_ONLY : PROTO_MODE_MQTT_ONLY;
        ESP_LOGI(TAG_HTTP, "proto→%s", val);
        int sq = 0; char *sp = strstr(plain, "\"seq\":"); if (sp) sq = atoi(sp + 6);
        char ack[128];
        snprintf(ack, sizeof(ack),
            "{\"type\":\"ack\",\"cmd\":\"proto\",\"ok\":true,\"val\":\"%s\",\"seq\":%d}", val, sq);
        send_http_ack_raw(ack);
    }

    /* ---- crypto 切换 ---- */
    else if (strstr(plain, "\"cmd\":\"crypto\"")) {
        bool sm4 = strstr(plain, "\"val\":\"sm4\"") != NULL;
        if (sm4 || strstr(plain, "\"val\":\"aes\"")) {
            crypto_set_mode(sm4);
            const char *val = sm4 ? "sm4" : "aes";
            ESP_LOGI(TAG_HTTP, "crypto→%s", val);
            int sq = 0; char *sp = strstr(plain, "\"seq\":"); if (sp) sq = atoi(sp + 6);
            char ack[128];
            snprintf(ack, sizeof(ack),
                "{\"type\":\"ack\",\"cmd\":\"crypto\",\"ok\":true,\"val\":\"%s\",\"seq\":%d}", val, sq);
            send_http_ack_raw(ack);
        }
    }

    /* ---- AC 控制 ---- */
    else if (strstr(plain, "\"cmd\":\"ac\"")) {
        ac_state_t target;
        if (xSemaphoreTake(s_ac_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            memcpy(&target, &s_ac_state, sizeof(target));
            xSemaphoreGive(s_ac_mutex);
        } else {
            memset(&target, 0, sizeof(target));
            target.target_temp = 26.0f;
        }

        char *pp = strstr(plain, "\"power\":");
        if (pp) {
            char *true_p  = strstr(pp, "true");
            char *false_p = strstr(pp, "false");
            if (true_p && true_p < pp + 20) target.power = 1;
            else if (false_p && false_p < pp + 20) target.power = 0;
        }

        char *tp = strstr(plain, "\"temp\":");
        if (tp) target.target_temp = (float)atof(tp + 7);

        char *mp = strstr(plain, "\"mode\":\"");
        if (mp) {
            mp += 8;
            if      (strncmp(mp, "cool", 4) == 0) target.mode = 0;
            else if (strncmp(mp, "heat", 4) == 0) target.mode = 1;
            else if (strncmp(mp, "fan",  3) == 0) target.mode = 2;
            else if (strncmp(mp, "dry",  3) == 0) target.mode = 3;
        }

        char *fp = strstr(plain, "\"fan\":\"");
        if (fp) {
            fp += 6;
            if      (strncmp(fp, "auto", 4) == 0) target.fan_speed = 0;
            else if (strncmp(fp, "low",  3) == 0) target.fan_speed = 1;
            else if (strncmp(fp, "mid",  3) == 0) target.fan_speed = 2;
            else if (strncmp(fp, "high", 4) == 0) target.fan_speed = 3;
        }

        char *sp = strstr(plain, "\"swing\":");
        if (sp) {
            char *true_s  = strstr(sp, "true");
            char *false_s = strstr(sp, "false");
            if (true_s && true_s < sp + 20) target.swing = 1;
            else if (false_s && false_s < sp + 20) target.swing = 0;
        }

        int seq = 0;
        char *sq = strstr(plain, "\"seq\":");
        if (sq) seq = atoi(sq + 6);

        ESP_LOGI(TAG_HTTP, "AC→power=%d temp=%.0f mode=%d fan=%d swing=%d",
                 target.power, target.target_temp,
                 target.mode, target.fan_speed, target.swing);

        if (xSemaphoreTake(s_ac_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
            ac_apply_state(&target);
            xSemaphoreGive(s_ac_mutex);
        }

        /* ACK */
        char ack[256];
        snprintf(ack, sizeof(ack),
            "{\"type\":\"ack\",\"cmd\":\"ac\",\"ok\":true,"
            "\"power\":%s,\"temp\":%.0f,\"mode\":\"%s\","
            "\"fan\":\"%s\",\"swing\":%s,\"seq\":%d}",
            target.power ? "true" : "false",
            target.target_temp,
            target.mode == 0 ? "cool" : target.mode == 1 ? "heat" :
            target.mode == 2 ? "fan" : "dry",
            target.fan_speed == 0 ? "auto" : target.fan_speed == 1 ? "low" :
            target.fan_speed == 2 ? "mid" : "high",
            target.swing ? "true" : "false", seq);
        send_http_ack_raw(ack);
    }

    /* ---- 报警解除指令 ---- */
    else if (strstr(plain, "\"cmd\":\"alarm\"") && strstr(plain, "\"action\":\"off\"")) {
        int seq = 0;
        char *sq = strstr(plain, "\"seq\":");
        if (sq) seq = atoi(sq + 6);
        alarm_clear();
        char ack[128];
        snprintf(ack, sizeof(ack),
            "{\"type\":\"ack\",\"cmd\":\"alarm\",\"ok\":true,"
            "\"action\":\"off\",\"msg\":\"alarm cleared\",\"seq\":%d}", seq);
        send_http_ack_raw(ack);
        ESP_LOGI(TAG_HTTP, "报警解除 ACK 已发送");
    }

    /* ---- IR 学习/发送/管理指令 ---- */
    else if (strstr(plain, "\"cmd\":\"ir\"")) {
        char *akp = strstr(plain, "\"action\":\"");
        char *ikp = strstr(plain, "\"index\":");
        int idx = ikp ? atoi(ikp + 8) : -1;
        int seq = 0;
        char *sq = strstr(plain, "\"seq\":");
        if (sq) seq = atoi(sq + 6);

        if (akp) {
            char action[16] = {0};
            strncpy(action, akp + 10, sizeof(action) - 1);
            char *eq = strchr(action, '"');
            if (eq) *eq = '\0';

            /* learn — HTTP 任务中阻塞执行 (不影响 MQTT) */
            if (strcmp(action, "learn") == 0 && idx >= 1 && idx <= 6) {
                ESP_LOGI(TAG_HTTP, "IR learn idx=%d (%s)...", idx, ac_key_names[idx]);
                if (ir_enter_learn((uint8_t)idx) != 0) {
                    char ack[128]; snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                        "\"ok\":false,\"index\":%d,\"msg\":\"enter failed\",\"seq\":%d}", idx, seq);
                    send_http_ack_raw(ack);
                } else {
                    ir_report_t report;
                    int ret = ir_wait_learn_report(&report, 65000);
                    if (ret == 0 && report.flag == IR_REPORT_LEARN_OK && report.status == 0) {
                        char ack[128]; snprintf(ack, sizeof(ack),
                            "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                            "\"ok\":true,\"index\":%d,\"keyName\":\"%s\",\"msg\":\"learned\",\"seq\":%d}",
                            idx, ac_key_names[idx], seq);
                        send_http_ack_raw(ack);
                    } else {
                        ir_exit_learn();
                        char ack[128]; snprintf(ack, sizeof(ack),
                            "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                            "\"ok\":false,\"index\":%d,\"msg\":\"timeout\",\"seq\":%d}", idx, seq);
                        send_http_ack_raw(ack);
                    }
                }
            }
            /* send */
            else if (strcmp(action, "send") == 0 && idx >= 1 && idx <= 6) {
                int ret = ir_send_stored_code((uint8_t)idx);
                char ack[128]; snprintf(ack, sizeof(ack),
                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"send\","
                    "\"ok\":%s,\"index\":%d,\"keyName\":\"%s\",\"seq\":%d}",
                    ret == 0 ? "true" : "false", idx, ac_key_names[idx], seq);
                send_http_ack_raw(ack);
            }
            /* read */
            else if (strcmp(action, "read") == 0 && idx >= 1 && idx <= 6) {
                uint8_t code[512]; uint16_t clen = 0;
                if (ir_read_code((uint8_t)idx, code, sizeof(code), &clen) == 0 && clen > 0) {
                    char hex[128], *hp = hex;
                    for (uint16_t i = 0; i < clen && i < 32; i++)
                        hp += snprintf(hp, 3, "%02X", code[i]);
                    if (clen > 32) { *hp++ = '.'; *hp++ = '.'; *hp = '\0'; }
                    char ack[256]; snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"read\","
                        "\"ok\":true,\"index\":%d,\"len\":%d,\"hex\":\"%s\",\"seq\":%d}",
                        idx, clen, hex, seq);
                    send_http_ack_raw(ack);
                } else {
                    char ack[128]; snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"read\","
                        "\"ok\":false,\"index\":%d,\"msg\":\"empty\",\"seq\":%d}", idx, seq);
                    send_http_ack_raw(ack);
                }
            }
            /* exit / format / reset */
            else if (strcmp(action, "exit") == 0) {
                int ret = ir_exit_learn();
                char ack[128]; snprintf(ack, sizeof(ack),
                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"exit\",\"ok\":%s,\"seq\":%d}",
                    ret == 0 ? "true" : "false", seq);
                send_http_ack_raw(ack);
            }
            else if (strcmp(action, "format") == 0) {
                int ret = ir_format();
                char ack[128]; snprintf(ack, sizeof(ack),
                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"format\",\"ok\":%s,\"seq\":%d}",
                    ret == 0 ? "true" : "false", seq);
                send_http_ack_raw(ack);
            }
            else if (strcmp(action, "reset") == 0) {
                int ret = ir_reset();
                char ack[128]; snprintf(ack, sizeof(ack),
                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"reset\",\"ok\":%s,\"seq\":%d}",
                    ret == 0 ? "true" : "false", seq);
                send_http_ack_raw(ack);
            }
        }
    }
}

/* ======================== HTTP 任务 ======================== */

void http_task(void *pvParameters)
{
    char sensor_url[256];
    build_sensor_url(sensor_url, sizeof(sensor_url));
    ESP_LOGI(TAG_HTTP, "HTTP task start → %s", sensor_url);

    /* Boot 通知: HTTP POST 加密 boot JSON */
    {
        char boot[128];
        int blen = snprintf(boot, sizeof(boot),
            "{\"type\":\"boot\",\"deviceId\":\"%s\","
            "\"epoch\":0,\"keySource\":\"static\","
            "\"crypto\":\"%s\",\"transport\":\"http\","
            "\"devType\":\"ac\"}",
            DEVICE_ID(), crypto_get_mode() ? "sm4" : "aes");
        uint8_t biv[AES_IV_LEN], bct[256], btg[AES_TAG_LEN];
        size_t bcl = 0;
        esp_fill_random(biv, sizeof(biv));
        if (crypto_aes_encrypt((uint8_t *)boot, blen,
                               biv, sizeof(biv), bct, &bcl,
                               btg, sizeof(btg))) {
            uint8_t bpkt[400];
            memcpy(bpkt, biv, AES_IV_LEN);
            memcpy(bpkt + AES_IV_LEN, btg, AES_TAG_LEN);
            memcpy(bpkt + AES_IV_LEN + AES_TAG_LEN, bct, bcl);
            int bpkt_len = AES_IV_LEN + AES_TAG_LEN + (int)bcl;
            char *b64 = malloc((bpkt_len + 2) / 3 * 4 + 4);
            if (b64) {
                base64_encode(bpkt, bpkt_len, b64, (bpkt_len + 2) / 3 * 4 + 4);
                char *body = malloc(strlen(b64) + 256);
                if (body) {
                    snprintf(body, strlen(b64) + 256,
                        "{\"deviceId\":\"%s\",\"topic\":\"esp32/ac\","
                        "\"payloadBase64\":\"%s\",\"crypto\":\"%s\"}",
                        DEVICE_ID(), b64, crypto_get_mode() ? "sm4" : "aes");
                    esp_http_client_config_t bcfg = {
                        .url = sensor_url, .timeout_ms = 3000,
                        .cert_pem = s_mqtt_ca_cert,
                    };
                    esp_http_client_handle_t bcli = esp_http_client_init(&bcfg);
                    esp_http_client_set_method(bcli, HTTP_METHOD_POST);
                    esp_http_client_set_header(bcli, "Content-Type", "application/json");
                    esp_http_client_set_post_field(bcli, body, strlen(body));
                    esp_http_client_perform(bcli);
                    esp_http_client_cleanup(bcli);
                    free(body);
                }
                free(b64);
            }
        }
        ESP_LOGI(TAG_HTTP, "Boot sent: epoch=0 keySource=static devType=ac");
    }
    int poll_seq = 0;

    while (1) {
        /* 传感器读取 — 两种模式都执行 */
        alarm_read();

        /* 检测报警状态变化, 有变化时发送报警事件 */
        if (alarm_check_and_send()) {
            alarm_data_t alm;
            if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
                memcpy(&alm, &s_alarm_data, sizeof(alm));
                xSemaphoreGive(s_alarm_mutex);
            } else {
                memset(&alm, 0, sizeof(alm));
            }
            char alarm_json[256];
            int alen = snprintf(alarm_json, sizeof(alarm_json),
                "{\"type\":\"alarm\",\"dev\":\"%s\","
                "\"smoke\":{\"alarm\":%s,\"raw\":%d,\"voltage\":%.2f},"
                "\"water\":{\"alarm\":%s,\"raw\":%d,\"voltage\":%.2f}}",
                DEVICE_ID(),
                alm.smoke_alarm ? "true" : "false", alm.smoke_raw, alm.smoke_voltage,
                alm.water_alarm ? "true" : "false", alm.water_raw, alm.water_voltage);
            send_http_ack_raw(alarm_json);
            ESP_LOGW(TAG_HTTP, "报警事件已发送: smoke=%d water=%d",
                     alm.smoke_alarm, alm.water_alarm);
        }

        if (g_proto_mode == PROTO_MODE_MQTT_ONLY) {
            vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
            continue;
        }

        /* ---- 读 AC 状态 ---- */
        ac_state_t cur;
        if (xSemaphoreTake(s_ac_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            memcpy(&cur, &s_ac_state, sizeof(cur));
            xSemaphoreGive(s_ac_mutex);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* ---- 读取报警数据 ---- */
        alarm_data_t alm;
        if (xSemaphoreTake(s_alarm_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            memcpy(&alm, &s_alarm_data, sizeof(alm));
            xSemaphoreGive(s_alarm_mutex);
        } else {
            memset(&alm, 0, sizeof(alm));
        }

        /* ---- 加密 AC + 报警 JSON ---- */
        char json_buf[400];
        int json_len = snprintf(json_buf, sizeof(json_buf),
            "{\"proto\":\"http\",\"dev\":\"%s\","
            "\"power\":%s,\"temp\":%.0f,\"mode\":\"%s\","
            "\"fan\":\"%s\",\"swing\":%s,"
            "\"smoke\":{\"raw\":%d,\"voltage\":%.2f,\"alarm\":%s},"
            "\"water\":{\"raw\":%d,\"voltage\":%.2f,\"alarm\":%s}}",
            DEVICE_ID(),
            cur.power ? "true" : "false",
            cur.target_temp,
            cur.mode == 0 ? "cool" : cur.mode == 1 ? "heat" :
            cur.mode == 2 ? "fan" : "dry",
            cur.fan_speed == 0 ? "auto" : cur.fan_speed == 1 ? "low" :
            cur.fan_speed == 2 ? "mid" : "high",
            cur.swing ? "true" : "false",
            alm.smoke_raw, alm.smoke_voltage,
            alm.smoke_alarm ? "true" : "false",
            alm.water_raw, alm.water_voltage,
            alm.water_alarm ? "true" : "false");

        uint8_t iv[AES_IV_LEN], ct[256], tag[AES_TAG_LEN];
        size_t ct_len = 0;
        esp_fill_random(iv, sizeof(iv));
        if (!crypto_aes_encrypt((uint8_t *)json_buf, json_len, iv, sizeof(iv),
                                ct, &ct_len, tag, sizeof(tag))) {
            vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
            continue;
        }
        uint8_t enc_pkt[300];
        memcpy(enc_pkt, iv, AES_IV_LEN);
        memcpy(enc_pkt + AES_IV_LEN, tag, AES_TAG_LEN);
        memcpy(enc_pkt + AES_IV_LEN + AES_TAG_LEN, ct, ct_len);
        int enc_len = AES_IV_LEN + AES_TAG_LEN + (int)ct_len;

        char b64[512];
        base64_encode(enc_pkt, enc_len, b64, sizeof(b64));

        char post_body[768];
        int body_len = snprintf(post_body, sizeof(post_body),
            "{\"deviceId\":\"%s\",\"topic\":\"%s\",\"payloadBase64\":\"%s\",\"crypto\":\"%s\"}",
            DEVICE_ID(), MQTT_TOPIC_PUB, b64, crypto_get_mode() ? "sm4" : "aes");

        /* ---- HTTP POST 上报 ---- */
        esp_http_client_config_t cfg = {
            .url = sensor_url, .timeout_ms = 5000,
            .cert_pem = s_mqtt_ca_cert,
        };
        esp_http_client_handle_t cli = esp_http_client_init(&cfg);
        esp_http_client_set_method(cli, HTTP_METHOD_POST);
        esp_http_client_set_header(cli, "Content-Type", "application/json");
        esp_http_client_set_post_field(cli, post_body, body_len);
        esp_err_t err = esp_http_client_perform(cli);
        if (err == ESP_OK)
            ESP_LOGI(TAG_HTTP, "POST OK (%d)", esp_http_client_get_status_code(cli));
        else
            ESP_LOGW(TAG_HTTP, "POST fail %d", err);
        esp_http_client_cleanup(cli);

        /* ---- HTTP GET 轮询命令 ---- */
        poll_seq++;
        char poll_url[256];
        snprintf(poll_url, sizeof(poll_url),
                 "%s/api/http/command?deviceId=%s",
                 g_pairing_config.http_url, DEVICE_ID());
        esp_http_client_config_t gcfg = {
            .url = poll_url,
            .timeout_ms = 3000,
            .cert_pem = s_mqtt_ca_cert,
        };
        esp_http_client_handle_t gcli = esp_http_client_init(&gcfg);
        esp_http_client_set_method(gcli, HTTP_METHOD_GET);
        esp_err_t gerr = esp_http_client_open(gcli, 0);
        if (gerr == ESP_OK) {
            int rlen = esp_http_client_fetch_headers(gcli);
            if (rlen < 0) rlen = 4096;
            uint8_t *rbuf = malloc(rlen + 1);
            int actual = 0;
            if (rbuf) {
                actual = esp_http_client_read(gcli, (char *)rbuf, rlen);
                if (actual < 0) actual = 0;
                rbuf[actual] = '\0';
            }
            ESP_LOGI(TAG_HTTP, "Poll#%d %dB", poll_seq, actual);

            if (rbuf && actual > 30 && rbuf[0] == '{') {
                char *b64s = strstr((char *)rbuf, "\"payloadBase64\":\"");
                if (b64s) {
                    b64s += 17;
                    char *b64e = strchr(b64s, '"');
                    if (b64e) {
                        *b64e = '\0';
                        int b64len = strlen(b64s);
                        uint8_t *dec = malloc(b64len);
                        int dlen = base64_decode(b64s, b64len, dec, b64len);
                        ESP_LOGI(TAG_HTTP, "b64len=%d dec=%d ct=%d",
                                 b64len, dlen, dlen-28);
                        /* 打印完整64字节hex供对齐 */
                        printf("  DEC: "); for(int i=0;i<dlen&&i<80;i++) printf("%02X",dec[i]); printf("\n");
                        if (dlen >= 29) {
                            const uint8_t *ivp = dec, *tgp = dec + AES_IV_LEN;
                            const uint8_t *ctp = dec + AES_IV_LEN + AES_TAG_LEN;
                            size_t clen = dlen - AES_IV_LEN - AES_TAG_LEN;
                            uint8_t plain[256]; size_t plen = 0;
                            bool ok = crypto_decrypt_fallback(ctp, clen, ivp, AES_IV_LEN,
                                                               tgp, AES_TAG_LEN, plain, &plen);
                            if (ok) plen = clen;
                            if (ok) {
                                plain[plen] = '\0';
                                ESP_LOGI(TAG_HTTP, "解密OK: %s", plain);
                                process_cmd((char *)plain);
                            }
                            if (!ok) {
                                ESP_LOGW(TAG_HTTP, "解密FAIL clen=%d dlen=%d", clen, dlen);
                            }
                        }
                        free(dec);
                    }
                }
            }
            if (rbuf) free(rbuf);
        } else {
            ESP_LOGW(TAG_HTTP, "Poll open fail %d", gerr);
        }
        esp_http_client_close(gcli);
        esp_http_client_cleanup(gcli);

        vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
    }
}
#endif /* PROTO_ENABLE_HTTP */

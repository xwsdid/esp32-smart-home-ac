/**
 * @file  http_app.c
 * @brief HTTP 数据上报 + 命令轮询
 */
#include "http_app.h"
#include <string.h>
#include <stdlib.h>

#if PROTO_ENABLE_HTTP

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
    int j = 0;
    for (int i = 0; i < slen; i += 4) {
        int v[4] = {-1,-1,-1,-1};
        for (int k = 0; k < 4 && i+k < slen; k++) {
            char c = src[i+k];
            if (c == '=') break;
            char *p = strchr(b64_tbl, c);
            if (p) v[k] = (int)(p - b64_tbl);
        }
        if (v[0] >= 0) {
            uint32_t t = ((uint32_t)v[0] << 18) | ((v[1] >= 0 ? (uint32_t)v[1] : 0) << 12);
            if (v[1] >= 0) t |= ((v[2] >= 0 ? (uint32_t)v[2] : 0) << 6);
            if (v[2] >= 0) t |= (uint32_t)(v[3] >= 0 ? v[3] : 0);
            if (j < dlen) dst[j++] = (uint8_t)(t >> 16);
            if (v[1] >= 0 && j < dlen) dst[j++] = (uint8_t)(t >> 8);
            if (v[2] >= 0 && j < dlen) dst[j++] = (uint8_t)t;
        }
    }
    return j;
}

static void process_cmd(const char *plain) {
    ESP_LOGI(TAG_HTTP, "HTTP解密成功 [%s]: %s",
             crypto_get_mode()?"SM4":"AES", plain);
    if (strstr(plain, "\"cmd\":\"proto\"")) {
        if (strstr(plain, "\"val\":\"http\"")) g_proto_mode = PROTO_MODE_HTTP_ONLY;
        else g_proto_mode = PROTO_MODE_MQTT_ONLY;
        ESP_LOGI(TAG_HTTP, "proto→%s", g_proto_mode==PROTO_MODE_MQTT_ONLY?"MQTT":"HTTP");
    }
    else if (strstr(plain, "\"cmd\":\"crypto\"")) {
        bool sm4 = strstr(plain, "\"val\":\"sm4\"") != NULL;
        if (sm4 || strstr(plain, "\"val\":\"aes\"")) {
            crypto_set_mode(sm4);
            ESP_LOGI(TAG_HTTP, "crypto→%s", sm4?"SM4":"AES");
        }
    }
    else if (strstr(plain, "\"cmd\":\"led\"")) {
        int v = -1, pr = 10, lm = 5000, sq = 0;
        char *vp = strstr(plain, "\"val\":"); if(vp)v=atoi(vp+6);
        char *pp = strstr(plain, "\"priority\":"); if(pp)pr=atoi(pp+11);
        char *lp = strstr(plain, "\"lockMs\":"); if(lp)lm=atoi(lp+9);
        char *sp = strstr(plain, "\"seq\":"); if(sp)sq=atoi(sp+6);
        if (v==0||v==1) {
            gpio_set_level(LED_GPIO, v?LED_ON_LEVEL:(1-LED_ON_LEVEL));
            ESP_LOGI(TAG_HTTP, "LED→%s pr=%d", v?"ON":"OFF", pr);
            if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                s_sys_data.led_cmd=v; s_sys_data.led_on=v;
                strncpy(s_sys_data.led_lock.owner, "dayu", 15);
                s_sys_data.led_lock.priority=pr;
                s_sys_data.led_lock.lock_until_ms=xTaskGetTickCount()+pdMS_TO_TICKS((uint32_t)lm);
                s_sys_data.led_lock.last_seq=sq;
                xSemaphoreGive(s_sys_mutex);
            }
        }
    }
    else if (strstr(plain, "\"cmd\":\"door\"")) {
        int v = -1, sq = 0;
        char *vp = strstr(plain, "\"val\":"); if(vp)v=atoi(vp+6);
        char *sp = strstr(plain, "\"seq\":"); if(sp)sq=atoi(sp+6);
        if (v==0||v==1) {
            ESP_LOGI(TAG_HTTP, "Door→%s", v?"OPEN":"CLOSE");
            if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                s_sys_data.door_open=v; s_sys_data.door_locked=(uint8_t)(v?0:1);
                s_sys_data.door_lock.last_seq=sq;
                xSemaphoreGive(s_sys_mutex);
            }
        }
    }
}

void http_task(void *pvParameters)
{
    ESP_LOGI(TAG_HTTP, "HTTP task start → %s", HTTP_TARGET_URL);
    int poll_seq = 0;

    while (1) {
        if (g_proto_mode == PROTO_MODE_MQTT_ONLY) {
            vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
            continue;
        }

        /* ---- 读传感器 ---- */
        float temperature, humidity, light_lux;
        uint8_t pir;
        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(200)) == pdTRUE) {
            temperature = s_sys_data.temperature;
            humidity    = s_sys_data.humidity;
            light_lux   = s_sys_data.light_lux;
            pir         = s_sys_data.pir_detected;
            xSemaphoreGive(s_sys_mutex);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* ---- 加密传感器 JSON ---- */
        char json_buf[256];
        int json_len = snprintf(json_buf, sizeof(json_buf),
            "{\"proto\":\"http\",\"dev\":\"%s\",\"temp\":%.1f,\"hum\":%.1f,\"lux\":%.1f,\"pir\":%d}",
            DEVICE_ID, temperature, humidity, light_lux, pir);
        uint8_t iv[AES_IV_LEN], ct[256], tag[AES_TAG_LEN];
        size_t ct_len = 0;
        esp_fill_random(iv, sizeof(iv));
        if (!crypto_aes_encrypt((uint8_t *)json_buf, json_len, iv, sizeof(iv),
                                ct, &ct_len, tag, sizeof(tag))) {
            vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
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
            DEVICE_ID, MQTT_TOPIC_PUB, b64, crypto_get_mode() ? "sm4" : "aes");

        /* ---- HTTP POST 上报 ---- */
        esp_http_client_config_t cfg = {
            .url = HTTP_TARGET_URL, .timeout_ms = 5000,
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
        esp_http_client_config_t gcfg = {
            .url = "https://192.168.3.5:3444/api/http/command?deviceId=" DEVICE_ID,
            .timeout_ms = 3000,
            .cert_pem = s_mqtt_ca_cert,
        };
        esp_http_client_handle_t gcli = esp_http_client_init(&gcfg);
        esp_http_client_set_method(gcli, HTTP_METHOD_GET);
        esp_err_t gerr = esp_http_client_open(gcli, 0);
        if (gerr == ESP_OK) {
            int rlen = esp_http_client_fetch_headers(gcli);
            int status = esp_http_client_get_status_code(gcli);
            if (rlen < 0) rlen = 4096;
            uint8_t *rbuf = malloc(rlen + 1);
            int actual = 0;
            if (rbuf) {
                actual = esp_http_client_read(gcli, (char *)rbuf, rlen);
                if (actual < 0) actual = 0;
                rbuf[actual] = '\0';
            }
            ESP_LOGI(TAG_HTTP, "Poll#%d %dB status=%d", poll_seq, actual, status);

            if (rbuf && actual > 30 && rbuf[0] == '{') {
                /* 解析 JSON: 取 payloadBase64 */
                char *b64s = strstr((char *)rbuf, "\"payloadBase64\":\"");
                if (b64s) {
                    b64s += 17;
                    char *b64e = strchr(b64s, '"');
                    if (b64e) {
                        *b64e = '\0';
                        int b64len = strlen(b64s);
                        uint8_t *dec = malloc(b64len);
                        int dlen = base64_decode(b64s, b64len, dec, b64len);
                        ESP_LOGI(TAG_HTTP, "base64(%d)→%dB hex=%02X%02X%02X%02X...",
                                 b64len, dlen, dec[0],dec[1],dec[2],dec[3]);
                        if (dlen >= 29) {
                            /* [IV(12)][TAG(16)][CT] 解密 */
                            const uint8_t *ivp = dec, *tgp = dec + AES_IV_LEN;
                            const uint8_t *ctp = dec + AES_IV_LEN + AES_TAG_LEN;
                            size_t clen = dlen - AES_IV_LEN - AES_TAG_LEN;
                            uint8_t plain[256]; size_t plen = 0;
                            /* 解密: 当前算法 → 静态SM4兜底 */
                            extern bool sm4_gcm_decrypt(const uint8_t*,const uint8_t*,size_t,const uint8_t*,const uint8_t*,uint8_t*);
                            bool ok = crypto_aes_decrypt(ctp, clen, ivp, AES_IV_LEN,
                                                          tgp, AES_TAG_LEN, plain, &plen);
                            if (!ok) {
                                ok = sm4_gcm_decrypt(CRYPTO_SM4_KEY, ctp, clen, ivp, tgp, plain);
                                if (ok) ESP_LOGW(TAG_HTTP, "静态SM4兜底成功");
                            }
                            if (ok) plen = clen;
                            if (ok) {
                                plain[plen] = '\0';
                                ESP_LOGI(TAG_HTTP, "解密OK: %s", plain);
                                process_cmd((char *)plain);
                            }
                            if (!ok) {
                                ESP_LOGW(TAG_HTTP, "解密FAIL clen=%d dlen=%d", clen, dlen);
                                /* 打印完整密文hex, 方便和大禹对齐 */
                                printf("  FAIL pkt[%d]: ", dlen);
                                for(int i=0;i<dlen&&i<64;i++)printf("%02X",dec[i]);
                                printf("\n");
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

        vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
    }
}
#endif /* PROTO_ENABLE_HTTP */

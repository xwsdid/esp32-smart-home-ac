/**
 * @file  mqtt_app.c
 * @brief MQTT 通信任务 — AC 状态上报 + 指令解析 + 密钥协商
 */
#include "mqtt_app.h"

/* 前置声明 (定义在 main.c) */
extern void ac_apply_state(const ac_state_t *target);

/* ======================== IR 学习状态 (MQTT task 中非阻塞执行) ======================== */
static int g_learn_pending = -1;   /* -1=无, 1~6=待学习索引 */
static bool g_learn_all = false;   /* true=learn-all 批量模式, 自动续学下一个 */
static int g_learn_seq = 0;        /* 待回复的 seq */

/* ======================== 加密 ACK 快捷发布 ======================== */
static void mqtt_publish_encrypted(const char *json, int json_len, int qos)
{
    uint8_t aiv[AES_IV_LEN], act[400], atg[AES_TAG_LEN];
    size_t acl = 0;
    esp_fill_random(aiv, sizeof(aiv));
    if (crypto_aes_encrypt((uint8_t *)json, json_len, aiv, sizeof(aiv),
                           act, &acl, atg, sizeof(atg))) {
        uint8_t apkt[512];
        memcpy(apkt, aiv, AES_IV_LEN);
        memcpy(apkt + AES_IV_LEN, atg, AES_TAG_LEN);
        memcpy(apkt + AES_IV_LEN + AES_TAG_LEN, act, acl);
        esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
            (char *)apkt, AES_IV_LEN + AES_TAG_LEN + (int)acl, qos, 0);
    }
}

/* ======================== MQTT 事件回调 ======================== */

static bool mqtt_connected = false;

void mqtt_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
        mqtt_connected = true;
        ESP_LOGI(TAG_MQTT, "已连接到 Broker (%s)",
                 MQTT_USE_TLS() ? "TLS 加密" : "明文");
        /* 订阅指令 topic (大禹下发通用指令 + AC指令) */
        esp_mqtt_client_subscribe(s_mqtt_client, MQTT_TOPIC_SUB, 0);
        ESP_LOGI(TAG_MQTT, "已订阅: %s", MQTT_TOPIC_SUB);
        esp_mqtt_client_subscribe(s_mqtt_client, MQTT_TOPIC_PUB, 0);
        ESP_LOGI(TAG_MQTT, "已订阅: %s", MQTT_TOPIC_PUB);

        /* Boot 通知 */
        {
            static bool boot_sent = false;
            if (!boot_sent) {
                boot_sent = true;
                char boot[128];
                int blen = snprintf(boot, sizeof(boot),
                    "{\"type\":\"boot\",\"deviceId\":\"%s\","
                    "\"epoch\":0,\"keySource\":\"static\","
                    "\"crypto\":\"%s\",\"transport\":\"mqtt\","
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
                    esp_mqtt_client_publish(s_mqtt_client, "esp32/ac",
                        (char *)bpkt,
                        AES_IV_LEN + AES_TAG_LEN + (int)bcl, 1, 0);
                    ESP_LOGI(TAG_MQTT, "Boot sent: epoch=0 keySource=static devType=ac");
                }
            }
        }

#if KEY_EXCHANGE_ENABLE
        /* 订阅 + 发布密钥协商 topic */
        {
            char key_topic[64];
            snprintf(key_topic, sizeof(key_topic), "%s/%s",
                     KEY_MQTT_TOPIC_PREFIX, DEVICE_ID());
            esp_mqtt_client_subscribe(s_mqtt_client, key_topic, 0);
            ESP_LOGI(TAG_MQTT, "已订阅密钥协商 topic: %s", key_topic);

            uint8_t pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  pubkey_len = 0;
            if (key_layer_get_pubkey(pubkey, &pubkey_len)) {
                esp_mqtt_client_publish(s_mqtt_client, key_topic,
                                        (char *)pubkey, pubkey_len, 0, 0);
                ESP_LOGI(TAG_KEY, "已发布本机 ECDH 公钥 (%d 字节)", pubkey_len);
            }
        }
#endif
        break;

    case MQTT_EVENT_DISCONNECTED:
        mqtt_connected = false;
        ESP_LOGW(TAG_MQTT, "与 Broker 断开连接, 将自动重连");
        break;

    case MQTT_EVENT_DATA:
    {
#if KEY_EXCHANGE_ENABLE
        /* ---- 密钥协商 topic ---- */
        {
            char key_topic[64];
            snprintf(key_topic, sizeof(key_topic), "%s/%s",
                     KEY_MQTT_TOPIC_PREFIX, DEVICE_ID());
            size_t kt_len = strlen(key_topic);
        if (ev->topic_len == kt_len &&
            memcmp(ev->topic, key_topic, kt_len) == 0) {

            static uint8_t last_peer_key[KEY_PUBKEY_MAX_LEN];
            static size_t  last_peer_len = 0;
            uint8_t our_pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  our_len = 0;
            if (key_layer_get_pubkey(our_pubkey, &our_len) &&
                ev->data_len == (int)our_len &&
                memcmp(ev->data, our_pubkey, our_len) == 0) {
                ESP_LOGD(TAG_KEY, "跳过自己的公钥");
                break;
            }
            if (ev->data_len == (int)last_peer_len &&
                memcmp(ev->data, last_peer_key, last_peer_len) == 0) {
                ESP_LOGD(TAG_KEY, "跳过重复的大禹公钥");
                break;
            }

            ESP_LOGI(TAG_KEY, "收到大禹公钥 (%d 字节), 开始协商...", ev->data_len);
            printf("  ESP32 公钥: ");
            for(int i=0;i<(int)our_len;i++)printf("%02X",our_pubkey[i]);
            printf("\n  大禹公钥: ");
            for(int i=0;i<ev->data_len;i++)printf("%02X",ev->data[i]);
            printf("\n");

            if (key_layer_negotiate((const uint8_t *)ev->data, ev->data_len)) {
                memcpy(last_peer_key, ev->data, ev->data_len);
                last_peer_len = ev->data_len;
                const key_material_t *keys = key_layer_get_keys();
                if (keys) {
                    int ep = key_layer_get_epoch();
                    ESP_LOGI(TAG_KEY, "密钥协商成功! epoch=%d", ep);

                    char kack[128];
                    int klen = snprintf(kack, sizeof(kack),
                        "{\"type\":\"ack\",\"cmd\":\"key\",\"ok\":true,"
                        "\"deviceId\":\"%s\",\"epoch\":%d,"
                        "\"keySource\":\"dynamic\","
                        "\"crypto\":\"%s\",\"transport\":\"mqtt\"}",
                        DEVICE_ID(), ep,
                        crypto_get_mode() ? "sm4" : "aes");
                    uint8_t kiv[AES_IV_LEN], kct[256], ktg[AES_TAG_LEN];
                    size_t kcl = 0;
                    esp_fill_random(kiv, sizeof(kiv));
                    if (crypto_aes_encrypt((uint8_t *)kack, klen, kiv, sizeof(kiv),
                                           kct, &kcl, ktg, sizeof(ktg))) {
                        uint8_t kpkt[400];
                        memcpy(kpkt, kiv, AES_IV_LEN);
                        memcpy(kpkt + AES_IV_LEN, ktg, AES_TAG_LEN);
                        memcpy(kpkt + AES_IV_LEN + AES_TAG_LEN, kct, kcl);
                        esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                            (char *)kpkt, AES_IV_LEN + AES_TAG_LEN + (int)kcl, 1, 0);
                        ESP_LOGI(TAG_KEY, "Key ACK epoch=%d 已发送", ep);
                    }
                }
            } else {
                ESP_LOGW(TAG_KEY, "密钥协商失败, 等待下次尝试");
            }
            break;
        }
        } /* end key_topic scope */
#endif

        /* ---- 接收大禹发来的指令 (HTTP模式跳过) ---- */
        if (g_proto_mode == PROTO_MODE_HTTP_ONLY) {
            break;
        }
        ESP_LOGI(TAG_MQTT, "收到大禹消息 topic=%.*s, %d 字节",
                 ev->topic_len, ev->topic, ev->data_len);

#if CRYPTO_ENABLE
        if (ev->data_len >= AES_IV_LEN + AES_TAG_LEN + 1) {
            const uint8_t *rx_iv      = (const uint8_t *)ev->data;
            const uint8_t *rx_tag     = (const uint8_t *)ev->data + AES_IV_LEN;
            const uint8_t *rx_cipher  = (const uint8_t *)ev->data + AES_IV_LEN + AES_TAG_LEN;
            size_t rx_cipher_len      = ev->data_len - AES_IV_LEN - AES_TAG_LEN;

            uint8_t rx_plain[256];
            size_t rx_plain_len = 0;

            if (crypto_decrypt_fallback(rx_cipher, rx_cipher_len,
                                         rx_iv, AES_IV_LEN,
                                         rx_tag, AES_TAG_LEN,
                                         rx_plain, &rx_plain_len)) {
                rx_plain[rx_plain_len] = '\0';
                ESP_LOGI(TAG_MQTT, "解密成功! 明文: %s", rx_plain);
                ESP_LOGI(TAG_MQTT, "[CMD] crypto=%s epoch=%d keySource=%s",
                         crypto_get_mode() ? "SM4" : "AES",
                         key_layer_get_epoch(),
                         key_layer_get_epoch() > 0 ? "dynamic" : "static");

                /* 过滤自己的回显: ACK / Boot / Key ACK (订阅esp32/ac后会收到) */
                if (strstr((char *)rx_plain, "\"type\":\"ack\"") != NULL ||
                    strstr((char *)rx_plain, "\"type\":\"boot\"") != NULL) {
                    ESP_LOGD(TAG_MQTT, "跳过自己的消息(type=ack/boot), 防ACK循环");
                    break;
                }

                /* ======== 密钥重发公钥 ======== */
                if (strstr((char *)rx_plain, "\"cmd\":\"key\"") &&
                    strstr((char *)rx_plain, "\"action\":\"pub\"")) {
                    ESP_LOGI(TAG_KEY, "收到 key/pub 请求, 重新发布公钥");
                    uint8_t pubkey[KEY_PUBKEY_MAX_LEN];
                    size_t  pubkey_len = 0;
                    if (key_layer_get_pubkey(pubkey, &pubkey_len)) {
                        char key_topic[64];
                        snprintf(key_topic, sizeof(key_topic), "%s/%s",
                                 KEY_MQTT_TOPIC_PREFIX, DEVICE_ID());
                        esp_mqtt_client_publish(s_mqtt_client, key_topic,
                            (char *)pubkey, pubkey_len, 1, 0);
                        ESP_LOGI(TAG_KEY, "已重新发布公钥 (%d 字节)", pubkey_len);
                        char kack[128]; int sq = 0;
                        char *sp = strstr((char *)rx_plain, "\"seq\":");
                        if (sp) sq = atoi(sp + 6);
                        int klen = snprintf(kack, sizeof(kack),
                            "{\"type\":\"ack\",\"cmd\":\"key\",\"ok\":true,"
                            "\"action\":\"pub\",\"deviceId\":\"%s\",\"seq\":%d}",
                            DEVICE_ID(), sq);
                        uint8_t kiv[AES_IV_LEN], kct[256], ktg[AES_TAG_LEN];
                        size_t kcl = 0;
                        esp_fill_random(kiv, sizeof(kiv));
                        if (crypto_aes_encrypt((uint8_t *)kack, klen,
                                               kiv, sizeof(kiv),
                                               kct, &kcl, ktg, sizeof(ktg))) {
                            uint8_t kpkt[400];
                            memcpy(kpkt, kiv, AES_IV_LEN);
                            memcpy(kpkt + AES_IV_LEN, ktg, AES_TAG_LEN);
                            memcpy(kpkt + AES_IV_LEN + AES_TAG_LEN, kct, kcl);
                            esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                                (char *)kpkt, AES_IV_LEN+AES_TAG_LEN+(int)kcl, 1, 0);
                        }
                    }
                }

                /* ======== 协议切换 ======== */
                if (strstr((char *)rx_plain, "\"cmd\":\"proto\"")) {
                    if (strstr((char *)rx_plain, "\"val\":\"http\""))
                        g_proto_mode = PROTO_MODE_HTTP_ONLY;
                    else
                        g_proto_mode = PROTO_MODE_MQTT_ONLY;
                    const char *pn = (g_proto_mode==PROTO_MODE_MQTT_ONLY)?"mqtt":"http";
                    ESP_LOGI(TAG_MQTT, "协议切换: %s", pn);

                    char ack[128];
                    int alen = snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"proto\",\"val\":\"%s\",\"ok\":true}", pn);
                    uint8_t aiv[AES_IV_LEN], act[256], atg[AES_TAG_LEN];
                    size_t acl = 0;
                    esp_fill_random(aiv, sizeof(aiv));
                    if (crypto_aes_encrypt((uint8_t *)ack, alen, aiv, sizeof(aiv),
                                           act, &acl, atg, sizeof(atg))) {
                        uint8_t apkt[400];
                        memcpy(apkt, aiv, AES_IV_LEN);
                        memcpy(apkt + AES_IV_LEN, atg, AES_TAG_LEN);
                        memcpy(apkt + AES_IV_LEN + AES_TAG_LEN, act, acl);
                        esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                            (char *)apkt, AES_IV_LEN + AES_TAG_LEN + (int)acl, 1, 0);
                        ESP_LOGI(TAG_MQTT, "Proto ACK: %s", pn);
                    }
                }

                /* ======== 加密算法切换 ======== */
                if (strstr((char *)rx_plain, "\"cmd\":\"crypto\"")) {
                    bool switch_to_sm4 = (strstr((char *)rx_plain, "\"val\":\"sm4\"") != NULL);
                    bool switch_to_aes = (strstr((char *)rx_plain, "\"val\":\"aes\"") != NULL);
                    if (switch_to_sm4 || switch_to_aes) {
                        bool new_mode = switch_to_sm4;
                        crypto_set_mode(new_mode);
                        ESP_LOGI(TAG_MQTT, "算法已切换为: %s",
                                 new_mode ? "SM4" : "AES");

                        char ack[128];
                        int ack_len = snprintf(ack, sizeof(ack),
                            "{\"type\":\"ack\",\"msg\":\"switched to %s\"}",
                            new_mode ? "SM4" : "AES");
                        uint8_t ack_iv[AES_IV_LEN], ack_ct[256], ack_tag[AES_TAG_LEN];
                        size_t ack_ct_len = 0;
                        esp_fill_random(ack_iv, sizeof(ack_iv));
                        if (crypto_aes_encrypt((uint8_t *)ack, ack_len,
                                               ack_iv, sizeof(ack_iv),
                                               ack_ct, &ack_ct_len,
                                               ack_tag, sizeof(ack_tag))) {
                            uint8_t ack_pkt[300];
                            memcpy(ack_pkt, ack_iv, AES_IV_LEN);
                            memcpy(ack_pkt + AES_IV_LEN, ack_tag, AES_TAG_LEN);
                            memcpy(ack_pkt + AES_IV_LEN + AES_TAG_LEN,
                                   ack_ct, ack_ct_len);
                            esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                                (char *)ack_pkt,
                                AES_IV_LEN + AES_TAG_LEN + ack_ct_len, 1, 0);
                            ESP_LOGI(TAG_MQTT, "已回复切换确认 [%s]", new_mode ? "SM4" : "AES");
                        }
                    }
                }

                /* ======== AC 控制指令 ======== */
                else if (strstr((char *)rx_plain, "\"cmd\":\"ac\"")) {
                    ac_state_t target;
                    memcpy(&target, &s_ac_state, sizeof(target)); /* 默认继承当前状态 */

                    /* 解析字段 */
                    char *pp = strstr((char *)rx_plain, "\"power\":");
                    if (pp) target.power = (strstr(pp, "true") > pp && strstr(pp, "true") < pp + 20) ? 1 : 0;
                    /* 更稳健的 power 解析 */
                    {
                        char *true_p  = pp ? strstr(pp, "true")  : NULL;
                        char *false_p = pp ? strstr(pp, "false") : NULL;
                        if (true_p && true_p < pp + 20) target.power = 1;
                        else if (false_p && false_p < pp + 20) target.power = 0;
                    }

                    char *tp = strstr((char *)rx_plain, "\"temp\":");
                    if (tp) target.target_temp = (float)atof(tp + 7);

                    char *mp = strstr((char *)rx_plain, "\"mode\":\"");
                    if (mp) {
                        mp += 8;
                        if      (strncmp(mp, "cool", 4) == 0) target.mode = 0;
                        else if (strncmp(mp, "heat", 4) == 0) target.mode = 1;
                        else if (strncmp(mp, "fan",  3) == 0) target.mode = 2;
                        else if (strncmp(mp, "dry",  3) == 0) target.mode = 3;
                    }

                    char *fp = strstr((char *)rx_plain, "\"fan\":\"");
                    if (fp) {
                        fp += 6;
                        if      (strncmp(fp, "auto", 4) == 0) target.fan_speed = 0;
                        else if (strncmp(fp, "low",  3) == 0) target.fan_speed = 1;
                        else if (strncmp(fp, "mid",  3) == 0) target.fan_speed = 2;
                        else if (strncmp(fp, "high", 4) == 0) target.fan_speed = 3;
                    }

                    char *sp = strstr((char *)rx_plain, "\"swing\":");
                    if (sp) {
                        char *true_s  = strstr(sp, "true");
                        char *false_s = strstr(sp, "false");
                        if (true_s && true_s < sp + 20) target.swing = 1;
                        else if (false_s && false_s < sp + 20) target.swing = 0;
                    }

                    int seq = 0;
                    char *sq = strstr((char *)rx_plain, "\"seq\":");
                    if (sq) seq = atoi(sq + 6);

                    ESP_LOGI(TAG_MQTT, "AC 指令: power=%d temp=%.0f mode=%d fan=%d swing=%d",
                             target.power, target.target_temp,
                             target.mode, target.fan_speed, target.swing);

                    /* 应用状态 → 发送红外码 */
                    if (xSemaphoreTake(s_ac_mutex, pdMS_TO_TICKS(500)) == pdTRUE) {
                        ac_apply_state(&target);
                        xSemaphoreGive(s_ac_mutex);
                    }

                    /* 发送 ACK */
                    char ack[256];
                    int ack_len = snprintf(ack, sizeof(ack),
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
                    uint8_t ack_iv[AES_IV_LEN], ack_ct[300], ack_tag[AES_TAG_LEN];
                    size_t ack_ct_len = 0;
                    esp_fill_random(ack_iv, sizeof(ack_iv));
                    if (crypto_aes_encrypt((uint8_t *)ack, ack_len,
                                           ack_iv, sizeof(ack_iv),
                                           ack_ct, &ack_ct_len,
                                           ack_tag, sizeof(ack_tag))) {
                        uint8_t ack_pkt[400];
                        memcpy(ack_pkt, ack_iv, AES_IV_LEN);
                        memcpy(ack_pkt + AES_IV_LEN, ack_tag, AES_TAG_LEN);
                        memcpy(ack_pkt + AES_IV_LEN + AES_TAG_LEN, ack_ct, ack_ct_len);
                        esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                            (char *)ack_pkt, AES_IV_LEN + AES_TAG_LEN + ack_ct_len, 1, 0);
                        ESP_LOGI(TAG_MQTT, "AC ACK 已发送: ok=true seq=%d", seq);
                    }
                }

                /* ======== 报警解除指令 ======== */
                else if (strstr((char *)rx_plain, "\"cmd\":\"alarm\"")) {
                    int seq = 0;
                    char *sq = strstr((char *)rx_plain, "\"seq\":");
                    if (sq) seq = atoi(sq + 6);

                    alarm_clear();
                    char ack[128];
                    int alen = snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"alarm\",\"ok\":true,"
                        "\"action\":\"off\",\"msg\":\"alarm cleared\",\"seq\":%d}", seq);
                    mqtt_publish_encrypted(ack, alen, 1);
                    ESP_LOGI(TAG_MQTT, "报警解除 ACK 已发送");
                }

                /* ======== IR 学习/发送/管理指令 ======== */
                else if (strstr((char *)rx_plain, "\"cmd\":\"ir\"")) {
                    char *akp = strstr((char *)rx_plain, "\"action\":\"");
                    char *ikp = strstr((char *)rx_plain, "\"index\":");
                    int idx = ikp ? atoi(ikp + 8) : -1;
                    int seq = 0;
                    char *sq = strstr((char *)rx_plain, "\"seq\":");
                    if (sq) seq = atoi(sq + 6);

                    if (akp) {
                        char action[16] = {0};
                        strncpy(action, akp + 10, sizeof(action) - 1);
                        char *eq = strchr(action, '"');
                        if (eq) *eq = '\0';

                        /* ---- learn: 标记待学习 (mqtt_task 主循环中非阻塞执行) ---- */
                        if (strcmp(action, "learn") == 0 && idx >= 1 && idx <= 6) {
                            if (g_learn_pending >= 0) {
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                                    "\"ok\":false,\"msg\":\"busy\",\"seq\":%d}", seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                            } else {
                                g_learn_pending = idx;
                                g_learn_all = false;
                                g_learn_seq = seq;
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                                    "\"ok\":true,\"index\":%d,\"msg\":\"learning, 60s timeout\","
                                    "\"keyName\":\"%s\",\"seq\":%d}",
                                    idx, ac_key_names[idx], seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                                ESP_LOGI(TAG_MQTT, "IR learn idx=%d (%s) 已入队", idx, ac_key_names[idx]);
                            }
                        }
                        /* ---- learn-all: 批量入队 ---- */
                        else if (strcmp(action, "learn-all") == 0) {
                            if (g_learn_pending >= 0) {
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn-all\","
                                    "\"ok\":false,\"msg\":\"busy\",\"seq\":%d}", seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                            } else {
                                g_learn_pending = 1;
                                g_learn_all = true;
                                g_learn_seq = seq;
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn-all\","
                                    "\"ok\":true,\"msg\":\"learning 1~6, ~6min\",\"seq\":%d}", seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                                ESP_LOGI(TAG_MQTT, "IR learn-all 已入队");
                            }
                        }
                        /* ---- exit: 退出学习模式 ---- */
                        else if (strcmp(action, "exit") == 0) {
                            g_learn_pending = -1;
                            g_learn_all = false;
                            if (ir_exit_learn() == 0) {
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"exit\","
                                    "\"ok\":true,\"seq\":%d}", seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                            } else {
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"exit\","
                                    "\"ok\":false,\"msg\":\"not in learn mode\",\"seq\":%d}", seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                            }
                        }
                        /* ---- send: 发送已学编码 ---- */
                        else if (strcmp(action, "send") == 0 && idx >= 1 && idx <= 6) {
                            int ret = ir_send_stored_code((uint8_t)idx);
                            char ack[128];
                            int alen = snprintf(ack, sizeof(ack),
                                "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"send\","
                                "\"ok\":%s,\"index\":%d,\"keyName\":\"%s\",\"seq\":%d}",
                                ret == 0 ? "true" : "false", idx, ac_key_names[idx], seq);
                            mqtt_publish_encrypted(ack, alen, 1);
                            ESP_LOGI(TAG_MQTT, "IR send idx=%d (%s) %s", idx, ac_key_names[idx],
                                     ret == 0 ? "OK" : "FAIL");
                        }
                        /* ---- read: 读取已学编码 (返回hex摘要) ---- */
                        else if (strcmp(action, "read") == 0 && idx >= 1 && idx <= 6) {
                            uint8_t code[512];
                            uint16_t clen = 0;
                            if (ir_read_code((uint8_t)idx, code, sizeof(code), &clen) == 0 && clen > 0) {
                                char hex[128], *hp = hex;
                                for (uint16_t i = 0; i < clen && i < 32; i++)
                                    hp += snprintf(hp, 3, "%02X", code[i]);
                                if (clen > 32) { *hp++ = '.'; *hp++ = '.'; *hp = '\0'; }
                                else *hp = '\0';
                                char ack[256];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"read\","
                                    "\"ok\":true,\"index\":%d,\"len\":%d,\"hex\":\"%s\",\"seq\":%d}",
                                    idx, clen, hex, seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                                ESP_LOGI(TAG_MQTT, "IR read idx=%d len=%d", idx, clen);
                            } else {
                                char ack[128];
                                int alen = snprintf(ack, sizeof(ack),
                                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"read\","
                                    "\"ok\":false,\"index\":%d,\"msg\":\"empty\",\"seq\":%d}",
                                    idx, seq);
                                mqtt_publish_encrypted(ack, alen, 1);
                            }
                        }
                        /* ---- format: 清除所有编码 ---- */
                        else if (strcmp(action, "format") == 0) {
                            int ret = ir_format();
                            char ack[128];
                            int alen = snprintf(ack, sizeof(ack),
                                "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"format\","
                                "\"ok\":%s,\"seq\":%d}",
                                ret == 0 ? "true" : "false", seq);
                            mqtt_publish_encrypted(ack, alen, 1);
                        }
                        /* ---- reset: 复位模块 ---- */
                        else if (strcmp(action, "reset") == 0) {
                            int ret = ir_reset();
                            char ack[128];
                            int alen = snprintf(ack, sizeof(ack),
                                "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"reset\","
                                "\"ok\":%s,\"seq\":%d}",
                                ret == 0 ? "true" : "false", seq);
                            mqtt_publish_encrypted(ack, alen, 1);
                        }
                        else {
                            char ack[128];
                            int alen = snprintf(ack, sizeof(ack),
                                "{\"type\":\"ack\",\"cmd\":\"ir\",\"ok\":false,"
                                "\"msg\":\"unknown action\",\"seq\":%d}", seq);
                            mqtt_publish_encrypted(ack, alen, 1);
                        }
                    }
                }
            } else {
                ESP_LOGW(TAG_MQTT, "解密失败! 数据长度=%d", ev->data_len);
            }
        } else {
            ESP_LOGW(TAG_MQTT, "数据太短无法解密: %d 字节 (需>=%d)",
                     ev->data_len, AES_IV_LEN + AES_TAG_LEN + 1);
        }
#else
        ESP_LOGI(TAG_MQTT, "收到: %.*s", ev->data_len, ev->data);
#endif
        break;
    }

    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG_MQTT, "MQTT 错误");
        break;

    default:
        break;
    }
}

/* ======================== MQTT 任务 ======================== */

void mqtt_task(void *pvParameters)
{
    ESP_LOGI(TAG_MQTT, "MQTT 任务已启动");

    const char *broker_uri = g_pairing_config.broker_url;

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = broker_uri,
        .session.keepalive = 30,
        .broker.verification.certificate =
            MQTT_USE_TLS() ? s_mqtt_ca_cert : NULL,
    };

    s_mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    if (s_mqtt_client == NULL) {
        ESP_LOGE(TAG_MQTT, "MQTT 客户端初始化失败");
        vTaskDelete(NULL);
        return;
    }

    esp_mqtt_client_register_event(s_mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    esp_mqtt_client_start(s_mqtt_client);

    TickType_t last_rotate_tick = xTaskGetTickCount();
    bool mqtt_idle = false;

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
            mqtt_publish_encrypted(alarm_json, alen, 1);
            ESP_LOGW(TAG_MQTT, "报警事件已发送: smoke=%d water=%d",
                     alm.smoke_alarm, alm.water_alarm);
        }

        /* HTTP 模式: 断开 MQTT, 休眠等待切回 */
        if (g_proto_mode == PROTO_MODE_HTTP_ONLY) {
            if (!mqtt_idle) {
                ESP_LOGI(TAG_MQTT, "HTTP模式, MQTT 暂停");
                mqtt_idle = true;
            }
            vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
            continue;
        }
        if (mqtt_idle) {
            ESP_LOGI(TAG_MQTT, "MQTT模式, 恢复连接");
            mqtt_idle = false;
            esp_mqtt_client_reconnect(s_mqtt_client);
        }

#if KEY_EXCHANGE_ENABLE
        /* 定时密钥轮换 (30分钟, learn-all期间跳过防中断) */
        if (g_learn_pending < 0 &&
            xTaskGetTickCount() - last_rotate_tick >=
            pdMS_TO_TICKS(KEY_ROTATE_INTERVAL_SEC * 1000)) {
            ESP_LOGI(TAG_KEY, "密钥轮换: 开始重新协商...");
            uint8_t new_pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  new_len = 0;
            if (key_layer_rotate(new_pubkey, &new_len)) {
                char key_topic[64];
                snprintf(key_topic, sizeof(key_topic), "%s/%s",
                         KEY_MQTT_TOPIC_PREFIX, DEVICE_ID());
                esp_mqtt_client_publish(s_mqtt_client, key_topic,
                                        (char *)new_pubkey, new_len, 0, 0);
                ESP_LOGI(TAG_KEY, "密钥轮换: 新公钥已发布 (%d 字节)", new_len);
            }
            last_rotate_tick = xTaskGetTickCount();
        }
#endif

        /* ---- IR 学习状态机 (非阻塞, learn / learn-all) ---- */
        if (g_learn_pending >= 1 && g_learn_pending <= 6) {
            int idx = g_learn_pending;
            ESP_LOGI(TAG_MQTT, "开始 IR learn idx=%d (%s)...", idx, ac_key_names[idx]);

            /* 进入学习模式 */
            if (ir_enter_learn((uint8_t)idx) != 0) {
                ESP_LOGE(TAG_MQTT, "IR enter learn failed idx=%d", idx);
                char ack[128];
                int alen = snprintf(ack, sizeof(ack),
                    "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                    "\"ok\":false,\"index\":%d,\"msg\":\"enter learn failed\",\"seq\":%d}",
                    idx, g_learn_seq);
                mqtt_publish_encrypted(ack, alen, 1);
                g_learn_pending = -1;
            } else {
                /* 等待学习结果 (阻塞, 最多 65 秒) */
                ir_report_t report;
                int ret = ir_wait_learn_report(&report, 65000);

                if (ret == 0 && report.flag == IR_REPORT_LEARN_OK && report.status == 0) {
                    ESP_LOGI(TAG_MQTT, "IR learn idx=%d (%s) SUCCESS", idx, ac_key_names[idx]);
                    char ack[128];
                    int alen = snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                        "\"ok\":true,\"index\":%d,\"keyName\":\"%s\","
                        "\"msg\":\"learned\",\"seq\":%d}",
                        idx, ac_key_names[idx], g_learn_seq);
                    mqtt_publish_encrypted(ack, alen, 1);
                } else {
                    ir_exit_learn();
                    ESP_LOGW(TAG_MQTT, "IR learn idx=%d TIMEOUT/FAIL", idx);
                    char ack[128];
                    int alen = snprintf(ack, sizeof(ack),
                        "{\"type\":\"ack\",\"cmd\":\"ir\",\"action\":\"learn\","
                        "\"ok\":false,\"index\":%d,\"keyName\":\"%s\","
                        "\"msg\":\"timeout\",\"seq\":%d}",
                        idx, ac_key_names[idx], g_learn_seq);
                    mqtt_publish_encrypted(ack, alen, 1);
                }

                /* learn-all 模式: 等3秒再续学下一个 */
                if (g_learn_all && g_learn_pending >= 0 && g_learn_pending < 6) {
                    ESP_LOGI(TAG_MQTT, "3秒后开始下一个按键...");
                    vTaskDelay(pdMS_TO_TICKS(3000));
                    g_learn_pending++;
                } else {
                    if (g_learn_all && g_learn_pending >= 6) {
                        ESP_LOGI(TAG_MQTT, "IR learn-all 全部完成 (0~6)");
                    }
                    g_learn_pending = -1;
                    g_learn_all = false;
                }
            }
        }

        /* ---- 读取 AC 状态 ---- */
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

        /* ---- 构造 AC + 报警 JSON ---- */
        char json_buf[512];
        int json_len = snprintf(json_buf, sizeof(json_buf),
            "{\"proto\":\"mqtt\",\"dev\":\"%s\","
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

        int publish_len = 0;
        uint8_t publish_buf[300];

#if CRYPTO_ENABLE
        uint8_t iv[AES_IV_LEN];
        esp_fill_random(iv, sizeof(iv));
        uint8_t ciphertext[256];
        size_t cipher_len = 0;
        uint8_t auth_tag[AES_TAG_LEN];

        if (crypto_aes_encrypt((uint8_t *)json_buf, json_len,
                               iv, sizeof(iv),
                               ciphertext, &cipher_len,
                               auth_tag, sizeof(auth_tag))) {
            memcpy(publish_buf,                    iv,         AES_IV_LEN);
            memcpy(publish_buf + AES_IV_LEN,       auth_tag,   AES_TAG_LEN);
            memcpy(publish_buf + AES_IV_LEN + AES_TAG_LEN, ciphertext, cipher_len);
            publish_len = AES_IV_LEN + AES_TAG_LEN + cipher_len;
        } else {
            ESP_LOGW(TAG_MQTT, "加密失败, 跳过本次上报");
            vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
            continue;
        }
#else
        memcpy(publish_buf, json_buf, json_len);
        publish_len = json_len;
#endif

        if (s_mqtt_client != NULL && g_proto_mode != PROTO_MODE_HTTP_ONLY &&
            mqtt_connected) {
            int ret = esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                                              (char *)publish_buf, publish_len,
                                              0, 0);  /* QoS 0 */
            if (ret < 0) {
                ESP_LOGW(TAG_MQTT, "MQTT 发布失败: %d", ret);
            } else {
                ESP_LOGI(TAG_MQTT, "MQTT 已发布 [%s%s]: %d 字节",
                         MQTT_USE_TLS() ? "TLS+" : "",
                         CRYPTO_ENABLE ? (crypto_get_mode() ? "SM4" : "AES") : "明文",
                         publish_len);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(TASK_LOOP_INTERVAL_MS));
    }
}

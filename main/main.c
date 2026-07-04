/**
 * @file  main.c
 * @brief ESP32 主程序 — 初始化 + 任务创建
 */
#include "main_config.h"
#include "sensors.h"
#include "wifi_app.h"
#include "mqtt_app.h"
#include "http_app.h"
#include "actuator.h"


/* ===== 全局变量定义 (extern 声明在 main_config.h) ===== */
SemaphoreHandle_t s_sys_mutex = NULL;
system_data_t s_sys_data = {0};
i2c_master_bus_handle_t s_i2c_bus = NULL;
i2c_master_dev_handle_t s_gy30_dev = NULL;
esp_mqtt_client_handle_t s_mqtt_client = NULL;
char s_broker_ip[32] = "192.168.3.5";
int s_broker_port = 1883;
int g_proto_mode = PROTO_MODE_MQTT_ONLY;  /* 默认仅MQTT */

/* ======================== 调试串口输出 ======================== */

static void dbg_uart_init(void)
{
    uart_config_t uart_config = {
        .baud_rate  = DBG_UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
    };
    uart_param_config(DBG_UART_PORT, &uart_config);
    uart_driver_install(DBG_UART_PORT, 256, 0, 0, NULL, 0);
    ESP_LOGI("SYS", "UART%d OK", DBG_UART_PORT);
}

void dbg_uart_printf(const char *fmt, ...)
{
#if DEBUG_SENSOR_UART
    char buf[128];
    va_list args;
    va_start(args, fmt);
    int len = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    if (len > 0) {
        uart_write_bytes(DBG_UART_PORT, buf, len);
    }
#endif
}

/* ======================== 系统初始化汇总 ======================== */

static void system_init(void)
{
    /* 硬件外设 */
    pir_gpio_init();
    gy30_i2c_init();
    led_gpio_init();
    sht31_uart_init();

    /* 互斥锁 */
    s_sys_mutex = xSemaphoreCreateMutex();

    ESP_LOGI("SYS", "========== ESP32 启动 ==========");
}

/* ======================== 主函数 ======================== */

void app_main(void)
{
    /* 0. 串口 */
    dbg_uart_init();

    /* 1. 硬件初始化 */
    system_init();

    /* 2. WiFi */
    ESP_LOGI("SYS", "--- WiFi ---");
    wifi_init_sta();

    /* 3. 安全 */
#if KEY_EXCHANGE_ENABLE
    ESP_LOGI("SYS", "--- 安全 ---");
    if (key_layer_init()) {
        ESP_LOGI("SYS", "ECDH+HKDF OK");
    } else {
        ESP_LOGW("SYS", "ECDH+HKDF FAIL");
    }
#endif

    /* 4. 任务 */
    ESP_LOGI("SYS", "--- 任务 ---");
    ESP_LOGI("SYS", "加密:%s TLS:%s MQTT:%s HTTP:%s",
             CRYPTO_ENABLE ? (crypto_get_mode() ? "SM4" : "AES") : "OFF",
             MQTT_USE_TLS ? "ON" : "OFF",
             PROTO_ENABLE_MQTT ? "ON" : "OFF",
             PROTO_ENABLE_HTTP ? "ON" : "OFF");

    xTaskCreate(sensor_task,    "sensor",    SENSOR_TASK_STACK_SIZE,
                NULL, SENSOR_TASK_PRIORITY, NULL);
    xTaskCreate(actuator_task,  "actuator",  ACTUATOR_TASK_STACK_SIZE,
                NULL, ACTUATOR_TASK_PRIORITY, NULL);
    xTaskCreate(mqtt_task,      "mqtt",      MQTT_TASK_STACK_SIZE,
                NULL, MQTT_TASK_PRIORITY, NULL);
#if PROTO_ENABLE_HTTP
    xTaskCreate(http_task,      "http",      HTTP_TASK_STACK_SIZE,
                NULL, HTTP_TASK_PRIORITY, NULL);
#endif

    /* ---- SM4自测: 小包(29B)加解密 ---- */
    {
        extern void sm4_gcm_encrypt(const uint8_t*,const uint8_t*,size_t,const uint8_t*,uint8_t*,uint8_t*);
        extern bool sm4_gcm_decrypt(const uint8_t*,const uint8_t*,size_t,const uint8_t*,const uint8_t*,uint8_t*);
        const char *test = "{\"cmd\":\"crypto\",\"val\":\"aes\"}"; // 29B
        uint8_t tkey[16] = {0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
                             0xFE,0xDC,0xBA,0x98,0x76,0x54,0x32,0x10};
        uint8_t tiv[12]; for(int i=0;i<12;i++)tiv[i]=i;
        uint8_t tct[64], ttag[16], tpt[64];
        sm4_gcm_encrypt(tkey, (uint8_t*)test, strlen(test), tiv, tct, ttag);
        bool tok = sm4_gcm_decrypt(tkey, tct, strlen(test), tiv, ttag, tpt);
        ESP_LOGI("SYS", "SM4 29B自测: %s", tok?"PASS":"FAIL");
        if (tok) { tpt[strlen(test)]=0; ESP_LOGI("SYS", "  明文: %s", tpt); }
    }

    ESP_LOGI("SYS", "========== 启动完成 ==========");
}

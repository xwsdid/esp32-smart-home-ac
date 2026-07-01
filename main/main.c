#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_err.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "driver/i2c_master.h"
#include "esp_wifi.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "nvs_flash.h"
#include "mqtt_client.h"
#include "esp_http_client.h"
#include "crypto_layer.h"
#include "key_layer.h"
#include "esp_random.h"

/* ======================== WiFi 配置 ======================== */
#define WIFI_SSID           "HUAWEI-1GRK2Z"
#define WIFI_PASS           "a9123456"
#define WIFI_MAX_RETRY      5

/* MQTT Broker — beacon 自动发现优先, 下面为 fallback */
static char  s_broker_ip[32] = "192.168.3.5";   /* 大禹 Broker IP */
static int   s_broker_port    __attribute__((unused)) = 1883;
#define MQTT_BROKER_IP      s_broker_ip           /* 指向动态变量 */
#define MQTT_BROKER_PORT    s_broker_port

/* 传输层加密: 公共 Broker 没有证书, 先用明文验证, 拿到大禹证书后切 TLS */
#define MQTT_USE_TLS        1   /* 大禹 TLS 已配置 */
#define MQTT_BROKER_PORT_TLS 8883

#define MQTT_TOPIC_PUB      "esp32/sensor"       /* TODO: 上报传感器数据 topic */
#define MQTT_TOPIC_SUB      "dayu/cmd"           /* TODO: 订阅指令 topic */

/* ======================== 多协议支持 ======================== */
#define DEVICE_ID           "esp32"              /* 设备标识, 大禹靠它识别 */
#define PROTO_ENABLE_MQTT   1                    /* MQTT 协议 */
#define PROTO_ENABLE_HTTP   0                    /* HTTP 协议 (测试连通时关闭) */
#define PROTO_ENABLE_COAP   0                    /* CoAP 协议(预留) */

/* 密钥协商开关: 0=关闭(测试连通), 1=启用(ECDH+HKDF动态密钥) */
#define KEY_EXCHANGE_ENABLE 1

/* HTTP 配置 (拿到大禹地址后填入) */
#define HTTP_TARGET_URL     "http://192.168.3.7:8080/api/sensor"

/* 数据层加密开关: 0=明文JSON, 1=AES-256-GCM加密 */
#define CRYPTO_ENABLE       1

/* 大禹 Broker CA 证书 */
static const char s_mqtt_ca_cert[] =
    "-----BEGIN CERTIFICATE-----\n"
    "MIID6TCCAtGgAwIBAgIUBYWSCdPlmmPfr7XmfOH0eET797MwDQYJKoZIhvcNAQEL\n"
    "BQAwfDELMAkGA1UEBhMCQ04xDjAMBgNVBAgMBUxvY2FsMQ4wDAYDVQQHDAVMb2Nh\n"
    "bDEWMBQGA1UECgwNTXkgU21hcnQgSG9tZTEWMBQGA1UECwwNTG9jYWwgTVFUVCBD\n"
    "QTEdMBsGA1UEAwwUTXlTbWFydEhvbWUgTG9jYWwgQ0EwHhcNMjYwNjI4MDQzMDQ1\n"
    "WhcNMzYwNjI1MDQzMDQ1WjB8MQswCQYDVQQGEwJDTjEOMAwGA1UECAwFTG9jYWwx\n"
    "DjAMBgNVBAcMBUxvY2FsMRYwFAYDVQQKDA1NeSBTbWFydCBIb21lMRYwFAYDVQQL\n"
    "DA1Mb2NhbCBNUVRUIENBMR0wGwYDVQQDDBRNeVNtYXJ0SG9tZSBMb2NhbCBDQTCC\n"
    "ASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALkrYrYaxMr1VSu3InLBVNxQ\n"
    "mpdSClL1vWziCiofTrt3iLFx+rXHscBi9FgwQxxOZ4j8paHsPW4bM8cAHnAdajHp\n"
    "BMNxAwTQ8O3BbOgg0Oabo3LoQW2Nb0Nl36Yz6ZlkkhlTbmedUWks+d/MJ6zw/KaC\n"
    "El1jSX6Icjqow0F6cIvEd1o4ubIC/1iykKrTQr/q+wb+fjT5FRTIktA9YIO0kvxe\n"
    "QQZ+cs3Kawo6cb5owoxYyVtDyzZWCu9ZotoogZbdF6RIOwnbJMQY9MvpJ9qIjXjM\n"
    "puCNrURm+GHcK/C92qWpb3Kvpaj4kMLdnr1DvrMI24uZxG7ie+W9oL8seyLj11UC\n"
    "AwEAAaNjMGEwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMCAQYwHQYDVR0O\n"
    "BBYEFHnBXb67+wWRwhw62+4UDPnHKY/sMB8GA1UdIwQYMBaAFHnBXb67+wWRwhw6\n"
    "2+4UDPnHKY/sMA0GCSqGSIb3DQEBCwUAA4IBAQCPxRRdUn9op87iZ7Qdknj881Lf\n"
    "KOFpNjRkWkhlliUA3addkdHvzaKIRltIGPT/KR5S/g6jlLcUjyZvhiXXCzpi9+gl\n"
    "moWjjwUpDWApLy4WOkBs1gzcevZVzJls4fJ/fuiCZT1VeWk4DgzoGE5KnkDmwNwO\n"
    "d0yTcn6H3VmmmgSDqPm8XihQwpV2pZI1v4xSnWABR0ApG5435abrkRm7J2zDRiy+\n"
    "PRSvPo3NeG/+lwgfWQbNALacROlq8ykqHX9jdAgXrco3CSXand5nNDM0ExrLEuhz\n"
    "m2Ar+heto6sMG5FPgmhGm5kyspxxyNLSxCuHOSQDx80i8czfaVZEk4DfqFDv\n"
    "-----END CERTIFICATE-----\n";

/* ======================== 调试控制位 ======================== */
#define DEBUG_SENSOR_UART   1    /* 传感器串口输出 (1=开启, 0=关闭) */
#define SHT31_DEBUG_LOG     0    /* SHT31 解析调试日志 (1=开启, 0=关闭) */

/* ======================== 硬件引脚配置 ======================== */

/* PIR SR602 人体红外传感器引脚 (数字量) */
#define PIR_SENSOR_GPIO       GPIO_NUM_13     /* PIR 信号输入引脚 */

/* GY-30 BH1750 光照传感器 I2C 引脚 */
#define GY30_I2C_SDA_PIN      GPIO_NUM_12    /* I2C SDA */
#define GY30_I2C_SCL_PIN      GPIO_NUM_11    /* I2C SCL */
#define GY30_I2C_FREQ_HZ      100000         /* I2C 时钟频率 100kHz */
#define GY30_SENSOR_ADDR      0x23           /* BH1750 I2C 地址 */

/* SHT31 温湿度传感器 UART 引脚 */
#define SHT31_UART_PORT       UART_NUM_1     /* UART1 */
#define SHT31_UART_RX_PIN     GPIO_NUM_4     /* UART RX (接收 SHT31 上报数据) */
#define SHT31_UART_TX_PIN     GPIO_NUM_5     /* UART TX */
#define SHT31_UART_BAUD_RATE  9600           /* SHT31 串口波特率 */

/* LED 控制引脚 */
#define LED_GPIO              GPIO_NUM_21     /* LED 引脚 */
#define LED_ON_LEVEL          1              /* LED 点亮电平: 1=高电平, 0=低电平 */

/* 光照度阈值: 低于此值且有人时点亮 LED */
#define LIGHT_THRESHOLD_LUX   200.0f

/* 调试串口输出配置 (使用板载烧录串口 UART0) */
#define DBG_UART_PORT         UART_NUM_0     /* UART0=板载烧录串口 */
#define DBG_UART_BAUD_RATE    115200         /* 波特率 */

/* ======================== 任务配置 ======================== */
#define SENSOR_TASK_STACK_SIZE    4096
#define SENSOR_TASK_PRIORITY      5
#define ACTUATOR_TASK_STACK_SIZE  2048
#define ACTUATOR_TASK_PRIORITY    4
#define MQTT_TASK_STACK_SIZE      6144
#define MQTT_TASK_PRIORITY        4
#if PROTO_ENABLE_HTTP
#define HTTP_TASK_STACK_SIZE      6144
#define HTTP_TASK_PRIORITY        3
#endif
#define SENSOR_READ_INTERVAL_MS   1000        /* 传感器读取间隔 (ms) */

static const char *TAG_SR602    = "SR602";
static const char *TAG_GY30     = "GY30";
static const char *TAG_SHT31    __attribute__((unused)) = "SHT31";
static const char *TAG_ACTUATOR = "ACTUATOR";
static const char *TAG_WIFI     = "WIFI";
static const char *TAG_MQTT     = "MQTT";
#if PROTO_ENABLE_HTTP
static const char *TAG_HTTP     = "HTTP";
#endif
static const char *TAG_KEY      = "KEY";


/* MQTT 客户端句柄 */
static esp_mqtt_client_handle_t s_mqtt_client = NULL;

/* ======================== 系统统一数据结构 ======================== */

/**
 * @brief LED 控制锁 (大禹远程控制时锁定, 禁止本地自动逻辑覆盖)
 */
typedef struct {
    char     owner[16];       /* 锁持有者: "dayu" 或 "" (无锁) */
    int      priority;        /* 优先级, 越高越优先 */
    uint32_t lock_until_ms;   /* 锁过期时间 (FreeRTOS tick, ms) */
    int      last_seq;        /* 最后一次指令序号 */
} led_lock_t;

/**
 * @brief 系统传感器/执行器数据 (所有任务共享)
 */
typedef struct {
    uint8_t  pir_detected;       /* 1=检测到人, 0=无人 */
    float    light_lux;          /* 光照度 (lux) */
    float    temperature;        /* 温度 (°C) */
    float    humidity;           /* 湿度 (%RH) */
    uint8_t  led_cmd;            /* LED 控制指令: 1=应点亮, 0=应熄灭 */
    uint8_t  led_on;             /* LED 实际状态: 1=亮, 0=灭 */
    led_lock_t led_lock;         /* 控制锁 */
    uint32_t timestamp;          /* 最近一次更新时间 (tick) */
} system_data_t;

/* 全局系统数据 & 互斥锁 */
static system_data_t s_sys_data = {0};
static SemaphoreHandle_t s_sys_mutex = NULL;

/* I2C 句柄 */
static i2c_master_bus_handle_t s_i2c_bus = NULL;
static i2c_master_dev_handle_t s_gy30_dev = NULL;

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

static void dbg_uart_printf(const char *fmt, ...)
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

/* ======================== SR602 PIR 传感器 ======================== */

static void pir_gpio_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << PIR_SENSOR_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
}

static uint8_t pir_read(void)
{
    return (uint8_t)gpio_get_level(PIR_SENSOR_GPIO);
}

/* ======================== GY-30 BH1750 光照传感器 ======================== */

static void gy30_i2c_init(void)
{
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port   = I2C_NUM_0,
        .sda_io_num = GY30_I2C_SDA_PIN,
        .scl_io_num = GY30_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &s_i2c_bus));

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = GY30_SENSOR_ADDR,
        .scl_speed_hz    = GY30_I2C_FREQ_HZ,
    };
    ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c_bus, &dev_cfg, &s_gy30_dev));

    ESP_LOGI(TAG_GY30, "GY30 OK SDA=%d SCL=%d", GY30_I2C_SDA_PIN, GY30_I2C_SCL_PIN);
}

static float gy30_read_lux(void)
{
    uint8_t cmd_power_on = 0x01;
    uint8_t cmd_measure  = 0x10;

    esp_err_t ret = i2c_master_transmit(s_gy30_dev, &cmd_power_on, 1, 100);
    if (ret != ESP_OK) return -1.0f;

    ret = i2c_master_transmit(s_gy30_dev, &cmd_measure, 1, 100);
    if (ret != ESP_OK) return -1.0f;

    vTaskDelay(pdMS_TO_TICKS(200));

    uint8_t data_buf[2] = {0};
    ret = i2c_master_receive(s_gy30_dev, data_buf, 2, 100);
    if (ret != ESP_OK) return -1.0f;

    uint16_t raw = ((uint16_t)data_buf[0] << 8) | data_buf[1];
    return (float)raw / 1.2f;
}

/* ======================== SHT31 温湿度传感器 (UART) ======================== */

/**
 * @brief 初始化 SHT31 UART 并切换为手动模式
 */
static void sht31_uart_init(void)
{
    uart_config_t uart_config = {
        .baud_rate  = SHT31_UART_BAUD_RATE,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
    };
    uart_param_config(SHT31_UART_PORT, &uart_config);
    uart_set_pin(SHT31_UART_PORT, SHT31_UART_TX_PIN, SHT31_UART_RX_PIN,
                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    uart_driver_install(SHT31_UART_PORT, 512, 0, 0, NULL, 0);

    /* 发送 Hand\r\n 切换为手动模式, 停止自动上报 */
    vTaskDelay(pdMS_TO_TICKS(500));  /* 等待模块稳定 */
    const char *cmd_hand = "Hand\r\n";
    uart_write_bytes(SHT31_UART_PORT, cmd_hand, strlen(cmd_hand));
    vTaskDelay(pdMS_TO_TICKS(200));
    /* 清空可能收到的 "OK\r\n" 回复 */
    uint8_t flush_buf[32];
    uart_read_bytes(SHT31_UART_PORT, flush_buf, sizeof(flush_buf), pdMS_TO_TICKS(100));

#if SHT31_DEBUG_LOG
    ESP_LOGI(TAG_SHT31, "UART%d 初始化完成 (RX=GPIO%d, TX=GPIO%d, 波特率=%d, 手动模式)",
             SHT31_UART_PORT, SHT31_UART_RX_PIN, SHT31_UART_TX_PIN, SHT31_UART_BAUD_RATE);
#endif
}

/**
 * @brief 解析 SHT31 ASCII 字符串
 *
 * 模块自动上报格式 (ASCII + \r\n):
 *   R:xxx.xRH yyy.yC\r\n
 *
 * 示例: R:070.0RH 032.4C\r\n
 *   → 湿度 70.0%RH, 温度 32.4°C
 *
 * 字段固定: R后3位整数+1位小数, RH后空格+3位整数+1位小数+C
 *
 * @param[in]  buf         接收到的原始数据
 * @param[in]  len         数据长度
 * @param[out] temperature 解析出的温度 (°C)
 * @param[out] humidity    解析出的湿度 (%RH)
 * @return true 解析成功, false 解析失败
 */
static bool sht31_parse_frame(const uint8_t *buf, uint16_t len,
                               float *temperature, float *humidity)
{
#if SHT31_DEBUG_LOG
    ESP_LOGI(TAG_SHT31, "解析: len=%d, buf[0..17]=%02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X",
             len, buf[0],buf[1],buf[2],buf[3],buf[4],buf[5],buf[6],buf[7],
             buf[8],buf[9],buf[10],buf[11],buf[12],buf[13],buf[14],buf[15],
             len>16?buf[16]:0xFF, len>17?buf[17]:0xFF);
#endif

    /* 在缓冲区中查找 "R:" 起始标志 */
    for (int i = 0; i + 15 <= len; i++) {
        if (buf[i] != 'R' || buf[i + 1] != ':') {
            continue;
        }

#if SHT31_DEBUG_LOG
        ESP_LOGI(TAG_SHT31, "找到R: at %d, 校验: buf[%d]=%02X(R?) buf[%d]=%02X(H?) buf[%d]=%02X(SP?) buf[%d]=%02X(C?)",
                 i, i+7, buf[i+7], i+8, buf[i+8], i+9, buf[i+9], i+15, buf[i+15]);
#endif

        /* 期望格式: R:xxx.xRH yyy.yC\r\n  (共16字节) */
        /* 验证关键位置字符: R在i+7, H在i+8, 空格在i+9, C在i+15 */
        if (buf[i + 7] != 'R' || buf[i + 8] != 'H' ||
            buf[i + 9] != ' ' || buf[i + 15] != 'C') {
#if SHT31_DEBUG_LOG
            ESP_LOGW(TAG_SHT31, "格式校验失败, 跳过");
#endif
            continue;
        }

        /* 提取湿度字符串 (xxx.x), 位置 i+2 ~ i+6 (5字符) */
        char hum_str[6] = {0};
        memcpy(hum_str, &buf[i + 2], 5);
        hum_str[5] = '\0';

        /* 提取温度字符串 (yyy.y), 位置 i+10 ~ i+14 (5字符) */
        char temp_str[6] = {0};
        memcpy(temp_str, &buf[i + 10], 5);
        temp_str[5] = '\0';

        *humidity    = strtof(hum_str,  NULL);
        *temperature = strtof(temp_str, NULL);

#if SHT31_DEBUG_LOG
        ESP_LOGI(TAG_SHT31, "提取: hum_str=%s -> %.1f, temp_str=%s -> %.1f",
                 hum_str, *humidity, temp_str, *temperature);
#endif

        /* 合理性检查 */
#if SHT31_DEBUG_LOG
        if (*temperature >= -40.0f && *temperature <= 80.0f &&
            *humidity >= 0.0f && *humidity <= 100.0f) {
            ESP_LOGI(TAG_SHT31, "解析成功!");
            return true;
        }
        ESP_LOGW(TAG_SHT31, "合理性检查失败: T=%.1f H=%.1f", *temperature, *humidity);
#else
        if (*temperature >= -40.0f && *temperature <= 80.0f &&
            *humidity >= 0.0f && *humidity <= 100.0f) {
            return true;
        }
#endif
    }

#if SHT31_DEBUG_LOG
    ESP_LOGW(TAG_SHT31, "未找到有效帧");
#endif
    return false;
}

/**
 * @brief 轮询读取 SHT31 温湿度
 *
 * 发送 Read\r\n 命令, 等待模块回复 R:xxx.xRH yyy.yC\r\n
 * 轮询间隔与 SENSOR_READ_INTERVAL_MS 一致
 *
 * @param[out] temperature 解析出的温度 (°C)
 * @param[out] humidity    解析出的湿度 (%RH)
 * @return true 读取并解析成功, false 失败
 */
static bool sht31_read(float *temperature, float *humidity)
{
    /* 1. 清空接收缓冲区, 避免残留旧数据 */
    uint8_t flush_buf[64];
    uart_read_bytes(SHT31_UART_PORT, flush_buf, sizeof(flush_buf), pdMS_TO_TICKS(50));

    /* 2. 发送 Read 命令 */
    const char *cmd_read = "Read\r\n";
    uart_write_bytes(SHT31_UART_PORT, cmd_read, strlen(cmd_read));

    /* 3. 等待回复 (最多 500ms) */
    uint8_t rx_buf[64];
    int len = uart_read_bytes(SHT31_UART_PORT, rx_buf, sizeof(rx_buf),
                              pdMS_TO_TICKS(500));
    if (len <= 0) {
#if SHT31_DEBUG_LOG
        ESP_LOGW(TAG_SHT31, "SHT31 无响应");
#endif
        return false;
    }

    /* 打印原始数据便于调试 */
#if SHT31_DEBUG_LOG
    char hex_str[128] = {0};
    for (int i = 0; i < len && i < 32; i++) {
        snprintf(hex_str + i * 3, sizeof(hex_str) - i * 3, "%02X ", rx_buf[i]);
    }
    ESP_LOGI(TAG_SHT31, "收到 %d 字节: [%s]", len, hex_str);
#endif

    /* 4. 解析 ASCII 帧 R:xxx.xRH yyy.yC */
    return sht31_parse_frame(rx_buf, len, temperature, humidity);
}

/* ======================== LED 执行器 ======================== */

static void led_gpio_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LED_GPIO),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_set_level(LED_GPIO, LED_ON_LEVEL ? 0 : 1);
}

/**
 * @brief 执行器控制任务: 有人且照度<阈值时点亮LED
 */
static void actuator_task(void *pvParameters)
{
    ESP_LOGI(TAG_ACTUATOR, "执行器启动 GPIO=%d", LED_GPIO);

    bool led_on = false;

    while (1) {
        uint8_t pir;
        float   lux;

        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            pir = s_sys_data.pir_detected;
            lux = s_sys_data.light_lux;
            xSemaphoreGive(s_sys_mutex);
        } else {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        /* 检查控制锁: 大禹锁有效时, 本地不覆盖 */
        bool locked = false;
        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            if (s_sys_data.led_lock.owner[0] != '\0') {
                int32_t remaining = (int32_t)(s_sys_data.led_lock.lock_until_ms
                    - xTaskGetTickCount());
                if (remaining > 0 && s_sys_data.led_lock.priority >= 10) {
                    locked = true;
                }
            }
            xSemaphoreGive(s_sys_mutex);
        }

        /* 判断: 有人 且 照度 < 阈值 → 点亮LED (控锁跳过) */
        if (locked) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        bool should_on = (pir == 1) && (lux < LIGHT_THRESHOLD_LUX);

        if (should_on != led_on) {
            led_on = should_on;
            gpio_set_level(LED_GPIO, led_on ? LED_ON_LEVEL : (1 - LED_ON_LEVEL));

            /* 更新系统数据中的 LED 状态 */
            if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                s_sys_data.led_cmd = should_on ? 1 : 0;
                s_sys_data.led_on  = led_on ? 1 : 0;
                xSemaphoreGive(s_sys_mutex);
            }

            ESP_LOGI(TAG_ACTUATOR, "LED %s (PIR=%s, 光照=%.1f lux)",
                     led_on ? "点亮 ✓" : "熄灭",
                     pir ? "有人" : "无人", lux);
        }

        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

/* ======================== 传感器采集任务 ======================== */

/**
 * @brief 传感器采集任务 (SR602 PIR + GY-30 光照 + SHT31 温湿度)
 *
 * 所有传感器的读取均在此任务中完成
 */
static void sensor_task(void *pvParameters)
{
    ESP_LOGI(TAG_SR602, "传感器启动 PIR=GPIO%d GY30=SDA%d/SCL%d SHT31=UART%d",
             PIR_SENSOR_GPIO, GY30_I2C_SDA_PIN, GY30_I2C_SCL_PIN, SHT31_UART_PORT);

    while (1) {
        /* ---- 1. 读取 SR602 PIR 状态 ---- */
        uint8_t level = pir_read();
        dbg_uart_printf("[SR602] 数字量: %s\r\n", level ? "有人" : "无人");

        /* ---- 2. 读取 GY-30 光照度 ---- */
        float lux = gy30_read_lux();
        if (lux >= 0.0f) {
            dbg_uart_printf("[GY30] 光照度: %.1f lux\r\n", lux);
        } else {
            ESP_LOGW(TAG_GY30, "GY-30 读取失败");
            lux = 0.0f;
        }

        /* ---- 3. 读取 SHT31 温湿度 (UART 自动上报) ---- */
        float temp = 0.0f, hum = 0.0f;
        if (sht31_read(&temp, &hum)) {
            dbg_uart_printf("[SHT31] 温度: %.1f °C, 湿度: %.1f %%RH\r\n", temp, hum);
#if SHT31_DEBUG_LOG
            ESP_LOGI(TAG_SHT31, "温度=%.1f°C, 湿度=%.1f%%RH", temp, hum);
#endif
        }

        /* ---- 4. 统一更新系统数据 ---- */
        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            s_sys_data.pir_detected = level;
            s_sys_data.light_lux    = lux;
            s_sys_data.temperature  = temp;
            s_sys_data.humidity     = hum;
            s_sys_data.timestamp    = xTaskGetTickCount();
            xSemaphoreGive(s_sys_mutex);
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
    }
}

/* ======================== WiFi STA 初始化 ======================== */

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    static int retry_count = 0;

    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (retry_count < WIFI_MAX_RETRY) {
            esp_wifi_connect();
            retry_count++;
            ESP_LOGW(TAG_WIFI, "重连中... (%d/%d)", retry_count, WIFI_MAX_RETRY);
        } else {
            ESP_LOGE(TAG_WIFI, "WiFi 连接失败, 已达最大重试次数");
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        retry_count = 0;
        ESP_LOGI(TAG_WIFI, "已获取 IP: " IPSTR, IP2STR(&event->ip_info.ip));
    }
}

static void wifi_init_sta(void)
{
    /* 初始化 NVS (WiFi 校准数据存储需要) */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    /* 初始化 TCP/IP 协议栈 */
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    /* 注册事件处理器 */
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                        &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                        &wifi_event_handler, NULL, NULL));

    /* 配置并启动 WiFi */
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_cfg = {
        .sta = {
            .ssid = WIFI_SSID,
            .password = WIFI_PASS,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG_WIFI, "WiFi STA 初始化完成, 正在连接 \"%s\"...", WIFI_SSID);

    /* 等待获取 IP (最多 15 秒) */
    ESP_LOGI(TAG_WIFI, "等待获取 IP...");
    int wait_ticks = 150;
    while (wait_ticks-- > 0) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }

}

/* ======================== MQTT 事件回调 ======================== */

static void mqtt_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t ev = (esp_mqtt_event_handle_t)event_data;

    switch ((esp_mqtt_event_id_t)event_id) {
    case MQTT_EVENT_CONNECTED:
#if MQTT_USE_TLS
        ESP_LOGI(TAG_MQTT, "已连接到 Broker (TLS 加密)");
#else
        ESP_LOGI(TAG_MQTT, "已连接到 Broker (明文)");
#endif
        /* 订阅大禹下发指令的 topic */
        esp_mqtt_client_subscribe(s_mqtt_client, MQTT_TOPIC_SUB, 0);
        ESP_LOGI(TAG_MQTT, "已订阅 topic: %s", MQTT_TOPIC_SUB);

#if KEY_EXCHANGE_ENABLE
        /* 订阅 + 发布密钥协商 topic: key/ecdh/pub/{deviceId} */
        {
            char key_topic[64];
            snprintf(key_topic, sizeof(key_topic), "%s/%s",
                     KEY_MQTT_TOPIC_PREFIX, DEVICE_ID);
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
        ESP_LOGW(TAG_MQTT, "与 Broker 断开连接, 将自动重连");
        break;

    case MQTT_EVENT_DATA:
    {
#if KEY_EXCHANGE_ENABLE
        /* ---- 密钥协商 topic ---- */
        /* 检查是否为密钥协商 topic: key/ecdh/pub/{deviceId} */
        {
            char key_topic[64];
            snprintf(key_topic, sizeof(key_topic), "%s/%s",
                     KEY_MQTT_TOPIC_PREFIX, DEVICE_ID);
            size_t kt_len = strlen(key_topic);
        if (ev->topic_len == kt_len &&
            memcmp(ev->topic, key_topic, kt_len) == 0) {

            /* 过滤自己发出的公钥 (不处理自己的公钥) */
            uint8_t our_pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  our_len = 0;
            if (key_layer_get_pubkey(our_pubkey, &our_len) &&
                ev->data_len == (int)our_len &&
                memcmp(ev->data, our_pubkey, our_len) == 0) {
                /* 自己的公钥, 跳过 */
                ESP_LOGD(TAG_KEY, "跳过自己的公钥");
                break;
            }

            ESP_LOGI(TAG_KEY, "收到大禹公钥 (%d 字节), 开始协商...", ev->data_len);

            /* 打印双方公钥 hex (复用上面已获取的 our_pubkey) */
            printf("  ESP32 公钥: ");
            for(int i=0;i<(int)our_len;i++)printf("%02X",our_pubkey[i]);
            printf("\n  大禹公钥: ");
            for(int i=0;i<ev->data_len;i++)printf("%02X",ev->data[i]);
            printf("\n");

            if (key_layer_negotiate((const uint8_t *)ev->data, ev->data_len)) {
                const key_material_t *keys = key_layer_get_keys();
                if (keys) {
                    ESP_LOGI(TAG_KEY, "密钥协商成功! AES+SM4 密钥已派生并存入 NVS");
                }
            } else {
                ESP_LOGW(TAG_KEY, "密钥协商失败, 等待下次尝试");
            }
            break;
        }
        } /* end key_topic scope */
#endif

        /* ---- 接收大禹发来的数据 ---- */
        ESP_LOGI(TAG_MQTT, "收到大禹消息 topic=%.*s, %d 字节",
                 ev->topic_len, ev->topic, ev->data_len);

#if CRYPTO_ENABLE
        /* 解包: [IV(12B)][AUTH_TAG(16B)][CIPHERTEXT(NB)] */
        if (ev->data_len >= AES_IV_LEN + AES_TAG_LEN + 1) {
            const uint8_t *rx_iv      = (const uint8_t *)ev->data;
            const uint8_t *rx_tag     = (const uint8_t *)ev->data + AES_IV_LEN;
            const uint8_t *rx_cipher  = (const uint8_t *)ev->data + AES_IV_LEN + AES_TAG_LEN;
            size_t rx_cipher_len      = ev->data_len - AES_IV_LEN - AES_TAG_LEN;

            uint8_t rx_plain[256];
            size_t rx_plain_len = 0;

            if (crypto_aes_decrypt(rx_cipher, rx_cipher_len,
                                   rx_iv, AES_IV_LEN,
                                   rx_tag, AES_TAG_LEN,
                                   rx_plain, &rx_plain_len)) {
                rx_plain[rx_plain_len] = '\0';
                ESP_LOGI(TAG_MQTT, "解密成功! 明文: %s", rx_plain);

                /* ---- 解析大禹指令 ---- */

                /* 1. 加密算法切换指令: {"cmd":"crypto","val":"aes"} */
                if (strstr((char *)rx_plain, "\"cmd\":\"crypto\"")) {
                    bool switch_to_sm4 = (strstr((char *)rx_plain, "\"val\":\"sm4\"") != NULL);
                    bool switch_to_aes = (strstr((char *)rx_plain, "\"val\":\"aes\"") != NULL);
                    if (switch_to_sm4 || switch_to_aes) {
                        bool new_mode = switch_to_sm4;
                        crypto_set_mode(new_mode);
                        ESP_LOGI(TAG_MQTT, "算法已切换为: %s",
                                 new_mode ? "SM4" : "AES");

                        /* 用新算法加密回复 */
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
                                                    AES_IV_LEN + AES_TAG_LEN + ack_ct_len,
                                                    1, 0);
                            ESP_LOGI(TAG_MQTT, "已回复切换确认 [%s]", new_mode ? "SM4" : "AES");
                        }
                    }
                }
                /* 2. LED 控制指令 (带控制锁) */
                else if (strstr((char *)rx_plain, "\"cmd\":\"led\"")) {
                    int val = -1, priority = 10, lock_ms = 5000, seq = 0;
                    /* 简单解析: 从 JSON 里提取字段 (不用完整 JSON parser) */
                    {
                        char *p = (char *)rx_plain;
                        char *vp = strstr(p, "\"val\":");
                        if (vp) val = atoi(vp + 6);
                        char *pp = strstr(p, "\"priority\":");
                        if (pp) priority = atoi(pp + 11);
                        char *lp = strstr(p, "\"lockMs\":");
                        if (lp) lock_ms = atoi(lp + 9);
                        char *sp = strstr(p, "\"seq\":");
                        if (sp) seq = atoi(sp + 6);
                    }

                    if (val == 0 || val == 1) {
                        /* 设置 LED */
                        gpio_set_level(LED_GPIO, val ? LED_ON_LEVEL : (1 - LED_ON_LEVEL));
                        ESP_LOGI(TAG_ACTUATOR, "大禹 LED 指令: %s (priority=%d, lock=%dms)",
                                 val ? "开" : "关", priority, lock_ms);

                        /* 更新系统数据 + 控制锁 */
                        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                            s_sys_data.led_cmd = (uint8_t)val;
                            s_sys_data.led_on  = (uint8_t)val;
                            /* 设置控制锁 */
                            strncpy(s_sys_data.led_lock.owner, "dayu", 15);
                            s_sys_data.led_lock.priority = priority;
                            s_sys_data.led_lock.lock_until_ms =
                                xTaskGetTickCount() + pdMS_TO_TICKS((uint32_t)lock_ms);
                            s_sys_data.led_lock.last_seq = seq;
                            xSemaphoreGive(s_sys_mutex);
                        }

                        /* 发送 ACK */
                        char ack[256];
                        int ack_len = snprintf(ack, sizeof(ack),
                            "{\"type\":\"ack\",\"cmd\":\"led\",\"val\":%d,"
                            "\"ok\":true,\"source\":\"esp32\","
                            "\"appliedSource\":\"dayu\",\"priority\":%d,"
                            "\"lockMs\":%d,\"seq\":%d}",
                            val, priority, lock_ms, seq);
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
                            memcpy(ack_pkt + AES_IV_LEN + AES_TAG_LEN,
                                   ack_ct, ack_ct_len);
                            esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                                (char *)ack_pkt, AES_IV_LEN + AES_TAG_LEN + ack_ct_len, 1, 0);
                            ESP_LOGI(TAG_MQTT, "LED ACK 已发送: ok=true seq=%d", seq);
                        }
                    }
                }
            } else {
                ESP_LOGW(TAG_MQTT, "解密失败! 密钥或格式不匹配, 数据长度=%d", ev->data_len);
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

/**
 * @brief MQTT 通信任务 (与大禹智能终端对接)
 *
 * 支持两种模式:
 *   - 明文 TCP:  mqtt://<ip>:1883     (MQTT_USE_TLS=0)
 *   - 加密 TLS:  mqtts://<ip>:8883    (MQTT_USE_TLS=1)
 *
 * 数据流:
 *   ESP32 --[JSON payload]--> publish("esp32/sensor")  --> 大禹
 *   ESP32 <--[指令]---------- subscribe("dayu/cmd")    <-- 大禹
 */
static void mqtt_task(void *pvParameters)
{
    ESP_LOGI(TAG_MQTT, "MQTT 任务已启动");

    /* ---- 1. 构造 Broker URI ---- */
    char broker_uri[128];
#if MQTT_USE_TLS
    snprintf(broker_uri, sizeof(broker_uri), "mqtts://%s:%d",
             MQTT_BROKER_IP, MQTT_BROKER_PORT_TLS);
#else
    snprintf(broker_uri, sizeof(broker_uri), "mqtt://%s:%d",
             MQTT_BROKER_IP, MQTT_BROKER_PORT);
#endif

    /* ---- 2. 配置 MQTT 客户端 ---- */
    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri = broker_uri,
#if MQTT_USE_TLS
        /* 传输层加密: 加载 CA 证书验证 Broker */
        .broker.verification.certificate = s_mqtt_ca_cert,
#endif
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

    /* ---- 3. 订阅大禹下发的指令 topic ---- */
    /* 等连接成功后在事件回调里订阅, 这里只是启动 */

    /* ---- 4. 主循环: 定时发布传感器数据 + 密钥轮换 ---- */
    TickType_t last_rotate_tick = xTaskGetTickCount();
    while (1) {
#if KEY_EXCHANGE_ENABLE
        /* 定时密钥轮换 (每30分钟重新ECDH协商) */
        if (xTaskGetTickCount() - last_rotate_tick >=
            pdMS_TO_TICKS(KEY_ROTATE_INTERVAL_SEC * 1000)) {
            ESP_LOGI(TAG_KEY, "密钥轮换: 开始重新协商...");
            uint8_t new_pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  new_len = 0;
            if (key_layer_rotate(new_pubkey, &new_len)) {
                char key_topic[64];
                snprintf(key_topic, sizeof(key_topic), "%s/%s",
                         KEY_MQTT_TOPIC_PREFIX, DEVICE_ID);
                esp_mqtt_client_publish(s_mqtt_client, key_topic,
                                        (char *)new_pubkey, new_len, 0, 0);
                ESP_LOGI(TAG_KEY, "密钥轮换: 新公钥已发布 (%d 字节)", new_len);
            }
            last_rotate_tick = xTaskGetTickCount();
        }
#endif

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

        /* ---- 构造 JSON payload (传感器 + LED + 锁状态) ---- */
        uint8_t led_state = 0;
        int lock_ttl_ms = 0;
        char lock_owner[16] = "";
        int lock_priority = 0;
        if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(50)) == pdTRUE) {
            led_state = s_sys_data.led_on;
            if (s_sys_data.led_lock.owner[0] != '\0') {
                int32_t remaining = (int32_t)(s_sys_data.led_lock.lock_until_ms
                    - xTaskGetTickCount());
                lock_ttl_ms = (remaining > 0) ? (int)(remaining * portTICK_PERIOD_MS) : 0;
                if (lock_ttl_ms > 0) {
                    strncpy(lock_owner, s_sys_data.led_lock.owner, 15);
                    lock_priority = s_sys_data.led_lock.priority;
                }
            }
            xSemaphoreGive(s_sys_mutex);
        }

        char json_buf[384];
        int json_len;
        if (lock_ttl_ms > 0) {
            json_len = snprintf(json_buf, sizeof(json_buf),
                "{\"proto\":\"mqtt\",\"dev\":\"%s\","
                "\"temp\":%.1f,\"hum\":%.1f,\"lux\":%.1f,\"pir\":%d,"
                "\"led\":%d,"
                "\"ledLock\":{\"owner\":\"%s\",\"priority\":%d,\"ttlMs\":%d}}",
                DEVICE_ID, temperature, humidity, light_lux, pir,
                led_state, lock_owner, lock_priority, lock_ttl_ms);
        } else {
            json_len = snprintf(json_buf, sizeof(json_buf),
                "{\"proto\":\"mqtt\",\"dev\":\"%s\","
                "\"temp\":%.1f,\"hum\":%.1f,\"lux\":%.1f,\"pir\":%d,\"led\":%d}",
                DEVICE_ID, temperature, humidity, light_lux, pir, led_state);
        }

        int publish_len = 0;
        uint8_t publish_buf[300];  /* IV(12) + TAG(16) + cipher(<=256) */

#if CRYPTO_ENABLE
        /* ---- 数据层加密: AES-256-GCM ---- */
        uint8_t iv[AES_IV_LEN];
        esp_fill_random(iv, sizeof(iv));  /* 每次加密用随机 nonce */

        uint8_t ciphertext[256];
        size_t cipher_len = 0;
        uint8_t auth_tag[AES_TAG_LEN];

        if (crypto_aes_encrypt((uint8_t *)json_buf, json_len,
                               iv, sizeof(iv),
                               ciphertext, &cipher_len,
                               auth_tag, sizeof(auth_tag))) {
            /* 组包: [IV][AUTH_TAG][CIPHERTEXT] */
            memcpy(publish_buf,                    iv,         AES_IV_LEN);
            memcpy(publish_buf + AES_IV_LEN,       auth_tag,   AES_TAG_LEN);
            memcpy(publish_buf + AES_IV_LEN + AES_TAG_LEN, ciphertext, cipher_len);
            publish_len = AES_IV_LEN + AES_TAG_LEN + cipher_len;
        } else {
            ESP_LOGW(TAG_MQTT, "AES 加密失败, 跳过本次上报");
            vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
            continue;
        }
#else
        /* 明文模式: 直接发 JSON */
        memcpy(publish_buf, json_buf, json_len);
        publish_len = json_len;
#endif

        if (s_mqtt_client != NULL) {
            int ret = esp_mqtt_client_publish(s_mqtt_client, MQTT_TOPIC_PUB,
                                              (char *)publish_buf, publish_len,
                                              1, 0);
            if (ret < 0) {
                ESP_LOGW(TAG_MQTT, "MQTT 发布失败: %d", ret);
            } else {
                ESP_LOGI(TAG_MQTT, "MQTT 已发布 [%s%s]: %d 字节",
                         MQTT_USE_TLS ? "TLS+" : "",
                         CRYPTO_ENABLE ? (crypto_get_mode() ? "SM4" : "AES") : "明文", publish_len);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
    }
}

#if PROTO_ENABLE_HTTP
/* ======================== HTTP 数据上报任务 ======================== */

/**
 * @brief HTTP 任务 — POST 加密传感器数据到大禹
 *
 * 与 MQTT 任务共享同一套加密层 (crypto_layer),
 * 换协议只需改 proto 字段, 加密逻辑完全不变。
 *
 * 数据格式: POST /api/sensor  Body: [IV][TAG][AES密文]
 * 大禹收到后根据 JSON 里的 "proto":"http" 知道来自 HTTP 通道
 */
static void http_task(void *pvParameters)
{
    ESP_LOGI(TAG_HTTP, "HTTP 任务已启动 (间隔=%d ms)", SENSOR_READ_INTERVAL_MS);

    /* 解析目标 URL: host + port + path */
    esp_http_client_config_t http_cfg = {
        .url = HTTP_TARGET_URL,
        .timeout_ms = 5000,
    };
    esp_http_client_handle_t http_client = esp_http_client_init(&http_cfg);

    while (1) {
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

        /* ---- 构造 JSON (proto=http 区分通道) ---- */
        char json_buf[256];
        int json_len = snprintf(json_buf, sizeof(json_buf),
                                "{\"proto\":\"http\",\"dev\":\"%s\","
                                "\"temp\":%.1f,\"hum\":%.1f,\"lux\":%.1f,\"pir\":%d}",
                                DEVICE_ID,
                                temperature, humidity, light_lux, pir);

#if CRYPTO_ENABLE
        /* ---- 数据层加密: AES-256-GCM (与 MQTT 共用同一套) ---- */
        uint8_t iv[AES_IV_LEN];
        esp_fill_random(iv, sizeof(iv));
        uint8_t ciphertext[256], auth_tag[AES_TAG_LEN];
        size_t cipher_len = 0;

        if (crypto_aes_encrypt((uint8_t *)json_buf, json_len,
                               iv, sizeof(iv),
                               ciphertext, &cipher_len,
                               auth_tag, sizeof(auth_tag))) {
            /* 组包: [IV][TAG][密文], 放入 HTTP body */
            uint8_t body[300];
            memcpy(body,                iv,        AES_IV_LEN);
            memcpy(body + AES_IV_LEN,   auth_tag,  AES_TAG_LEN);
            memcpy(body + AES_IV_LEN + AES_TAG_LEN, ciphertext, cipher_len);
            int body_len = AES_IV_LEN + AES_TAG_LEN + cipher_len;

            esp_http_client_set_method(http_client, HTTP_METHOD_POST);
            esp_http_client_set_header(http_client, "Content-Type",
                                       "application/octet-stream");
            esp_http_client_set_post_field(http_client,
                                           (char *)body, body_len);
            esp_err_t err = esp_http_client_perform(http_client);
            if (err == ESP_OK) {
                ESP_LOGI(TAG_HTTP, "HTTP POST 成功 [AES]: %d 字节", body_len);
            } else {
                ESP_LOGW(TAG_HTTP, "HTTP POST 失败: %d", err);
            }
        }
#else
        /* 明文模式: POST JSON */
        esp_http_client_set_method(http_client, HTTP_METHOD_POST);
        esp_http_client_set_header(http_client, "Content-Type",
                                   "application/json");
        esp_http_client_set_post_field(http_client, json_buf, json_len);
        esp_err_t err = esp_http_client_perform(http_client);
        if (err == ESP_OK) {
            ESP_LOGI(TAG_HTTP, "HTTP POST 成功 [明文]: %s", json_buf);
        } else {
            ESP_LOGW(TAG_HTTP, "HTTP POST 失败: %d", err);
        }
#endif

        vTaskDelay(pdMS_TO_TICKS(SENSOR_READ_INTERVAL_MS));
    }

    esp_http_client_cleanup(http_client);
}
#endif /* PROTO_ENABLE_HTTP */

/* ======================== 系统初始化汇总 ======================== */

/**
 * @brief 一次性初始化所有硬件并打印简洁汇总, 替代分散的 ESP_LOGI
 */
static void system_init(void)
{
    /* ---- 硬件外设 ---- */
    pir_gpio_init();
    gy30_i2c_init();
    led_gpio_init();
    sht31_uart_init();

    /* ---- 互斥锁 ---- */
    s_sys_mutex = xSemaphoreCreateMutex();

    ESP_LOGI("SYS", "========== ESP32 启动 ==========");
}

/* ======================== 主函数 ======================== */

void app_main(void)
{
    /* 0. 串口 (传感器 debug 输出需要) */
    dbg_uart_init();

    /* 1. 硬件初始化 (汇总打印) */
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

    ESP_LOGI("SYS", "========== 启动完成 ==========");
}

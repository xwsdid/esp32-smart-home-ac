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
#include "lwip/sockets.h"
#include "mqtt_client.h"
#include "esp_http_client.h"
#include "crypto_layer.h"
#include "key_layer.h"
#include "sm4.h"
#include "esp_random.h"

/* ======================== WiFi / UDP 配置 ======================== */
#define WIFI_SSID           "HUAWEI-1GRK2Z"
#define WIFI_PASS           "a9123456"
#define WIFI_MAX_RETRY      5

/* UDP 开关: 接收和beacon必须开, 发送可选关闭 */
#define UDP_ENABLE          1       /* 总开关 (含 beacon 自动发现) */
#define UDP_RX_PORT         1350    /* 收大禹 UDP 数据 */
#define UDP_SEND_ENABLE     0       /* 1=每秒发传感器, 0=只收不发 */
#define UDP_SEND_PORT       1351    /* 发大禹 UDP (→ broker) */
#define UDP_BEACON_PORT     1346    /* 监听 Broker beacon (自动发现 IP) */

/* MQTT Broker — beacon 自动发现优先, 下面为 fallback */
static char  s_broker_ip[32] = "192.168.3.7";
static int   s_broker_port    = 1883;
#define MQTT_BROKER_IP      s_broker_ip           /* 指向动态变量 */
#define MQTT_BROKER_PORT    s_broker_port

/* 传输层加密: 公共 Broker 没有证书, 先用明文验证, 拿到大禹证书后切 TLS */
#define MQTT_USE_TLS        0
#define MQTT_BROKER_PORT_TLS 8883

#define MQTT_TOPIC_PUB      "esp32/sensor"       /* TODO: 上报传感器数据 topic */
#define MQTT_TOPIC_SUB      "dayu/cmd"           /* TODO: 订阅指令 topic */

/* ======================== 多协议支持 ======================== */
#define DEVICE_ID           "esp32"              /* 设备标识, 大禹靠它识别 */
#define PROTO_ENABLE_MQTT   1                    /* MQTT 协议 */
#define PROTO_ENABLE_HTTP   0                    /* HTTP 协议 (测试连通时关闭) */
#define PROTO_ENABLE_COAP   0                    /* CoAP 协议(预留) */

/* 密钥协商开关: 0=关闭(仅测试连通), 1=启用(加密验证) */
#define KEY_EXCHANGE_ENABLE 0

/* HTTP 配置 (拿到大禹地址后填入) */
#define HTTP_TARGET_URL     "http://192.168.3.7:8080/api/sensor"

/* 数据层加密开关: 0=明文JSON, 1=AES-256-GCM加密 */
#define CRYPTO_ENABLE       1

/* MQTT Broker CA 证书 (PEM 格式, 拿到后再填入, 仅 TLS 模式使用) */
#if MQTT_USE_TLS
static const char s_mqtt_ca_cert[] =
    "-----BEGIN CERTIFICATE-----\n"
    "TODO: 粘贴大禹 Broker 的 CA 证书内容\n"
    "-----END CERTIFICATE-----\n";
#endif

/* JustFloat 帧尾标记: float 正无穷 (0x00, 0x00, 0x80, 0x7F) */
#define JUSTFLOAT_TAIL      0x7F800000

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
#if UDP_ENABLE
#define UDP_TASK_STACK_SIZE       4096
#define UDP_TASK_PRIORITY         3
#endif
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
#if UDP_ENABLE
static const char *TAG_UDP      = "UDP";
#endif
static const char *TAG_WIFI     = "WIFI";
static const char *TAG_MQTT     = "MQTT";
#if PROTO_ENABLE_HTTP
static const char *TAG_HTTP     = "HTTP";
#endif
static const char *TAG_KEY      = "KEY";

#if UDP_ENABLE
/* UDP socket 句柄 (wifi_init_sta 创建, udp_task 使用) */
static int s_udp_socket = -1;
#endif

/* MQTT 客户端句柄 */
static esp_mqtt_client_handle_t s_mqtt_client = NULL;

/* ======================== 系统统一数据结构 ======================== */

/**
 * @brief 系统传感器/执行器数据 (所有任务共享)
 *
 * - sensor_task 写入
 * - actuator_task / mqtt_task 读取
 * - 通过 s_sys_mutex 互斥保护
 */
typedef struct {
    /* SR602 PIR 人体红外 */
    uint8_t  pir_detected;       /* 1=检测到人, 0=无人 */

    /* GY-30 BH1750 光照 */
    float    light_lux;          /* 光照度 (lux) */

    /* SHT31 温湿度 */
    float    temperature;        /* 温度 (°C) */
    float    humidity;           /* 湿度 (%RH) */

    /* LED / 执行器状态 */
    uint8_t  led_cmd;            /* LED 控制指令: 1=应点亮, 0=应熄灭 */
    uint8_t  led_on;             /* LED 实际状态: 1=亮, 0=灭 */

    /* 时间戳 */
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
    ESP_LOGI("SYS", "调试串口 UART%d 初始化完成 (波特率=%d)",
             DBG_UART_PORT, DBG_UART_BAUD_RATE);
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

    ESP_LOGI(TAG_GY30, "I2C 初始化完成 (SDA=GPIO%d, SCL=GPIO%d, 地址=0x%02X)",
             GY30_I2C_SDA_PIN, GY30_I2C_SCL_PIN, GY30_SENSOR_ADDR);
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
    ESP_LOGI(TAG_ACTUATOR, "执行器控制任务已启动 (GPIO=%d, 阈值=%.0f lux)",
             LED_GPIO, LIGHT_THRESHOLD_LUX);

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

        /* 判断: 有人 且 照度 < 阈值 → 点亮LED */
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
    ESP_LOGI(TAG_SR602, "传感器采集任务已启动");
    ESP_LOGI(TAG_SR602, "  PIR  = GPIO%d", PIR_SENSOR_GPIO);
    ESP_LOGI(TAG_GY30,  "  GY30 = SDA:%d SCL:%d", GY30_I2C_SDA_PIN, GY30_I2C_SCL_PIN);
#if SHT31_DEBUG_LOG
    ESP_LOGI(TAG_SHT31, "  SHT31= UART%d RX:%d TX:%d", SHT31_UART_PORT, SHT31_UART_RX_PIN, SHT31_UART_TX_PIN);
#endif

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

#if UDP_ENABLE
    /* 创建 UDP 监听 socket (接收大禹广播) */
    s_udp_socket = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s_udp_socket < 0) {
        ESP_LOGE(TAG_UDP, "UDP socket 创建失败: errno=%d", errno);
    } else {
        /* 绑定端口, 监听广播 */
        struct sockaddr_in bind_addr = {0};
        bind_addr.sin_family = AF_INET;
        bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind_addr.sin_port = htons(UDP_RX_PORT);
        if (bind(s_udp_socket, (struct sockaddr *)&bind_addr,
                 sizeof(bind_addr)) == 0) {
            ESP_LOGI(TAG_UDP, "UDP 监听端口 %d 成功 (fd=%d)",
                     UDP_RX_PORT, s_udp_socket);
        } else {
            ESP_LOGE(TAG_UDP, "UDP 绑定端口 %d 失败: errno=%d",
                     UDP_RX_PORT, errno);
        }
    }
#endif
}

#if UDP_ENABLE
/* ======================== Broker 自动发现 (beacon) ======================== */

/**
 * @brief 监听 UDP beacon, 自动获取 Broker IP 和端口
 *
 * 大禹的 broker.js 每 5 秒在 1346 端口广播:
 *   {"type":"beacon","broker_ip":"192.168.3.7","mqtt_port":1883,...}
 *
 * 本函数阻塞等待 beacon, 最长等 15 秒, 超时用 fallback IP
 */
static void beacon_discover(void)
{
    int beacon_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (beacon_sock < 0) return;

    struct sockaddr_in bind_addr = {0};
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind_addr.sin_port = htons(UDP_BEACON_PORT);
    bind(beacon_sock, (struct sockaddr *)&bind_addr, sizeof(bind_addr));

    ESP_LOGI("SYS", "等待 Broker beacon (端口 %d)...", UDP_BEACON_PORT);

    uint8_t buf[256];
    int max_wait = 150;  /* 15 秒 */
    while (max_wait-- > 0) {
        int len = recvfrom(beacon_sock, buf, sizeof(buf) - 1,
                           MSG_DONTWAIT, NULL, NULL);
        if (len > 0) {
            buf[len] = '\0';
            /* 简单解析 JSON: 找 "broker_ip" 字段 */
            char *ip_start = strstr((char *)buf, "\"broker_ip\":\"");
            if (ip_start) {
                ip_start += 13;  /* 跳过 "broker_ip":" */
                char *ip_end = strchr(ip_start, '"');
                if (ip_end) {
                    size_t ip_len = ip_end - ip_start;
                    if (ip_len < sizeof(s_broker_ip)) {
                        memcpy(s_broker_ip, ip_start, ip_len);
                        s_broker_ip[ip_len] = '\0';
                        ESP_LOGI("SYS", "Beacon 发现 Broker: %s", s_broker_ip);
                        break;
                    }
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    close(beacon_sock);
}

/* ======================== UDP 数据接收任务 ======================== */

/**
 * @brief UDP 数据上报任务 (JustFloat 协议)
 *
 * 每秒从 s_sys_data 读取传感器数据并打包为 JustFloat 格式发送:
 *   [温度(float)][湿度(float)][光照(float)][PIR(float)][帧尾 0x7F800000]
 *
 * 目标: PC (192.168.242.208:1347), 协议: UDP
 */
static void udp_task(void *pvParameters)
{
    ESP_LOGI(TAG_UDP, "UDP 监听任务已启动 (RX=%d TX→broker:%d)",
             UDP_RX_PORT, UDP_SEND_PORT);

    /* 发送目标: broker (每次发送前更新 IP, 因为 s_broker_ip 会被 beacon 更新) */
    struct sockaddr_in send_addr = {0};
    send_addr.sin_family = AF_INET;
    send_addr.sin_port = htons(UDP_SEND_PORT);

    TickType_t last_send_tick = 0;

    while (1) {
        /* ---- 非阻塞接收 ---- */
        uint8_t rx_buf[256];
        struct sockaddr_in from_addr = {0};
        socklen_t from_len = sizeof(from_addr);

        int rx_len = recvfrom(s_udp_socket, rx_buf, sizeof(rx_buf) - 1,
                              MSG_DONTWAIT,
                              (struct sockaddr *)&from_addr, &from_len);
        if (rx_len > 0) {
            rx_buf[rx_len] = '\0';
            char sender_ip[32];
            inet_ntop(AF_INET, &from_addr.sin_addr, sender_ip, sizeof(sender_ip));
            ESP_LOGI(TAG_UDP, "收到大禹 UDP (%s:%d): %s",
                     sender_ip, ntohs(from_addr.sin_port), rx_buf);
        }

        /* ---- 每秒发送传感器数据给大禹 ---- */
#if UDP_SEND_ENABLE
        if (xTaskGetTickCount() - last_send_tick >= pdMS_TO_TICKS(1000)) {
            last_send_tick = xTaskGetTickCount();

            /* 从共享数据读取 */
            float temp = 0, hum = 0, lux = 0;
            uint8_t pir = 0;
            if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                temp = s_sys_data.temperature;
                hum  = s_sys_data.humidity;
                lux  = s_sys_data.light_lux;
                pir  = s_sys_data.pir_detected;
                xSemaphoreGive(s_sys_mutex);
            }

            char send_buf[256];
            int send_len = snprintf(send_buf, sizeof(send_buf),
                                    "{\"type\":\"sensor\",\"dev\":\"esp32\","
                                    "\"temperature\":%.1f,\"humidity\":%.1f,"
                                    "\"light\":%.1f,\"pir\":%d}",
                                    temp, hum, lux, pir);
            /* 每次用最新 IP (beacon 可能刚更新 s_broker_ip) */
            inet_aton(s_broker_ip, &send_addr.sin_addr);
            sendto(s_udp_socket, send_buf, send_len, 0,
                   (struct sockaddr *)&send_addr, sizeof(send_addr));
            ESP_LOGI(TAG_UDP, "UDP 已发送传感器数据 → %s:%d",
                     s_broker_ip, UDP_SEND_PORT);
        }
#endif /* UDP_SEND_ENABLE */

        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
#endif /* UDP_ENABLE */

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
        /* 订阅密钥协商 topic */
        esp_mqtt_client_subscribe(s_mqtt_client, KEY_MQTT_TOPIC, 0);
        ESP_LOGI(TAG_MQTT, "已订阅密钥协商 topic: %s", KEY_MQTT_TOPIC);

        /* 发布本机 ECDH 公钥 */
        {
            uint8_t pubkey[KEY_PUBKEY_MAX_LEN];
            size_t  pubkey_len = 0;
            if (key_layer_get_pubkey(pubkey, &pubkey_len)) {
                esp_mqtt_client_publish(s_mqtt_client, KEY_MQTT_TOPIC,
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
        if (ev->topic_len == strlen(KEY_MQTT_TOPIC) &&
            memcmp(ev->topic, KEY_MQTT_TOPIC, ev->topic_len) == 0) {

            ESP_LOGI(TAG_KEY, "收到大禹公钥 (%d 字节), 开始协商...", ev->data_len);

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
                if (strstr((char *)rx_plain, "\"val\":1")) {
                    gpio_set_level(LED_GPIO, LED_ON_LEVEL);
                    ESP_LOGI(TAG_ACTUATOR, "大禹指令: LED 开");
                    if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                        s_sys_data.led_cmd = 1;
                        s_sys_data.led_on  = 1;
                        xSemaphoreGive(s_sys_mutex);
                    }
                } else if (strstr((char *)rx_plain, "\"val\":0")) {
                    gpio_set_level(LED_GPIO, 1 - LED_ON_LEVEL);
                    ESP_LOGI(TAG_ACTUATOR, "大禹指令: LED 关");
                    if (xSemaphoreTake(s_sys_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
                        s_sys_data.led_cmd = 0;
                        s_sys_data.led_on  = 0;
                        xSemaphoreGive(s_sys_mutex);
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

    /* ---- 0. 自动发现 Broker (UDP beacon 1346) ---- */
#if UDP_ENABLE
    beacon_discover();
#endif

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

    /* ---- 4. 主循环: 定时发布传感器数据 ---- */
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

        /* ---- 构造 JSON payload (协议标识 + 设备ID + 传感器数据) ---- */
        char json_buf[256];
        int json_len = snprintf(json_buf, sizeof(json_buf),
                                "{\"proto\":\"mqtt\",\"dev\":\"%s\","
                                "\"temp\":%.1f,\"hum\":%.1f,\"lux\":%.1f,\"pir\":%d}",
                                DEVICE_ID,
                                temperature, humidity, light_lux, pir);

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
                         CRYPTO_ENABLE ? (CRYPTO_USE_SM4 ? "SM4" : "AES") : "明文", publish_len);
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

/* ======================== 主函数 ======================== */

void app_main(void)
{
    /* ---- SM4-GCM 自测 (已验证通过, 注释掉) ---- */
#if 0
    {
        uint8_t test_key[16] = {0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
                                 0xFE,0xDC,0xBA,0x98,0x76,0x54,0x32,0x10};
        uint8_t test_iv[12]  = {0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,
                                 0xAA,0xAA,0xAA,0xAA,0xAA,0xAA};
        uint8_t test_pt[25];
        memcpy(test_pt, "{\"test\":\"hello\",\"val\":42}", 25);

        uint8_t our_ct[32], our_tag[16];
        sm4_gcm_encrypt(test_key, test_pt, 25, test_iv, our_ct, our_tag);

        /* 0. SM4 块密码标准测试向量 (GM/T 0002-2012) */
        extern void sm4_key_expand(const uint8_t *key, uint32_t *rk);
        extern void sm4_encrypt_block(const uint32_t *rk, const uint8_t *in, uint8_t *out);
        {
            uint8_t sm4_test_key[16] = {0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
                                         0xFE,0xDC,0xBA,0x98,0x76,0x54,0x32,0x10};
            uint8_t sm4_test_pt[16]  = {0x01,0x23,0x45,0x67,0x89,0xAB,0xCD,0xEF,
                                         0xFE,0xDC,0xBA,0x98,0x76,0x54,0x32,0x10};
            uint8_t expected_ct[16]  = {0x68,0x1e,0xdf,0x34,0xd2,0x06,0x96,0x5e,
                                         0x86,0xb3,0xe9,0x4f,0x53,0x6e,0x42,0x46};
            uint32_t rk[32];
            uint8_t result[16];
            sm4_key_expand(sm4_test_key, rk);
            sm4_encrypt_block(rk, sm4_test_pt, result);
            printf("SM4 Block Test: %s\n",
                   memcmp(result, expected_ct, 16)==0 ? "PASS" : "FAIL");
            printf("Expected: "); for(int i=0;i<16;i++)printf("%02X",expected_ct[i]);printf("\n");
            printf("Got:      "); for(int i=0;i<16;i++)printf("%02X",result[i]);printf("\n");
        }

        /* Debug: 计算 H, enc_J0, 逐块 GHASH 和 Dayu 对比 */
        {
            uint32_t rk[32];
            sm4_key_expand(test_key, rk);
            uint8_t zero[16]={0}, H[16], J0[16]={0}, enc_J0[16];
            memcpy(J0, test_iv, 12); J0[15]=1;
            sm4_encrypt_block(rk, zero, H);
            sm4_encrypt_block(rk, J0, enc_J0);
            printf("\n=== SM4-GCM DEBUG ===\n");
            printf("H:       "); for(int i=0;i<16;i++) printf("%02X",H[i]); printf("\n");
            printf("Dayu H:  2677f46b09c122cc975533105bd4a22a\n");
            printf("enc_J0:  "); for(int i=0;i<16;i++) printf("%02X",enc_J0[i]); printf("\n");
            printf("Dayu eJ0:44a58c31f4e03350a5cd321cbb2fe714\n");
            /* 逐块 GHASH */
            uint8_t Y[16]={0};
            extern void gf128_mul(uint8_t *X, const uint8_t *Y);
            for (size_t bi=0; bi<25; bi+=16) {
                size_t blk=(25-bi<16)?(25-bi):16;
                uint8_t tmp[16]={0};
                memcpy(tmp, our_ct+bi, blk);
                for(int j=0;j<16;j++) Y[j]^=tmp[j];
                gf128_mul(Y, H);
                printf("Y[%d]:    ", (int)(bi/16));
                for(int i=0;i<16;i++) printf("%02X",Y[i]);
                printf("\n");
            }
            /* len block */
            uint8_t lb[16]={0};
            uint64_t cb=(uint64_t)25*8;
            lb[8]=(uint8_t)(cb>>56); lb[9]=(uint8_t)(cb>>48);
            lb[10]=(uint8_t)(cb>>40); lb[11]=(uint8_t)(cb>>32);
            lb[12]=(uint8_t)(cb>>24); lb[13]=(uint8_t)(cb>>16);
            lb[14]=(uint8_t)(cb>>8); lb[15]=(uint8_t)cb;
            printf("LenBlk:  "); for(int i=0;i<16;i++) printf("%02X",lb[i]); printf("\n");
            for(int j=0;j<16;j++) Y[j]^=lb[j];
            gf128_mul(Y, H);
            printf("GHASH:   "); for(int i=0;i<16;i++) printf("%02X",Y[i]); printf("\n");
            printf("Dayu GH: fc9c630c9494b713c2cd7c3a3c3e391c\n");
        }

        printf("\n=== SM4-GCM SELF-TEST ===\n");
        printf("IV:  "); for(int i=0;i<12;i++) printf("%02X",test_iv[i]);printf("\n");
        printf("TAG: "); for(int i=0;i<16;i++) printf("%02X",our_tag[i]);printf("\n");
        printf("CT:  "); for(int i=0;i<25;i++) printf("%02X",our_ct[i]);printf("\n");
        printf("Dayu TAG: b839ef3d6074844367004e268711de08\n");
        printf("Match TAG: %s\n",
               memcmp(our_tag,
                      (uint8_t[]){0xb8,0x39,0xef,0x3d,0x60,0x74,0x84,0x43,
                                  0x67,0x00,0x4e,0x26,0x87,0x11,0xde,0x08},
                      16)==0 ? "YES" : "NO");

        /* 解密大禹的 payload */
        uint8_t dayu_payload[] = {
            0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,
            0xb8,0x39,0xef,0x3d,0x60,0x74,0x84,0x43,0x67,0x00,0x4e,0x26,0x87,0x11,0xde,0x08,
            0xb5,0x5f,0x16,0x22,0xdf,0xf5,0x8e,0xf7,0x4e,0x85,0x86,0xf3,0xbd,0x00,0xd3,0x5d,
            0x60,0x3a,0x64,0x59,0x69,0x76,0xa0,0x0c,0x25
        };
        uint8_t decrypted[64];
        bool dec_ok = sm4_gcm_decrypt(test_key,
                                      dayu_payload + 28, 25,
                                      test_iv,
                                      dayu_payload + 12,
                                      decrypted);
        printf("Decrypt OK: %s\n", dec_ok ? "YES" : "NO");
        if (dec_ok) {
            decrypted[25] = 0;
            printf("Plain: %s\n", decrypted);
        }
        printf("=== END SM4 TEST ===\n\n");
    }
#endif

    /* 创建互斥锁 */
    s_sys_mutex = xSemaphoreCreateMutex();

    /* 初始化硬件外设 */
    pir_gpio_init();
    gy30_i2c_init();
    led_gpio_init();
    dbg_uart_init();
    sht31_uart_init();

    /* 初始化 WiFi (阻塞等待连接 + 创建 UDP socket) */
    wifi_init_sta();

#if KEY_EXCHANGE_ENABLE
    /* 初始化密钥层 (ECDH 密钥对生成 + NVS 恢复) */
    if (key_layer_init()) {
        ESP_LOGI("SYS", "密钥层初始化完成 (ECDH + HKDF)");
    } else {
        ESP_LOGW("SYS", "密钥层初始化失败, 加密功能不可用");
    }
#endif

    /* 创建任务 */
    xTaskCreate(sensor_task,    "sensor_task",    SENSOR_TASK_STACK_SIZE,
                NULL, SENSOR_TASK_PRIORITY, NULL);
    xTaskCreate(actuator_task,  "actuator_task",  ACTUATOR_TASK_STACK_SIZE,
                NULL, ACTUATOR_TASK_PRIORITY, NULL);
#if UDP_ENABLE
    xTaskCreate(udp_task,       "udp_task",       UDP_TASK_STACK_SIZE,
                NULL, UDP_TASK_PRIORITY, NULL);
#endif
    xTaskCreate(mqtt_task,      "mqtt_task",      MQTT_TASK_STACK_SIZE,
                NULL, MQTT_TASK_PRIORITY, NULL);
#if PROTO_ENABLE_HTTP
    xTaskCreate(http_task,      "http_task",      HTTP_TASK_STACK_SIZE,
                NULL, HTTP_TASK_PRIORITY, NULL);
#endif

    ESP_LOGI("SYS", "系统启动完成! MQTT:%s HTTP:%s COAP:%s",
             PROTO_ENABLE_MQTT ? "ON" : "OFF",
             PROTO_ENABLE_HTTP ? "ON" : "OFF",
             PROTO_ENABLE_COAP ? "ON" : "OFF");
}

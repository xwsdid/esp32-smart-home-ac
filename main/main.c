/**
 * @file  main.c
 * @brief ESP32 空调控制器主程序 — 初始化 + 任务创建
 */
#include "main_config.h"
#include "wifi_app.h"
#include "mqtt_app.h"
#include "http_app.h"
#include "esp_sntp.h"
#include <time.h>

/* ===== 全局变量定义 (extern 声明在 main_config.h) ===== */
SemaphoreHandle_t s_sys_mutex = NULL;
SemaphoreHandle_t s_ac_mutex = NULL;
ac_state_t s_ac_state = {0};
esp_mqtt_client_handle_t s_mqtt_client = NULL;
char s_broker_ip[32] = "192.168.3.5";
int s_broker_port = 1883;
int g_proto_mode = PROTO_MODE_MQTT_ONLY;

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

/* ======================== AC 状态初始化 ======================== */

static void ac_state_init(void)
{
    s_ac_state.power       = 0;
    s_ac_state.target_temp = 26.0f;
    s_ac_state.mode        = 0;  /* 制冷 */
    s_ac_state.fan_speed   = 0;  /* 自动 */
    s_ac_state.swing       = 0;  /* 关 */
    s_ac_state.timestamp   = xTaskGetTickCount();
}

/**
 * @brief 发送单个红外按键 (带延迟)
 */
static void ac_send_key(ac_key_index_t key, int delay_ms)
{
    if (ir_send_stored_code((uint8_t)key) != 0) {
        ESP_LOGW(TAG_IR, "发送 %s 失败 (未学习?)", ac_key_names[key]);
    } else {
        ESP_LOGI(TAG_IR, "已发送: %s", ac_key_names[key]);
    }
    if (delay_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS((uint32_t)delay_ms));
    }
}

/**
 * @brief 根据目标状态翻译并发送红外码
 *
 * 基于当前 s_ac_state 和目标状态计算差异, 发送对应按键。
 * 调用此函数前需持有 s_ac_mutex。
 *
 * @param target  目标空调状态
 */
void ac_apply_state(const ac_state_t *target)
{
    ac_state_t cur = s_ac_state;  /* 快照当前状态 */

    /* ---- 电源 ---- */
    if (target->power != cur.power) {
        ac_send_key(AC_KEY_POWER, 500);
        cur.power = target->power;
        if (!target->power) {
            /* 关机: 其他状态不发送, 直接更新并返回 */
            memcpy(&s_ac_state, &cur, sizeof(cur));
            s_ac_state.timestamp = xTaskGetTickCount();
            return;
        }
    }

    if (!target->power) {
        /* 目标关机但当前已关机, 不做任何操作 */
        memcpy(&s_ac_state, &cur, sizeof(cur));
        return;
    }

    /* ---- 开机状态下的参数调整 ---- */

    /* 模式切换 (循环按直到命中) */
    if (target->mode != cur.mode) {
        /* 最坏情况按 3 次 (4种模式循环) */
        for (int i = 0; i < 3; i++) {
            ac_send_key(AC_KEY_MODE, 300);
            cur.mode = (cur.mode + 1) % 4;
            if (cur.mode == target->mode) break;
        }
    }

    /* 温度调整 */
    if (target->target_temp != cur.target_temp) {
        int diff = (int)(target->target_temp - cur.target_temp);
        ac_key_index_t key = (diff > 0) ? AC_KEY_TEMP_UP : AC_KEY_TEMP_DN;
        int steps = (diff > 0) ? diff : -diff;
        for (int i = 0; i < steps; i++) {
            ac_send_key(key, 300);
        }
        cur.target_temp = target->target_temp;
    }

    /* 风速 */
    if (target->fan_speed != cur.fan_speed) {
        for (int i = 0; i < 3; i++) {
            ac_send_key(AC_KEY_FAN, 300);
            cur.fan_speed = (cur.fan_speed + 1) % 4;
            if (cur.fan_speed == target->fan_speed) break;
        }
    }

    /* 摆风 */
    if (target->swing != cur.swing) {
        ac_send_key(AC_KEY_SWING, 300);
        cur.swing = target->swing;
    }

    /* 保存新状态 */
    cur.timestamp = xTaskGetTickCount();
    memcpy(&s_ac_state, &cur, sizeof(cur));
}

/* ======================== SNTP 时间同步 ======================== */

static void sntp_sync(void)
{
    ESP_LOGI("SYS", "SNTP 时间同步中...");
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "pool.ntp.org");
    esp_sntp_init();

    int retry = 0;
    while (sntp_get_sync_status() == SNTP_SYNC_STATUS_RESET && retry < 150) {
        vTaskDelay(pdMS_TO_TICKS(200));
        retry++;
    }

    if (sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) {
        time_t now;
        time(&now);
        struct tm ti;
        localtime_r(&now, &ti);
        ESP_LOGI("SYS", "SNTP OK: %04d-%02d-%02d %02d:%02d:%02d UTC",
                 ti.tm_year + 1900, ti.tm_mon + 1, ti.tm_mday,
                 ti.tm_hour, ti.tm_min, ti.tm_sec);
    } else {
        ESP_LOGW("SYS", "SNTP sync timeout (retry=%d), TLS may fail", retry);
    }
}

/* ======================== 串口 CLI (调试/学习) ======================== */

static void cli_help(void)
{
    printf("\n");
    printf("========================================\n");
    printf("  ESP32 空调控制器 — 串口调试 CLI\n");
    printf("========================================\n");
    printf("\n");
    printf("=== 学习操作 ===\n");
    printf("  learn <0-6>      进入学习模式,按遥控器按键\n");
    printf("  learn-all         一键学习全部按键 (0-6)\n");
    printf("  exit              退出当前学习模式\n");
    printf("\n");
    printf("=== 发送操作 ===\n");
    printf("  send <0-6>        发送指定索引的红外编码\n");
    printf("  send all          依次发送所有已学编码\n");
    printf("\n");
    printf("=== 读写操作 ===\n");
    printf("  read <0-6>        读取编码 (十六进制)\n");
    printf("\n");
    printf("=== AC 状态 ===\n");
    printf("  ac                 查看当前空调状态\n");
    printf("\n");
    printf("=== 上电自动发送 ===\n");
    printf("  pwron <0-6> <0|1> 设置上电自动发送\n");
    printf("  pwrdelay <秒>      设置上电发码延时\n");
    printf("  pwrshow             查看上电自动发送状态\n");
    printf("\n");
    printf("=== 系统操作 ===\n");
    printf("  format             格式化(清除所有编码)\n");
    printf("  reset              复位模块\n");
    printf("  status             查看模块地址和波特率\n");
    printf("  help               显示本帮助\n");
    printf("\n");
    printf("索引: 0=电源 1=温度+ 2=温度- 3=模式 4=风速 5=摆风 6=自定义\n");
    printf("========================================\n\n");
}

static int cli_learn_single(uint8_t index)
{
    printf("  进入学习模式 (索引=%d: %s)...\n", index, ac_key_names[index]);

    if (ir_enter_learn(index) != 0) {
        printf("  [错误] 进入学习模式失败!\n");
        return 1;
    }
    printf("  [就绪] 请按下遥控器对应按键...\n");

    ir_report_t report;
    int ret = ir_wait_learn_report(&report, 60000);

    if (ret == 0) {
        if (report.flag == IR_REPORT_LEARN_OK && report.status == 0) {
            printf("  [成功] 索引 %d (%s) 学习完成!\n", report.index, ac_key_names[report.index]);
            return 0;
        }
        printf("  [失败] flag=%02X status=%d\n", report.flag, report.status);
    } else {
        printf("  [超时] 60秒未收到遥控信号, 退出学习模式\n");
        ir_exit_learn();
    }
    return 1;
}

static void cli_learn_all(void)
{
    printf("\n========== 一键学习空调全部按键 (共7个) ==========\n\n");
    for (int i = 0; i <= 6; i++) {
        printf(">>> 第 %d/7 个: [%s]\n", i + 1, ac_key_names[i]);
        cli_learn_single((uint8_t)i);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    printf("\n========== 学习完成! ==========\n\n");
}

static void cli_send_all(void)
{
    printf("依次发送所有已学编码...\n");
    for (int i = 0; i <= 6; i++) {
        printf("  索引 %d (%s): ", i, ac_key_names[i]);
        printf(ir_send_stored_code((uint8_t)i) == 0 ? "OK\n" : "FAIL (未学习?)\n");
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

static void cli_process(char *line)
{
    size_t len = strlen(line);
    while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) line[--len] = '\0';
    if (len == 0) return;

    char *cmd = strtok(line, " ");
    char *a1  = strtok(NULL, " ");
    char *a2  = strtok(NULL, " ");
    if (!cmd) return;

    if (strcmp(cmd, "help") == 0) {
        cli_help();
    }
    else if (strcmp(cmd, "learn") == 0 && a1) {
        int idx = atoi(a1);
        if (idx >= 0 && idx <= 6) cli_learn_single((uint8_t)idx);
        else printf("用法: learn <0-6>\n");
    }
    else if (strcmp(cmd, "learn-all") == 0) {
        cli_learn_all();
    }
    else if (strcmp(cmd, "exit") == 0) {
        printf(ir_exit_learn() == 0 ? "已退出学习模式\n" : "退出失败\n");
    }
    else if (strcmp(cmd, "send") == 0 && a1) {
        if (strcmp(a1, "all") == 0) cli_send_all();
        else {
            int idx = atoi(a1);
            if (idx >= 0 && idx <= 6)
                printf(ir_send_stored_code((uint8_t)idx) == 0 ?
                       "已发送 索引=%d (%s)\n" : "发送失败! 请先学习\n",
                       idx, ac_key_names[idx]);
            else printf("用法: send <0-6> 或 send all\n");
        }
    }
    else if (strcmp(cmd, "read") == 0 && a1) {
        int idx = atoi(a1);
        if (idx >= 0 && idx <= 6) {
            uint8_t buf[512]; uint16_t out = 0;
            if (ir_read_code((uint8_t)idx, buf, sizeof(buf), &out) == 0 && out > 0) {
                printf("索引 %d (%s) %d 字节:\n  ", idx, ac_key_names[idx], out);
                for (uint16_t i = 0; i < out; i++) {
                    printf("%02X ", buf[i]);
                    if ((i+1) % 32 == 0) printf("\n  ");
                }
                printf("\n");
            } else printf("读取失败! 索引 %d 无数据\n", idx);
        }
    }
    else if (strcmp(cmd, "ac") == 0) {
        if (xSemaphoreTake(s_ac_mutex, pdMS_TO_TICKS(100)) == pdTRUE) {
            printf("空调状态: power=%s temp=%.0f mode=%d fan=%d swing=%s\n",
                   s_ac_state.power ? "ON" : "OFF", s_ac_state.target_temp,
                   s_ac_state.mode, s_ac_state.fan_speed,
                   s_ac_state.swing ? "ON" : "OFF");
            xSemaphoreGive(s_ac_mutex);
        }
    }
    else if (strcmp(cmd, "pwron") == 0 && a1 && a2) {
        int idx = atoi(a1), en = atoi(a2);
        if (idx >= 0 && idx <= 6)
            printf(ir_set_poweron_send((uint8_t)idx, (uint8_t)(en?1:0)) == 0 ?
                   "索引 %d (%s): 上电发送已%s\n" : "设置失败!\n",
                   idx, ac_key_names[idx], en ? "启用" : "取消");
    }
    else if (strcmp(cmd, "pwrshow") == 0) {
        for (int i = 0; i <= 6; i++) {
            uint8_t en = 0;
            if (ir_get_poweron_send((uint8_t)i, &en) == 0)
                printf("  索引 %d (%s): %s\n", i, ac_key_names[i], en ? "启用" : "未启用");
        }
        uint16_t d; if (ir_get_poweron_delay(&d) == 0) printf("  延时: %d 秒\n", d);
    }
    else if (strcmp(cmd, "pwrdelay") == 0 && a1) {
        printf(ir_set_poweron_delay((uint16_t)atoi(a1)) == 0 ?
               "延时已设为 %d 秒\n" : "设置失败!\n", atoi(a1));
    }
    else if (strcmp(cmd, "format") == 0) {
        printf("清除所有编码... ");
        printf(ir_format() == 0 ? "完成!\n" : "失败!\n");
    }
    else if (strcmp(cmd, "reset") == 0) {
        printf("复位模块... ");
        printf(ir_reset() == 0 ? "完成!\n" : "失败!\n");
    }
    else if (strcmp(cmd, "status") == 0) {
        uint8_t addr = 0xFF;
        if (ir_get_addr(&addr) == 0)
            printf("模块地址: %02X\n", addr);
        else printf("获取失败!\n");
    }
    else {
        printf("未知命令: '%s', 输入 help 查看帮助\n", cmd);
    }
}

static void cli_task(void *arg)
{
    char buf[256]; int pos = 0;
    printf("\nIR> ");
    fflush(stdout);

    while (1) {
        int ch = getchar();
        if (ch == EOF) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }

        if (ch == '\n' || ch == '\r') {
            printf("\n");
            if (pos > 0) { buf[pos] = '\0'; cli_process(buf); pos = 0; }
            printf("IR> ");
            fflush(stdout);
        } else if (ch == '\b' || ch == 0x7F) {
            if (pos > 0) { pos--; printf("\b \b"); fflush(stdout); }
        } else {
            if (pos < (int)sizeof(buf) - 1) { buf[pos++] = (char)ch; putchar(ch); fflush(stdout); }
        }
    }
}

/* ======================== 主函数 ======================== */

void app_main(void)
{
    /* 0. 串口配网 (上电最早: NVS加载 + 配网窗口监听大禹) */
    pairing_init();

    /* 0b. 串口 debug */
    dbg_uart_init();

    /* 0c. 根据配网配置设置初始协议模式和加密模式 */
    if (strcmp(g_pairing_config.transport, "http") == 0)
        g_proto_mode = PROTO_MODE_HTTP_ONLY;
    else
        g_proto_mode = PROTO_MODE_MQTT_ONLY;
    crypto_set_mode(g_pairing_config.crypto_sm4);

    /* 1. 互斥锁 */
    s_sys_mutex = xSemaphoreCreateMutex();
    s_ac_mutex  = xSemaphoreCreateMutex();

    /* 2. 空调状态初始化 */
    ac_state_init();

    /* 3. 红外模块初始化 */
    ESP_LOGI("SYS", "--- 红外模块 ---");
    if (ir_init(IR_TX_PIN, IR_RX_PIN, IR_BAUD_RATE)) {
        ESP_LOGI("SYS", "红外模块 OK TX=%d RX=%d Baud=%d", IR_TX_PIN, IR_RX_PIN, IR_BAUD_RATE);
        /* 验证模块通信 */
        uint8_t addr = 0xFF;
        if (ir_get_addr(&addr) == 0) {
            ESP_LOGI("SYS", "模块地址=%02X, 通信正常", addr);
        }
        /* 检查哪些按键已学习 */
        int learned = 0, total = 0;
        for (int i = 0; i <= 6; i++) {
            total++;
            uint8_t code[32]; uint16_t clen = 0;
            if (ir_read_code((uint8_t)i, code, sizeof(code), &clen) == 0 && clen > 0)
                learned++;
        }
        if (learned < total) {
            ESP_LOGW("SYS", "红外编码: %d/%d 已学习, 请通过 MQTT 发送 learn 指令学习遥控器", learned, total);
            ESP_LOGW("SYS", "例: {\"cmd\":\"ir\",\"action\":\"learn\",\"index\":0}");
            ESP_LOGW("SYS", "或: {\"cmd\":\"ir\",\"action\":\"learn-all\"}");
        } else {
            ESP_LOGI("SYS", "红外编码: 全部 %d 个已学习, 可以控制空调", learned);
        }
    } else {
        ESP_LOGE("SYS", "红外模块初始化失败! 检查接线");
    }

    /* 4. WiFi */
    ESP_LOGI("SYS", "--- WiFi ---");
    wifi_init_sta();

    /* 5. 时间同步 (TLS证书校验依赖正确时间) */
    ESP_LOGI("SYS", "--- SNTP ---");
    sntp_sync();

    /* 6. 安全 */
#if KEY_EXCHANGE_ENABLE
    ESP_LOGI("SYS", "--- 安全 ---");
    if (key_layer_init()) {
        ESP_LOGI("SYS", "ECDH+HKDF OK");
    } else {
        ESP_LOGW("SYS", "ECDH+HKDF FAIL");
    }
    key_layer_reset_boot();
#endif

    /* 6. 任务 */
    ESP_LOGI("SYS", "--- 任务 ---");
    ESP_LOGI("SYS", "WiFi SSID : %s", g_pairing_config.wifi_ssid);
    ESP_LOGI("SYS", "协议传输  : %s", g_pairing_config.transport);
    ESP_LOGI("SYS", "MQTT      : %s (%s, TLS:%s)",
             g_pairing_config.broker_url,
             PROTO_ENABLE_MQTT ? "ON" : "OFF",
             MQTT_USE_TLS() ? "ON" : "OFF");
    ESP_LOGI("SYS", "HTTP      : %s (%s, TLS:%s)",
             g_pairing_config.http_url,
             PROTO_ENABLE_HTTP ? "ON" : "OFF",
             strncmp(g_pairing_config.http_url, "https", 5) == 0 ? "ON" : "OFF");
    ESP_LOGI("SYS", "数据加密  : %s",
             CRYPTO_ENABLE ? (crypto_get_mode() ? "SM4-GCM" : "AES-256-GCM") : "OFF");

    xTaskCreate(mqtt_task,      "mqtt",      MQTT_TASK_STACK_SIZE,
                NULL, MQTT_TASK_PRIORITY, NULL);
#if PROTO_ENABLE_HTTP
    xTaskCreate(http_task,      "http",      HTTP_TASK_STACK_SIZE,
                NULL, HTTP_TASK_PRIORITY, NULL);
#endif
    xTaskCreate(cli_task,       "cli",       4096,
                NULL, 5, NULL);

    ESP_LOGI("SYS", "========== 启动完成 ==========");
    ESP_LOGI("SYS", "串口CLI就绪 — 输入 help 查看命令");
}

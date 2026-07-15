# ESP32 空调控制器 — 实现总结

> 最后更新：2026-07-16 | 基于 ESP-IDF v6.0.1 + ESP32-S3

---

## 一、项目概述

ESP32-S3 空调控制器，通过**红外学习模块（ZJ-IR-V2）**控制空调，具备**三层安全加密**、**MQTT/HTTP 双通道**、**烟雾+水浸报警**功能。

---

## 二、硬件引脚

| 外设 | 芯片/接口 | 引脚 |
|------|----------|------|
| 红外 TX | UART2 | GPIO16 |
| 红外 RX | UART2 | GPIO17 |
| 烟雾传感器 | ADC1_CH3 | GPIO4 |
| 水浸传感器 | ADC1_CH4 | GPIO5 |
| 蜂鸣器 | GPIO输出 | GPIO18 |
| 调试串口 | UART0 | 板载USB |
| 配网通信 | USB Serial/JTAG | Type-C口 |

---

## 三、文件结构

```
main/
├── main.c           # app_main 入口 + ac_apply_state 红外翻译
├── main_config.h    # 全局配置/引脚/证书/数据类型/TAG
├── alarm.c/h        # 烟雾+水浸 ADC 读取 + 阈值报警 + 蜂鸣器
├── ir_learning.c/h  # 红外模块 UART 驱动 + 学习/发送协议
├── pairing.c/h      # 串口配网 (AA55帧协议 + CRC16 + NVS)
├── wifi_app.c/h     # WiFi STA 连接
├── mqtt_app.c/h     # MQTT 上报 + 指令解析 + 密钥协商
├── http_app.c/h     # HTTP POST 上报 + GET 命令轮询
├── crypto_layer.c/h # AES-256-GCM (PSA) + SM4-GCM (纯软件)
├── key_layer.c/h    # ECDH P-256 + HKDF-SHA256 + NVS
└── CMakeLists.txt
```

---

## 四、FreeRTOS 任务

| 任务 | 栈 | 优先级 | 职责 |
|------|-----|--------|------|
| mqtt_task | 10240 | 4 | MQTT 加密上报 + 指令处理 + IR 学习 + 密钥轮换 |
| http_task | 10240 | 3 | HTTP POST 上报 + GET 命令轮询 |

alarm_read() 在两个任务循环中都被调用，不受协议切换影响。

---

## 五、三层安全

| 层 | 技术 | 说明 |
|----|------|------|
| 传输层 | MQTTS / HTTPS (TLS 1.2) | 自签 CA 证书，端口 8884/3444 |
| 数据层 | AES-256-GCM / SM4-GCM | 运行时切换，加密所有业务数据 |
| 密钥层 | ECDH P-256 + HKDF-SHA256 | 30min 轮换，NVS 持久化，learn-all 期间暂停 |

---

## 六、AC 控制协议

### 按键映射（红外模块索引 1~6）

| 索引 | 按键 | 枚举 | 说明 |
|------|------|------|------|
| 1 | 开机 | AC_KEY_ON | 独立开 |
| 2 | 关机 | AC_KEY_OFF | 独立关 |
| 3 | 温度+ | AC_KEY_TEMP_UP | |
| 4 | 温度- | AC_KEY_TEMP_DN | |
| 5 | 制冷 | AC_KEY_COOL | |
| 6 | 制热 | AC_KEY_HEAT | |

### 大禹 → ESP32（加密到 dayu/cmd 或 esp32/ac）

```json
{"cmd":"ac","power":true,"temp":24,"mode":"cool","seq":1}
```

### ac_apply_state 翻译逻辑

1. 当前关机 + 目标开机 → 发 index=1（开机）
2. 当前开机 + 目标关机 → 发 index=2（关机）
3. 开机状态下：
   - mode 变化 → 发 index=5（制冷）或 index=6（制热）
   - temp 变化 → 计算差值，发 N 次 index=3（温度+）或 index=4（温度-）

### ESP32 → 大禹 ACK

```json
{"type":"ack","cmd":"ac","ok":true,"power":true,"temp":24,"mode":"cool","seq":1}
```

---

## 七、IR 学习模式

### learn-all 流程

```
大禹发 {"cmd":"ir","action":"learn-all","seq":1}
  → ESP32 ACK: "learning 1~6, ~6min"
  → 逐键: index=1(开机) 等65秒 → ACK ok → 等3秒 → index=2 → ...
  → 超时: ACK ok:false msg:timeout → 自动跳过
  → 6键完成
```

| 大禹指令 | 说明 |
|----------|------|
| `{"cmd":"ir","action":"learn-all","seq":N}` | 一键学习 1→6 |
| `{"cmd":"ir","action":"learn","index":N,"seq":N}` | 单独学习第 N 键 |
| `{"cmd":"ir","action":"send","index":N}` | 测试发射 |
| `{"cmd":"ir","action":"read","index":N}` | 读取编码 |
| `{"cmd":"ir","action":"format"}` | 清除全部编码 |

### 注意事项

- per-key ACK 的 seq 使用 learn-all 的原始 seq，按 index 区分键位
- learn-all 期间禁止 30min 密钥轮换，避免 ACK 解密失败
- 红外编码存在红外模块 Flash 中，掉电不丢，换 ESP32 固件不丢

---

## 八、烟雾+水浸报警

### 阈值（alarm.h）

```c
#define SMOKE_THRESHOLD_RAW  2000   // 活性高: raw > 2000 触发
#define WATER_THRESHOLD_RAW  2000   // 活性低: 0 < raw < 2000 触发
#define ALARM_HYSTERESIS     150    // 回差防振荡
```

### 报警流程

```
传感器超阈值 → 蜂鸣器GPIO18响 + 持续发 {"type":"alarm",...} 大禹
     ↓
大禹回执 {"type":"ack","cmd":"alarm","action":"received",...}
     ↓
大禹决定解除 → 发 {"cmd":"alarm","action":"off","seq":N}
     ↓
ESP32 → alarm_clear() → 蜂鸣器关 + 回复 ACK
```

### 报文格式

**报警事件（持续发送）：**
```json
{"type":"alarm","dev":"esp32","smoke":{"alarm":false,"raw":500,"voltage":0.40},"water":{"alarm":true,"raw":1100,"voltage":0.89}}
```

**常规上报（每秒，含 alarm 标志）：**
```json
{"proto":"mqtt","dev":"esp32","power":false,"temp":26,...,"smoke":{"raw":500,"voltage":0.40,"alarm":false},"water":{"raw":1100,"voltage":0.89,"alarm":true}}
```

---

## 九、MQTT Topic 架构

| Topic | 方向 | 说明 |
|-------|------|------|
| `esp32/ac` | 双向 | AC 状态 + 报警事件 + ACK + AC 指令 |
| `dayu/cmd` | 大禹→ESP32 | 通用指令（proto/crypto/alarm 解除/IR 学习） |
| `key/ecdh/pub/{deviceId}` | 双向 | ECDH 公钥交换 |

---

## 十、协议切换

| 指令 | 说明 |
|------|------|
| `{"cmd":"proto","val":"mqtt"}` | 切到 MQTT |
| `{"cmd":"proto","val":"http"}` | 切到 HTTP |
| `{"cmd":"crypto","val":"aes"}` | 切到 AES-256-GCM |
| `{"cmd":"crypto","val":"sm4"}` | 切到 SM4-GCM |

启动默认 MQTT + SM4，后续可按需切换。所有模块（AC、报警、IR 学习）共用同一套加密路径。

---

## 十一、串口配网

AA55 帧协议，大禹通过 Type-C 口配网：

```
0x10(ENTER_CONFIG) → 0x11(ACK) → 0x20(CONFIG_SET) → 0x21(ACK) → 0x50(REBOOT)
```

CONFIG_SET JSON：
```json
{"ssid":"WiFi","password":"密码","brokerUrl":"mqtts://192.168.3.5:8884","httpBridge":"https://192.168.3.5:3444","deviceId":"esp32","crypto":"sm4","transport":"mqtt"}
```

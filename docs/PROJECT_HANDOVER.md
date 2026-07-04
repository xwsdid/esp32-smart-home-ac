# ESP32 项目完整交接文档

> 最后更新: 2026-07-04 | HTTP通道建设中, 其他功能已验证通过

---

## 一、项目概述

ESP32-S3 传感器采集 + 三层安全加密 + 大禹终端 MQTT 通信系统。

- **芯片**: ESP32-S3
- **IDE**: ESP-IDF v6.0.1 + VS Code 扩展
- **WiFi**: 路由器 HUAWEI-1GRK2Z / a9123456
- **大禹 Broker**: 192.168.3.5:8883 (TLS) / 1883 (明文)
- **编译工具**: xtensa-esp-elf-gcc 15.2.0, cmake + ninja
- **ESP-IDF 位置**: `C:\esp\v6.0.1\esp-idf`
- **工具链位置**: `C:\Espressif\tools\`
- **当前 COM 口**: COM9 (可能需要查设备管理器确认)

### 开发环境注意

- Git Bash (MinGW) 不支持 idf.py，需要 VS Code 里点击构建按钮，或用 `cmd.exe` 绕过
- 编译有时会报 GCC segfault（esp_lcd_panel_rgb.c），重试即可
- 项目从 `main_project/main_project` 重命名为 `main_project/main_project-fen`，compile_commands.json 已修复

---

## 二、项目文件结构

```
main_project-fen/
├── main/
│   ├── main.c              (100行) app_main + system_init + 全局变量定义 + dbg_uart
│   ├── main_config.h              所有 #define / typedef / TAG / extern 声明 / 传感器引脚 / 证书
│   ├── sensors.c/h         (300行) PIR + GY-30 BH1750 + SHT31 温湿度 + sensor_task
│   ├── wifi_app.c/h        (100行) wifi_init_sta + wifi_event_handler
│   ├── mqtt_app.c/h        (450行) mqtt_task + mqtt_event_handler + LED/门锁/crypto 指令解析
│   ├── http_app.c/h         (250行) HTTP数据上报(POST base64加密JSON) + 命令轮询(GET + 解密)
│   ├── actuator.c/h        (100行) led_gpio_init + actuator_task + LED/门锁控制锁
│   ├── crypto_layer.c/h    (450行) AES-256-GCM (PSA Crypto) + SM4-GCM (纯软件) + 运行时切换
│   ├── key_layer.c/h       (240行) ECDH P-256 + HKDF-SHA256 + NVS + 密钥轮换
│   ├── CMakeLists.txt              编译配置 (SRCS + REQUIRES)
│   └── idf_component.yml           MQTT 依赖 espressif/mqtt
├── docs/
│   ├── ESP32_MQTT_Dayu_对接说明.md
│   ├── ESP32_项目总结_与大禹对接方案.md
│   └── PROJECT_HANDOVER.md (本文件)
├── build/                  编译产物 (build_output.txt, build_error.txt)
├── sdkconfig               硬件配置 (esp32s3, WiFi, mbedtls, lwip)
├── CMakeLists.txt          顶层 CMake (include IDF project.cmake)
├── dependencies.lock       组件依赖锁文件
├── test_dayu.py            PC 端大禹模拟器 (MQTT + HTTP 双通道)
├── mosquitto_clean.conf    本地 MQTT Broker 配置
└── .vscode/
    ├── settings.json        IDF 配置 (端口 COM9, clangd, flash)
    └── c_cpp_properties.json
```

---

## 三、硬件引脚

| 外设           | 芯片                   | 引脚                                  |
| -------------- | ---------------------- | ------------------------------------- |
| PIR 人体红外   | SR602                  | GPIO13                                |
| 光照传感器     | GY-30 BH1750 (I2C)     | SDA=GPIO12, SCL=GPIO11                |
| 温湿度传感器   | SHT31 (UART1)          | RX=GPIO4, TX=GPIO5                    |
| LED 执行器     | GPIO                   | GPIO21, 高电平亮 (`LED_ON_LEVEL=1`) |
| 调试串口       | UART0                  | 板载 USB 转串口                       |
| **门锁** | **暂无硬件引脚** | 当前只做状态记录                      |

---

## 四、软件开关总览

```c
// main_config.h
#define WIFI_SSID           "HUAWEI-1GRK2Z"
#define WIFI_PASS           "a9123456"
#define MQTT_USE_TLS        1        // 传输层 TLS (mqtts://8883)
#define CRYPTO_ENABLE       1        // 数据层加密 (AES/SM4)
#define KEY_EXCHANGE_ENABLE 1        // 密钥层 ECDH+HKDF
#define PROTO_ENABLE_MQTT   1        // MQTT 协议
#define PROTO_ENABLE_HTTP   1        // HTTP 协议 (已开启)
#define PROTO_ENABLE_COAP   0        // CoAP 协议 (预留)
#define DEVICE_ID           "esp32"  // 设备 ID

// crypto_layer.h
#define CRYPTO_USE_SM4_DEFAULT  1   // 默认 SM4 (0=AES)

// key_layer.h
#define KEY_ROTATE_INTERVAL_SEC  1800  // 30分钟密钥轮换
```

---

## 五、MQTT Topic

| Topic                  | 方向        | 说明                     |
| ---------------------- | ----------- | ------------------------ |
| `esp32/sensor`       | ESP32→大禹 | 传感器数据 (加密 binary) |
| `dayu/cmd`           | 大禹→ESP32 | 控制指令 (加密 binary)   |
| `key/ecdh/pub/esp32` | 双向        | ECDH 公钥交换            |

---

## 六、数据格式

### 加密线格式（AES/SM4 通用）

```
[IV(12B)] [AUTH_TAG(16B)] [CIPHERTEXT(NB)]
```

加密前明文 JSON → `crypto_aes_encrypt()` → 拼成上面的线格式 → MQTT publish。

### ESP32→大禹：传感器上报（加密前明文）

```json
{
  "proto": "mqtt",
  "dev": "esp32",
  "temp": 26.1,
  "hum": 47.3,
  "lux": 320.5,
  "pir": 1,
  "led": 1,
  "ledLock": {"owner": "dayu", "priority": 10, "ttlMs": 4321},
  "door": 0,
  "locked": 0
}
```

### 大禹→ESP32：LED 控制

```json
{"cmd":"led","val":1,"source":"dayu","priority":10,"lockMs":5000,"seq":1}
```

### 大禹→ESP32：门锁控制

```json
{"cmd":"door","val":1,"userId":"...","userName":"...","score":0.823}
```

### 大禹→ESP32：算法切换

```json
{"cmd":"crypto","val":"aes"}    // 切到 AES
{"cmd":"crypto","val":"sm4"}    // 切到 SM4
```

### ESP32→大禹：ACK 回复

```json
// LED ACK
{"type":"ack","cmd":"led","ok":true,"val":1,"source":"esp32","appliedSource":"dayu","priority":10,"lockMs":5000,"seq":1}

// 门锁 ACK
{"type":"ack","cmd":"door","ok":true,"val":1,"locked":false,"source":"esp32","seq":1}

// 算法切换 ACK
{"type":"ack","msg":"switched to AES"}
```

---

## 七、三层安全体系

### 传输层 — MQTT over TLS

- **证书**: 大禹自签 CA 证书，PEM 格式，硬编码在 `s_mqtt_ca_cert`
- **端口**: 8883 (mqtts://)
- **开关**: `MQTT_USE_TLS 1`
- **代码位置**: main_config.h 证书, wifi_app.c URI 构造

### 数据层 — AES-256-GCM / SM4-GCM

- **AES**: 基于 PSA Crypto (mbedtls 4.x)，密钥 32 字节
- **SM4**: 纯软件实现（mbedtls 4.x 不含 SM4），含 S-box + 密钥扩展 + GCM + GHASH
- **GHASH**: 使用 bit-reflect 约定（和大禹 Node.js 库一致），GF128 乘法严格对齐 mbedtls 算法
- **运行时切换**: `crypto_set_mode(true/false)`，大禹发 `{"cmd":"crypto","val":"aes/sm4"}` 触发
- **密钥**: 初始为测试静态密钥，ECDH 协商后动态替换
- **代码位置**: crypto_layer.c/h

### 密钥层 — ECDH + HKDF + NVS

- **ECDH**: P-256 (secp256r1)，PSA Crypto 实现
- **公钥格式**: 未压缩 65 字节 (`0x04 || x(32B) || y(32B)`)，原始二进制
- **HKDF**: SHA-256, Salt=`C0FFEECAFEBABEDACEDEADBEEFFEEDFA` (16B, 固定)
  - Info `"aes-key"` → AES-256 key (32B)
  - Info `"sm4-key"` → SM4 key (16B)
- **NVS**: 密钥持久化到 Flash (namespace `key_store`)
- **密钥轮换**: 30 分钟自动重新协商（mqtt_task 主循环中检查）
- **自过滤**: 收到 topic `key/ecdh/pub/esp32` 的消息时，payload == 自己公钥则跳过
- **Topic**: `key/ecdh/pub/{deviceId}` 格式，支持多设备独立协商
- **代码位置**: key_layer.c/h, mqtt_app.c (轮换逻辑)

### HKDF 重要笔记

- PSA Crypto HKDF 中 Salt 必须在 Secret 之前输入
- 每个派生密钥需要独立的 HKDF operation（不能在一个 operation 里换 INFO 重复派生）
- Error `-137` = `PSA_ERROR_INSUFFICIENT_MEMORY`

---

## 八、控制锁机制

大禹 LED/门锁控制使用优先级锁，防止本地自动逻辑覆盖远程控制。

- 大禹指令到达 → 设置 GPIO + 记录 `led_lock`/`door_lock`
- actuator_task 每 200ms 检查锁：如果 `owner != "" && remaining > 0 && priority >= 10` → 跳过本地控制
- 锁过期后本地自动逻辑恢复
- sensor JSON 带 `ledLock.ttlMs` 实时反馈锁剩余时间

---

## 九、已知问题 & 待办

### ✅ 已完成

- 三层安全 (TLS + AES/SM4 + ECDH+HKDF) 全部和大禹联调通过
- MQTT 双向加密通信
- AES/SM4 运行时切换
- LED 控制 + 控制锁 + ACK
- 门锁控制 + ACK（仅状态记录，无硬件引脚）
- 传感器采集 (SHT31/GY-30/PIR)
- 代码拆分 6 模块（extern 声明在 main_config.h，全局变量真定义在 main.c）
- 日志模块化输出 (WiFi/安全/任务分节)
- UDP 代码全部删除
- 密钥 30 分钟自动轮换
- SM4-GCM GHASH bit-reflect 和大禹 Node.js 对齐
- HTTP 数据上报(POST base64加密JSON) + 命令轮询(GET) 已实现
- HTTP LED 指令解密成功, AC/proto/crypto 指令待大禹排查

### ❌ 待完成

| # | 任务                              | 优先级 | 说明                                                                                                                  |
| - | --------------------------------- | ------ | --------------------------------------------------------------------------------------------------------------------- |
| 1 | **NVS 配网 + 串口配对模式** | 🔴     | WiFi/Broker 配置存 NVS，重启免配。启动 2-3 秒串口按键进入配对，上位机发 JSON 配网。上次实现被回退了，逻辑需要重新设计 |
| 2 | **门锁硬件引脚**            | 🔴     | 当前只有状态记录，需要连接物理门锁模块 (继电器/电机) 并配 GPIO                                                        |
| 3 | **HTTP 协议**               | 🟡     | http_task已实现POST加密传感器+GET轮询命令。LED指令正常,但AC/proto/crypto指令HTTP解密失败(同一把密钥LED能解其他不能) |
| 3.1 | **HTTP非LED指令解密失败** | 🔴     | 自测29B SM4-GCM加解密PASS。MQTT通道正常。疑大禹对不同指令走不同加密路径,待大禹排查                                 |
| 4 | **CoAP 协议**               | 🟢     | 预留，不需要                                                                                                          |
| 5 | **多 ESP32 支持**           | 🟡     | Topic 已支持 deviceId (`key/ecdh/pub/{id}`)，但需测试多个设备同时在线                                               |
| 6 | **GY-30 传感器**            | 🟢     | 已正常工作，偶尔读取失败属正常                                                                                        |
| 7 | **DRAM 优化**               | 🟢     | 当前 30%，编译后的代码在 Flash，DRAM 主要被 WiFi+lwip+TLS 占用                                                        |

### ⚠️ 注意事项

1. **`static` 变量不能跨文件**：全局共享变量 (s_sys_mutex, s_sys_data, s_i2c_bus 等) 在 main_config.h 是 `extern` 声明，真定义在 main.c
2. **TAG 变量仍是 `static`**：每个 .c 文件各自定义需要的 TAG，互不干扰
3. **dbg_uart_init()** 配置 UART0 用于传感器 debug 输出，ESP-IDF 控制台日志用另一个通道
4. **Beacon 自动发现已删除**：broker IP 现在是硬编码 `192.168.3.5`
5. **Git 最新 commit**: `b69d527` — "fix: extern var fix"

---

## 十、编译 & 烧录

### 编译

VS Code 里点击 ESP-IDF 扩展的**构建按钮**（火炬图标）。关键文件：

- `main/CMakeLists.txt` 列出了所有 SRCS
- `idf_build.bat` 是 cmd 构建脚本（绕过 Git Bash 限制）
- `dependencies.lock` 锁定 `espressif/mqtt` 版本

### 烧录

```powershell
# 监视器开着的话先关掉 (Ctrl+])
idf.py -p COM9 flash monitor
```

### 新对话快速启动

1. 检查 COM 口：设备管理器 → 端口
2. 更新 `.vscode/settings.json` 中的 `idf.portWin`
3. `idf.py build` 或 VS Code 构建按钮
4. `idf.py -p COMx flash monitor`

---

## 十一、大禹联调关键参数

| 参数           | 值                                    |
| -------------- | ------------------------------------- |
| ESP32 IP       | DHCP 自动分配 (192.168.3.x)           |
| 大禹 Broker IP | beacon 自动发现 / 硬编码 192.168.3.5  |
| MQTT TLS 端口  | 8883                                  |
| CA 证书        | 大禹自签 PEM (硬编码在 main_config.h) |
| Topic 上报     | `esp32/sensor`                      |
| Topic 指令     | `dayu/cmd`                          |
| Topic 密钥     | `key/ecdh/pub/esp32`                |
| 加密算法       | SM4-GCM (当前默认)                    |
| ECDH 曲线      | P-256 (secp256r1)                     |
| 公钥格式       | 65B 未压缩, 原始二进制                |
| HKDF Salt      | `C0FFEECAFEBABEDACEDEADBEEFFEEDFA`  |

---

## 十二、Git 历史（从近到远）

```
b542f1b docs: 更新PROJECT_HANDOVER — HTTP状态/LED/AC解密问题/最新开关配置
8637af0 wip: HTTP命令轮询完成, LED指令可解密, AC/proto/crypto解密失败待排查
46ab792 wip: HTTP命令轮询已收到LED指令, 其他指令解密失败待排查
563cd6c docs: 完整项目交接文档 — 架构/硬件/协议/安全/待办/Git历史
b69d527 fix: extern var fix
0dfb92c refactor: 拆分main.c为6个模块文件 (sensors/wifi/mqtt/actuator/config)
f795d24 refactor: 整理初始化日志, 模块化输出结构 (WiFi/安全/任务分节)
2fdbee8 chore: 删除UDP相关代码, 精简项目 (Beacon/LED控制锁保留)
77c2afd feat: 密钥层ECDH+HKDF联调通过 — 三层安全全部验证成功
171cbfc feat: 密钥层ECDH联调就绪 — topic带deviceId, 自过滤, 动态密钥更新crypto层
86a4f15 feat: 传输层TLS — 大禹CA证书已配置, mqtts://192.168.3.5:8883
547c38e refactor: 合并sm4代码到crypto_layer, 删除sm4.c/h独立文件
3d7a342 feat: AES/SM4运行时动态切换
3799afa chore: 清理SM4自测代码, 恢复static函数, 准备联调
fe97a47 feat: SM4-GCM加密双向通信验证通过
```

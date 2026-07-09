# ESP32-S3 智能家居传感终端

ESP32-S3 传感器采集 + 三层安全加密 + 大禹终端 MQTT/HTTP 双通道通信系统。

## 技术栈

- **芯片：** ESP32-S3
- **IDE：** ESP-IDF v6.0.1 + VS Code
- **RTOS：** FreeRTOS
- **加密：** PSA Crypto (mbedtls 4.x) + SM4-GCM 纯软件实现
- **协议：** MQTT (espressif/mqtt) + HTTP (esp_http_client)
- **安全：** TLS 1.2 + AES-256-GCM / SM4-GCM + ECDH P-256 + HKDF-SHA256

## 硬件引脚

| 外设 | 芯片 | 接口 | 引脚 |
|------|------|------|------|
| PIR 人体红外 | SR602 | GPIO | GPIO13 |
| 光照传感器 | GY-30 BH1750 | I2C | SDA=GPIO12, SCL=GPIO11 |
| 温湿度传感器 | SHT31 | UART1 | RX=GPIO4, TX=GPIO5 |
| LED 执行器 | GPIO | 输出 | GPIO21 |

## 快速开始

### 编译

```bash
idf.py build
```

或在 VS Code 中点击 ESP-IDF 扩展的构建按钮。

### 烧录

```bash
idf.py -p COM9 erase-flash
idf.py -p COM9 flash
```

### 配网

1. Type-C 口接大禹设备，COM 口接 PC
2. 大禹点"自动探测"
3. ESP32 上电 / Reset
4. 大禹依次点"发送配置" → "保存重启"
5. ESP32 重启后自动连 WiFi/MQTT

## 项目结构

```
├── main/
│   ├── main.c              # app_main 入口
│   ├── main_config.h       # 全局配置、引脚、证书
│   ├── pairing.c/h         # 串口配网 (AA55 帧协议 + NVS)
│   ├── sensors.c/h         # PIR + GY-30 + SHT31 采集
│   ├── wifi_app.c/h        # WiFi STA 连接
│   ├── mqtt_app.c/h        # MQTT 上报 + 指令解析
│   ├── http_app.c/h        # HTTP POST/GET 上报
│   ├── actuator.c/h        # LED 控制 + 控制锁
│   ├── crypto_layer.c/h    # AES-256-GCM + SM4-GCM
│   ├── key_layer.c/h       # ECDH + HKDF + NVS + 密钥轮换
│   └── CMakeLists.txt
├── tools/
│   └── pairing_simulator.py # PC 端大禹帧协议模拟器
├── docs/
│   └── 项目总结_完整技术文档.md
└── sdkconfig                # ESP-IDF 配置
```

## 三层安全

| 层 | 技术 | 说明 |
|----|------|------|
| 传输层 | MQTTS / HTTPS (TLS 1.2) | 自签 CA 证书，通信全程加密 |
| 数据层 | AES-256-GCM / SM4-GCM | 端到端加密+认证，运行时切换 |
| 密钥层 | ECDH P-256 + HKDF-SHA256 | 动态密钥协商，30min 轮换，NVS 持久化 |

## MQTT Topics

| Topic | 方向 | 说明 |
|-------|------|------|
| `esp32/sensor` | ESP32 → 大禹 | 传感器加密上报 |
| `dayu/cmd` | 大禹 → ESP32 | 控制指令 |
| `key/ecdh/pub/{id}` | 双向 | ECDH 公钥交换 |
| `esp32/status` | ESP32 → 大禹 | Boot 通知 |

## 配网帧协议

```
AA 55 | ver | type | seq | len(2B BE) | payload | CRC16(2B LE)
CRC16 MODBUS (poly=0x8005), 覆盖 ver~payload
```

## 许可证

MIT

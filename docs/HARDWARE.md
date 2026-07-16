# ESP32-S3 智能家居系统 — 硬件清单

> 最后更新：2026-07-16

---

## 一、系统拓扑

```
┌─────────────────────────────────────────────────────────┐
│                    大禹智能终端 (OpenHarmony)              │
│                    WiFi AP / MQTT Broker                  │
│                  mqtts://192.168.3.5:8884                 │
│                  https://192.168.3.5:3444                 │
└──────┬──────────────────────────────┬───────────────────┘
       │ USB Type-C                    │ USB Type-C
       │ (配网 + 调试)                  │ (配网 + 调试)
┌──────┴──────────────┐    ┌──────────┴──────────────────────┐
│   ESP32-S3 #1       │    │   ESP32-S3 #2                    │
│   空调控制器 (AC)     │    │   传感器采集板 (Sensor)           │
│   ESP_air_condition │    │   main_project-fen               │
│                     │    │                                  │
│  ├ ZJ-IR-V2 (红外)   │    │  ├ GY-30 BH1750 (光照)          │
│  ├ MH MQ Sensor (烟雾)│   │  ├ SHT31 (温湿度)               │
│  ├ MH-RD (水浸)      │    │  ├ SR602 PIR (人体红外)         │
│  └ 蜂鸣器            │    │  ├ LED1 (照明执行器)            │
│                     │    │  ├ 门锁继电器 (GPIO14)           │
│                     │    │  └ 门磁传感器 (GPIO15)           │
└─────────────────────┘    └─────────────────────────────────┘
```

---

## 二、ESP32-S3 #1 — 空调控制器

**固件项目**：`ESP_air_condition`

**设备 ID**：`esp32-{BaseMAC}`（如 `esp32-94A990D24D10`）

**能力声明**：`["ac", "ir_learning", "alarm"]`

### 硬件清单

| 硬件 | 型号/芯片 | 接口 | 引脚 | 说明 |
|------|----------|------|------|------|
| 红外学习模块 | ZJ-IR-V2 | UART2, 115200bps | TX=GPIO16, RX=GPIO17 | 学习+发射红外编码，内部 Flash 存储 7 组编码 |
| 烟雾传感器 | MH MQ Sensor Flying fish | ADC1_CH3 | GPIO4 | 模拟量输出，活性高触发报警 |
| 水浸传感器 | MH-RD Raindrops module | ADC1_CH4 | GPIO5 | 模拟量输出，活性低触发报警 |
| 蜂鸣器 | 有源蜂鸣器 | GPIO 输出 | GPIO18 | 高电平响，报警时触发，大禹解除后关闭 |
| 调试/配网 | USB Serial/JTAG | USB | Type-C | 固件烧录 + 串口配网 (AA55帧协议) |

### 传感器阈值

| 传感器 | 触发条件 | 阈值 | 回差 |
|--------|---------|------|------|
| 烟雾 | raw > 2000 | 2000 | 150 |
| 水浸 | 0 < raw < 2000 | 2000 | 150 |

### 红外学习槽位

| 槽位 | 功能 |
|------|------|
| 1 | 开机 |
| 2 | 关机 |
| 3 | 温度+ |
| 4 | 温度- |
| 5 | 制冷 |
| 6 | 制热 |
| 0 | 保留 |

---

## 三、ESP32-S3 #2 — 传感器采集板

**固件项目**：`main_project-fen`

**设备 ID**：`esp32-{BaseMAC}`

**能力声明**：`["sensor", "door", "light"]`

### 硬件清单

| 硬件 | 型号/芯片 | 接口 | 引脚 | 说明 |
|------|----------|------|------|------|
| 光照传感器 | GY-30 BH1750 | I2C, 100kHz | SDA=GPIO12, SCL=GPIO11 | 0~65535 lux |
| 温湿度传感器 | SHT31 | UART1, 9600bps | RX=GPIO4, TX=GPIO5 | 手动轮询模式，Read 命令触发 |
| 人体红外传感器 | SR602 PIR | GPIO 数字量 | GPIO13 | 高电平=有人，低电平=无人 |
| LED 执行器 | LED1 | GPIO 输出 | GPIO21 | 高电平亮 (`LED_ON_LEVEL=1`) |
| 门锁继电器 | — | GPIO 输出 | GPIO14 | `DOOR_HARDWARE_ENABLE=0`（软件禁用） |
| 门磁传感器 | — | GPIO 输入 | GPIO15 | `DOOR_HARDWARE_ENABLE=0`（软件禁用） |
| 调试/配网 | USB Serial/JTAG | USB | Type-C | 固件烧录 + 串口配网 (AA55帧协议) |

---

## 四、配网通信

两块 ESP32 **共用同一套配网方案**：

| 项目 | 参数 |
|------|------|
| 物理接口 | USB Type-C (USB Serial/JTAG) |
| 协议 | AA55 帧协议 |
| 校验 | CRC16 MODBUS (poly=0x8005) |
| 波特率 | 115200 |
| NVS 存储 | `pairing` 命名空间 |

---

## 五、通信协议

### MQTT

| 项目 | 值 |
|------|-----|
| 协议版本 | MQTT 3.1.1 |
| 加密 | TLS 1.2 (CA 证书校验) |
| 端口 | 8884 (单向TLS) |
| Keepalive | 30 秒 |
| QoS | 0 (数据上报) / 1 (ACK) |

### HTTP

| 项目 | 值 |
|------|-----|
| 加密 | TLS 1.2 (CA 证书校验) |
| 端口 | 3444 |
| 数据格式 | JSON + base64 (GCM 加密) |

### 数据加密

| 项目 | 值 |
|------|-----|
| 算法 | AES-256-GCM / SM4-GCM（运行时切换） |
| 密钥协商 | ECDH P-256 + HKDF-SHA256 |
| 轮换周期 | 30 分钟 |

---

## 六、Topic 架构（多设备）

每块 ESP32 使用基于 Base MAC 的唯一 deviceId。

| 用途 | Topic 格式 |
|------|-----------|
| 命令订阅 | `dayu/cmd/{deviceId}` |
| AC 控制器上报 | `device/{deviceId}/ac` |
| 传感器板上报 | `device/{deviceId}/sensor` |
| 设备状态 / device_hello | `device/{deviceId}/status` |
| ACK 回复 | `device/{deviceId}/ack` |
| ECDH 公钥交换 | `key/ecdh/pub/{deviceId}` |
| HTTP 命令轮询 | `GET /api/http/command?deviceId={deviceId}` |

---

## 七、GPIO 占用一览

### ESP32-S3 #1 (AC)

| GPIO | 功能 | 通信方式 | 状态 |
|------|------|----------|------|
| 4 | 烟雾 ADC | ADC (模拟量) | 占用 |
| 5 | 水浸 ADC | ADC (模拟量) | 占用 |
| 16 | 红外 TX | UART2 @115200 | 占用 |
| 17 | 红外 RX | UART2 @115200 | 占用 |
| 18 | 蜂鸣器 | GPIO 数字输出 | 占用 |

### ESP32-S3 #2 (Sensor)

| GPIO | 功能 | 通信方式 | 状态 |
|------|------|----------|------|
| 4 | SHT31 RX | UART1 @9600 | 占用 |
| 5 | SHT31 TX | UART1 @9600 | 占用 |
| 11 | GY-30 SCL | I2C @100kHz | 占用 |
| 12 | GY-30 SDA | I2C @100kHz | 占用 |
| 13 | SR602 PIR | GPIO 数字输入 | 占用 |
| 14 | 门锁继电器 | GPIO 数字输出 | 预留 (软件禁用) |
| 15 | 门磁传感器 | GPIO 数字输入 | 预留 (软件禁用) |
| 21 | LED1 | GPIO 数字输出 | 占用 |

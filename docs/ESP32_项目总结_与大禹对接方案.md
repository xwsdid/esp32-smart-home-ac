# ESP32 项目总结 & 与大禹终端对接方案

> 更新: 2026-06-16 | 验证环境: 路由器 HUAWEI-1GRK2Z (192.168.3.x)

---

## 一、ESP32 端已完成功能

### 1.1 硬件传感器

| 传感器 | 接口 | 引脚 | 代码状态 | 硬件状态 |
|--------|------|------|---------|---------|
| SHT31 温湿度 | UART1 | RX=GPIO4, TX=GPIO5 | ✅ | ⚠️ 另一块板子 |
| GY-30 BH1750 光照 | I2C | SDA=GPIO12, SCL=GPIO11 | ✅ | ⚠️ 另一块板子 |
| PIR SR602 人体红外 | GPIO | GPIO13 | ✅ | ⚠️ 另一块板子 |
| LED 执行器 | GPIO | GPIO21 | ✅ | ⚠️ 另一块板子 |

### 1.2 通信协议（三协议框架）

| 协议 | 开关 | 传输方式 | 验证状态 |
|------|------|---------|---------|
| MQTT | `PROTO_ENABLE_MQTT 1` | publish → Broker → subscribe | ✅ 已通过 |
| HTTP | `PROTO_ENABLE_HTTP 1` | POST /api/sensor | ✅ 已通过 |
| CoAP | `PROTO_ENABLE_COAP 0` | PUT/POST | ❌ 暂未实现 |

### 1.3 三层安全

| 安全层 | 技术 | 开关 | 验证状态 |
|--------|------|------|---------|
| **传输层加密** | MQTT over TLS (mqtts://) | `MQTT_USE_TLS 0` | ⏳ 缺 CA 证书 |
| **数据层加密** | AES-256-GCM / SM4-GCM | `CRYPTO_ENABLE 0` | ⏳ 待开启 |
| **密钥层保护** | ECDH(P-256) + HKDF + NVS | 自动 | ⏳ 需双方协商 |

### 1.4 数据包格式（已定义，待和大禹确认）

**ESP32 → 大禹（所有协议共用此格式）：**

```json
{
  "proto": "mqtt",     // 协议标识: mqtt / http / coap
  "dev":   "esp32",    // 设备标识
  "temp":  27.5,       // 温度 (°C)
  "hum":   46.0,       // 湿度 (%RH)
  "lux":   0.0,        // 光照度 (lux)
  "pir":   0           // 人体检测 (0=无人, 1=有人)
}
```

**大禹 → ESP32（控制指令）：**

```json
{
  "cmd": "led",        // 指令类型
  "val": 1             // 参数 (1=开, 0=关)
}
```

### 1.5 代码开关总览

```c
// ===== WiFi =====
#define WIFI_SSID           "HUAWEI-1GRK2Z"      // 路由器名
#define WIFI_PASS           "a9123456"            // 路由器密码

// ===== 传输层 =====
#define MQTT_BROKER_IP      "192.168.3.7"         // Broker 所在 IP
#define MQTT_BROKER_PORT    1883
#define MQTT_USE_TLS        0                     // 0=明文 1=TLS (需证书)

// ===== 数据层 =====
#define CRYPTO_ENABLE       0                     // 0=明文JSON 1=AES加密
#define CRYPTO_USE_SM4      0                     // 0=AES 1=SM4国密

// ===== 协议开关 =====
#define PROTO_ENABLE_MQTT   1                     // 启用 MQTT
#define PROTO_ENABLE_HTTP   1                     // 启用 HTTP
#define PROTO_ENABLE_COAP   0                     // CoAP 预留
#define UDP_ENABLE          0                     // 调试用, 已禁用

// ===== HTTP 配置 =====
#define HTTP_TARGET_URL     "http://192.168.3.7:8080/api/sensor"
```

### 1.6 项目文件结构

```
main/
├── main.c              # 主程序 (6个任务)
├── crypto_layer.h/c    # 数据层加密 (AES-256-GCM + SM4-GCM)
├── key_layer.h/c       # 密钥层保护 (ECDH + HKDF + NVS)
├── CMakeLists.txt      # 编译配置
└── idf_component.yml   # MQTT 组件依赖

test_dayu.py            # PC端大禹模拟器 (MQTT+HTTP双通道验证)
docs/
├── ESP32_MQTT_Dayu_对接说明.md
└── ESP32_项目总结_与大禹对接方案.md   ← 本文件
```

---

## 二、验证通过的测试（2026-06-16）

### 测试环境

```
路由器: HUAWEI-1GRK2Z
  ├─ PC:     192.168.3.7   (Mosquitto Broker + HTTP Server + test_dayu.py)
  └─ ESP32:  192.168.3.8   (MQTT + HTTP 双通道上报)
```

### 验证结果

```
MQTT:  ESP32 → publish("esp32/sensor") → Mosquitto → test_dayu.py 收到 ✅
         proto=mqtt dev=esp32 temp=0.0°C hum=0.0% lux=0.0lx pir=0

HTTP:  ESP32 → POST /api/sensor → HTTP Server → test_dayu.py 收到 ✅
         proto=http dev=esp32 temp=0.0°C hum=0.0% lux=0.0lx pir=0
```

---

## 三、大禹同学需要做的事情

### 3.1 必须提供

| # | 信息 | 示例 | 用于 |
|---|------|------|------|
| 1 | MQTT Broker IP | `192.168.3.7` | ESP32 连接 |
| 2 | MQTT 端口 | `1883` (明文) / `8883` (TLS) | ESP32 连接 |
| 3 | CA 证书（如果用 TLS） | PEM 格式文件 | 传输层加密 |
| 4 | 数据 Topic | 上报用哪个 topic？指令用哪个 topic？ | 双方对齐 |

### 3.2 需要协商

| # | 协商项 | ESP32 当前值 | 大禹要求 |
|---|--------|------------|---------|
| 5 | 上报数据 Topic | `esp32/sensor` | ? |
| 6 | 下发指令 Topic | `dayu/cmd` | ? |
| 7 | 密钥协商 Topic | `key/ecdh/pub` | ? |
| 8 | 数据格式 | JSON (如上) | ? |
| 9 | 字段名 | temp/hum/lux/pir | ? |
| 10 | 加密算法 | AES-256-GCM + SM4-GCM | ? |
| 11 | 密钥交换方式 | ECDH(P-256) over MQTT | ? |
| 12 | 用哪个协议？ | MQTT + HTTP 都已支持 | 大禹用哪个？ |

### 3.3 大禹端需要实现的代码

无论用什么语言（Python/C++/Java），大禹端需要实现：

```
┌─────────────────────────────────────────┐
│            大禹终端软件                   │
│                                          │
│  1. MQTT 客户端                          │
│     - 连接 Broker                        │
│     - 订阅 "esp32/sensor"               │
│     - 收到数据 → 解析 JSON → 读 proto     │
│     - 发布指令到 "dayu/cmd"              │
│                                          │
│  2. HTTP 服务端 (如果选 HTTP)             │
│     - 监听 POST /api/sensor              │
│     - 收到数据 → 解析 JSON → 读 proto     │
│                                          │
│  3. 数据解析                              │
│     - JSON 解析: data['temp'], ...       │
│     - 如果加密: 先 AES-GCM 解密          │
│                                          │
│  4. ECDH 密钥协商 (如果开启加密)           │
│     - 订阅 "key/ecdh/pub"               │
│     - 收到 ESP32 公钥 → 计算共享密钥       │
│     - 发布自己的公钥                      │
└─────────────────────────────────────────┘
```

**参考代码：** 项目里的 `test_dayu.py` 就是大禹端的参考实现，包含 MQTT 和 HTTP 两种接收方式、JSON 解析、预留给加密解密的入口。

### 3.4 大禹端加密/解密实现参考

开启 `CRYPTO_ENABLE` 后，ESP32 发的数据不再是明文 JSON，而是加密后的二进制包。

**加密前（明文）：**
```json
{"proto":"mqtt","dev":"esp32","temp":27.5,"hum":46.0,"lux":0.0,"pir":0}
```

**加密后（二进制，MQTT payload / HTTP body）：**
```
┌──────────┬───────────┬────────────────────┐
│ IV(12B)  │ TAG(16B)  │ AES-GCM 密文(NB)    │
│ 随机数    │ 认证标签   │ = 明文长度           │
└──────────┴───────────┴────────────────────┘
共 28 + 明文长度 字节
```

**大禹端解密伪代码（Python）：**
```python
from cryptography.hazmat.primitives.ciphers.aead import AESGCM

# 密钥（测试阶段用静态密钥，后面换成 ECDH 动态协商的）
AES_KEY = bytes([0x00,0x01,0x02,...,0x1F])  # 32 bytes, 见 crypto_layer.h

def decrypt(payload: bytes) -> dict:
    iv = payload[:12]           # 前 12 字节
    tag = payload[12:28]        # 接下来 16 字节
    ciphertext = payload[28:]   # 剩余是密文

    aesgcm = AESGCM(AES_KEY)
    plaintext = aesgcm.decrypt(iv, ciphertext + tag, None)
    return json.loads(plaintext)  # 得到 JSON
```

**ESP32 端密钥定义（[main/crypto_layer.h](main/crypto_layer.h)）：**
```c
static const uint8_t CRYPTO_AES_KEY[32] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,
    0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,
    0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F,
};
```

> 注意：测试阶段用这个静态密钥。正式比赛时，ECDH 协商后密钥会动态变化，双方需要同步更新。

---

## 四、ESP32 与大禹连接步骤

### 比赛现场部署

```
         路由器 (插电即可, 不需要外网)
               │
      ┌────────┼────────┐
      │        │        │
    ESP32     PC      大禹
  (传感器)  (Broker)  (终端)
```

### 操作流程

1. **路由器插电**，三台设备都连同一个 WiFi
2. **PC 启动 Mosquitto**（如果大禹自带 Broker 则跳过）
3. **ESP32 上电**，自动连 WiFi → 连 Broker → 开始上报
4. **大禹启动**，连 Broker → 订阅 topic → 收到数据
5. **验证加密**：双方先明文跑通 → 开 `CRYPTO_ENABLE` → 开 `MQTT_USE_TLS`

---

## 五、待完成事项

| # | 事项 | 优先级 | 依赖 |
|---|------|--------|------|
| 1 | 传感器板子烧录最新代码 | 🔴 高 | 无 |
| 2 | 获取大禹 Broker 信息 | 🔴 高 | 大禹同学 |
| 3 | 和同学对齐数据格式 | 🔴 高 | 大禹同学 |
| 4 | 开启 AES 加密验证 | 🟡 中 | 事项 2 |
| 5 | 开启 TLS 传输加密 | 🟡 中 | 大禹提供证书 |
| 6 | ECDH 密钥协商联调 | 🟡 中 | 大禹实现 ECDH |
| 7 | CoAP 协议实现 | 🟢 低 | 无 |
| 8 | GY-30 传感器硬件修复 | 🟢 低 | 硬件 |

---

## 六、Git 版本历史

```
fff6d4b 验证通过: MQTT+HTTP双通道通信成功, Mosquitto本地Broker配置, proto协议标识生效
e286ca4 docs: ESP32项目状态 & 大禹对接需求文档
57a619b feat: 多协议支持 — JSON增加proto/dev标识, 新增HTTP任务, MQTT/HTTP/CoAP可切换
48c754d feat: 密钥层保护 — ECDH协商 + HKDF派生 + NVS存储 + 动态轮换
eb4d025 feat: 传输层TLS + 数据层AES-256-GCM/SM4-GCM加密 (PSA Crypto)
69709b1 feat: 添加 MQTT 任务框架, 预留大禹终端对接接口
c2116bd feat: UDP传感器上报 + WiFi连接 + PC双向通信 (VOFA+验证通过)
```

# ESP32 智能家居空调终端

基于 ESP32-S3 的空调红外控制 + 安防报警 + 窗帘终端。支持 ZJ-IR-V2 红外学习、烟雾/水浸报警、蜂鸣器、步进电机窗帘。通过 WiFi 连接大禹智能终端，MQTT/HTTP 双通道加密通信。

## 硬件

- ESP32-S3 开发板
- ZJ-IR-V2 红外学习模块 (UART2: TX=16, RX=17)
- MH MQ Sensor 烟雾传感器 (ADC: GPIO4)
- MH-RD Raindrops 水浸传感器 (ADC: GPIO5)
- 无源蜂鸣器 (GPIO6, LEDC PWM)
- 报警指示灯 (GPIO18)
- 28BYJ-48 步进电机 + ULN2003 (GPIO7/8/9/10)

## 功能

- 空调红外控制：学习模式录制编码，远程开关/调温/切换模式
- 烟雾报警：浓度超标 → 蜂鸣器 + LED 闪烁 + MQTT 上报
- 水浸报警：检测漏水 → 蜂鸣器 + LED 闪烁 + MQTT 上报
- 窗帘控制：步进电机百分比开合，4 相 8 拍驱动
- 三层安全：TLS + AES-256-GCM/SM4-GCM + ECDH P-256 + HKDF
- 串口配网：AA55 帧协议，deviceId 自动 MAC 生成
- MQTT/HTTP 双通道，运行时热切换

## 快速开始

```bash
idf.py set-target esp32s3
idf.py build
idf.py -p COM11 erase-flash
idf.py -p COM11 flash
```

配网：Type-C 口接大禹 → 大禹自动探测 → 填写 WiFi 密码和 Broker 地址 → 保存重启。

红外学习：大禹空调页面 → 进入学习模式 → 按提示依次按遥控器各键 → 学习完成。

## 目录结构

```
├── main/
│   ├── main.c              # 入口 + AC 状态机
│   ├── main_config.h       # 全局配置/引脚/CA证书
│   ├── pairing.c/h         # 串口配网
│   ├── ir_learning.c/h     # 红外学习模块
│   ├── alarm.c/h           # 烟雾/水浸 + 蜂鸣器
│   ├── stepper.c/h         # 窗帘步进电机
│   ├── mqtt_app.c/h        # MQTT 上报/指令
│   ├── http_app.c/h        # HTTP 上报/轮询
│   ├── wifi_app.c/h        # WiFi STA
│   ├── crypto_layer.c/h    # AES/SM4-GCM
│   ├── key_layer.c/h       # ECDH + HKDF + NVS
│   └── CMakeLists.txt
├── docs/
└── sdkconfig
```

## License

MIT

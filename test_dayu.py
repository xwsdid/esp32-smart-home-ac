#!/usr/bin/env python3
"""
大禹终端模拟器 — 验证 ESP32 三层安全功能

用法:
  pip install paho-mqtt
  python test_dayu.py

功能:
  1. 连接公共 MQTT Broker
  2. 订阅 ESP32 传感器数据 (esp32/sensor)
  3. 订阅密钥协商 (key/ecdh/pub)
  4. 发送模拟大禹指令 (dayu/cmd)
"""
import paho.mqtt.client as mqtt
import json
import time
import struct
import os

# ========== 配置 ==========
BROKER = "broker.emqx.io"
PORT   = 1883

TOPIC_SENSOR = "esp32/sensor"   # ESP32 上报的传感器数据
TOPIC_CMD    = "dayu/cmd"       # 发给 ESP32 的指令
TOPIC_KEY    = "key/ecdh/pub"   # 密钥协商

# ========== MQTT 回调 ==========
def on_connect(client, userdata, flags, rc):
    print(f"[MQTT] 已连接 (rc={rc})")
    client.subscribe(TOPIC_SENSOR, qos=1)
    client.subscribe(TOPIC_KEY, qos=1)
    print(f"[MQTT] 已订阅: {TOPIC_SENSOR}, {TOPIC_KEY}")

def on_message(client, userdata, msg):
    topic = msg.topic
    payload = msg.payload
    plen = len(payload)

    if topic == TOPIC_KEY:
        print(f"\n[密钥协商] 收到 ESP32 公钥 ({plen} 字节)")
        print(f"  首字节: 0x{payload[0]:02X} (应为 0x04 = uncompressed)")
        # 模拟大禹: 回复一个假公钥 (实际应该生成 ECDH 密钥对)
        fake_pubkey = b'\x04' + os.urandom(64)  # 假公钥, 仅验证流程
        client.publish(TOPIC_KEY, fake_pubkey, qos=0)
        print(f"  → 已回复模拟大禹公钥 ({len(fake_pubkey)} 字节)")
        print(f"  (注意: 这是假公钥, ESP32 协商会失败但流程已验证)")

    elif topic == TOPIC_SENSOR:
        print(f"\n[传感器数据] {plen} 字节")
        if plen == 28 + 4:  # IV(12)+TAG(16)+密文? 不对, 纯 JSON 的话...
            pass
        # 尝试当明文 JSON 解析
        try:
            text = payload.decode('utf-8')
            data = json.loads(text)
            print(f"  📡 明文 JSON: temp={data.get('temp')}°C, "
                  f"hum={data.get('hum')}%, "
                  f"lux={data.get('lux')}lx, "
                  f"pir={data.get('pir')}")
        except:
            # 加密数据, 打印 hex
            print(f"  🔒 加密数据 (前32字节): {payload[:32].hex()}")

def on_subscribe(client, userdata, mid, granted_qos):
    print(f"[MQTT] 订阅成功 (mid={mid}, qos={granted_qos})")

# ========== 发送指令 ==========
def send_cmd(client, cmd_json):
    """发送 JSON 指令到 ESP32"""
    payload = json.dumps(cmd_json).encode()
    client.publish(TOPIC_CMD, payload, qos=1)
    print(f"\n[发送指令] {cmd_json}")

# ========== 主函数 ==========
def main():
    client = mqtt.Client(client_id="dayu_simulator")
    client.on_connect = on_connect
    client.on_message = on_message
    client.on_subscribe = on_subscribe

    print(f"连接到 {BROKER}:{PORT} ...")
    client.connect(BROKER, PORT, 60)
    client.loop_start()

    time.sleep(2)

    # 交互菜单
    print("\n" + "="*60)
    print("大禹终端模拟器 — 等待 ESP32 数据...")
    print("命令: led=1(开灯) | led=0(关灯) | quit(退出)")
    print("="*60 + "\n")

    try:
        while True:
            cmd = input("> ").strip().lower()
            if cmd == "quit":
                break
            elif cmd in ("led=1", "led=0", "led1", "led0"):
                val = 1 if "1" in cmd else 0
                send_cmd(client, {"cmd": "led", "val": val})
            elif cmd == "":
                pass
            else:
                print("未知命令, 试试: led=1 / led=0 / quit")
    except KeyboardInterrupt:
        pass

    client.loop_stop()
    client.disconnect()
    print("已退出")

if __name__ == "__main__":
    main()

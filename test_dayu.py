#!/usr/bin/env python3
"""
大禹终端模拟器 — 验证 ESP32 MQTT + HTTP 双通道

用法:
  pip install paho-mqtt
  python test_dayu.py

功能:
  MQTT:  连接 Broker, 订阅 esp32/sensor, 接收数据
  HTTP:  启动本地服务器, 接收 POST /api/sensor
  同时验证两个通道, 看 proto 字段区分 mqtt/http
"""
import paho.mqtt.client as mqtt
import json
import time
import struct
import os
import threading
from http.server import HTTPServer, BaseHTTPRequestHandler

# ========== 配置 ==========
BROKER = "192.168.3.7"   # 本地 Mosquitto Broker (PC)
PORT   = 1883
HTTP_PORT = 8080

TOPIC_SENSOR = "esp32/sensor"
TOPIC_CMD    = "dayu/cmd"
TOPIC_KEY    = "key/ecdh/pub"

# ========== HTTP 服务器 ==========
class DayuHTTPHandler(BaseHTTPRequestHandler):
    def do_POST(self):
        content_len = int(self.headers.get('Content-Length', 0))
        body = self.rfile.read(content_len)
        print(f"\n[HTTP 收到] {self.path} | {content_len} 字节")

        # 尝试解析 JSON
        try:
            data = json.loads(body.decode('utf-8'))
            proto = data.get('proto', '?')
            dev   = data.get('dev', '?')
            temp  = data.get('temp', '?')
            hum   = data.get('hum', '?')
            lux   = data.get('lux', '?')
            pir   = data.get('pir', '?')
            print(f"  proto={proto} dev={dev}")
            print(f"  temp={temp}°C hum={hum}% lux={lux}lx pir={pir}")
        except:
            # 加密数据
            print(f"  🔒 加密数据: {body[:32].hex()}...")
            print(f"  (需开 #define CRYPTO_ENABLE 0 先验明文)")

        resp = b'OK'
        self.send_response(200)
        self.send_header('Content-Type', 'text/plain')
        self.send_header('Content-Length', str(len(resp)))
        self.end_headers()
        self.wfile.write(resp)

    def log_message(self, format, *args):
        pass  # 屏蔽 HTTP 默认日志

def start_http_server():
    server = HTTPServer(('0.0.0.0', HTTP_PORT), DayuHTTPHandler)
    print(f"[HTTP] 服务器启动: http://0.0.0.0:{HTTP_PORT}/api/sensor")
    print(f"  ESP32 的 HTTP_TARGET_URL 应设为: http://<PC_IP>:{HTTP_PORT}/api/sensor")
    server.serve_forever()

# ========== MQTT 回调 ==========
def on_connect(client, userdata, flags, rc):
    print(f"\n[MQTT] 已连接 Broker (rc={rc})")
    client.subscribe(TOPIC_SENSOR, qos=1)
    client.subscribe(TOPIC_KEY, qos=1)

def on_message(client, userdata, msg):
    topic = msg.topic
    payload = msg.payload

    if topic == TOPIC_KEY:
        print(f"\n[密钥协商] 收到 ESP32 公钥 ({len(payload)} 字节)")
        fake_pubkey = b'\x04' + os.urandom(64)
        client.publish(TOPIC_KEY, fake_pubkey, qos=0)
        print(f"  → 已回复模拟公钥")

    elif topic == TOPIC_SENSOR:
        print(f"\n[MQTT 收到] {len(payload)} 字节")
        try:
            data = json.loads(payload.decode('utf-8'))
            proto = data.get('proto', '?')
            dev   = data.get('dev', '?')
            print(f"  proto={proto} dev={dev}")
            print(f"  temp={data.get('temp')}°C hum={data.get('hum')}% "
                  f"lux={data.get('lux')}lx pir={data.get('pir')}")
        except:
            print(f"  🔒 加密数据: {payload[:32].hex()}...")

def on_subscribe(client, userdata, mid, granted_qos):
    print(f"[MQTT] 订阅成功")

# ========== 发送指令 ==========
def send_cmd(client, cmd_json):
    payload = json.dumps(cmd_json).encode()
    client.publish(TOPIC_CMD, payload, qos=1)
    print(f"\n[发送指令] {cmd_json}")

# ========== 主函数 ==========
def main():
    # 启动 HTTP 服务器 (后台线程)
    http_thread = threading.Thread(target=start_http_server, daemon=True)
    http_thread.start()

    # 启动 MQTT 客户端
    client = mqtt.Client(client_id="dayu_simulator")
    client.on_connect = on_connect
    client.on_message = on_message
    client.on_subscribe = on_subscribe

    print(f"连接 MQTT Broker: {BROKER}:{PORT} ...")
    client.connect(BROKER, PORT, 60)
    client.loop_start()
    time.sleep(2)

    print("\n" + "="*60)
    print("大禹模拟器 — MQTT + HTTP 双通道验证")
    print(f"  MQTT: {BROKER}:{PORT} 订阅 {TOPIC_SENSOR}")
    print(f"  HTTP: 0.0.0.0:{HTTP_PORT} POST /api/sensor")
    print("  命令: led=1 | led=0 | quit")
    print("="*60 + "\n")

    try:
        while True:
            cmd = input("> ").strip().lower()
            if cmd == "quit":
                break
            elif cmd in ("led=1", "led=0", "led1", "led0"):
                val = 1 if "1" in cmd else 0
                send_cmd(client, {"cmd": "led", "val": val})
            elif cmd:
                print("命令: led=1 / led=0 / quit")
    except KeyboardInterrupt:
        pass

    client.loop_stop()
    client.disconnect()
    print("已退出")

if __name__ == "__main__":
    main()

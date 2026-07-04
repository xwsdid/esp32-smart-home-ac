#!/usr/bin/env python3
"""
大禹串口配网模拟器 — PC 端测试工具

用法:
  python pairing_simulator.py COM9

功能:
  - 连接 ESP32 串口
  - 发送 AA55 帧协议 (ENTER_CONFIG / CONFIG_SET / REBOOT)
  - 解析并显示 ESP32 回复的帧
  - 全程不需要真大禹, 在 PC 上验证配网协议

帧格式 (大禹约定):
  AA 55 | ver | type | seq | len(2B BE) | payload | CRC16(2B MODBUS, 低字节在前)
"""

import serial
import struct
import sys
import time
import json
import threading

# ========== CRC16 MODBUS ==========
def crc16_modbus(data: bytes) -> int:
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            if crc & 0x0001:
                crc = (crc >> 1) ^ 0xA001
            else:
                crc >>= 1
    return crc & 0xFFFF


# ========== 帧操作 ==========
SYNC1, SYNC2 = 0xAA, 0x55
VER = 0x01

TYPE_ENTER_CONFIG    = 0x10
TYPE_CONFIG_MODE_ACK = 0x11
TYPE_CONFIG_SET      = 0x20
TYPE_CONFIG_ACK      = 0x21
TYPE_CONFIG_SAVE     = 0x30
TYPE_CONFIG_SAVED    = 0x31
TYPE_CONFIG_TEST     = 0x40
TYPE_CONFIG_TEST_RES = 0x41
TYPE_REBOOT          = 0x50
TYPE_ERROR           = 0x7F

TYPE_NAMES = {
    0x10: "ENTER_CONFIG",
    0x11: "CONFIG_MODE_ACK",
    0x20: "CONFIG_SET",
    0x21: "CONFIG_ACK",
    0x30: "CONFIG_SAVE",
    0x31: "CONFIG_SAVED",
    0x40: "CONFIG_TEST",
    0x41: "CONFIG_TEST_RESULT",
    0x50: "REBOOT",
    0x7F: "ERROR",
}


def build_frame(typ: int, seq: int, payload: bytes = b"") -> bytes:
    """构建 AA55 帧"""
    plen = len(payload)
    # ver(1) + type(1) + seq(1) + len(2B BE) + payload
    crc_data = struct.pack(">BBB", VER, typ, seq)
    crc_data += struct.pack(">H", plen)
    crc_data += payload

    crc = crc16_modbus(crc_data)

    frame = bytes([SYNC1, SYNC2]) + crc_data
    frame += struct.pack("<H", crc)  # CRC 低字节在前
    return frame


def parse_frame(data: bytes):
    """尝试从字节流中解析一帧, 返回 (type, seq, payload) 或 None"""
    if len(data) < 9:
        return None

    # 找 AA 55
    for i in range(len(data) - 8):
        if data[i] == SYNC1 and data[i + 1] == SYNC2:
            if i + 9 > len(data):
                return None  # 头部不够

            ver  = data[i + 2]
            typ  = data[i + 3]
            seq  = data[i + 4]
            plen = (data[i + 5] << 8) | data[i + 6]  # 大端

            if i + 9 + plen > len(data):
                return None  # payload 还没收完

            payload = data[i + 7 : i + 7 + plen]
            crc_rx = data[i + 7 + plen] | (data[i + 8 + plen] << 8)

            # 验证 CRC (覆盖 ver..payload)
            crc_calc = crc16_modbus(data[i + 2 : i + 7 + plen])

            name = TYPE_NAMES.get(typ, f"UNKNOWN(0x{typ:02X})")
            payload_str = ""
            if plen > 0:
                try:
                    payload_str = payload.decode("utf-8", errors="replace")
                except:
                    payload_str = payload.hex()

            if crc_calc == crc_rx:
                return (typ, seq, payload, name, payload_str, crc_calc, True)
            else:
                return (typ, seq, payload, name, payload_str, crc_calc, False)

    return None


# ========== 串口读取线程 ==========
def reader_thread(ser: serial.Serial, stop_event: threading.Event):
    """持续读取串口并解析帧"""
    buf = bytearray()
    while not stop_event.is_set():
        try:
            if ser.in_waiting > 0:
                buf.extend(ser.read(ser.in_waiting))
            else:
                time.sleep(0.01)
                continue
        except Exception as e:
            print(f"\n[串口读取错误] {e}")
            break

        # 尝试解析
        while True:
            result = parse_frame(bytes(buf))
            if result is None:
                # 只保留最后 64 字节防止粘包
                if len(buf) > 64:
                    buf = buf[-32:]
                break

            typ, seq, payload, name, pstr, crc, ok = result
            marker = "✓" if ok else "✗ CRC ERROR"
            print(f"\n[ESP32 →] {marker} type=0x{typ:02X}({name}) seq={seq} len={len(payload)}")
            if pstr:
                print(f"           payload: {pstr}")
            if not ok:
                print(f"           期望CRC=0x{crc:04X}")

            # 消费已解析的数据
            plen = len(payload)
            frame_end = buf.find(bytes([SYNC1, SYNC2])) + 9 + plen
            buf = buf[frame_end:]


# ========== 主流程 ==========
def main():
    if len(sys.argv) < 2:
        print("用法: python pairing_simulator.py <COM口>")
        print("  e.g. python pairing_simulator.py COM9")
        sys.exit(1)

    port = sys.argv[1]
    print(f"打开串口 {port} @ 115200 ...")
    ser = serial.Serial(port, 115200, timeout=0.1)
    print(f"已连接: {ser.name}")

    # 启动读取线程
    stop_evt = threading.Event()
    t = threading.Thread(target=reader_thread, args=(ser, stop_evt), daemon=True)
    t.start()

    seq = 0

    # ===== 配置内容 (修改这里的默认值) =====
    config = {
        "ssid":       "HUAWEI-1GRK2Z",
        "password":   "a9123456",
        "brokerUrl":  "mqtts://192.168.3.5:8883",
        "httpBridge": "https://192.168.3.5:3444/api/http/sensor",
        "deviceId":   "esp32",
        "crypto":     "sm4",
        "transport":  "mqtt",
    }

    print("\n" + "=" * 60)
    print("大禹配网模拟器 — 帧协议测试")
    print("=" * 60)
    print()
    print("操作步骤:")
    print("  1. 确保 ESP32 已通过 USB 连到本 PC")
    print("  2. 关闭 VS Code 串口监视器 (Ctrl+])")
    print("  3. ESP32 上电 / 按 Reset")
    print("  4. 立即按 Enter 发送 ENTER_CONFIG (0x10)")
    print("  5. 收到 ACK 后按 Enter 发送 CONFIG_SET")
    print("  6. 收到 ACK 后按 Enter 发送 REBOOT")
    print()

    step = 0
    while True:
        cmd = input("> ").strip().lower()

        if cmd == "q" or cmd == "quit":
            break

        elif cmd == "" or cmd == "go":
            if step == 0:
                # Step 1: ENTER_CONFIG
                seq = (seq + 1) & 0xFF
                frm = build_frame(TYPE_ENTER_CONFIG, seq)
                print(f"\n→ 发送 ENTER_CONFIG (0x10) seq={seq}: {frm.hex(' ')}")
                ser.write(frm)
                print("  等待 ESP32 回复 0x11 ...")
                step = 1

            elif step == 1:
                # Step 2: CONFIG_SET
                seq = (seq + 1) & 0xFF
                payload = json.dumps(config, ensure_ascii=False, separators=(',', ':')).encode("utf-8")
                print(f"\n→ 发送 CONFIG_SET (0x20) seq={seq}")
                print(f"  payload ({len(payload)}B): {payload.decode()}")
                frm = build_frame(TYPE_CONFIG_SET, seq, payload)
                print(f"  帧hex: {frm.hex(' ')}")
                ser.write(frm)
                print("  等待 ESP32 回复 0x21 ...")
                step = 2

            elif step == 2:
                # Step 3: REBOOT
                seq = (seq + 1) & 0xFF
                frm = build_frame(TYPE_REBOOT, seq)
                print(f"\n→ 发送 REBOOT (0x50) seq={seq}: {frm.hex(' ')}")
                ser.write(frm)
                print("  等待 ESP32 回复 0x31 并重启 ...")
                step = 3

            elif step == 3:
                print("配网流程已完成。ESP32 应已重启并正常连接 WiFi/MQTT。")
                print("可以打开 VS Code 监视器看日志。")
                step = 0

        elif cmd == "r" or cmd == "reset":
            step = 0
            print("[状态已重置, 从 ENTER_CONFIG 重新开始]")

        elif cmd == "c":
            # 显示当前配置
            print("\n当前配置 JSON:")
            print(json.dumps(config, indent=2, ensure_ascii=False))
            print()

        elif cmd.startswith("set "):
            # 修改配置: set ssid=xxx
            parts = cmd[4:].split("=", 1)
            if len(parts) == 2:
                key, val = parts[0].strip(), parts[1].strip()
                if key in config:
                    config[key] = val
                    print(f"  {key} = {val}")
                else:
                    print(f"  未知配置项: {key}")

        elif cmd == "help":
            print("""
命令:
  Enter / go   执行下一步
  r / reset    重置流程
  c            显示当前配置
  set key=val  修改配置 (e.g. set ssid=MyWiFi)
  q / quit     退出
""")

    stop_evt.set()
    t.join(timeout=1)
    ser.close()
    print("\n已退出")


if __name__ == "__main__":
    main()

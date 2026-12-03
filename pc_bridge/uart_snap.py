# -*- coding: utf-8 -*-
"""串口日志抓取：监听开发板串口输出，用于确认固件是否收到 BLE 写回调。

用法:
    python uart_snap.py [秒数, 默认10] [串口号, 默认 COM3 或 $STATUS_LED_COM_PORT]

注意: 打开串口通常会让 ESP32-S3 复位一次，bridge.py 会自动重连（约数秒）。
"""
import os
import sys
import time

import serial

seconds = float(sys.argv[1]) if len(sys.argv) > 1 else 10.0
port = sys.argv[2] if len(sys.argv) > 2 else os.environ.get("STATUS_LED_COM_PORT", "COM3")

ser = serial.Serial(port, 115200, timeout=0.2)
ser.dtr = False   # 关键: 尽量不因打开串口而复位板子
ser.rts = False
print("[uart] listening %s for %.1fs ..." % (port, seconds), flush=True)

end = time.time() + seconds
while time.time() < end:
    line = ser.readline()
    if line:
        print(line.decode(errors="replace").rstrip(), flush=True)
ser.close()
print("[uart] done", flush=True)

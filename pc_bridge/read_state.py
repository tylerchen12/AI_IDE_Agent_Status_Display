# -*- coding: utf-8 -*-
"""一次性 BLE 回读脚本：从 ESP32 读取状态特征当前值，用于与 bridge.py 缓存交叉核对。

用法:
    python read_state.py

设备支持多连接，bridge.py 运行时也可直接回读。
    STATUS_LED_DEVICE / STATUS_LED_CHR_UUID 可覆盖默认设备名与特征 UUID。

依赖: bleak (pip install -r requirements.txt)
"""
import asyncio
import os

from bleak import BleakScanner, BleakClient

DEVICE_NAME = os.environ.get("STATUS_LED_DEVICE", "AI_IDE_Status")
CHR_UUID = os.environ.get(
    "STATUS_LED_CHR_UUID", "12345678-1234-5678-1234-56789abcdef1")
STATE_NAMES = {0: "idle", 1: "processing", 2: "attention", 3: "done"}


async def main():
    print("[read] scanning for %s ..." % DEVICE_NAME, flush=True)
    dev = await BleakScanner.find_device_by_name(DEVICE_NAME, timeout=15)
    if dev is None:
        print("[read] device not found (bridge 可能仍占用连接，或设备未广播)", flush=True)
        return
    async with BleakClient(dev, timeout=20) as client:
        data = await client.read_gatt_char(CHR_UUID)
        state = data[0]
        print("[read] firmware state = %d (%s)" % (state, STATE_NAMES.get(state, "?")), flush=True)


if __name__ == "__main__":
    asyncio.run(main())

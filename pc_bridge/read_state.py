# -*- coding: utf-8 -*-
"""状态回读：优先走 bridge 的 HTTP 在线回读，bridge 未运行时直连 BLE。

用法:
    python read_state.py          # bridge 常驻时走 HTTP（不占用第二条 BLE 连接）
    python read_state.py --ble    # 强制直连 BLE（bridge 未运行时用）

背景:
    实测在 Windows 上，bridge 常驻时另开进程直连同一设备会一直卡在
    BleakClient.connect（固件本身支持多连接，手机等其它中心可同时接入）。
    因此默认先问 bridge，绕开这个问题；--ble 分支的每一步都带超时，不会挂死。

    STATUS_LED_BRIDGE_URL / STATUS_LED_DEVICE / STATUS_LED_CHR_UUID 可覆盖默认值。
"""
import argparse
import asyncio
import json
import os
import urllib.request

BRIDGE_URL = os.environ.get(
    "STATUS_LED_BRIDGE_URL", "http://127.0.0.1:8765/state")
DEVICE_NAME = os.environ.get("STATUS_LED_DEVICE", "AI_IDE_Status")
CHR_UUID = os.environ.get(
    "STATUS_LED_CHR_UUID", "12345678-1234-5678-1234-56789abcdef1")
STATE_NAMES = {0: "idle", 1: "processing", 2: "attention", 3: "done"}


def read_via_bridge():
    """GET /state?live=1：由 bridge 在已持有的连接上回读，毫秒级返回。"""
    sep = "&" if "?" in BRIDGE_URL else "?"
    with urllib.request.urlopen(BRIDGE_URL + sep + "live=1", timeout=6) as resp:
        data = json.loads(resp.read() or b"{}")
    return int(data["state"])


async def read_via_ble():
    """直连 BLE 回读；每步都带超时，避免无响应时永久挂住。"""
    from bleak import BleakClient, BleakScanner      # 只有直连模式才依赖 bleak

    print("[read] scanning for %s ..." % DEVICE_NAME, flush=True)
    dev = await asyncio.wait_for(
        BleakScanner.find_device_by_name(DEVICE_NAME, timeout=15), timeout=25)
    if dev is None:
        return None

    # connect 也必须自己包超时：Windows 上被别的进程占用时它不会自己返回
    client = BleakClient(dev, timeout=15)
    try:
        await asyncio.wait_for(client.connect(), timeout=20)
        data = await asyncio.wait_for(client.read_gatt_char(CHR_UUID), timeout=8)
    finally:
        try:
            await asyncio.wait_for(client.disconnect(), timeout=5)
        except Exception:
            pass
    return data[0]


def main():
    parser = argparse.ArgumentParser(description="回读 ESP32 当前状态")
    parser.add_argument("--ble", action="store_true",
                        help="跳过 bridge，直接连 BLE")
    args = parser.parse_args()

    if not args.ble:
        try:
            state = read_via_bridge()
            print("[read] bridge live read -> %d (%s)"
                  % (state, STATE_NAMES.get(state, "?")), flush=True)
            return 0
        except Exception as e:
            print("[read] bridge unavailable (%s), falling back to BLE" % e,
                  flush=True)

    try:
        state = asyncio.run(read_via_ble())
    except Exception as e:
        print("[read] BLE read failed: %s: %s" % (type(e).__name__, e), flush=True)
        return 1
    if state is None:
        print("[read] device not found (设备未上电/未广播)", flush=True)
        return 1
    print("[read] firmware state = %d (%s)"
          % (state, STATE_NAMES.get(state, "?")), flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

# -*- coding: utf-8 -*-
"""QMK / VIA 机械键盘灯光控制（raw HID）

通过 VIA 协议的 raw HID 接口（usage page 0xFF60 / usage 0x61）控制
刷了 QMK/VIA 固件的键盘 RGB 背光：颜色、亮度、灯效模式、速度。

支持的灯效通道:
    rgb_matrix  RGB Matrix 键盘（多数现代 QMK 键盘），默认
    rgblight    旧版 RGB Light 键盘
    backlight   单色背光键盘（只支持亮度/开关）

用法示例:
    python keyboard_light.py --list                     # 列出 HID 设备，找 raw HID
    python keyboard_light.py --state processing         # 应用某个状态的预设灯效
    python keyboard_light.py --color FF3C3C --brightness 200
    python keyboard_light.py --effect 1 --speed 128 --save

依赖: hidapi (pip install -r requirements.txt)
"""
import argparse
import json
import os
import sys
import threading
import time

try:
    import hid
except ImportError:      # 未安装 hidapi 时仍可导入本模块，open() 时再报错
    hid = None

REPORT_LEN = 32          # VIA raw HID 报文长度（含 report id）
CMD_GET_PROTOCOL = 0x07
CMD_SET_VALUE = 0x0D
CMD_GET_VALUE = 0x0E
CMD_SAVE = 0x0F

# custom channel 编号（QMK quantum/via.h）
CHANNELS = {
    "rgblight": 1,
    "backlight": 2,
    "rgb_matrix": 3,
}

# custom value 编号（QMK quantum/via.c）
VAL_BRIGHTNESS = 1
VAL_EFFECT = 2
VAL_SPEED = 3
VAL_COLOR = 4

RAW_HID_USAGE_PAGE = 0xFF60
RAW_HID_USAGE = 0x61

STATE_NAMES = {0: "idle", 1: "processing", 2: "attention", 3: "done"}

# 默认状态预设：颜色(0xRRGGBB) + 亮度(0-255)
# effect 留空表示不改键盘当前灯效（不同固件的效果编号不同，改了可能变成别的效果）
DEFAULT_PRESETS = {
    "idle":       {"color": "1E90FF", "brightness": 32},
    "processing": {"color": "00C8CD", "brightness": 180},
    "attention":  {"color": "FF3C3C", "brightness": 255},
    "done":       {"color": "28C878", "brightness": 200},
}


def rgb_to_hsv(r, g, b):
    """0-255 RGB -> (h 0-359, s 0-255)，QMK 使用 HSV 设置颜色"""
    r, g, b = r / 255.0, g / 255.0, b / 255.0
    mx, mn = max(r, g, b), min(r, g, b)
    d = mx - mn
    h = 0.0
    if d > 0:
        if mx == r:
            h = ((g - b) / d) % 6
        elif mx == g:
            h = (b - r) / d + 2
        else:
            h = (r - g) / d + 4
        h *= 60
    s = 0.0 if mx == 0 else d / mx
    return int(h) % 360, int(s * 255)


def hex_to_rgb(text):
    """'FF3C3C' / '0xFF3C3C' / '#FF3C3C' -> (r, g, b)"""
    t = text.strip().lower().replace("0x", "").replace("#", "")
    if len(t) != 6:
        raise ValueError("颜色格式应为 RRGGBB: %s" % text)
    v = int(t, 16)
    return (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF


class ViaKeyboard:
    """一个 QMK/VIA 键盘的 raw HID 控制句柄（线程安全，可被 bridge 多线程调用）"""

    def __init__(self, path=None, match=None, channel="rgb_matrix", preset_file=None):
        self._path = path
        self._match = match
        self._channel = channel if channel in CHANNELS else "rgb_matrix"
        self._dev = None
        self._lock = threading.Lock()
        self._last_state = None
        self._presets = dict(DEFAULT_PRESETS)
        if preset_file:
            self._load_presets(preset_file)

    def _load_presets(self, preset_file):
        with open(preset_file, "r", encoding="utf-8") as f:
            data = json.load(f)
        if data.get("channel") in CHANNELS:
            self._channel = data["channel"]
        for name in ("idle", "processing", "attention", "done"):
            if isinstance(data.get(name), dict):
                self._presets[name] = data[name]

    # ---------- 设备发现与打开 ----------

    @staticmethod
    def enumerate_devices():
        """返回所有 HID 设备；QMK raw HID 以 usage_page=0xFF60/usage=0x61 识别"""
        if hid is None:
            raise RuntimeError("hidapi 未安装，请先 pip install hidapi")
        return hid.enumerate()

    @staticmethod
    def is_via_raw_hid(dev):
        return (dev.get("usage_page") == RAW_HID_USAGE_PAGE
                and dev.get("usage") == RAW_HID_USAGE)

    def _find_path(self):
        for dev in self.enumerate_devices():
            if not self.is_via_raw_hid(dev):
                continue
            if self._path and os.fsdecode(dev.get("path", b"")) != self._path:
                continue
            if self._match:
                name = "%s %s" % (dev.get("manufacturer_string") or "",
                                  dev.get("product_string") or "")
                if self._match.lower() not in name.lower():
                    continue
            return dev.get("path")
        return None

    def open(self):
        if hid is None:
            raise RuntimeError("hidapi 未安装，请先 pip install hidapi")
        if not hasattr(hid, "Device"):
            raise RuntimeError("hidapi 版本过旧，请升级到 >= 0.14")
        path = self._find_path()
        if path is None:
            raise RuntimeError(
                "未找到 QMK/VIA 键盘（raw HID usage 0xFF60/0x61）。"
                "请确认键盘已插好且固件启用 VIA；用 --list 查看设备")
        self._dev = hid.Device(path=path)
        self._path = os.fsdecode(path)
        return True

    def close(self):
        if self._dev is not None:
            try:
                self._dev.close()
            except Exception:
                pass
            self._dev = None

    def describe(self):
        name = "?"
        for dev in self.enumerate_devices():
            if self.is_via_raw_hid(dev) and os.fsdecode(dev.get("path", b"")) == self._path:
                name = "%s %s" % (dev.get("manufacturer_string") or "",
                                  dev.get("product_string") or "")
                break
        return "channel=%s device=%s" % (self._channel, name.strip())

    # ---------- VIA 报文 ----------

    def _tx(self, payload, wait=False):
        """发送一条 VIA 命令；wait=True 时再读回 32 字节应答。

        set_* 类命令键盘不返回数据，若也去 read 会白等满 300ms 超时；
        一次状态切换要发 2~4 条命令，桥接的 HTTP 线程会被阻塞近 1 秒。
        """
        if self._dev is None:
            self.open()
        buf = bytearray(REPORT_LEN)
        buf[0] = 0x00           # report id
        buf[1:1 + len(payload)] = payload
        with self._lock:
            try:
                self._dev.write(bytes(buf))
            except Exception:
                self.close()    # 键盘拔出/重置：释放句柄，下次调用重新枚举打开
                raise
            if not wait:
                return None
            try:
                return self._dev.read(REPORT_LEN, timeout=300)
            except Exception:
                return None

    def get_protocol_version(self):
        resp = self._tx(bytes([CMD_GET_PROTOCOL]), wait=True)
        if resp and len(resp) >= 3:
            return (resp[1] << 8) | resp[2]
        return None

    def set_value(self, value_id, data):
        payload = bytes([CMD_SET_VALUE, CHANNELS[self._channel], value_id]) + bytes(data)
        self._tx(payload)

    def get_value(self, value_id):
        resp = self._tx(bytes([CMD_GET_VALUE, CHANNELS[self._channel], value_id]), wait=True)
        if resp and len(resp) > 3:
            return bytes(resp[3:])
        return None

    # ---------- 便捷设置 ----------

    def set_brightness(self, value):
        self.set_value(VAL_BRIGHTNESS, [max(0, min(255, int(value)))])

    def set_effect(self, value):
        self.set_value(VAL_EFFECT, [max(0, min(255, int(value)))])

    def set_speed(self, value):
        self.set_value(VAL_SPEED, [max(0, min(255, int(value)))])

    def set_color_rgb(self, rgb_hex):
        r, g, b = hex_to_rgb(rgb_hex)
        h, s = rgb_to_hsv(r, g, b)
        self.set_value(VAL_COLOR, [h * 255 // 360, s])

    def save(self):
        """把当前灯效写入键盘 EEPROM（频繁调用会磨损，只在用户显式要求时用）"""
        self._tx(bytes([CMD_SAVE, CHANNELS[self._channel]]))

    def apply_preset(self, preset):
        if preset.get("color"):
            self.set_color_rgb(preset["color"])
        if preset.get("effect") is not None:
            self.set_effect(preset["effect"])
        if preset.get("speed") is not None:
            self.set_speed(preset["speed"])
        if preset.get("brightness") is not None:
            self.set_brightness(preset["brightness"])

    def apply_state(self, state):
        """把 AI 状态（0-3 或名称）映射到键盘灯效；重复状态跳过"""
        name = STATE_NAMES.get(state) if isinstance(state, int) else str(state).lower()
        if name not in self._presets or name == self._last_state:
            return
        if self._dev is None:
            self.open()
        self.apply_preset(self._presets[name])
        self._last_state = name


def print_devices():
    try:
        devices = ViaKeyboard.enumerate_devices()
    except RuntimeError as e:
        print("错误: %s" % e)
        return 1
    if not devices:
        print("未发现 HID 设备")
        return 1
    print("%-4s %-10s %-9s %-34s %s" % ("VIA", "VID:PID", "usage", "product", "manufacturer"))
    found = False
    for d in devices:
        via = ViaKeyboard.is_via_raw_hid(d)
        found = found or via
        print("%-4s %04x:%04x  0x%04x/0x%02x  %-32s %s" % (
            "*" if via else "",
            d.get("vendor_id") or 0,
            d.get("product_id") or 0,
            d.get("usage_page") or 0,
            d.get("usage") or 0,
            (d.get("product_string") or "")[:32],
            (d.get("manufacturer_string") or "")[:32],
        ))
    if not found:
        print("\n没有 raw HID (0xFF60/0x61) 设备：键盘需刷 QMK/VIA 固件才支持灯光控制")
    return 0 if found else 2


def build_parser():
    p = argparse.ArgumentParser(description="QMK/VIA 机械键盘灯光控制")
    p.add_argument("--list", action="store_true", help="列出 HID 设备并标记 VIA raw HID")
    p.add_argument("--state", choices=["idle", "processing", "attention", "done"],
                   help="应用该状态的预设灯效")
    p.add_argument("--color", help="颜色 RRGGBB，如 FF3C3C")
    p.add_argument("--brightness", type=int, help="亮度 0-255")
    p.add_argument("--effect", type=int, help="灯效模式编号（因固件而异）")
    p.add_argument("--speed", type=int, help="灯效速度 0-255")
    p.add_argument("--channel", choices=list(CHANNELS), default="rgb_matrix",
                   help="灯效通道，默认 rgb_matrix")
    p.add_argument("--match", help="按产品/厂商名子串选择设备")
    p.add_argument("--path", help="raw HID 设备路径（--list 可看）")
    p.add_argument("--preset", help="JSON 预设文件，覆盖各状态颜色/亮度")
    p.add_argument("--save", action="store_true", help="写入键盘 EEPROM 持久保存")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.list:
        return print_devices()

    kbd = ViaKeyboard(path=args.path, match=args.match,
                      channel=args.channel, preset_file=args.preset)
    try:
        kbd.open()
        print("已连接: %s" % kbd.describe())
        ver = kbd.get_protocol_version()
        if ver is not None:
            print("VIA 协议版本: 0x%04x" % ver)

        if args.state:
            kbd.apply_state(args.state)
        else:
            preset = {}
            if args.color:
                preset["color"] = args.color
            if args.brightness is not None:
                preset["brightness"] = args.brightness
            if args.effect is not None:
                preset["effect"] = args.effect
            if args.speed is not None:
                preset["speed"] = args.speed
            if not preset:
                print("没有要应用的参数（用 --state 或 --color/--brightness/--effect）")
                return 1
            kbd.apply_preset(preset)
        if args.save:
            kbd.save()
            print("已写入 EEPROM")
        print("完成")
        return 0
    except Exception as e:
        print("失败: %s" % e)
        return 1
    finally:
        kbd.close()


if __name__ == "__main__":
    time.sleep(0.01)     # 保持模块级 import 顺序稳定（避免某些环境导入即退出）
    sys.exit(main())

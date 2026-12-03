# -*- coding: utf-8 -*-
"""OpenRGB 键盘灯光控制（SDK 后端）

OpenRGB 是通用的 RGB 设备控制软件，支持主板/内存/键盘/鼠标等大量型号。
它内置 SDK 服务（默认 TCP 127.0.0.1:6742），本模块通过 openrgb-python
客户端把 AI 状态映射成键盘灯效。

与 keyboard_light.py（QMK/VIA raw HID）的区别:
    VIA      只支持刷了 QMK/VIA 固件的键盘，无需额外服务
    OpenRGB  支持 OpenRGB 官方支持列表里的键盘（华硕/海盗船/雷蛇/微星等），
             需要本机运行 OpenRGB 并开启 SDK Server

用法示例:
    python openrgb_light.py --list                  # 列出 OpenRGB 检测到的设备
    python openrgb_light.py --state processing
    python openrgb_light.py --color FF3C3C --brightness 200
    python openrgb_light.py --device "Scope"        # 多设备时按名称子串选择

依赖: openrgb-python (pip install openrgb-python)
"""
import argparse
import json
import sys
import threading
import time

try:
    from openrgb import OpenRGBClient
    from openrgb.utils import RGBColor, DeviceType
except ImportError:      # 未安装时仍可导入本模块，open() 时再报错
    OpenRGBClient = None
    RGBColor = None
    DeviceType = None

DEFAULT_ADDRESS = "127.0.0.1"
DEFAULT_PORT = 6742

STATE_NAMES = {0: "idle", 1: "processing", 2: "attention", 3: "done"}

DEFAULT_PRESETS = {
    "idle":       {"color": "1E90FF", "brightness": 32},
    "processing": {"color": "00C8CD", "brightness": 180},
    "attention":  {"color": "FF3C3C", "brightness": 255},
    "done":       {"color": "28C878", "brightness": 200},
}


def hex_to_rgb(text):
    """'FF3C3C' / '0xFF3C3C' / '#FF3C3C' -> (r, g, b)"""
    t = text.strip().lower().replace("0x", "").replace("#", "")
    if len(t) != 6:
        raise ValueError("颜色格式应为 RRGGBB: %s" % text)
    v = int(t, 16)
    return (v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF


class OpenRgbKeyboard:
    """一个 OpenRGB 设备的灯光控制句柄（接口与 ViaKeyboard 对齐）"""

    def __init__(self, address=DEFAULT_ADDRESS, port=DEFAULT_PORT,
                 device=None, preset_file=None):
        self._address = address
        self._port = port
        self._device_match = device
        self._client = None
        self._dev = None
        self._last_state = None
        self._lock = threading.Lock()      # bridge 多 HTTP 线程并发下发时串行化 SDK 请求
        self._presets = dict(DEFAULT_PRESETS)
        if preset_file:
            self._load_presets(preset_file)

    def _load_presets(self, preset_file):
        with open(preset_file, "r", encoding="utf-8") as f:
            data = json.load(f)
        for name in ("idle", "processing", "attention", "done"):
            if isinstance(data.get(name), dict):
                self._presets[name] = data[name]

    # ---------- 连接与设备选择 ----------

    def open(self):
        if OpenRGBClient is None:
            raise RuntimeError(
                "openrgb-python 未安装，请先 pip install openrgb-python，"
                "并确保 OpenRGB 已运行且开启 SDK Server(6742)")
        try:
            self._client = OpenRGBClient(self._address, self._port, name="Qoder Status")
        except Exception as e:
            raise RuntimeError(
                "连接 OpenRGB SDK 失败(%s:%s): %s；"
                "请确认 OpenRGB 正在运行并在 Settings 中开启了 SDK Server"
                % (self._address, self._port, e))
        try:
            devices = self._client.devices
            if not devices:
                raise RuntimeError("OpenRGB 未检测到任何设备，请先在 OpenRGB 中确认键盘可见")
            self._dev = self._pick_device(devices)
            self._select_direct_mode()
        except Exception:
            self.close()    # 选设备/切模式失败也要释放已建立的 SDK 连接，避免反复重试时累积
            raise
        return True

    @staticmethod
    def _keyboard_types():
        """OpenRGB 里键盘可能报告为 KEYBOARD 或 KEYPAD"""
        return tuple(t for t in (getattr(DeviceType, "KEYBOARD", None),
                                 getattr(DeviceType, "KEYPAD", None)) if t is not None)

    def _pick_device(self, devices):
        if self._device_match:
            for d in devices:
                if self._device_match.lower() in (d.name or "").lower():
                    return d
            raise RuntimeError("OpenRGB 中未找到名称包含 %r 的设备" % self._device_match)
        kb_types = self._keyboard_types()
        for d in devices:
            if DeviceType is not None and getattr(d, "type", None) in kb_types:
                return d
        names = ", ".join((d.name or "?") for d in devices)
        raise RuntimeError(
            "OpenRGB 设备列表中没有键盘（%s）；如需控制其他设备请用 --device 指定名称" % names)

    def _select_direct_mode(self):
        """尽力切到 Direct/Custom 模式；失败不影响后续 set_color 尝试"""
        for mode in ("direct", "custom", "per-key"):
            try:
                self._dev.set_mode(mode)
                return
            except Exception:
                continue

    def close(self):
        client = self._client
        self._client = None
        self._dev = None
        if client is not None:
            try:
                client.comms.stop_connection()    # 断开 SDK 连接
            except Exception:
                pass

    def describe(self):
        leds = len(getattr(self._dev, "leds", []))
        return "%s (%s, %d LEDs)" % (self._dev.name, self._dev.type, leds)

    # ---------- 灯效 ----------

    def apply_preset(self, preset):
        """颜色按 brightness 缩放后整体下发（OpenRGB 无统一亮度指令，
        缩放颜色可以保证所有设备生效，也避免改动用户的设备亮度设置）"""
        if self._dev is None:
            self.open()
        r, g, b = hex_to_rgb(preset.get("color") or "FFFFFF")   # 只给 brightness 时用白色
        k = max(0, min(255, int(preset.get("brightness", 255)))) / 255.0
        with self._lock:
            try:
                if preset.get("mode"):
                    try:
                        self._dev.set_mode(preset["mode"])
                    except Exception:
                        pass
                self._dev.set_color(RGBColor(int(r * k), int(g * k), int(b * k)))
            except Exception:
                self._last_state = None
                self.close()    # SDK 连接失效：下次状态变化时重新连接
                raise

    def apply_state(self, state):
        """把 AI 状态（0-3 或名称）映射到键盘灯效；重复状态跳过"""
        name = STATE_NAMES.get(state) if isinstance(state, int) else str(state).lower()
        if name not in self._presets or name == self._last_state:
            return
        if self._dev is None:
            self.open()
        self.apply_preset(self._presets[name])
        self._last_state = name


def print_devices(address, port):
    if OpenRGBClient is None:
        print("错误: openrgb-python 未安装，请先 pip install openrgb-python")
        return 1
    try:
        client = OpenRGBClient(address, port, name="Qoder Status (list)")
        devices = client.devices
    except Exception as e:
        print("连接 OpenRGB 失败: %s" % e)
        print("请确认 OpenRGB 正在运行，并在设置中开启了 SDK Server（默认端口 6742）")
        return 1
    if not devices:
        print("OpenRGB 未检测到设备")
        return 1
    print("%-4s %-24s %-22s %s" % ("sel", "name", "type", "LEDs"))
    kb_types = OpenRgbKeyboard._keyboard_types()
    for i, d in enumerate(devices):
        is_kb = DeviceType is not None and getattr(d, "type", None) in kb_types
        print("%-4s %-24s %-22s %d" % (
            "*" if is_kb else "", (d.name or "")[:24], str(d.type)[:22],
            len(getattr(d, "leds", []))))
    print("\n* 为自动选中的键盘；多键盘用 --device 名称子串指定")
    return 0


def build_parser():
    p = argparse.ArgumentParser(description="OpenRGB 键盘灯光控制")
    p.add_argument("--list", action="store_true", help="列出 OpenRGB 设备")
    p.add_argument("--state", choices=["idle", "processing", "attention", "done"],
                   help="应用该状态的预设灯效")
    p.add_argument("--color", help="颜色 RRGGBB，如 FF3C3C")
    p.add_argument("--brightness", type=int, help="亮度 0-255（按颜色缩放实现）")
    p.add_argument("--device", help="设备名称子串（多键盘时指定）")
    p.add_argument("--address", default=DEFAULT_ADDRESS, help="OpenRGB SDK 地址")
    p.add_argument("--port", type=int, default=DEFAULT_PORT, help="OpenRGB SDK 端口")
    p.add_argument("--preset", help="JSON 预设文件，覆盖各状态颜色/亮度")
    return p


def main(argv=None):
    args = build_parser().parse_args(argv)
    if args.list:
        return print_devices(args.address, args.port)

    kbd = OpenRgbKeyboard(address=args.address, port=args.port,
                          device=args.device, preset_file=args.preset)
    try:
        kbd.open()
        print("已连接: %s" % kbd.describe())

        if args.state:
            kbd.apply_state(args.state)
        else:
            preset = {}
            if args.color:
                preset["color"] = args.color
            if args.brightness is not None:
                preset["brightness"] = args.brightness
            if not preset:
                print("没有要应用的参数（用 --state 或 --color/--brightness）")
                return 1
            kbd.apply_preset(preset)
        print("完成")
        return 0
    except Exception as e:
        print("失败: %s" % e)
        return 1
    finally:
        kbd.close()


if __name__ == "__main__":
    time.sleep(0.01)     # 保持模块级 import 顺序稳定
    sys.exit(main())

# -*- coding: utf-8 -*-
"""多 Agent IDE 状态灯 PC 桥接程序（常驻运行）

链路: Qoder/Claude/Cursor/Codex Hooks -> notify_led.py -> 本程序 HTTP(127.0.0.1:8765) -> BLE 写入 ESP32-S3

多 Agent 并发时按 (source, session_id) 分别记账再聚合下发：
    attention > processing > done(按会话保持) > idle
同一会话继续工作会作废自己的 done 提醒，但不会清掉其他会话的完成提醒。

用法:
    python bridge.py

依赖: bleak (pip install -r requirements.txt)

可通过环境变量覆盖默认配置:
    STATUS_LED_DEVICE      BLE 设备名，默认 AI_IDE_Status；可用逗号分隔多个候选名
                           （如 "AI_IDE_Status,Qoder-Status" 兼容改名过渡期）
    STATUS_LED_CHR_UUID    状态特征值 UUID
    STATUS_LED_HTTP_HOST   HTTP 监听地址，默认 127.0.0.1
    STATUS_LED_HTTP_PORT   HTTP 端口，默认 8765
    STATUS_LED_DONE_HOLD   done 提醒保持秒数（默认 120，0=不提醒）
    STATUS_LED_SESSION_TTL 会话无事件多久后自动清理（默认 7200 秒）
    STATUS_LED_UNSCOPED_TTL 无 session 归属的事件保持秒数（默认 90）
    STATUS_LED_PROCESSING_TTL processing 无事件超时秒数（默认 900，0=不限）
    STATUS_LED_KEYBOARD    设为 1 同步控制键盘灯光
    STATUS_LED_KEYBOARD_BACKEND 键盘后端: via(QMK raw HID，默认) / openrgb(SDK)
    STATUS_LED_KBD_CHANNEL VIA: 灯效通道 rgb_matrix / rgblight / backlight
    STATUS_LED_KBD_MATCH   VIA: 按产品名子串选择键盘
    STATUS_LED_KBD_PATH    VIA: 直接指定 raw HID 设备路径（--list 可看）
    STATUS_LED_OPENRGB_ADDR / STATUS_LED_OPENRGB_PORT / STATUS_LED_OPENRGB_DEVICE
                           OpenRGB 后端地址(127.0.0.1)、端口(6742)、设备名子串
    STATUS_LED_KBD_PRESET  自定义状态灯效预设 JSON 文件
"""
import asyncio
import json
import os
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from bleak import BleakScanner, BleakClient

try:
    from keyboard_light import ViaKeyboard
except ImportError:
    ViaKeyboard = None

try:
    from openrgb_light import OpenRgbKeyboard
except ImportError:
    OpenRgbKeyboard = None

DEVICE_NAMES = [n.strip() for n in os.environ.get(
    "STATUS_LED_DEVICE", "AI_IDE_Status").split(",") if n.strip()]
CHR_UUID = os.environ.get(
    "STATUS_LED_CHR_UUID", "12345678-1234-5678-1234-56789abcdef1")
HTTP_HOST = os.environ.get("STATUS_LED_HTTP_HOST", "127.0.0.1")
HTTP_PORT = int(os.environ.get("STATUS_LED_HTTP_PORT", "8765"))
KEYBOARD_ENABLE = os.environ.get("STATUS_LED_KEYBOARD", "0").lower() in ("1", "true", "yes", "on")
SCAN_TIMEOUT = 8          # 单次扫描秒数：设备未广播时尽快进入下一轮
DEDUP_WINDOW = 1.0        # 相同状态的重复写抑制窗口(秒)，超过则重写以纠正外部写入
GATT_TIMEOUT = 5.0        # 单次 GATT 读写上限：设备卡死时靠超时断开重连，不拖死事件循环
MAX_BODY = 8192           # POST 请求体上限，防止异常调用灌爆内存
STATE_NAMES = {0: "idle", 1: "processing", 2: "attention", 3: "done"}

STATE_IDLE = 0
STATE_PROCESSING = 1
STATE_ATTENTION = 2
STATE_DONE = 3
try:
    DONE_HOLD = max(0.0, float(os.environ.get("STATUS_LED_DONE_HOLD", "120")))
except ValueError:
    DONE_HOLD = 120.0     # 环境变量非法时退回默认
try:
    SESSION_TTL = max(30.0, float(os.environ.get("STATUS_LED_SESSION_TTL", "7200")))
except ValueError:
    SESSION_TTL = 7200.0  # 会话无事件多久后清理（防 IDE 崩溃残留 processing）
try:
    UNSCOPED_TTL = max(30.0, float(os.environ.get("STATUS_LED_UNSCOPED_TTL", "90")))
except ValueError:
    UNSCOPED_TTL = 90.0   # 无 session 归属的事件（旧 hook / 部分 UserPromptSubmit）只短时占位
try:
    PROCESSING_TTL = max(0.0, float(os.environ.get("STATUS_LED_PROCESSING_TTL", "900")))
except ValueError:
    PROCESSING_TTL = 900.0  # processing 无事件超时后回落（IDE 崩溃没发 Stop 的兜底，0=关闭）

latest_state = 0          # 聚合后的最新状态（重连后补写）
last_written = -1         # 最近一次成功写入固件的状态
last_write_ts = 0.0       # 上次写入的时间点（monotonic）
queue = None              # asyncio.Queue，HTTP线程 -> BLE协程
loop = None               # 事件循环引用，供 HTTP 线程调度 BLE 读
current_client = None     # 当前已连接的 BleakClient（由 ble_loop 维护）
ble_lock = None           # asyncio.Lock，串行化同一 client 上的 GATT 读写，避免并发操作
keyboard = None           # 可选的 QMK/VIA 键盘控制器（由 init_keyboard 创建）
keyboard_lock = threading.Lock()   # 串行化键盘写：HTTP 线程与 watchdog 可能并发

# 多 Agent 并发：按会话记账，聚合后才下发固件（LED 与屏幕只认聚合结果）
sessions = {}             # key -> {"state":0/1/2, "seen":monotonic, "source":str, "session":str}
done_deadlines = {}       # key -> done 提醒截止时间（monotonic）
sessions_lock = threading.Lock()


def log(msg):
    """带时间戳的统一日志，重定向到文件时也便于定位问题"""
    print("%s %s" % (time.strftime("%H:%M:%S"), msg), flush=True)


def session_key(source, session):
    """会话键：source + session_id 前 8 位；无 session_id 时退化为 source 级。"""
    return "%s:%s" % (source, session[:8]) if session else source


def aggregate_locked(now):
    """聚合各会话状态（调用方需持有 sessions_lock）。

    优先级: attention > processing > done(任一会话在提醒窗口内) > idle。
    顺带清理僵尸会话：
      - 超过 SESSION_TTL 无事件的会话；
      - processing 会话超过 PROCESSING_TTL 无事件视为异常结束；
      - 无 session 归属的 processing 只保留 UNSCOPED_TTL（这类事件通常是一次性提示，
        追不到后续 Stop；attention 需人工处理、done 由独立提醒窗口控制，不缩短）。
    返回 (聚合状态, done 剩余秒数, 活跃会话数)。
    """
    for k, v in list(sessions.items()):
        ttl = SESSION_TTL
        if v["state"] == STATE_PROCESSING:
            if PROCESSING_TTL > 0:
                ttl = min(ttl, PROCESSING_TTL)
            if not v.get("session"):
                # 不带 session 的事件无法追踪后续 Stop，长期压住聚合会让空闲时也显示 WORKING
                ttl = min(ttl, UNSCOPED_TTL)
        if now - v["seen"] > ttl:
            sessions.pop(k, None)
            done_deadlines.pop(k, None)
    for k in [k for k, t in done_deadlines.items() if t <= now]:
        done_deadlines.pop(k, None)
    states = [v["state"] for v in sessions.values()]
    if STATE_ATTENTION in states:
        return STATE_ATTENTION, 0, len(sessions)
    if STATE_PROCESSING in states:
        return STATE_PROCESSING, 0, len(sessions)
    if done_deadlines:      # done 只被遮蔽、不被取消：别的会话忙完仍能看到完成提醒
        held = int(max(done_deadlines.values()) - now) + 1
        return STATE_DONE, held, len(sessions)
    return STATE_IDLE, 0, len(sessions)


def describe_agents_locked():
    """各会话状态拼一行供日志排查，如 qoder:ab12=processing cursor:cd34=done(45s)。"""
    now = time.monotonic()
    parts = []
    for k, v in sorted(sessions.items()):
        name = STATE_NAMES.get(v["state"], "?")
        left = done_deadlines.get(k, 0.0) - now
        if left > 0:
            name = "done(%ds)" % int(left + 1)
        parts.append("%s=%s" % (k, name))
    return " ".join(parts)


async def read_live_state():
    """在持有连接的事件循环上下文中回读固件真实状态码。

    与 ble_loop 的写操作共用 ble_lock，确保同一 client 上不会并发发起 GATT 事务。
    """
    client = current_client
    if client is None or not client.is_connected:
        raise RuntimeError("no active BLE connection")
    async with ble_lock:
        data = await asyncio.wait_for(
            client.read_gatt_char(CHR_UUID), timeout=3)
    return data[0]


def clear_queue():
    """丢弃队列中所有待写状态。断连/重连时调用：

    latest_state 已保存最新值，ble_loop 重连后会补写，故积压项均为冗余，
    清空可避免设备长时间离线时队列无界增长。
    """
    try:
        while True:
            queue.get_nowait()
    except (asyncio.QueueEmpty, AttributeError):
        pass


def init_keyboard():
    """初始化可选的键盘灯效后端（via=QMK raw HID / openrgb=SDK）；
    失败只禁用该功能，不影响 BLE 主链路"""
    global keyboard
    if not KEYBOARD_ENABLE:
        return
    backend = os.environ.get("STATUS_LED_KEYBOARD_BACKEND", "via").lower()
    if backend not in ("via", "openrgb"):
        log("[kbd] unknown backend %r, falling back to via" % backend)
        backend = "via"
    try:
        if backend == "openrgb":
            if OpenRgbKeyboard is None:
                log("[kbd] disabled: openrgb_light 导入失败")
                return
            keyboard = OpenRgbKeyboard(
                address=os.environ.get("STATUS_LED_OPENRGB_ADDR", "127.0.0.1"),
                port=int(os.environ.get("STATUS_LED_OPENRGB_PORT", "6742")),
                device=os.environ.get("STATUS_LED_OPENRGB_DEVICE") or None,
                preset_file=os.environ.get("STATUS_LED_KBD_PRESET") or None,
            )
        else:
            if ViaKeyboard is None:
                log("[kbd] disabled: keyboard_light 导入失败")
                return
            keyboard = ViaKeyboard(
                path=os.environ.get("STATUS_LED_KBD_PATH") or None,
                match=os.environ.get("STATUS_LED_KBD_MATCH") or None,
                channel=os.environ.get("STATUS_LED_KBD_CHANNEL", "rgb_matrix"),
                preset_file=os.environ.get("STATUS_LED_KBD_PRESET") or None,
            )
        keyboard.open()
        log("[kbd] %s: %s" % (backend, keyboard.describe()))
    except Exception as e:
        log("[kbd] disabled: %s" % e)
        keyboard = None


def apply_keyboard(state):
    """把聚合状态同步到键盘；加锁串行化，避免 HTTP 线程与 watchdog 并发写 HID/SDK。"""
    if keyboard is None:
        return
    with keyboard_lock:
        try:
            keyboard.apply_state(state)
        except Exception as e:
            log("[kbd] apply failed: %s" % e)


class Handler(BaseHTTPRequestHandler):
    """极简 HTTP 接口: POST /state {"state":0..3,"source":"qoder","session":"..."}；GET /state 查询聚合与各会话明细"""

    timeout = 5  # 单次请求处理超时，防止半开连接使 handler 线程永久阻塞

    def _send(self, code, obj):
        body = json.dumps(obj).encode("utf-8")
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def _read_body(self):
        """读取并丢弃请求体，避免 4xx 响应后连接上残留未读数据"""
        try:
            n = min(max(0, int(self.headers.get("Content-Length", 0) or 0)), MAX_BODY)
            if n:
                self.rfile.read(n)
        except Exception:
            pass

    def do_POST(self):
        global latest_state
        # 先解析请求体，再判断路径（保证任何分支下请求体都被读走）
        try:
            n = int(self.headers.get("Content-Length", 0) or 0)
        except Exception:
            self._send(400, {"error": "bad state"})
            return
        if n < 0 or n > MAX_BODY:
            self._send(413, {"error": "body too large"})
            return
        try:
            data = json.loads(self.rfile.read(n) or b"{}")
            s = int(data.get("state"))
            if not 0 <= s <= 3:
                raise ValueError("state out of range")
        except Exception:
            self._send(400, {"error": "bad state"})
            return
        if urlparse(self.path).path != "/state":
            self._send(404, {"error": "not found"})
            return
        if loop is None or queue is None:
            self._send(503, {"error": "ble loop not ready"})
            return
        # 来源与会话：notify_led.py 传入；缺省视为单会话(default)，兼容旧调用
        source = str(data.get("source") or "default").strip().lower()[:32] or "default"
        session = str(data.get("session") or "").strip()[:64]
        key = session_key(source, session)
        now = time.monotonic()
        with sessions_lock:
            if s == STATE_DONE:
                # 本轮完成：会话不再算活跃，改用独立的提醒窗口，不阻塞其他 Agent
                sessions[key] = {"state": STATE_IDLE, "seen": now,
                                 "source": source, "session": session}
                if DONE_HOLD > 0:
                    done_deadlines[key] = now + DONE_HOLD
                else:
                    done_deadlines.pop(key, None)
            else:
                sessions[key] = {"state": s, "seen": now,
                                 "source": source, "session": session}
                if s in (STATE_PROCESSING, STATE_ATTENTION):
                    done_deadlines.pop(key, None)   # 同一会话继续干活，旧完成提醒作废
            agg, held, agents = aggregate_locked(now)
            changed = agg != latest_state
            if changed:
                latest_state = agg
            desc = describe_agents_locked()
        if changed:
            loop.call_soon_threadsafe(queue.put_nowait, agg)
            apply_keyboard(agg)   # 键盘灯跟随聚合状态，独立于 BLE 链路
        log("[http] %s -> %d (%s)%s" % (key, s, STATE_NAMES[s],
                                       (" | " + desc) if desc else ""))
        self._send(200, {"ok": True, "state": agg, "held": held, "agents": agents})

    def do_GET(self):
        parsed = urlparse(self.path)
        self._read_body()   # GET 一般无请求体，防御性消费残留数据
        if parsed.path != "/state":
            self._send(404, {"error": "not found"})
            return
        live = parse_qs(parsed.query).get("live", ["0"])[0] in ("1", "true", "yes")
        connected = bool(current_client is not None and current_client.is_connected)
        if not live:
            now = time.monotonic()
            with sessions_lock:
                agg, held, _ = aggregate_locked(now)
                agents = [{"id": k, "state": v["state"],
                           "age": round(now - v["seen"], 1),
                           "done_hold": max(0, int(done_deadlines.get(k, 0.0) - now) + 1)}
                          for k, v in sorted(sessions.items())]
            self._send(200, {"state": latest_state, "aggregate": agg, "held": held,
                             "connected": connected, "agents": agents})
            return
        # 在线回读：把 BLE 读调度到持有连接的事件循环，HTTP 线程阻塞等待结果
        if loop is None:
            self._send(503, {"error": "ble loop not ready", "state": latest_state})
            return
        try:
            fut = asyncio.run_coroutine_threadsafe(read_live_state(), loop)
            s = int(fut.result(timeout=5))
            log("[http] live read -> %d (%s)" % (s, STATE_NAMES.get(s, "?")))
            self._send(200, {"state": s, "live": True, "connected": True})
        except Exception as e:
            self._send(503, {"error": "live read failed: %s" % e, "state": latest_state})

    def log_message(self, *args):
        pass  # 屏蔽默认访问日志


async def ble_loop():
    """扫描 -> 连接 -> 补写最新状态 -> 持续转发状态变化；断线自动重连"""
    global current_client, last_written, last_write_ts
    while True:
        log("[ble] scanning for %s ..." % " / ".join(DEVICE_NAMES))
        dev = await BleakScanner.find_device_by_filter(
            lambda d, ad: (d.name or "") in DEVICE_NAMES, timeout=SCAN_TIMEOUT)
        if dev is None:
            log("[ble] device not found, retrying")
            clear_queue()
            continue
        try:
            async with BleakClient(dev, timeout=20) as client:
                current_client = client
                last_written = -1
                clear_queue()   # 先清掉离线期间积压的旧状态；随后补写的 latest_state 已含它们的影响
                log("[ble] connected %s" % dev.address)
                async with ble_lock:
                    await asyncio.wait_for(
                        client.write_gatt_char(CHR_UUID, bytes([latest_state]), response=True),
                        timeout=GATT_TIMEOUT)
                last_written = latest_state
                last_write_ts = time.monotonic()
                log("[ble] sync state %d (%s)" % (latest_state, STATE_NAMES[latest_state]))
                while client.is_connected:
                    try:
                        s = await asyncio.wait_for(queue.get(), timeout=1.0)
                    except asyncio.TimeoutError:
                        continue
                    # 合并排队状态，只保留最新一条，避免积压
                    try:
                        while True:
                            s = queue.get_nowait()
                    except asyncio.QueueEmpty:
                        pass
                    # 短窗口内的相同状态不重发，抑制 hook 爆发式重复写
                    if s == last_written and (time.monotonic() - last_write_ts) < DEDUP_WINDOW:
                        continue
                    async with ble_lock:
                        await asyncio.wait_for(
                            client.write_gatt_char(CHR_UUID, bytes([s]), response=True),
                            timeout=GATT_TIMEOUT)
                    last_written = s
                    last_write_ts = time.monotonic()
                    log("[ble] write %d (%s)" % (s, STATE_NAMES[s]))
        except Exception as e:
            log("[ble] error: %s: %s" % (type(e).__name__, e))
        finally:
            current_client = None
            last_written = -1
        clear_queue()   # 断连后清空积压，重连时由 sync latest_state 补写最新值
        log("[ble] disconnected, reconnect in 2s")
        await asyncio.sleep(2)


async def state_watchdog():
    """每秒刷新聚合：done 提醒到期或会话超时后自动回落（LED 与屏幕同步）"""
    global latest_state
    while True:
        await asyncio.sleep(1)
        with sessions_lock:
            agg, _, agents = aggregate_locked(time.monotonic())
            changed = agg != latest_state
            if changed:
                latest_state = agg
        if not changed:
            continue
        queue.put_nowait(agg)     # 本协程就在事件循环内，可直接入队
        apply_keyboard(agg)
        log("[agg] refresh -> %d (%s, %d agents)" % (agg, STATE_NAMES[agg], agents))


async def main():
    global queue, loop, ble_lock
    loop = asyncio.get_running_loop()
    queue = asyncio.Queue()
    ble_lock = asyncio.Lock()
    server = ThreadingHTTPServer((HTTP_HOST, HTTP_PORT), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    log("[http] listening on %s:%d" % (HTTP_HOST, HTTP_PORT))
    init_keyboard()
    asyncio.create_task(state_watchdog())
    if DONE_HOLD > 0:
        log("[hold] done state held for %ds" % int(DONE_HOLD))
    log("[multi] session ttl %ds, unscoped ttl %ds, processing ttl %ds, per-session aggregation on"
        % (int(SESSION_TTL), int(UNSCOPED_TTL), int(PROCESSING_TTL)))
    await ble_loop()


if __name__ == "__main__":
    try:
        asyncio.run(main())
    except KeyboardInterrupt:
        pass
    finally:
        if keyboard is not None:      # 释放 HID/SDK 会话，避免键盘侧残留占用
            try:
                keyboard.close()
            except Exception:
                pass
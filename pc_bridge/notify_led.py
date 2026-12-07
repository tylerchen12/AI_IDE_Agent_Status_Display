# -*- coding: utf-8 -*-
"""多 Agent IDE 状态灯 Hook 入口（Qoder / Claude Code / Cursor / Codex 通用）。

各家 hook 机制一致：事件触发时把一段 JSON 通过 stdin 灌给本脚本。差别只在
事件名体系。本脚本自动识别来源、归一化为统一状态码，再 POST 到 bridge.py。

状态码: 0=idle  1=processing  2=attention  3=done

多 Agent 并发: 上报时附带 source（--source / STATUS_LED_SOURCE）与
会话 id（从 payload 的 session_id/conversation_id/thread_id 提取），
bridge.py 按会话聚合后再驱动 LED/屏幕，互不覆盖。

用法:
  1) 作为 hook（stdin 传事件 JSON，各家通用）:
       <tool> ... | python notify_led.py
  2) 手动直调（测试）:
       python notify_led.py --state attention

仅用标准库，毫秒级返回；桥接未启动时静默快速失败，不影响 IDE。
可通过环境变量 STATUS_LED_BRIDGE_URL 覆盖桥接地址（默认 http://127.0.0.1:8765/state）。
"""
import argparse
import json
import os
import sys
import urllib.request

BRIDGE_URL = os.environ.get(
    "STATUS_LED_BRIDGE_URL", "http://127.0.0.1:8765/state")

STATE_NAME_TO_CODE = {"idle": 0, "processing": 1, "attention": 2, "done": 3}

# ---------------------------------------------------------------------------
# 事件名 -> 状态码 归一化表
#   覆盖 Qoder / Claude Code（同名）、Cursor（before*/after*/stop）、Codex（notify）
#   取值为该事件应驱动的 LED 状态；错误/失败类事件统一归到 attention(2) 需人工介入
# ---------------------------------------------------------------------------
EVENT_TO_STATE = {
    # --- Qoder / Claude Code ---
    "UserPromptSubmit": 1,
    "PreToolUse": 1,
    "PostToolUse": 1,
    "PreCompact": 1,
    "SubagentStart": 1,
    "SubagentStop": 1,
    "PermissionRequest": 2,
    "Elicitation": 2,
    "Stop": 3,
    "StopFailure": 2,         # 异常结束：需人工确认，走 attention（见 looks_like_error）
    "PostToolUseFailure": 2,   # 工具出错 -> 需介入
    "SessionStart": 0,
    "SessionEnd": 0,
    # --- Cursor (1.7+ hooks) ---
    "beforeSubmitPrompt": 1,
    "beforeShellExecution": 1,
    "afterShellExecution": 1,
    "beforeMCPExecution": 1,
    "afterMCPExecution": 1,
    "beforeReadFile": 1,
    "afterFileEdit": 1,
    "afterAgentResponse": 3,   # Agent 一轮输出完成 -> done
    "afterAgentThought": 1,
    "preCompact": 1,
    "sessionStart": 0,
    "sessionEnd": 0,
    "stop": 3,
    # --- Codex CLI notify（旧版仅此一个事件）---
    "agent-turn-complete": 3,
}


def extract_event(data):
    """从各家 payload 中取出事件名。字段优先级: hook_event_name > event > event_name > type。"""
    for key in ("hook_event_name", "event", "event_name", "type"):
        v = data.get(key)
        if isinstance(v, str) and v:
            return v
    return ""


def looks_like_error(data, ev):
    """判断是否为错误/失败事件（应归入 attention 提醒介入）。"""
    if "Failure" in ev or ev.lower() in ("error", "posttoolusefailure"):
        return True
    # 顶层或嵌套字段里带 error 信息
    if data.get("error"):
        return True
    reason = str(data.get("terminationReason", "")).upper()
    if reason in ("ERROR", "USER_CANCELED"):
        return True
    return False


def map_state(data):
    """把一条 hook 事件 JSON 归一化为状态码；无法识别返回 None。"""
    ev = extract_event(data)
    if not ev:
        return None

    # Notification: 含权限/等待语义 -> attention，否则视为 done 提示
    if ev == "Notification":
        nt = str(data.get("notification_type", "")).lower()
        msg = str(data.get("message", "")).lower()
        if "permission" in nt or "approval" in nt or "permission" in msg or "授权" in msg or "确认" in msg:
            return 2
        return 3

    if looks_like_error(data, ev):
        return 2

    if ev in EVENT_TO_STATE:
        return EVENT_TO_STATE[ev]

    # Stop 且带 error 已在上面处理；正常 Stop -> done
    return None


def post_state(state, source="", session=""):
    """向桥接程序 POST 状态码；桥接未启动时静默快速失败，不影响 IDE。

    带 source/session 时 bridge 按会话聚合，多 Agent 并发互不覆盖。
    """
    payload = {"state": state}
    if source:
        payload["source"] = source
    if session:
        payload["session"] = session
    body = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        BRIDGE_URL, data=body,
        headers={"Content-Type": "application/json"},
    )
    try:
        with urllib.request.urlopen(req, timeout=1):
            pass        # 响应体无内容，显式关闭连接，避免 hook 进程堆积未释放的套接字
    except Exception:
        pass  # 桥接未启动时静默失败


def read_stdin_json():
    # 终端里直接运行（未给 --state）时不要阻塞等 EOF
    if sys.stdin is None or sys.stdin.isatty():
        return {}
    try:
        # 优先按字节读再按 UTF-8 解码：Windows 下 sys.stdin.read() 走 GBK 等
        # 本地编码，含中文的 UTF-8 payload 可能抛 UnicodeDecodeError 导致整条事件丢失
        buf = getattr(sys.stdin, "buffer", None)
        raw = buf.read() if buf is not None else sys.stdin.read().encode("utf-8", "replace")
        if not raw.strip():
            return {}
        return json.loads(raw.decode("utf-8", "replace"))
    except Exception:
        return {}


def extract_session(data):
    """从各家 payload 提取会话 id，用于多 Agent 并发时区分会话。"""
    for key in ("session_id", "sessionId", "conversation_id", "conversationId",
                "thread_id", "threadId"):
        v = data.get(key)
        if isinstance(v, str) and v:
            return v
    return ""


def main():
    parser = argparse.ArgumentParser(
        description="触发 ESP32 状态灯（多 Agent IDE Hook 入口 / 手动直调）")
    parser.add_argument("--state", choices=sorted(STATE_NAME_TO_CODE),
                        help="手动指定状态直调；未指定时从 stdin 读取 hook 事件 JSON")
    parser.add_argument("--source", default=os.environ.get("STATUS_LED_SOURCE", ""),
                        help="来源标记（qoder/claude/cursor/codex），参与多 Agent 聚合")
    parser.add_argument("--session", default="",
                        help="可选会话 id（手动调试用；hook 模式自动从 payload 提取）")
    args = parser.parse_args()

    # 直调模式
    if args.state is not None:
        post_state(STATE_NAME_TO_CODE[args.state], args.source, args.session)
        return

    # Hook 模式：从 stdin 读取事件 JSON 并归一化
    data = read_stdin_json()
    state = map_state(data)
    if state is None:
        return
    post_state(state, args.source, extract_session(data))


if __name__ == "__main__":
    main()

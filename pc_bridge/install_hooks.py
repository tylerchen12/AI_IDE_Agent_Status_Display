#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 hooks_config 里的模板生成为带本机真实路径的配置片段。

用法:
    python install_hooks.py           # 生成到 hooks_config/generated/
    python install_hooks.py --print   # 只打印到终端，不写文件

模板中的占位符:
    __PYTHON__  当前解释器路径（sys.executable）
    __REPO__    本仓库根目录
"""
import argparse
import sys
from pathlib import Path

TEMPLATE_DIR = Path(__file__).resolve().parent / "hooks_config"
REPO_DIR = Path(__file__).resolve().parent.parent
GEN_DIR = TEMPLATE_DIR / "generated"

TEMPLATES = [
    ("claude_code_settings.json",
     "合并进 ~/.claude/settings.json 或 <项目>/.claude/settings.json"),
    ("cursor_hooks.json",
     "合并进 ~/.cursor/hooks.json 或 <项目>/.cursor/hooks.json"),
    ("codex_config.toml",
     "合并进 ~/.codex/config.toml"),
]


def render(text):
    """替换占位符；统一使用正斜杠，避免 Windows shell 解析问题。"""
    return (text.replace("__PYTHON__", Path(sys.executable).as_posix())
                .replace("__REPO__", REPO_DIR.as_posix()))


def main():
    parser = argparse.ArgumentParser(description="生成 IDE hooks 配置")
    parser.add_argument("--print", action="store_true", help="仅打印，不写文件")
    args = parser.parse_args()

    for name, target in TEMPLATES:
        src = TEMPLATE_DIR / name
        if not src.exists():
            print("skip missing template: %s" % src)
            continue
        out = render(src.read_text(encoding="utf-8"))
        if args.print:
            print("=== %s ===" % name)
            print(out)
        else:
            GEN_DIR.mkdir(parents=True, exist_ok=True)
            dst = GEN_DIR / name
            dst.write_text(out, encoding="utf-8")
            print("generated: %s  ->  %s" % (dst, target))


if __name__ == "__main__":
    main()

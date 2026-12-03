cmake_minimum_required(VERSION 3.16)

# 禁用 ccache：编译命令不再依赖 PATH 中的 ccache 程序
set(CCACHE_ENABLE OFF CACHE BOOL "Enable ccache" FORCE)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(ai_ide_agent_status_display)
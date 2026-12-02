"""Milo 语音硬件终端 AstrBot v4 插件入口：注册自定义平台适配器与硬件控制 AI Tools。"""

from __future__ import annotations

import json

from astrbot.api import logger
from astrbot.api.event import AstrMessageEvent, filter
from astrbot.api.star import Context, Star, register

# 导入即触发 @register_platform_adapter 注册
from . import adapter as _milo_adapter  # noqa: F401
from .protocol import GLOBAL_DEVICE_HUB


def _resolve_device_id(event: AstrMessageEvent) -> str:
    sender_id = event.get_sender_id()
    if sender_id:
        return str(sender_id)
    return str(getattr(event, "session_id", "milo_01"))


@register(
    "astrbot_plugin_milo",
    "Milo",
    "Milo 语音硬件终端 WebSocket 平台适配器与本地硬件控制工具集",
    "0.1.0",
)
class MiloPlugin(Star):
    def __init__(self, context: Context) -> None:
        super().__init__(context)
        logger.info("[astrbot_plugin_milo] Plugin loaded.")

    @filter.llm_tool(name="set_volume")
    async def set_volume(self, event: AstrMessageEvent, level: int) -> str:
        """调节 Milo 语音硬件设备的扬声器音量。

        Args:
            level(number): 目标音量百分比，范围 0 到 100，0 表示静音，100 表示最大音量。
        """
        clamped = max(0, min(100, int(level)))
        device_id = _resolve_device_id(event)
        res = await GLOBAL_DEVICE_HUB.call_device_tool(
            device_id=device_id,
            tool_name="set_volume",
            args={"level": clamped},
            timeout=5.0,
        )
        return json.dumps(res, ensure_ascii=False)

    @filter.llm_tool(name="get_device_status")
    async def get_device_status(self, event: AstrMessageEvent) -> str:
        """获取 Milo 语音硬件设备的当前运行状态，包括音量、Wi-Fi 信号强度、空闲内存与运行时长。"""
        device_id = _resolve_device_id(event)
        res = await GLOBAL_DEVICE_HUB.call_device_tool(
            device_id=device_id,
            tool_name="get_device_status",
            args={},
            timeout=5.0,
        )
        return json.dumps(res, ensure_ascii=False)

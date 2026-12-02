"""Milo 语音硬件终端 AstrBot v4 插件入口：注册自定义平台适配器与硬件控制 AI Tools。"""

from __future__ import annotations

import json

from astrbot.api import logger
from astrbot.api.event import AstrMessageEvent, filter
from astrbot.api.star import Context, Star, register

# 导入即触发 @register_platform_adapter 注册
from . import adapter as _milo_adapter
from .protocol import GLOBAL_DEVICE_HUB


def _resolve_device_id(event: AstrMessageEvent) -> tuple[str | None, str]:
    """解析目标 Milo 硬件 device_id，防止非硬件平台误触发或越权控制。"""
    platform_name = ""
    if hasattr(event, "get_platform_name"):
        platform_name = str(event.get_platform_name() or "")
    elif hasattr(event, "platform_meta"):
        platform_name = str(getattr(event.platform_meta, "name", "") or "")

    if platform_name == "milo_hardware":
        sender_id = event.get_sender_id()
        if sender_id:
            return str(sender_id), ""
        return str(getattr(event, "session_id", "milo_01")), ""

    # 非 Milo 硬件平台：仅允许管理员在全局唯一在线设备时跨端控制
    is_admin = bool(event.is_admin()) if hasattr(event, "is_admin") else False
    if not is_admin:
        return None, "hardware tools can only be invoked from Milo hardware or by admin"

    online = GLOBAL_DEVICE_HUB.list_device_ids()
    if len(online) == 1:
        return online[0], ""
    if not online:
        return None, "no Milo hardware device is currently online"
    return None, f"multiple Milo devices online ({', '.join(online)}); invoke from target device"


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

    async def initialize(self) -> None:
        """热重载后对齐已运行的 milo_hardware 平台实例，避免 GLOBAL_DEVICE_HUB 脑裂。"""
        pm = getattr(self.context, "platform_manager", None)
        if pm is None:
            return
        for inst in list(pm.get_insts()):
            meta = inst.meta() if hasattr(inst, "meta") else None
            if getattr(meta, "name", None) != "milo_hardware":
                continue
            if not isinstance(inst, _milo_adapter.MiloPlatformAdapter):
                cfg = getattr(inst, "config", None)
                if isinstance(cfg, dict) and hasattr(pm, "reload"):
                    logger.info(
                        "[astrbot_plugin_milo] Reloading stale MiloPlatformAdapter instance after plugin reload."
                    )
                    try:
                        await pm.reload(cfg)
                    except Exception as exc:
                        logger.error(
                            f"[astrbot_plugin_milo] Failed to reload MiloPlatformAdapter: {exc}"
                        )

    async def terminate(self) -> None:
        """插件卸载或禁用时主动停止 WebSocket 平台实例并释放端口。"""
        pm = getattr(self.context, "platform_manager", None)
        if pm is not None and hasattr(pm, "terminate_platform"):
            for inst in list(pm.get_insts()):
                meta = inst.meta() if hasattr(inst, "meta") else None
                if getattr(meta, "name", None) == "milo_hardware":
                    inst_id = getattr(meta, "id", None)
                    if inst_id:
                        try:
                            await pm.terminate_platform(inst_id)
                        except Exception as exc:
                            logger.warning(
                                f"[astrbot_plugin_milo] Error terminating platform '{inst_id}': {exc}"
                            )
        await GLOBAL_DEVICE_HUB.close_all()
        logger.info("[astrbot_plugin_milo] Plugin terminated.")

    @filter.llm_tool(name="set_volume")
    async def set_volume(self, event: AstrMessageEvent, level: int) -> str:
        """调节 Milo 语音硬件设备的扬声器音量。

        Args:
            level(number): 目标音量百分比，范围 0 到 100，0 表示静音，100 表示最大音量。
        """
        device_id, err = _resolve_device_id(event)
        if device_id is None:
            return json.dumps({"ok": False, "result": {}, "error": err}, ensure_ascii=False)

        try:
            clamped = max(0, min(100, round(float(level))))
        except (TypeError, ValueError):
            return json.dumps(
                {"ok": False, "result": {}, "error": f"invalid volume level: {level!r}"},
                ensure_ascii=False,
            )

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
        device_id, err = _resolve_device_id(event)
        if device_id is None:
            return json.dumps({"ok": False, "result": {}, "error": err}, ensure_ascii=False)

        res = await GLOBAL_DEVICE_HUB.call_device_tool(
            device_id=device_id,
            tool_name="get_device_status",
            args={},
            timeout=5.0,
        )
        return json.dumps(res, ensure_ascii=False)

"""Milo <-> AstrBot WebSocket 协议编解码、设备会话管理与硬件 RPC 协调器。"""

from __future__ import annotations

import asyncio
import json
import uuid
from dataclasses import dataclass, field
from typing import Any


def encode_frame(frame_type: str, **payload: Any) -> str:
    data: dict[str, Any] = {"type": frame_type}
    data.update(payload)
    return json.dumps(data, ensure_ascii=False, separators=(",", ":"))


def decode_frame(raw: str | bytes) -> dict[str, Any] | None:
    try:
        if isinstance(raw, bytes):
            raw = raw.decode("utf-8")
        obj = json.loads(raw)
        if isinstance(obj, dict) and isinstance(obj.get("type"), str):
            return obj
    except (UnicodeDecodeError, json.JSONDecodeError):
        return None
    return None


@dataclass
class DeviceSession:
    device_id: str
    websocket: Any
    capabilities: set[str] = field(default_factory=set)
    active_turn_id: str = ""
    cancelled_turns: set[str] = field(default_factory=set)
    send_lock: asyncio.Lock = field(default_factory=asyncio.Lock)

    async def send_frame(self, frame_type: str, **payload: Any) -> bool:
        raw = encode_frame(frame_type, **payload)
        async with self.send_lock:
            try:
                await self.websocket.send(raw)
                return True
            except Exception:
                return False


class DeviceHub:
    """管理所有在线 Milo 硬件连接以及 tool_call -> tool_result 的异步 RPC。"""

    def __init__(self) -> None:
        self._devices: dict[str, DeviceSession] = {}
        self._pending_calls: dict[str, asyncio.Future[dict[str, Any]]] = {}

    def register(
        self, device_id: str, websocket: Any, capabilities: list[str] | None = None
    ) -> DeviceSession:
        session = DeviceSession(
            device_id=device_id,
            websocket=websocket,
            capabilities=set(capabilities or []),
        )
        self._devices[device_id] = session
        return session

    def unregister(self, device_id: str, websocket: Any | None = None) -> None:
        existing = self._devices.get(device_id)
        if existing is None:
            return
        if websocket is not None and existing.websocket is not websocket:
            return
        del self._devices[device_id]

    def get(self, device_id: str) -> DeviceSession | None:
        return self._devices.get(device_id)

    def resolve_tool_result(self, frame: dict[str, Any]) -> bool:
        call_id = frame.get("call_id")
        if not isinstance(call_id, str):
            return False
        fut = self._pending_calls.pop(call_id, None)
        if fut is None or fut.done():
            return False
        fut.set_result(
            {
                "ok": bool(frame.get("ok", False)),
                "result": frame.get("result", {}),
                "error": str(frame.get("error", "")),
            }
        )
        return True

    async def call_device_tool(
        self,
        device_id: str,
        tool_name: str,
        args: dict[str, Any],
        timeout: float = 5.0,
    ) -> dict[str, Any]:
        session = self._devices.get(device_id)
        if session is None:
            return {
                "ok": False,
                "result": {},
                "error": f"device '{device_id}' is offline",
            }

        if session.capabilities and tool_name not in session.capabilities:
            return {
                "ok": False,
                "result": {},
                "error": f"device '{device_id}' does not support tool '{tool_name}'",
            }

        call_id = f"c_{uuid.uuid4().hex[:10]}"
        loop = asyncio.get_running_loop()
        fut: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending_calls[call_id] = fut

        # 通知硬件正在调用工具，刷新其读超时计时器
        if session.active_turn_id:
            await session.send_frame(
                "status",
                turn_id=session.active_turn_id,
                state="tool_calling",
                tool=tool_name,
            )

        sent = await session.send_frame(
            "tool_call",
            call_id=call_id,
            name=tool_name,
            args=args,
        )
        if not sent:
            self._pending_calls.pop(call_id, None)
            return {
                "ok": False,
                "result": {},
                "error": "failed to send tool_call over websocket",
            }

        try:
            return await asyncio.wait_for(fut, timeout=timeout)
        except asyncio.TimeoutError:
            self._pending_calls.pop(call_id, None)
            return {
                "ok": False,
                "result": {},
                "error": f"tool_call '{tool_name}' timed out after {timeout:.1f}s",
            }


# 全局共享 Hub：由 MiloPlatformAdapter 与 @filter.llm_tool 共同访问
GLOBAL_DEVICE_HUB = DeviceHub()

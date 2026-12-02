"""Milo <-> AstrBot WebSocket 协议编解码、设备会话管理与硬件 RPC 协调器。"""

from __future__ import annotations

import asyncio
import json
import uuid
from collections import deque
from collections.abc import Coroutine
from dataclasses import dataclass, field
from typing import Any

MAX_WS_FRAME_BYTES = 32 * 1024
MAX_TEXT_CHUNK_BYTES = 4096
MAX_CANCELLED_TURNS = 64


def encode_frame(frame_type: str, **payload: Any) -> str:
    data: dict[str, Any] = {"type": frame_type}
    data.update(payload)
    return json.dumps(data, ensure_ascii=False, separators=(",", ":"))


def decode_frame(raw: str | bytes) -> dict[str, Any] | None:
    # 协议仅接受 UTF-8 文本帧，拒绝二进制帧
    if not isinstance(raw, str):
        return None
    try:
        obj = json.loads(raw)
        if isinstance(obj, dict) and isinstance(obj.get("type"), str):
            return obj
    except json.JSONDecodeError:
        return None
    return None


def split_utf8_chunks(text: str, max_bytes: int = MAX_TEXT_CHUNK_BYTES) -> list[str]:
    """按安全 UTF-8 字节上限切分长文本，防止单帧超出 ESP32 接收上限。"""
    if not text:
        return []
    encoded = text.encode("utf-8")
    if len(encoded) <= max_bytes:
        return [text]

    chunks: list[str] = []
    start = 0
    total = len(encoded)
    while start < total:
        end = min(start + max_bytes, total)
        if end < total:
            while end > start and (encoded[end] & 0xC0) == 0x80:
                end -= 1
            if end == start:
                end = min(start + max_bytes, total)
        chunks.append(encoded[start:end].decode("utf-8", errors="ignore"))
        start = end
    return chunks


@dataclass
class DeviceSession:
    device_id: str
    websocket: Any
    capabilities: set[str] = field(default_factory=set)
    active_turn_id: str = ""
    cancelled_turns: deque[str] = field(
        default_factory=lambda: deque(maxlen=MAX_CANCELLED_TURNS)
    )
    active_events: dict[str, Any] = field(default_factory=dict)
    background_tasks: set[asyncio.Task[Any]] = field(default_factory=set)
    send_lock: asyncio.Lock = field(default_factory=asyncio.Lock)

    def mark_cancelled(self, turn_id: str) -> None:
        if turn_id and turn_id not in self.cancelled_turns:
            self.cancelled_turns.append(turn_id)

    def is_cancelled(self, turn_id: str) -> bool:
        return bool(turn_id) and turn_id in self.cancelled_turns

    def clear_cancelled(self, turn_id: str) -> None:
        if turn_id in self.cancelled_turns:
            self.cancelled_turns.remove(turn_id)

    def track_task(self, coro: Coroutine[Any, Any, Any]) -> asyncio.Task[Any]:
        task = asyncio.create_task(coro)
        self.background_tasks.add(task)
        task.add_done_callback(self.background_tasks.discard)
        return task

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
        # call_id -> (owning_device_id, future)
        self._pending_calls: dict[str, tuple[str, asyncio.Future[dict[str, Any]]]] = {}

    def _fail_pending_for_device(self, device_id: str, error_msg: str) -> None:
        stale_ids = [
            cid for cid, (owner, _) in self._pending_calls.items() if owner == device_id
        ]
        for cid in stale_ids:
            entry = self._pending_calls.pop(cid, None)
            if entry is None:
                continue
            _, fut = entry
            if not fut.done():
                fut.set_result({"ok": False, "result": {}, "error": error_msg})

    def register(
        self, device_id: str, websocket: Any, capabilities: list[str] | None = None
    ) -> DeviceSession:
        old = self._devices.get(device_id)
        if old is not None and old.websocket is not websocket:
            self._fail_pending_for_device(
                device_id, f"device '{device_id}' superseded by new connection"
            )
            old_ws = old.websocket
            old.track_task(old_ws.close(4000, "superseded by new session"))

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
        self._fail_pending_for_device(
            device_id, f"device '{device_id}' disconnected during tool_call"
        )

    def get(self, device_id: str) -> DeviceSession | None:
        return self._devices.get(device_id)

    def list_device_ids(self) -> list[str]:
        return list(self._devices.keys())

    async def close_all(self) -> None:
        sessions = list(self._devices.values())
        self._devices.clear()
        for cid in list(self._pending_calls.keys()):
            entry = self._pending_calls.pop(cid, None)
            if entry is not None and not entry[1].done():
                entry[1].set_result(
                    {"ok": False, "result": {}, "error": "adapter shutting down"}
                )
        for session in sessions:
            try:
                await session.websocket.close(1001, "server shutting down")
            except Exception:
                pass

    def resolve_tool_result(self, device_id: str, frame: dict[str, Any]) -> bool:
        call_id = frame.get("call_id")
        if not isinstance(call_id, str) or not call_id:
            return False
        entry = self._pending_calls.get(call_id)
        if entry is None:
            return False
        owner_id, fut = entry
        if owner_id != device_id:
            return False
        self._pending_calls.pop(call_id, None)
        if fut.done():
            return False
        raw_err = frame.get("error")
        err_str = raw_err if isinstance(raw_err, str) else ""
        raw_res = frame.get("result")
        result_obj = raw_res if isinstance(raw_res, dict) else {}
        fut.set_result(
            {
                "ok": bool(frame.get("ok", False)),
                "result": result_obj,
                "error": err_str,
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

        if tool_name not in session.capabilities:
            return {
                "ok": False,
                "result": {},
                "error": f"device '{device_id}' does not support tool '{tool_name}'",
            }

        call_id = f"c_{uuid.uuid4().hex[:10]}"
        loop = asyncio.get_running_loop()
        fut: asyncio.Future[dict[str, Any]] = loop.create_future()
        self._pending_calls[call_id] = (device_id, fut)

        try:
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
                return {
                    "ok": False,
                    "result": {},
                    "error": "failed to send tool_call over websocket",
                }

            return await asyncio.wait_for(fut, timeout=timeout)
        except asyncio.TimeoutError:
            return {
                "ok": False,
                "result": {},
                "error": f"tool_call '{tool_name}' timed out after {timeout:.1f}s",
            }
        finally:
            self._pending_calls.pop(call_id, None)


# 全局共享 Hub：由 MiloPlatformAdapter 与 @filter.llm_tool 共同访问
GLOBAL_DEVICE_HUB = DeviceHub()

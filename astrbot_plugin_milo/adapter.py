"""Milo 语音硬件终端的 AstrBot v4 自定义平台适配器（WebSocket 双向流式）。"""

from __future__ import annotations

import asyncio
import uuid
from collections.abc import AsyncGenerator
from typing import Any

import websockets
from astrbot.api import logger
from astrbot.api.event import AstrMessageEvent, MessageChain
from astrbot.api.message_components import Plain
from astrbot.api.platform import (
    AstrBotMessage,
    MessageMember,
    MessageType,
    Platform,
    PlatformMetadata,
    register_platform_adapter,
)

from .protocol import GLOBAL_DEVICE_HUB, DeviceSession, decode_frame
from .text_sanitizer import StreamTextSanitizer, sanitize_text_for_tts


def _extract_plain_text(message: MessageChain) -> str:
    parts: list[str] = []
    for comp in getattr(message, "chain", []):
        if isinstance(comp, Plain) and comp.text:
            parts.append(comp.text)
    if parts:
        return "".join(parts)
    if hasattr(message, "get_plain_text"):
        return message.get_plain_text() or ""
    return ""


class MiloMessageEvent(AstrMessageEvent):
    """封装单轮来自 Milo 硬件的语音文本事件，支持流式与非流式回推。"""

    def __init__(
        self,
        message_str: str,
        message_obj: AstrBotMessage,
        platform_meta: PlatformMetadata,
        session_id: str,
        device_session: DeviceSession,
        turn_id: str,
    ) -> None:
        super().__init__(message_str, message_obj, platform_meta, session_id)
        self.device_session = device_session
        self.turn_id = turn_id
        self.is_wake = True
        self.is_at_or_wake_command = True
        self._done_sent = False

    def _is_cancelled(self) -> bool:
        return self.turn_id in self.device_session.cancelled_turns

    async def send(self, message: MessageChain) -> None:
        if not self._is_cancelled():
            raw_text = _extract_plain_text(message)
            cleaned = sanitize_text_for_tts(raw_text)
            if cleaned:
                await self.device_session.send_frame(
                    "delta", turn_id=self.turn_id, text=cleaned
                )
            if not self._done_sent:
                await self.device_session.send_frame("done", turn_id=self.turn_id)
                self._done_sent = True
        await super().send(message)

    async def send_streaming(
        self,
        generator: AsyncGenerator[MessageChain, None],
        use_fallback: bool = False,
    ) -> None:
        sanitizer = StreamTextSanitizer()
        try:
            async for chain in generator:
                if self._is_cancelled():
                    break
                raw_text = _extract_plain_text(chain)
                if not raw_text:
                    continue
                cleaned = sanitizer.feed(raw_text)
                if cleaned:
                    ok = await self.device_session.send_frame(
                        "delta", turn_id=self.turn_id, text=cleaned
                    )
                    if not ok:
                        break
            if not self._is_cancelled():
                tail = sanitizer.flush()
                if tail:
                    await self.device_session.send_frame(
                        "delta", turn_id=self.turn_id, text=tail
                    )
        except Exception as exc:
            logger.error(f"[MiloAdapter] send_streaming error (turn={self.turn_id}): {exc}")
            await self.device_session.send_frame(
                "error", turn_id=self.turn_id, message=str(exc)
            )
        finally:
            if not self._done_sent and not self._is_cancelled():
                await self.device_session.send_frame("done", turn_id=self.turn_id)
                self._done_sent = True
            self._has_send_oper = True


MILO_CONFIG_METADATA: dict[str, dict[str, Any]] = {
    "host": {
        "description": "反向 Websocket 主机",
        "type": "string",
        "hint": "AstrBot 将作为服务器端。",
    },
    "port": {
        "description": "反向 Websocket 端口",
        "type": "int",
        "hint": "AstrBot WebSocket 服务端监听端口，默认 8765。",
    },
    "token": {
        "description": "反向 Websocket Token",
        "type": "string",
        "hint": "反向 Websocket Token。未设置则不启用 Token 验证。",
    },
    "logo_token": {
        "description": "Logo Token",
        "type": "string",
        "invisible": True,
    },
}


@register_platform_adapter(
    "milo_hardware",
    "Milo 语音硬件终端（WebSocket 双向流式 + 硬件工具控制）",
    default_config_tmpl={
        "id": "Milo终端",
        "type": "milo_hardware",
        "enable": True,
        "host": "0.0.0.0",
        "port": 8765,
        "token": "",
    },
    config_metadata=MILO_CONFIG_METADATA,
    adapter_display_name="Milo终端",
    logo_path="logo.png",
    support_streaming_message=True,
)
class MiloPlatformAdapter(Platform):
    """AstrBot v4 自定义平台适配器：启动 WS Server 对接 Milo ESP32 硬件。"""

    def __init__(
        self,
        platform_config: dict[str, Any],
        platform_settings: dict[str, Any],
        event_queue: asyncio.Queue,
    ) -> None:
        super().__init__(platform_config, event_queue)
        self.config = platform_config or {}
        self.settings = platform_settings or {}
        self.host: str = str(self.config.get("host", "0.0.0.0"))
        self.port: int = int(self.config.get("port", 8765))
        self.token: str = str(self.config.get("token", ""))
        self._stop_event = asyncio.Event()
        self._server: Any = None
        self.metadata = PlatformMetadata(
            name="milo_hardware",
            description="Milo 语音硬件终端",
            id=str(self.config.get("id", "Milo终端")),
            adapter_display_name="Milo终端",
            logo_path="logo.png",
            support_streaming_message=True,
        )

    def meta(self) -> PlatformMetadata:
        return self.metadata

    async def run(self) -> None:
        logger.info(
            f"[MiloAdapter] Starting WebSocket server on ws://{self.host}:{self.port}"
        )
        self._stop_event.clear()
        async with websockets.serve(
            self._handle_connection,
            self.host,
            self.port,
            ping_interval=20,
            ping_timeout=20,
            max_size=64 * 1024,
        ) as server:
            self._server = server
            await self._stop_event.wait()
        self._server = None
        logger.info("[MiloAdapter] WebSocket server stopped.")

    async def terminate(self) -> None:
        self._stop_event.set()
        if self._server is not None:
            self._server.close()

    async def send_by_session(self, session: Any, message_chain: MessageChain) -> None:
        """供定时任务、插件或跨端通知主动向 Milo 推送语音播报。"""
        device_id = str(getattr(session, "session_id", session))
        device = GLOBAL_DEVICE_HUB.get(device_id)
        if device is None:
            logger.warning(f"[MiloAdapter] Cannot push speak: device '{device_id}' offline")
            return
        text = sanitize_text_for_tts(_extract_plain_text(message_chain))
        if not text:
            return
        await device.send_frame("speak", text=text)

    async def _handle_connection(self, websocket: Any) -> None:
        device_id: str | None = None
        device_session: DeviceSession | None = None
        remote = getattr(websocket, "remote_address", None)
        logger.info(f"[MiloAdapter] Incoming connection from {remote}")

        try:
            # 1. 首帧必须在 10 秒内完成鉴权
            raw_auth = await asyncio.wait_for(websocket.recv(), timeout=10.0)
            auth_frame = decode_frame(raw_auth)
            if auth_frame is None or auth_frame.get("type") != "auth":
                await websocket.send(
                    '{"type":"auth_error","message":"first frame must be auth"}'
                )
                return

            req_token = str(auth_frame.get("token", ""))
            if self.token and req_token != self.token:
                await websocket.send(
                    '{"type":"auth_error","message":"invalid token"}'
                )
                logger.warning(f"[MiloAdapter] Auth failed from {remote}")
                return

            device_id = str(auth_frame.get("device_id") or "milo_default").strip()
            raw_caps = auth_frame.get("capabilities", [])
            capabilities = [str(c) for c in raw_caps] if isinstance(raw_caps, list) else []

            device_session = GLOBAL_DEVICE_HUB.register(device_id, websocket, capabilities)
            await device_session.send_frame("auth_ok", device_id=device_id)
            logger.info(
                f"[MiloAdapter] Device '{device_id}' authenticated, capabilities={capabilities}"
            )

            # 2. 主消息循环
            async for raw_msg in websocket:
                frame = decode_frame(raw_msg)
                if frame is None:
                    logger.warning(f"[MiloAdapter] Ignored malformed frame from {device_id}")
                    continue

                msg_type = frame["type"]
                if msg_type == "chat":
                    self._handle_chat(device_session, frame)
                elif msg_type == "tool_result":
                    GLOBAL_DEVICE_HUB.resolve_tool_result(frame)
                elif msg_type == "cancel":
                    turn_id = str(frame.get("turn_id", ""))
                    if turn_id:
                        device_session.cancelled_turns.add(turn_id)
                        logger.info(f"[MiloAdapter] Turn '{turn_id}' cancelled by {device_id}")
                else:
                    logger.debug(
                        f"[MiloAdapter] Unhandled frame type '{msg_type}' from {device_id}"
                    )

        except asyncio.TimeoutError:
            logger.warning(f"[MiloAdapter] Auth timeout from {remote}")
        except websockets.exceptions.ConnectionClosed:
            logger.info(f"[MiloAdapter] Device '{device_id or remote}' disconnected")
        except Exception as exc:
            logger.error(f"[MiloAdapter] Connection error ({device_id or remote}): {exc}")
        finally:
            if device_id is not None:
                GLOBAL_DEVICE_HUB.unregister(device_id, websocket)

    def _handle_chat(self, device_session: DeviceSession, frame: dict[str, Any]) -> None:
        text = str(frame.get("text", "")).strip()
        turn_id = str(frame.get("turn_id") or f"t_{uuid.uuid4().hex[:8]}")
        if not text:
            asyncio.create_task(
                device_session.send_frame("done", turn_id=turn_id)
            )
            return

        device_session.active_turn_id = turn_id
        device_session.cancelled_turns.discard(turn_id)

        abm = AstrBotMessage()
        abm.type = MessageType.FRIEND_MESSAGE
        abm.self_id = str(self.config.get("id") or "Milo终端")
        abm.session_id = device_session.device_id
        abm.message_id = turn_id
        abm.sender = MessageMember(
            user_id=device_session.device_id,
            nickname=device_session.device_id,
        )
        abm.message_str = text
        abm.message = [Plain(text=text)]
        abm.raw_message = frame

        event = MiloMessageEvent(
            message_str=text,
            message_obj=abm,
            platform_meta=self.meta(),
            session_id=device_session.device_id,
            device_session=device_session,
            turn_id=turn_id,
        )
        self.commit_event(event)

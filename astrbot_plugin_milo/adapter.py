"""Milo 语音硬件终端的 AstrBot v4 自定义平台适配器（WebSocket 双向流式）。"""

from __future__ import annotations

import asyncio
import contextlib
import hmac
import re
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

from .protocol import (
    GLOBAL_DEVICE_HUB,
    MAX_WS_FRAME_BYTES,
    DeviceSession,
    decode_frame,
    split_utf8_chunks,
)
from .text_sanitizer import StreamTextSanitizer, sanitize_text_for_tts

_MAX_CONCURRENT_CONNECTIONS = 32
_IGNORED_CHAIN_TYPES = frozenset(
    {
        "reasoning",
        "audio_chunk",
        "tool_call_result",
        "agent_stats",
        "ui_action_result",
    }
)
_TOOL_NAME_RE = re.compile(r"(?:调用工具|tool)[\s:：]+([A-Za-z0-9_\-.]+)", re.IGNORECASE)
_END_PUNCT = ("。", "！", "？", "!", "?", "；", ";")


def _get_str(mapping: dict[str, Any], key: str, default: str = "") -> str:
    val = mapping.get(key)
    return val if isinstance(val, str) else default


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
        self.device_session.active_events[self.turn_id] = self

    def _is_cancelled(self) -> bool:
        return self.device_session.is_cancelled(self.turn_id)

    async def _send_delta_chunks(self, text: str) -> bool:
        for chunk in split_utf8_chunks(text):
            ok = await self.device_session.send_frame(
                "delta", turn_id=self.turn_id, text=chunk
            )
            if not ok:
                return False
        return True

    async def send(self, message: MessageChain) -> None:
        if message is not None and not self._is_cancelled():
            msg_type = getattr(message, "type", None)
            if msg_type == "tool_call":
                raw_text = _extract_plain_text(message)
                match = _TOOL_NAME_RE.search(raw_text)
                tool_name = match.group(1) if match else ""
                await self.device_session.send_frame(
                    "status",
                    turn_id=self.turn_id,
                    state="tool_calling",
                    tool=tool_name,
                )
                await super().send(message)
                return

            if msg_type in _IGNORED_CHAIN_TYPES:
                await super().send(message)
                return

            raw_text = _extract_plain_text(message)
            cleaned = sanitize_text_for_tts(raw_text)
            if cleaned:
                await self._send_delta_chunks(cleaned)
        await super().send(message)

    async def send_streaming(
        self,
        generator: AsyncGenerator[MessageChain, None],
        use_fallback: bool = False,
    ) -> None:
        sanitizer = StreamTextSanitizer()
        last_sent = ""
        try:
            async with contextlib.aclosing(generator) as stream:
                async for chain in stream:
                    if self._is_cancelled():
                        break
                    chain_type = getattr(chain, "type", None)
                    if chain_type == "break":
                        tail = sanitizer.flush()
                        if tail:
                            if not await self._send_delta_chunks(tail):
                                break
                            last_sent = tail
                        if last_sent and not last_sent.rstrip().endswith(_END_PUNCT):
                            if not await self.device_session.send_frame(
                                "delta", turn_id=self.turn_id, text="。"
                            ):
                                break
                            last_sent = "。"
                        continue

                    if chain_type == "tool_call":
                        raw_text = _extract_plain_text(chain)
                        match = _TOOL_NAME_RE.search(raw_text)
                        tool_name = match.group(1) if match else ""
                        await self.device_session.send_frame(
                            "status",
                            turn_id=self.turn_id,
                            state="tool_calling",
                            tool=tool_name,
                        )
                        continue

                    if chain_type == "chatui_error":
                        err_text = _extract_plain_text(chain) or "AstrBot agent error"
                        await self.device_session.send_frame(
                            "error", turn_id=self.turn_id, message=err_text
                        )
                        self._done_sent = True
                        break

                    if chain_type in _IGNORED_CHAIN_TYPES:
                        continue

                    raw_text = _extract_plain_text(chain)
                    if not raw_text:
                        continue
                    cleaned = sanitizer.feed(raw_text)
                    if cleaned:
                        if not await self._send_delta_chunks(cleaned):
                            break
                        last_sent = cleaned

            if not self._is_cancelled() and not self._done_sent:
                tail = sanitizer.flush()
                if tail:
                    await self._send_delta_chunks(tail)
        except Exception as exc:
            logger.error(
                f"[MiloAdapter] send_streaming error (turn={self.turn_id}): {exc}"
            )
            if not self._done_sent and not self._is_cancelled():
                await self.device_session.send_frame(
                    "error", turn_id=self.turn_id, message=str(exc)
                )
                self._done_sent = True
        finally:
            if not self._done_sent and not self._is_cancelled():
                await self.device_session.send_frame("done", turn_id=self.turn_id)
                self._done_sent = True
            await super().send_streaming(generator, use_fallback)

    def cleanup_temporary_local_files(self) -> None:
        """AstrBot Pipeline 结束时的统一收尾钩子：确保任意分支都向硬件发送且仅发送一次终态帧。"""
        super().cleanup_temporary_local_files()
        self.device_session.active_events.pop(self.turn_id, None)
        if self.device_session.active_turn_id == self.turn_id:
            self.device_session.active_turn_id = ""
        if not self._done_sent and not self._is_cancelled():
            self._done_sent = True
            self.device_session.track_task(
                self.device_session.send_frame("done", turn_id=self.turn_id)
            )


MILO_CONFIG_METADATA: dict[str, dict[str, Any]] = {
    "host": {
        "description": "WebSocket 监听地址",
        "type": "string",
        "hint": "AstrBot WebSocket 服务端监听地址，默认 0.0.0.0。",
    },
    "port": {
        "description": "WebSocket 监听端口",
        "type": "int",
        "hint": "AstrBot WebSocket 服务端监听端口，默认 8765。",
    },
    "token": {
        "description": "WebSocket 鉴权 Token",
        "type": "string",
        "hint": "设备首帧鉴权 Token。建议在公网或局域网环境中务必设置强随机值；留空则不校验。",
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
        "enable": False,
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
        raw_host = self.config.get("host")
        self.host: str = raw_host.strip() if isinstance(raw_host, str) and raw_host.strip() else "0.0.0.0"
        raw_port = self.config.get("port", 8765)
        try:
            self.port: int = int(raw_port)
        except (TypeError, ValueError):
            logger.warning(f"[MiloAdapter] Invalid port '{raw_port}', falling back to 8765")
            self.port = 8765
        raw_token = self.config.get("token")
        self.token: str = raw_token if isinstance(raw_token, str) else ""
        self._stop_event = asyncio.Event()
        self._conn_sem = asyncio.Semaphore(_MAX_CONCURRENT_CONNECTIONS)
        self._server: Any = None
        self.metadata = PlatformMetadata(
            name="milo_hardware",
            description="Milo 语音硬件终端",
            id=_get_str(self.config, "id", "Milo终端") or "Milo终端",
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
        if not self.token:
            logger.warning(
                "[MiloAdapter] Security warning: WebSocket token is empty; "
                "any client that can reach this port can authenticate."
            )
        self._stop_event.clear()
        async with websockets.serve(
            self._handle_connection,
            self.host,
            self.port,
            ping_interval=20,
            ping_timeout=20,
            max_size=MAX_WS_FRAME_BYTES,
        ) as server:
            self._server = server
            await self._stop_event.wait()
        self._server = None
        logger.info("[MiloAdapter] WebSocket server stopped.")

    async def terminate(self) -> None:
        self._stop_event.set()
        await GLOBAL_DEVICE_HUB.close_all()
        if self._server is not None:
            self._server.close()
            await self._server.wait_closed()

    async def send_by_session(self, session: Any, message_chain: MessageChain) -> None:
        """供定时任务、插件或跨端通知主动向 Milo 推送语音播报。"""
        await super().send_by_session(session, message_chain)
        raw_sid = getattr(session, "session_id", None)
        if isinstance(raw_sid, str) and raw_sid:
            device_id = raw_sid
        else:
            raw_str = str(session)
            device_id = raw_str.rsplit(":", 1)[-1] if ":" in raw_str else raw_str

        device = GLOBAL_DEVICE_HUB.get(device_id)
        if device is None:
            logger.warning(
                f"[MiloAdapter] Cannot push speak: device '{device_id}' offline"
            )
            return
        text = sanitize_text_for_tts(_extract_plain_text(message_chain))
        if not text:
            return
        for chunk in split_utf8_chunks(text):
            await device.send_frame("speak", text=chunk)

    async def _handle_connection(self, websocket: Any) -> None:
        if self._conn_sem.locked():
            await websocket.close(1013, "too many concurrent connections")
            return

        async with self._conn_sem:
            await self._serve_authenticated_client(websocket)

    async def _serve_authenticated_client(self, websocket: Any) -> None:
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
                await websocket.close(1008, "first frame must be auth")
                return

            req_token = _get_str(auth_frame, "token")
            if self.token and not hmac.compare_digest(
                req_token.encode("utf-8"), self.token.encode("utf-8")
            ):
                await websocket.send(
                    '{"type":"auth_error","message":"invalid token"}'
                )
                await websocket.close(1008, "unauthorized")
                logger.warning(f"[MiloAdapter] Auth failed from {remote}")
                return

            raw_dev_id = _get_str(auth_frame, "device_id").strip()
            device_id = raw_dev_id or "milo_01"
            if len(device_id) > 64 or ":" in device_id or "!" in device_id:
                await websocket.send(
                    '{"type":"auth_error","message":"invalid device_id"}'
                )
                await websocket.close(1008, "invalid device_id")
                return

            raw_caps = auth_frame.get("capabilities", [])
            capabilities = (
                [c for c in raw_caps if isinstance(c, str) and c]
                if isinstance(raw_caps, list)
                else []
            )

            device_session = GLOBAL_DEVICE_HUB.register(
                device_id, websocket, capabilities
            )
            await device_session.send_frame("auth_ok", device_id=device_id)
            logger.info(
                f"[MiloAdapter] Device '{device_id}' authenticated, capabilities={capabilities}"
            )

            # 2. 主消息循环
            async for raw_msg in websocket:
                frame = decode_frame(raw_msg)
                if frame is None:
                    logger.warning(
                        f"[MiloAdapter] Ignored malformed frame from {device_id}"
                    )
                    continue

                msg_type = frame["type"]
                if msg_type == "chat":
                    await self._handle_chat(device_session, frame)
                elif msg_type == "tool_result":
                    GLOBAL_DEVICE_HUB.resolve_tool_result(device_id, frame)
                elif msg_type == "cancel":
                    self._handle_cancel(device_session, frame)
                else:
                    logger.debug(
                        f"[MiloAdapter] Unhandled frame type '{msg_type}' from {device_id}"
                    )

        except asyncio.TimeoutError:
            logger.warning(f"[MiloAdapter] Auth timeout from {remote}")
            with contextlib.suppress(Exception):
                await websocket.close(1008, "auth timeout")
        except websockets.exceptions.ConnectionClosed:
            logger.info(f"[MiloAdapter] Device '{device_id or remote}' disconnected")
        except Exception as exc:
            logger.error(
                f"[MiloAdapter] Connection error ({device_id or remote}): {exc}"
            )
        finally:
            if device_id is not None:
                GLOBAL_DEVICE_HUB.unregister(device_id, websocket)

    def _handle_cancel(
        self, device_session: DeviceSession, frame: dict[str, Any]
    ) -> None:
        turn_id = _get_str(frame, "turn_id").strip()
        if not turn_id:
            return
        device_session.mark_cancelled(turn_id)
        logger.info(
            f"[MiloAdapter] Turn '{turn_id}' cancelled by {device_session.device_id}"
        )
        active_ev = device_session.active_events.get(turn_id)
        if active_ev is not None:
            active_ev.stop_event()
            with contextlib.suppress(Exception):
                active_ev.set_extra("agent_stop_requested", True)
            try:
                from astrbot.core.utils.active_event_registry import (
                    active_event_registry,
                )

                active_event_registry.stop_all(active_ev.unified_msg_origin)
            except Exception:
                pass

    async def _handle_chat(
        self, device_session: DeviceSession, frame: dict[str, Any]
    ) -> None:
        text = _get_str(frame, "text").strip()
        turn_id = _get_str(frame, "turn_id").strip() or f"t_{uuid.uuid4().hex[:8]}"
        if not text:
            await device_session.send_frame("done", turn_id=turn_id)
            return

        device_session.active_turn_id = turn_id
        device_session.clear_cancelled(turn_id)

        abm = AstrBotMessage()
        abm.type = MessageType.FRIEND_MESSAGE
        abm.self_id = _get_str(self.config, "id", "Milo终端") or "Milo终端"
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

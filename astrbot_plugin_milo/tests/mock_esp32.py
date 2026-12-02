#!/usr/bin/env python3
"""模拟 Milo ESP32 硬件客户端，用于在不烧录固件的情况下联调 AstrBot 插件。"""

from __future__ import annotations

import argparse
import asyncio
import json
import time
import uuid

import websockets


class MockMiloDevice:
    def __init__(self, url: str, device_id: str, token: str) -> None:
        self.url = url
        self.device_id = device_id
        self.token = token
        self.volume = 80
        self.start_time = time.monotonic()

    def handle_tool(self, name: str, args: object) -> tuple[bool, dict, str]:
        if not isinstance(args, dict):
            return False, {}, "invalid arguments object"
        if name == "set_volume":
            try:
                level = round(float(args.get("level", self.volume)))
            except (TypeError, ValueError):
                return False, {}, "invalid numeric field 'level'"
            self.volume = max(0, min(100, level))
            print(f"\n[HW] set_volume -> {self.volume}%")
            return True, {"volume": self.volume}, ""
        if name == "get_device_status":
            status = {
                "volume": self.volume,
                "wifi_rssi": -48,
                "free_heap_bytes": 180000,
                "free_psram_bytes": 6200000,
                "uptime_sec": int(time.monotonic() - self.start_time),
            }
            print(f"\n[HW] get_device_status -> {status}")
            return True, status, ""
        return False, {}, f"unsupported_tool: {name}"

    async def run(self) -> None:
        print(f"Connecting to {self.url} as {self.device_id}...")
        async with websockets.connect(self.url) as ws:
            auth_frame = {
                "type": "auth",
                "device_id": self.device_id,
                "token": self.token,
                "capabilities": ["set_volume", "get_device_status"],
            }
            await ws.send(json.dumps(auth_frame, ensure_ascii=False))
            resp = json.loads(await ws.recv())
            print(f"[Auth] {resp}")
            if resp.get("type") != "auth_ok":
                return

            done_event = asyncio.Event()
            current_turn_id = ""
            disconnected = False

            async def recv_loop() -> None:
                nonlocal disconnected
                try:
                    async for raw in ws:
                        frame = json.loads(raw)
                        ftype = frame.get("type")
                        frame_turn = frame.get("turn_id", "")
                        if ftype == "delta":
                            if not frame_turn or frame_turn == current_turn_id:
                                print(frame.get("text", ""), end="", flush=True)
                        elif ftype == "done":
                            if not frame_turn or frame_turn == current_turn_id:
                                print("\n[Done]")
                                done_event.set()
                        elif ftype == "status":
                            if not frame_turn or frame_turn == current_turn_id:
                                print(
                                    f"\n[Status] state={frame.get('state')} tool={frame.get('tool')}"
                                )
                        elif ftype == "tool_call":
                            ok, result, err = self.handle_tool(
                                str(frame.get("name", "")), frame.get("args", {})
                            )
                            reply = {
                                "type": "tool_result",
                                "call_id": frame.get("call_id", ""),
                                "ok": ok,
                                "result": result,
                                "error": err,
                            }
                            await ws.send(json.dumps(reply, ensure_ascii=False))
                        elif ftype == "speak":
                            print(f"\n[Proactive Speak] {frame.get('text', '')}")
                        elif ftype == "error":
                            if not frame_turn or frame_turn == current_turn_id:
                                print(f"\n[Error] {frame.get('message', '')}")
                                done_event.set()
                except websockets.exceptions.ConnectionClosed as exc:
                    print(f"\n[Disconnected] {exc}")
                finally:
                    disconnected = True
                    done_event.set()

            recv_task = asyncio.create_task(recv_loop())
            loop = asyncio.get_running_loop()

            try:
                print("输入对话内容并回车（输入 quit 退出）：")
                while not disconnected:
                    try:
                        text = await loop.run_in_executor(None, input, "\nYou> ")
                    except (EOFError, KeyboardInterrupt):
                        break
                    if disconnected:
                        break
                    text = text.strip()
                    if not text:
                        continue
                    if text.lower() in ("quit", "exit"):
                        break
                    done_event.clear()
                    current_turn_id = f"t_{uuid.uuid4().hex[:8]}"
                    print("Milo> ", end="", flush=True)
                    await ws.send(
                        json.dumps(
                            {"type": "chat", "turn_id": current_turn_id, "text": text},
                            ensure_ascii=False,
                        )
                    )
                    await done_event.wait()
            finally:
                recv_task.cancel()


def main() -> None:
    parser = argparse.ArgumentParser(description="Mock Milo ESP32 WebSocket Client")
    parser.add_argument("--url", default="ws://127.0.0.1:8765")
    parser.add_argument("--device-id", default="milo_01")
    parser.add_argument("--token", default="change-me-milo-token")
    args = parser.parse_args()
    asyncio.run(MockMiloDevice(args.url, args.device_id, args.token).run())


if __name__ == "__main__":
    main()

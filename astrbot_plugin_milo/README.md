# Milo终端 (`astrbot_plugin_milo`)

面向 **AstrBot v4.29.4** 的 Milo 语音硬件终端插件：提供 WebSocket 双向流式平台适配器（`Milo终端` / `milo_hardware`）及本地硬件控制 AI Tools（`set_volume`、`get_device_status`）。

## 安装与启用

1. 将本目录复制到 AstrBot 的 `data/plugins/astrbot_plugin_milo`（或创建软链接）。
2. 确保 AstrBot Python 环境已安装 `websockets>=12.0`（AstrBot 会自动读取 `requirements.txt`）。
3. 重启 AstrBot，在 WebUI 中：
   - 打开 **平台管理 → 新增平台 → `Milo终端`**（`milo_hardware`）。
   - 配置监听地址（默认 `0.0.0.0`）、端口（默认 `8765`）与 `token`，并启用。
   - 确认 AstrBot 已开启 **流式输出（Streaming）** 且已配置好 LLM 提供商（无需配置 AstrBot 的 STT/TTS）。

## 使用模拟客户端联调

```bash
python3 tests/mock_esp32.py --url ws://127.0.0.1:8765 --device-id milo_01 --token change-me-milo-token
```

可依次测试：
- 普通聊天：“你好，介绍一下你自己”
- 调节音量：“把音量调到 50”
- 查询设备信息：“看看设备现在的状态”

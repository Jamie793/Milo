"""面向语音 TTS 的口语文本清洗工具（支持流式增量与整段清洗）。"""

from __future__ import annotations

import re

_URL_RE = re.compile(r"https?://\S+|www\.\S+", re.IGNORECASE)
_MD_LINK_RE = re.compile(r"\[([^\]]+)\]\(([^)]+)\)")
_CODE_BLOCK_RE = re.compile(r"```[\s\S]*?```")
_INLINE_CODE_RE = re.compile(r"`([^`]*)`")
_HEADING_RE = re.compile(r"(?m)^\s{0,3}#{1,6}\s*")
_LIST_MARKER_RE = re.compile(r"(?m)^\s*[-*+]\s+")
_BOLD_ITALIC_RE = re.compile(r"(\*{1,3}|_{1,3}|~~)")
_MULTI_SPACE_RE = re.compile(r"[ \t]{2,}")
_MULTI_NEWLINE_RE = re.compile(r"\n{2,}")

# 常见 Emoji / 符号区段（保留中文、英文、数字及常规标点）
_EMOJI_RE = re.compile(
    "["
    "\U0001F300-\U0001F9FF"
    "\U0001FA00-\U0001FAFF"
    "\U00002600-\U000027BF"
    "\U0000FE00-\U0000FE0F"
    "\U0000200D"
    "]+",
    flags=re.UNICODE,
)


def sanitize_text_for_tts(text: str) -> str:
    """将整段 Markdown/富文本清洗为适合 TTS 朗读的纯口语文本。"""
    if not text:
        return ""
    s = _CODE_BLOCK_RE.sub(" 代码内容已省略。", text)
    s = _MD_LINK_RE.sub(r"\1", s)
    s = _URL_RE.sub("", s)
    s = _INLINE_CODE_RE.sub(r"\1", s)
    s = _HEADING_RE.sub("", s)
    s = _LIST_MARKER_RE.sub("", s)
    s = _BOLD_ITALIC_RE.sub("", s)
    s = _EMOJI_RE.sub("", s)
    s = _MULTI_NEWLINE_RE.sub("。", s)
    s = s.replace("\r", "").replace("\n", " ")
    s = _MULTI_SPACE_RE.sub(" ", s)
    return s.strip()


class StreamTextSanitizer:
    """流式增量清洗器：尽量低延迟吐出安全文本，过滤 Markdown/代码块/URL/Emoji。"""

    def __init__(self) -> None:
        self._in_code_block = False
        self._pending = ""

    def feed(self, chunk: str) -> str:
        if not chunk:
            return ""
        text = self._pending + chunk
        self._pending = ""

        out: list[str] = []
        i = 0
        n = len(text)
        while i < n:
            # 检测三反引号代码块边界
            if text.startswith("```", i):
                self._in_code_block = not self._in_code_block
                if not self._in_code_block:
                    out.append("，代码内容已省略。")
                i += 3
                continue

            # 末尾可能出现不完整的 ` 或 ``
            if text[i] == "`" and n - i < 3 and text[i:] == "`" * (n - i):
                self._pending = text[i:]
                break

            if self._in_code_block:
                i += 1
                continue

            ch = text[i]
            # 跳过常见 Markdown 装饰字符
            if ch in ("*", "#", "`", "~"):
                i += 1
                continue
            if ch in ("\r", "\n"):
                out.append(" ")
                i += 1
                continue

            out.append(ch)
            i += 1

        cleaned = "".join(out)
        if not cleaned:
            return ""
        cleaned = _URL_RE.sub("", cleaned)
        cleaned = _EMOJI_RE.sub("", cleaned)
        cleaned = _MULTI_SPACE_RE.sub(" ", cleaned)
        return cleaned

    def flush(self) -> str:
        if not self._pending:
            return ""
        rem = self._pending
        self._pending = ""
        if self._in_code_block:
            return ""
        return rem.replace("`", "")

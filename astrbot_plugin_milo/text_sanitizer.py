"""面向语音 TTS 的口语文本清洗工具（支持流式增量与整段清洗）。"""

from __future__ import annotations

import re

# 仅匹配合法 ASCII URL 字符，避免 \S+ 误吞紧跟在 URL 后的中文字符
_URL_RE = re.compile(
    r"(?:https?://|www\.)[A-Za-z0-9\-._~:/?#\[\]@!$&'*+,;=%]+",
    re.IGNORECASE,
)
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

_URL_PREFIXES = ("http://", "https://", "www.")
_MAX_PENDING_LEN = 256


def _is_url_char(ch: str) -> bool:
    code = ord(ch)
    if code >= 128:
        return False
    return ch.isalnum() or ch in "-._~:/?#[]@!$&'*+,;=%"


def _might_be_url_prefix(buf: str) -> bool:
    low = buf.lower()
    return any(p.startswith(low) or low.startswith(p) for p in _URL_PREFIXES)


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
    """流式增量清洗器：低延迟吐出安全口语文本，跨 chunk 过滤代码块/Markdown链接/URL/Emoji。"""

    def __init__(self) -> None:
        self._in_code_block = False
        self._at_line_start = True
        self._pending = ""
        self._hold_mode: str = ""  # "", "url", "link"
        self._hold_buf: str = ""

    def _clean_fragment(self, text: str) -> str:
        if not text:
            return ""
        s = _MD_LINK_RE.sub(r"\1", text)
        s = _URL_RE.sub("", s)
        s = _EMOJI_RE.sub("", s)
        s = _MULTI_SPACE_RE.sub(" ", s)
        return s

    def _flush_hold(self, out: list[str]) -> None:
        if self._hold_buf:
            out.append(self._clean_fragment(self._hold_buf))
            self._hold_buf = ""
        self._hold_mode = ""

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
                self._flush_hold(out)
                self._in_code_block = not self._in_code_block
                if not self._in_code_block:
                    out.append("，代码内容已省略。")
                self._at_line_start = False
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

            # 处于 Markdown 链接 [text](url) 跨 chunk 缓冲态
            if self._hold_mode == "link":
                self._hold_buf += ch
                i += 1
                if ch == ")" or ch in ("\r", "\n") or len(self._hold_buf) >= _MAX_PENDING_LEN:
                    self._flush_hold(out)
                    if ch in ("\r", "\n"):
                        self._at_line_start = True
                elif ch == "]" and (i < n and text[i] != "("):
                    # 仅普通方括号而非链接
                    self._flush_hold(out)
                continue

            # 处于 URL 跨 chunk 缓冲态
            if self._hold_mode == "url":
                if _is_url_char(ch) and len(self._hold_buf) < _MAX_PENDING_LEN:
                    self._hold_buf += ch
                    i += 1
                    if not _might_be_url_prefix(self._hold_buf):
                        self._flush_hold(out)
                    continue
                # 遇到中文/空白/结束边界，先清算 URL 再重新处理当前字符
                self._flush_hold(out)
                continue

            # 行首跳过 Markdown 标题标记 '#'
            if self._at_line_start:
                if ch in (" ", "\t"):
                    out.append(ch)
                    i += 1
                    continue
                if ch == "#":
                    while i < n and text[i] == "#":
                        i += 1
                    if i < n and text[i] == " ":
                        i += 1
                    self._at_line_start = False
                    continue

            if ch in ("\r", "\n"):
                out.append(" ")
                self._at_line_start = True
                i += 1
                continue

            self._at_line_start = False

            # 检测 Markdown 链接起始
            if ch == "[":
                self._hold_mode = "link"
                self._hold_buf = ch
                i += 1
                continue

            # 检测 URL 起始（h/H 或 w/W 且不紧跟在 ASCII 字母数字之后）
            if ch in ("h", "H", "w", "W"):
                prev = out[-1][-1] if out and out[-1] else ""
                if not (prev.isascii() and prev.isalnum()):
                    self._hold_mode = "url"
                    self._hold_buf = ch
                    i += 1
                    continue

            # 跳过常见 Markdown 装饰字符（保留行内 '#' 如 C#）
            if ch in ("*", "`", "~"):
                i += 1
                continue

            out.append(ch)
            i += 1

        cleaned = "".join(out)
        if not cleaned:
            return ""
        return self._clean_fragment(cleaned)

    def flush(self) -> str:
        out: list[str] = []
        if not self._in_code_block:
            self._flush_hold(out)
            if self._pending:
                out.append(self._pending.replace("`", ""))
        else:
            self._hold_buf = ""
            self._hold_mode = ""
        self._pending = ""
        return self._clean_fragment("".join(out))

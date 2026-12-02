#pragma once

#include <array>
#include <cctype>
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>

namespace VoiceAssistant::Detail {

/**
 * @brief UTF-8 aware streaming sentence splitter for low-latency LLM -> TTS pipelining.
 *
 * Splits the first clause aggressively on commas/colons once a short threshold is reached
 * to minimize time-to-first-audio (TTFA), then splits subsequent text on sentence-ending
 * punctuation (or soft clause boundaries when a sentence grows long) so TTS synthesis stays
 * natural and responsive.
 */
class SentenceSplitter {
public:
    using EmitCallback = std::function<void(std::string)>;

    static constexpr size_t FIRST_CLAUSE_MIN_BYTES = 18;   // ~6 Chinese chars
    static constexpr size_t NORMAL_SENTENCE_MIN_BYTES = 12; // ~4 Chinese chars
    static constexpr size_t SOFT_SPLIT_MAX_BYTES = 96;      // ~32 Chinese chars
    static constexpr size_t HARD_SPLIT_MAX_BYTES = 180;     // ~60 Chinese chars

    void reset() noexcept
    {
        buf_.clear();
        first_emitted_ = false;
    }

    void feed(std::string_view delta, const EmitCallback &on_sentence)
    {
        for (const char ch : delta) {
            if (is_markdown_noise(ch)) {
                continue;
            }
            buf_.push_back(ch);
        }

        extract_ready_sentences(on_sentence);
    }

    void flush(const EmitCallback &on_sentence)
    {
        std::string tail = trim(buf_);
        buf_.clear();
        if (!tail.empty() && has_speakable_content(tail)) {
            first_emitted_ = true;
            on_sentence(std::move(tail));
        }
    }

private:
    [[nodiscard]] static bool is_markdown_noise(char ch) noexcept
    {
        return ch == '*' || ch == '`' || ch == '#' || ch == '_';
    }

    [[nodiscard]] static bool is_ascii_space(char ch) noexcept
    {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
    }

    [[nodiscard]] static std::string trim(std::string_view sv)
    {
        size_t start = 0;
        while (start < sv.size() && is_ascii_space(sv[start])) {
            ++start;
        }
        size_t end = sv.size();
        while (end > start && is_ascii_space(sv[end - 1])) {
            --end;
        }
        return std::string{sv.substr(start, end - start)};
    }

    [[nodiscard]] static bool has_speakable_content(std::string_view sv) noexcept
    {
        for (const unsigned char ch : sv) {
            if (ch >= 0x80U || std::isalnum(ch)) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] static size_t match_delimiter_at(std::string_view s,
                                                   size_t pos,
                                                   bool &is_strong) noexcept
    {
        static constexpr std::array<std::string_view, 8> STRONG_DELIMS = {
            "\xE3\x80\x82", // 。
            "\xEF\xBC\x81", // ！
            "\xEF\xBC\x9F", // ？
            "\xEF\xBC\x9B", // ；
            "\n",
            "!",
            "?",
            ";",
        };
        static constexpr std::array<std::string_view, 6> SOFT_DELIMS = {
            "\xEF\xBC\x8C", // ，
            "\xE3\x80\x81", // 、
            "\xEF\xBC\x9A", // ：
            ",",
            ":",
            "\xE2\x80\xA6", // …
        };

        const std::string_view tail = s.substr(pos);
        for (const auto d : STRONG_DELIMS) {
            if (tail.starts_with(d)) {
                is_strong = true;
                return d.size();
            }
        }
        // Treat ASCII '.' as strong delimiter only when not inside a decimal number like 3.14
        // If '.' is at the very end of the buffer right after a digit, wait for the next chunk.
        if (tail.starts_with(".")) {
            const bool prev_digit = (pos > 0) && std::isdigit(static_cast<unsigned char>(s[pos - 1]));
            if (prev_digit && pos + 1 >= s.size()) {
                return 0;
            }
            const bool next_digit =
                (pos + 1 < s.size()) && std::isdigit(static_cast<unsigned char>(s[pos + 1]));
            if (!prev_digit || !next_digit) {
                is_strong = true;
                return 1;
            }
        }
        for (const auto d : SOFT_DELIMS) {
            if (tail.starts_with(d)) {
                is_strong = false;
                return d.size();
            }
        }
        return 0;
    }

    [[nodiscard]] static size_t utf8_char_len(unsigned char lead) noexcept
    {
        if ((lead & 0x80U) == 0x00U) {
            return 1U;
        }
        if ((lead & 0xE0U) == 0xC0U) {
            return 2U;
        }
        if ((lead & 0xF0U) == 0xE0U) {
            return 3U;
        }
        if ((lead & 0xF8U) == 0xF0U) {
            return 4U;
        }
        return 1U;
    }

    [[nodiscard]] static size_t find_utf8_safe_cut(std::string_view s, size_t max_bytes) noexcept
    {
        size_t cut = std::min(s.size(), max_bytes);
        if (cut == 0) {
            return 0;
        }
        // If cutting inside s, back up past any UTF-8 continuation bytes
        if (cut < s.size()) {
            while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0U) == 0x80U) {
                --cut;
            }
        } else {
            // Even when cut == s.size(), ensure the trailing codepoint is complete
            size_t last_lead = cut - 1U;
            while (last_lead > 0 && (static_cast<unsigned char>(s[last_lead]) & 0xC0U) == 0x80U) {
                --last_lead;
            }
            const size_t expected = utf8_char_len(static_cast<unsigned char>(s[last_lead]));
            if (last_lead + expected > cut) {
                cut = last_lead;
            }
        }
        return (cut > 0) ? cut : std::min(s.size(), max_bytes);
    }

    void extract_ready_sentences(const EmitCallback &on_sentence)
    {
        while (!buf_.empty()) {
            size_t split_end = 0;

            for (size_t i = 0; i < buf_.size(); ++i) {
                bool is_strong = false;
                const size_t dlen = match_delimiter_at(buf_, i, is_strong);
                if (dlen == 0) {
                    continue;
                }

                const size_t candidate_end = i + dlen;
                const bool allow_soft =
                    (!first_emitted_ && candidate_end >= FIRST_CLAUSE_MIN_BYTES) ||
                    (candidate_end >= SOFT_SPLIT_MAX_BYTES);
                const bool allow_strong =
                    candidate_end >= (first_emitted_ ? NORMAL_SENTENCE_MIN_BYTES : 6U);

                if ((is_strong && allow_strong) || (!is_strong && allow_soft)) {
                    split_end = candidate_end;
                    break;
                }
                i += dlen - 1;
            }

            if (split_end == 0 && buf_.size() >= HARD_SPLIT_MAX_BYTES) {
                split_end = find_utf8_safe_cut(buf_, HARD_SPLIT_MAX_BYTES);
            }

            if (split_end == 0) {
                break;
            }

            std::string piece = trim(std::string_view{buf_}.substr(0, split_end));
            buf_.erase(0, split_end);

            if (!piece.empty() && has_speakable_content(piece)) {
                first_emitted_ = true;
                on_sentence(std::move(piece));
            }
        }
    }

    std::string buf_;
    bool first_emitted_ = false;
};

} // namespace VoiceAssistant::Detail

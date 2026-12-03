#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace BleConfig::Detail {

inline constexpr uint8_t FRAME_MAGIC = 0xA5;
inline constexpr size_t FRAME_HEADER_BYTES = 4;
inline constexpr size_t MAX_REASSEMBLED_BYTES = 4096;
inline constexpr uint8_t MAX_CHUNKS = 64;
inline constexpr size_t MIN_ATT_MTU = 23;

class FrameReassembler {
public:
    void reset() noexcept
    {
        active_ = false;
        seq_ = 0;
        total_ = 0;
        next_index_ = 0;
        buffer_.clear();
    }

    /**
     * @brief Feed one incoming BLE chunk.
     * @return Complete UTF-8 payload when the final chunk arrives; std::nullopt if more chunks
     *         are needed or if the chunk was malformed (in which case state is reset).
     */
    [[nodiscard]] std::optional<std::string> feed(std::span<const uint8_t> packet,
                                                  std::string &err_out)
    {
        err_out.clear();
        if (packet.size() < FRAME_HEADER_BYTES) {
            reset();
            err_out = "frame too short";
            return std::nullopt;
        }

        const uint8_t magic = packet[0];
        const uint8_t seq = packet[1];
        const uint8_t total = packet[2];
        const uint8_t index = packet[3];
        if (magic != FRAME_MAGIC) {
            reset();
            err_out = "invalid frame magic";
            return std::nullopt;
        }
        if (total == 0 || total > MAX_CHUNKS || index >= total) {
            reset();
            err_out = "invalid chunk header";
            return std::nullopt;
        }

        const auto payload = packet.subspan(FRAME_HEADER_BYTES);
        if (index == 0) {
            reset();
            active_ = true;
            seq_ = seq;
            total_ = total;
            next_index_ = 0;
        }

        if (!active_ || seq != seq_ || total != total_ || index != next_index_) {
            reset();
            err_out = "out-of-order chunk";
            return std::nullopt;
        }

        if (buffer_.size() + payload.size() > MAX_REASSEMBLED_BYTES) {
            reset();
            err_out = "payload exceeds 4096 bytes";
            return std::nullopt;
        }

        buffer_.append(reinterpret_cast<const char *>(payload.data()), payload.size());
        ++next_index_;

        if (next_index_ == total_) {
            std::string completed = std::move(buffer_);
            reset();
            return completed;
        }
        return std::nullopt;
    }

private:
    bool active_ = false;
    uint8_t seq_ = 0;
    uint8_t total_ = 0;
    uint8_t next_index_ = 0;
    std::string buffer_;
};

[[nodiscard]] inline std::vector<std::vector<uint8_t>> encode_frames(std::string_view payload,
                                                                     uint8_t seq,
                                                                     uint16_t att_mtu)
{
    const size_t effective_mtu = std::max<size_t>(att_mtu, MIN_ATT_MTU);
    // ATT notification overhead is 3 bytes; framing header is 4 bytes.
    const size_t max_chunk_payload = std::max<size_t>(1, effective_mtu - 3 - FRAME_HEADER_BYTES);

    const size_t total_chunks = payload.empty()
                                    ? 1
                                    : (payload.size() + max_chunk_payload - 1) / max_chunk_payload;
    if (total_chunks > MAX_CHUNKS) {
        return {};
    }

    std::vector<std::vector<uint8_t>> frames;
    frames.reserve(total_chunks);

    for (size_t i = 0; i < total_chunks; ++i) {
        const size_t offset = i * max_chunk_payload;
        const size_t len = std::min(max_chunk_payload, payload.size() - offset);

        std::vector<uint8_t> pkt;
        pkt.reserve(FRAME_HEADER_BYTES + len);
        pkt.push_back(FRAME_MAGIC);
        pkt.push_back(seq);
        pkt.push_back(static_cast<uint8_t>(total_chunks));
        pkt.push_back(static_cast<uint8_t>(i));
        for (size_t j = 0; j < len; ++j) {
            pkt.push_back(static_cast<uint8_t>(payload[offset + j]));
        }
        frames.push_back(std::move(pkt));
    }
    return frames;
}

} // namespace BleConfig::Detail

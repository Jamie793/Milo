#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Milo::Core::Ble {

[[nodiscard]] std::vector<std::vector<uint8_t>> encode_frames(std::string_view payload,
                                                              uint8_t seq,
                                                              uint16_t att_mtu);

class FrameReassembler {
public:
    void reset() noexcept;

    [[nodiscard]] std::optional<std::string> feed(std::span<const uint8_t> packet,
                                                  std::string &err_out);

private:
    bool active_ = false;
    uint8_t seq_ = 0;
    uint8_t total_ = 0;
    uint8_t next_index_ = 0;
    std::string buffer_;
};

} // namespace Milo::Core::Ble

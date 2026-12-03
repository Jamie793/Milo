#include "core/ble/ble_config.hpp"
#include "core/ble/ble_framer.hpp"

#include <cassert>
#include <cstdio>
#include <string>

int main()
{
    using namespace Milo::Core::Ble;

    // 1. Single-chunk round-trip
    {
        const std::string msg = R"({"cmd":"get_config"})";
        const auto frames = encode_frames(msg, 7, 247);
        assert(frames.size() == 1);
        assert(frames[0][0] == FRAME_MAGIC);
        assert(frames[0][1] == 7);
        assert(frames[0][2] == 1);
        assert(frames[0][3] == 0);

        FrameReassembler r;
        std::string err;
        const auto out = r.feed(frames[0], err);
        assert(err.empty());
        assert(out.has_value());
        assert(*out == msg);
    }

    // 2. Multi-chunk UTF-8 round-trip at minimum MTU 23
    {
        const std::string long_msg =
            R"({"cmd":"set_config","config":{"tts_voice":"苏打糖果","wifi_ssid":"MyCuteHomeWiFi_5G","ab_ws_url":"ws://192.168.1.10:8765"}})";
        const auto frames = encode_frames(long_msg, 42, MIN_ATT_MTU);
        assert(frames.size() > 5);

        FrameReassembler r;
        std::string err;
        std::optional<std::string> out;
        for (const auto &pkt : frames) {
            out = r.feed(pkt, err);
            assert(err.empty());
        }
        assert(out.has_value());
        assert(*out == long_msg);
    }

    // 3. Invalid magic & out-of-order rejection
    {
        FrameReassembler r;
        std::string err;
        const std::vector<uint8_t> bad_magic{0x00, 1, 1, 0, 'a'};
        assert(!r.feed(bad_magic, err).has_value());
        assert(!err.empty());

        const auto frames = encode_frames(R"({"a":"12345678901234567890"})", 3, MIN_ATT_MTU);
        assert(frames.size() >= 2);
        assert(!r.feed(frames[0], err).has_value());
        assert(err.empty());
        const std::vector<uint8_t> wrong_idx{FRAME_MAGIC, 3, static_cast<uint8_t>(frames.size()), 2, 'x'};
        assert(!r.feed(wrong_idx, err).has_value());
        assert(!err.empty());
    }

    std::puts("ble_framer_test PASSED");
    return 0;
}

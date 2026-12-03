#include "core/ble/backends/mock_ble_backend.hpp"
#include "core/ble/ble_service.hpp"
#include "core/device/device_model.hpp"
#include "core/device/device_service.hpp"
#include "core/device/device_store.hpp"

#include <cassert>
#include <cstdio>
#include <memory>
#include <string>

int main()
{
    using namespace Milo::Core;

    // 1. Masked JSON parsing & minimal diff patch
    {
        const auto base = Device::parse_masked_config_json(
            R"({"provisioned":true,"wifi_ssid":"HomeWiFi","wifi_pass_set":true,"use_astrbot":false,"spk_volume":80,"spk_gain":1.8})");
        assert(base.provisioned);
        assert(base.wifi_ssid == "HomeWiFi");
        assert(base.wifi_pass_set);
        assert(base.spk_volume == 80);

        auto draft = base;
        draft.wifi_pass.clear();
        draft.tts_model = "mimo-v2.5-tts";
        draft.tts_voice_prompt = "温柔少年音";
        draft.tts_voice = "冰糖";
        draft.tts_optimize_text_preview = true;
        draft.spk_volume = 65;

        const std::string patch = Device::build_diff_patch_json(draft, base);
        assert(patch.find("wifi_pass") == std::string::npos);
        assert(patch.find("wifi_ssid") == std::string::npos);
        assert(patch.find(R"("tts_model":"mimo-v2.5-tts")") != std::string::npos);
        assert(patch.find(R"("tts_voice_prompt":"温柔少年音")") != std::string::npos);
        assert(patch.find(R"("tts_voice":"冰糖")") != std::string::npos);
        assert(patch.find(R"("tts_optimize_text_preview":true)") != std::string::npos);
        assert(patch.find(R"("spk_volume":65)") != std::string::npos);
    }

    // 2. End-to-end DeviceStore <-> BleService <-> MockBleBackend flow
    {
        auto backend = std::make_shared<Ble::MockBleBackend>();
        auto ble = std::make_shared<Ble::BleService>(backend);
        auto svc = std::make_shared<Device::DeviceService>(ble);
        Device::DeviceStore store(svc);

        assert(store.connect("AA:BB:CC:11:22:33", "Milo-2233"));
        assert(store.state().is_connected);
        assert(store.state().info.device_id == "Milo_112233");
        assert(store.state().config.wifi_ssid == "MiloHome");

        assert(store.scan_wifi());
        assert(store.state().scanned_wifi.size() == 2);
        assert(store.state().scanned_wifi[0].ssid == "MiloHome");

        auto draft = store.state().config;
        draft.spk_volume = 70;
        assert(store.save_diff(draft, true));
        assert(!store.state().is_connected);

        // Saving with no diff while reboot=true must still send reboot and disconnect
        assert(store.connect("AA:BB:CC:11:22:33", "Milo-2233"));
        const auto unchanged = store.state().config;
        assert(store.save_diff(unchanged, true));
        assert(!store.state().is_connected);
    }

    // 3. Saved devices local persistence across DeviceStore restarts
    {
        const std::string temp_path = "/tmp/milo_test_saved_devices.tsv";
        std::remove(temp_path.c_str());

        auto backend = std::make_shared<Ble::MockBleBackend>();
        auto ble = std::make_shared<Ble::BleService>(backend);
        auto svc = std::make_shared<Device::DeviceService>(ble);

        {
            Device::DeviceStore store1(svc, temp_path);
            assert(store1.saved_devices().empty());
            assert(store1.connect("AA:BB:CC:11:22:33", "Milo-2233"));
            assert(store1.saved_devices().size() == 1);
            assert(store1.saved_devices()[0].id == "AA:BB:CC:11:22:33");
            assert(store1.saved_devices()[0].device_id == "Milo_112233");
            store1.disconnect();
        }
        {
            Device::DeviceStore store2(svc, temp_path);
            assert(store2.saved_devices().size() == 1);
            assert(store2.saved_devices()[0].id == "AA:BB:CC:11:22:33");
            assert(store2.saved_devices()[0].name == "Milo-2233");
            store2.remove_saved_device("AA:BB:CC:11:22:33");
            assert(store2.saved_devices().empty());
        }
        {
            Device::DeviceStore store3(svc, temp_path);
            assert(store3.saved_devices().empty());
        }
        std::remove(temp_path.c_str());
    }

    std::puts("device_model_test PASSED");
    return 0;
}

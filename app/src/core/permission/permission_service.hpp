#pragma once

namespace Milo::Core::Permission {

class PermissionService {
public:
    [[nodiscard]] bool ensure_ble_permissions() const
    {
        // Android 侧由 BleBridge.kt 在扫描前申请 BLUETOOTH_SCAN / BLUETOOTH_CONNECT；桌面默认放行
        return true;
    }
};

} // namespace Milo::Core::Permission

#include "alert_engine.h"

#include "protocols/protocol_types.h"
#include "storage/paths.h"
#include "storage/preferences_store.h"

#include <shellapi.h>

namespace pr {

std::vector<PrAlertEvent> AlertEngine::observe(std::span<const PrDevice> devices, const PrPreferences& prefs, bool busy) {
    std::vector<PrAlertEvent> result;
    auto emit = [&](const PrDevice& device, int level, bool full) {
        PrAlertEvent evt{};
        copy_text(evt.device_id, device.id);
        copy_text(evt.display_name, device.alias[0] ? device.alias : device.name);
        evt.level = level;
        evt.is_full_charge = full;
        result.push_back(evt);
    };
    for (const auto& device : devices) {
        if (!device.connected || device.is_cached) continue;
        auto& state = states_[device.id];
        const int threshold = valid_custom_threshold(device.custom_low_threshold)
            ? device.custom_low_threshold : prefs.low_battery_threshold;
        const int level = displayed_level(device, prefs.prefer_vendor_display);
        if (state.threshold != threshold || level > threshold + 5 || !prefs.low_battery_alerts) state.low_sent = false;
        state.threshold = threshold;

        if (!device.charging || (valid_level(device.battery) && device.battery <= 95) || !prefs.full_charge_alerts)
            state.full_sent = false;
        if (prefs.fullscreen_dnd && busy) continue;

        if (prefs.low_battery_alerts && !device.charging && valid_level(level) && level <= threshold && !state.low_sent) {
            emit(device, level, false);
            state.low_sent = true;
        }
        if (prefs.full_charge_alerts && device.charging && device.battery == 100 && !state.full_sent) {
            emit(device, device.battery, true);
            state.full_sent = true;
        }
    }
    return result;
}

bool is_fullscreen_busy() {
    QUERY_USER_NOTIFICATION_STATE state{};
    return SUCCEEDED(SHQueryUserNotificationState(&state)) &&
        (state == QUNS_BUSY || state == QUNS_RUNNING_D3D_FULL_SCREEN || state == QUNS_PRESENTATION_MODE);
}

} // namespace pr

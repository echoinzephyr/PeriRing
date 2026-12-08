#pragma once

#include "periring_core.h"

#include <map>
#include <span>
#include <string>
#include <vector>

namespace pr {

class AlertEngine {
public:
    std::vector<PrAlertEvent> observe(std::span<const PrDevice> devices, const PrPreferences& prefs, bool busy);
private:
    struct DeviceState { int threshold{}; bool low_sent{}; bool full_sent{}; };
    std::map<std::string, DeviceState, std::less<>> states_;
};

bool is_fullscreen_busy();

} // namespace pr

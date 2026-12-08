#pragma once

#include "protocol_types.h"

namespace pr {

int battery_capacity_percent(uint32_t remaining, uint32_t full);

class StandardBatteryProvider final : public IBatteryProvider {
public:
    PrProviderInfo info() const override;
    std::vector<RawDevice> scan(HANDLE stop) override;
};

} // namespace pr

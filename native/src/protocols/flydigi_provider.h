#pragma once

#include "protocol_types.h"

namespace pr {

std::vector<RawDevice> parse_flydigi_devices(std::span<const uint8_t> response);

class FlydigiProvider final : public IBatteryProvider {
public:
    PrProviderInfo info() const override;
    std::vector<RawDevice> scan(HANDLE stop) override;
};

} // namespace pr

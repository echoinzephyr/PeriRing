#pragma once

#include "protocol_types.h"

namespace pr {

std::optional<PrDevice> parse_sony_report(std::span<const uint8_t> report, const HidDescriptor& descriptor);
std::optional<PrDevice> from_xinput(unsigned slot, uint8_t type, uint8_t level);

class ControllerProvider final : public IBatteryProvider {
public:
    PrProviderInfo info() const override;
    std::vector<RawDevice> scan(HANDLE stop) override;
};

} // namespace pr

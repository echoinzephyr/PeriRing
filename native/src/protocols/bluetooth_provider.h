#pragma once

#include "protocol_types.h"

#include <map>

namespace pr {

struct AirPodsBattery {
    int battery{-1};
    int secondary_battery{-1};
    int case_battery{-1};
    bool charging{};
};

std::optional<AirPodsBattery> parse_airpods_ble_payload(std::span<const uint8_t> payload);
std::map<uint64_t, AirPodsBattery> read_apple_advertisements(std::span<const uint64_t> addresses, HANDLE stop);

class BluetoothProvider final : public IBatteryProvider {
public:
    PrProviderInfo info() const override;
    std::vector<RawDevice> scan(HANDLE stop) override;
};

} // namespace pr

#pragma once

#include "periring_core.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace pr {

struct RawDevice {
    PrDevice device{};
    std::string connection_id;
};

struct HidDescriptor {
    std::wstring path;
    std::string id;
    std::string group;
    std::string name;
    uint16_t vendor{};
    uint16_t product{};
    uint16_t usage_page{};
    uint16_t usage{};
    uint16_t input_length{};
    uint16_t output_length{};
    uint16_t feature_length{};
    PrTransport transport{PR_TRANSPORT_UNKNOWN};
};

using Report = std::vector<uint8_t>;

class IHidSession {
public:
    virtual ~IHidSession() = default;
    virtual std::optional<Report> read(DWORD timeout_ms) = 0;
    virtual bool write(std::span<const uint8_t> report, DWORD timeout_ms) = 0;
    virtual bool write_cleanup(std::span<const uint8_t> report, DWORD timeout_ms) {
        return write(report, timeout_ms);
    }
    virtual bool set_output_report(std::span<const uint8_t> report) { return write(report, 500); }
    virtual bool set_feature(std::span<const uint8_t> report) = 0;
    virtual std::optional<Report> get_input_report(uint8_t /* id */) { return {}; }
    virtual std::optional<Report> get_feature(uint8_t id, size_t length) = 0;
};

using HidSessionFactory = std::function<std::unique_ptr<IHidSession>(const HidDescriptor&, bool read_only)>;

class IHidAdapter {
public:
    virtual ~IHidAdapter() = default;
    virtual std::string_view name() const = 0;
    virtual std::string_view coverage() const = 0;
    virtual bool matches(const HidDescriptor& descriptor) const = 0;
    virtual PrDevice unavailable(const HidDescriptor& descriptor) const;
    virtual std::vector<RawDevice> read(const HidDescriptor& descriptor, std::span<const HidDescriptor> all,
                                        const HidSessionFactory& open, HANDLE stop) const = 0;
};

class IBatteryProvider {
public:
    virtual ~IBatteryProvider() = default;
    virtual PrProviderInfo info() const = 0;
    virtual std::vector<RawDevice> scan(HANDLE stop) = 0;
};

PrDeviceIcon infer_device_icon(std::string_view name, PrTransport transport);
PrTransport parse_transport(std::string_view name);
std::string stable_device_id(std::string_view id);
PrDevice make_device(std::string_view id, std::string_view name, std::string_view source, PrTransport transport);
PrProviderInfo provider_info(std::string_view name, std::string_view coverage, std::string_view verification);
bool valid_level(int level);
int displayed_level(const PrDevice& device, bool prefer_vendor);

} // namespace pr

#pragma once

#include "hid_adapters.h"

namespace pr {

std::span<const HidProtocol* const> get_all_hid_protocols();

class CatalogHidAdapter final : public IHidAdapter {
public:
    CatalogHidAdapter(const Catalog& catalog, const HidProtocol& protocol, HidSessionFactory session = {})
        : catalog_(catalog), protocol_(protocol), session_(std::move(session)) {}

    std::string_view name() const override { return protocol_.label; }
    std::string_view coverage() const override { return protocol_.label; }
    bool matches(const HidDescriptor& descriptor) const override;
    PrDevice unavailable(const HidDescriptor& descriptor) const override;
    std::vector<RawDevice> read(const HidDescriptor& descriptor, std::span<const HidDescriptor> all,
                                const HidSessionFactory& open, HANDLE stop) const override;

private:
    const CatalogRule* rule_for(const HidDescriptor& d) const;
    const Catalog& catalog_;
    const HidProtocol& protocol_;
    HidSessionFactory session_;
};

class UsbProvider final : public IBatteryProvider {
public:
    explicit UsbProvider(const Catalog& catalog) : catalog_(catalog) {}
    PrProviderInfo info() const override;
    std::vector<RawDevice> scan(HANDLE stop) override;
    const std::vector<HidDescriptor>& inventory() const { return inventory_; }

private:
    const Catalog& catalog_;
    std::vector<HidDescriptor> inventory_;
};

} // namespace pr

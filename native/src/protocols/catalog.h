#pragma once

#include "protocol_types.h"
#include "storage/paths.h"

#include <map>
#include <tuple>

namespace pr {

struct CatalogRule {
    uint16_t vendor{};
    uint16_t product{};
    std::string brand;
    std::string name;
    std::string protocol;
    PrTransport transport{PR_TRANSPORT_UNKNOWN};
    PrDeviceIcon icon{PR_ICON_AUTO};
    int parameter{};
    int peer_product{};
    int interface_number{-1};
    int usage_page{-1};
    int usage{-1};
    int report{};
    int report_size{65};
    int offset{4};
    int charge_offset{9};
    int scale{1};
    std::string marker;
    std::vector<std::string> descriptor_names;
    bool receiver{};
    bool custom{};

    bool matches_collection(const HidDescriptor& d) const;
};

class Catalog {
public:
    using Key = std::tuple<uint16_t, uint16_t, std::string>;
    using Rules = std::map<Key, CatalogRule>;

    static Catalog load(const Path& app_dir = {}, const Path& data_dir = {});
    const CatalogRule* find(uint16_t vendor, uint16_t product, std::string_view protocol) const;
    const CatalogRule* find(const HidDescriptor& d, std::string_view protocol) const {
        return find(d.vendor, d.product, protocol);
    }
    const Rules& rules() const { return rules_; }
    PrCatalogStats stats() const { return stats_; }

private:
    void merge(std::string_view document, bool custom);
    Rules rules_;
    PrCatalogStats stats_{};
};

bool known_protocol(std::string_view protocol);
std::string_view oem_platform(std::string_view protocol);

} // namespace pr

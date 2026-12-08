#include "catalog.h"

#include "devices_embedded.h"
#include "hid_adapters.h"
#include "storage/json_mini.h"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <set>

namespace pr {
namespace {

std::optional<int> number(const json::Value& value) {
    if (const auto* integer = std::get_if<int64_t>(&value.data)) {
        if (*integer >= -1 && *integer <= 65535) return static_cast<int>(*integer);
        return {};
    }
    auto digits = value.string();
    int base = 10;
    if (digits.starts_with("0x") || digits.starts_with("0X")) {
        digits.remove_prefix(2);
        base = 16;
    }
    if (digits.empty()) return {};
    int result{};
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), result, base);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size()) return {};
    return result;
}

bool optional_number(const json::Value& item, std::string_view key, int& field, int low, int high) {
    if (!item.object().contains(key)) return true;
    const auto value = number(item[key]);
    if (!value || *value < low || *value > high) return false;
    field = *value;
    return true;
}

bool optional_text(const json::Value& item, std::string_view key, std::string& field) {
    if (!item.object().contains(key)) return true;
    const auto* value = std::get_if<std::string>(&item[key].data);
    if (!value || value->size() > 255 || value->find('\0') != std::string::npos) return false;
    field = *value;
    return true;
}

PrDeviceIcon icon_for(std::string_view type) {
    if (type == "mouse") return PR_ICON_MOUSE;
    if (type == "keyboard") return PR_ICON_KEYBOARD;
    if (type == "headset") return PR_ICON_HEADSET;
    if (type == "earbuds") return PR_ICON_EARBUDS;
    if (type == "controller") return PR_ICON_CONTROLLER;
    return PR_ICON_AUTO;
}

bool read_fields(const json::Value& item, CatalogRule& r) {
    if (!optional_text(item, "brand", r.brand) || r.brand.empty() ||
        !optional_text(item, "name", r.name) ||
        !optional_text(item, "marker", r.marker) ||
        !optional_number(item, "parameter", r.parameter, 0, 255) ||
        !optional_number(item, "peer_product", r.peer_product, 0, 65535) ||
        !optional_number(item, "interface", r.interface_number, -1, 255) ||
        !optional_number(item, "usage_page", r.usage_page, -1, 65535) ||
        !optional_number(item, "usage", r.usage, -1, 65535) ||
        !optional_number(item, "report", r.report, 0, 255) ||
        !optional_number(item, "report_size", r.report_size, 1, 4096) ||
        !optional_number(item, "offset", r.offset, 0, 4095) ||
        !optional_number(item, "charge_offset", r.charge_offset, 0, 4095) ||
        !optional_number(item, "scale", r.scale, 1, 100)) return false;

    if (item.object().contains("transport")) {
        r.transport = parse_transport(item["transport"].string());
        if (r.transport == PR_TRANSPORT_UNKNOWN && item["transport"].string() != "auto") return false;
    }
    if (item.object().contains("type")) {
        r.icon = icon_for(item["type"].string());
        if (r.icon == PR_ICON_AUTO && item["type"].string() != "auto") return false;
    }
    if (item.object().contains("receiver")) {
        const auto* receiver = std::get_if<bool>(&item["receiver"].data);
        if (!receiver) return false;
        r.receiver = *receiver;
    }
    if (item.object().contains("descriptor_names")) {
        const auto* names = std::get_if<json::Value::Array>(&item["descriptor_names"].data);
        if (!names) return false;
        r.descriptor_names.clear();
        for (const auto& name : *names) {
            if (name.string().empty() || name.string().size() > 127) return false;
            r.descriptor_names.emplace_back(name.string());
        }
    }
    return true;
}

std::string folded(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    std::string result(value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1));
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

} // namespace

bool CatalogRule::matches_collection(const HidDescriptor& d) const {
    if (vendor && (d.vendor != vendor || d.product != product)) return false;
    if ((usage_page >= 0 && d.usage_page != usage_page) || (usage >= 0 && d.usage != usage)) return false;
    if (interface_number >= 0) {
        char token[7]{};
        std::snprintf(token, sizeof(token), "&mi_%02x", static_cast<unsigned>(interface_number));
        if (!contains_path(d, token)) return false;
    }
    if (!marker.empty() && !contains_path(d, marker)) return false;
    if (descriptor_names.empty()) return true;
    const auto name = folded(d.name);
    return std::ranges::any_of(descriptor_names, [&](const auto& expected) { return folded(expected) == name; });
}

const CatalogRule* Catalog::find(uint16_t vendor, uint16_t product, std::string_view protocol) const {
    const auto found = rules_.find({vendor, product, std::string(protocol)});
    return found == rules_.end() ? nullptr : &found->second;
}

std::string_view oem_platform(std::string_view protocol) {
    for (const auto key : {"compx", "nordic", "telink", "realtek", "sinowealth"})
        if (protocol == key) return key;
    if (protocol == "mchose-keyboard") return "compx";
    return {};
}

void Catalog::merge(std::string_view document, bool custom) {
    if (document.starts_with("\xef\xbb\xbf")) document.remove_prefix(3);
    const auto root = json::parse(document);
    if (!root) return;
    const auto& items = root->array().empty() ? (*root)["devices"].array() : root->array();
    for (const auto& item : items) {
        const auto vendor = number(item["vendor"]);
        const auto product = number(item["product"]);
        const auto protocol = item["protocol"].string();
        if (!vendor || *vendor <= 0 || *vendor > 65535 || !product || *product < 0 || *product > 65535 ||
            !known_protocol(protocol)) continue;

        const auto vid = static_cast<uint16_t>(*vendor);
        const auto pid = static_cast<uint16_t>(*product);
        const auto replacement = item["replaces"].string();
        if (item.object().contains("replaces") &&
            (!custom || replacement == protocol || !known_protocol(replacement))) continue;

        CatalogRule rule;
        if (const auto* previous = find(vid, pid, protocol)) {
            rule = *previous;
        } else if (!replacement.empty()) {
            if (const auto* previous = find(vid, pid, replacement)) {
                rule.brand = previous->brand;
                rule.name = previous->name;
                rule.transport = previous->transport;
                rule.icon = previous->icon;
            }
        }
        rule.vendor = vid;
        rule.product = pid;
        rule.protocol = protocol;
        rule.custom = custom;
        if (!read_fields(item, rule) || folded(rule.brand).empty()) continue;

        if (!replacement.empty()) rules_.erase({vid, pid, std::string(replacement)});
        rules_.insert_or_assign({vid, pid, rule.protocol}, std::move(rule));
    }
}

Catalog Catalog::load(const Path& app_dir, const Path& data_dir) {
    static const auto built_in = [] {
        std::string document;
        for (const auto chunk : embedded_device_chunks) document.append(chunk);
        Catalog catalog;
        catalog.merge(document, false);
        return catalog;
    }();
    auto catalog = built_in;
    if (!app_dir.empty())
        if (const auto file = read_file(app_dir / L"data" / L"devices.json", 2 * 1024 * 1024))
            catalog.merge(*file, false);
    if (!data_dir.empty())
        if (const auto file = read_file(data_dir / L"custom-devices.json", 2 * 1024 * 1024))
            catalog.merge(*file, true);

    std::set<std::string, std::less<>> brands;
    std::set<std::string_view> platforms;
    for (const auto& [key, rule] : catalog.rules_) {
        brands.insert(folded(rule.brand));
        if (const auto platform = oem_platform(rule.protocol); !platform.empty()) platforms.insert(platform);
        if (rule.custom) ++catalog.stats_.custom_entry_count;
    }
    catalog.stats_.brand_count = static_cast<int32_t>(brands.size());
    catalog.stats_.device_entry_count = static_cast<int32_t>(catalog.rules_.size());
    catalog.stats_.oem_platform_count = static_cast<int32_t>(platforms.size());
    return catalog;
}

} // namespace pr

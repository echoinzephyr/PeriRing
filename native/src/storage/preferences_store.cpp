#include "preferences_store.h"

#include "json_mini.h"
#include "protocols/protocol_types.h"

#include <algorithm>
#include <tuple>

namespace pr {
namespace {

using json::Value;
constexpr std::string_view tray_styles[]{"Segmented", "Concentric", "DotRing"};
constexpr std::string_view themes[]{"System", "Light", "Dark"};

int int_field(const Value& value, int fallback) {
    const auto n = value.integer(fallback);
    return n >= INT_MIN && n <= INT_MAX ? static_cast<int>(n) : fallback;
}

std::string_view trim(std::string_view value) {
    constexpr std::string_view space = " \t\r\n\f\v";
    const auto first = value.find_first_not_of(space);
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(space) - first + 1);
}

std::wstring folded(std::string_view value) {
    auto text = widen(value);
    if (text.empty()) return text;
    std::wstring mapped(text.size(), L'\0');
    const auto length = static_cast<int>(text.size());
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), length, mapped.data(), length,
                      nullptr, nullptr, 0) == length) return mapped;
    return text;
}

std::vector<std::wstring> model_tokens(std::string_view name) {
    const auto text = folded(name);
    std::vector<std::wstring> result;
    std::wstring token;
    auto flush = [&] {
        constexpr std::wstring_view generic[] = {L"bluetooth", L"ble", L"wireless", L"dongle", L"receiver",
            L"usb", L"2", L"4g", L"4ghz", L"24g", L"24ghz", L"ghz", L"bt", L"le", L"nearlink",
            L"mouse", L"keyboard", L"headset", L"controller",
            L"gaming", L"device", L"hid", L"connected", L"wired", L"edition"};
        if (token == L"logi") token = L"logitech";
        if (!token.empty() && std::find(std::begin(generic), std::end(generic), token) == std::end(generic))
            result.push_back(token);
        token.clear();
    };
    for (wchar_t c : text) {
        WORD type{};
        if (GetStringTypeW(CT_CTYPE1, &c, 1, &type) && (type & (C1_ALPHA | C1_DIGIT))) token += c;
        else if (c != L'\'') flush();
    }
    flush();
    return result;
}

template<class Range>
Value string_array(const Range& values) {
    Value::Array result;
    for (const auto& value : values) result.emplace_back(value);
    return result;
}

template<class Map>
Value mapped_values(const Map& values) {
    Value::Object result;
    for (const auto& [key, value] : values) result.emplace(key, value);
    return result;
}

} // namespace

PrPreferences default_preferences() {
    PrPreferences values{};
    values.tray_style = PR_TRAY_SEGMENTED;
    values.theme = PR_THEME_SYSTEM;
    copy_text(values.language, "auto");
    values.prefer_vendor_display = true;
    values.low_battery_alerts = true;
    values.low_battery_threshold = 20;
    values.full_charge_alerts = true;
    values.fullscreen_dnd = true;
    values.automatic_updates = true;
    values.refresh_seconds = 60;
    values.popup_width = 450;
    return values;
}

bool valid_custom_threshold(int value) { return value >= 10 && value <= 50; }
bool valid_threshold(int value) { return valid_custom_threshold(value) && value % 5 == 0; }

PrPreferences normalize_preferences(PrPreferences p) {
    if (p.tray_style < PR_TRAY_SEGMENTED || p.tray_style > PR_TRAY_DOT_RING) p.tray_style = PR_TRAY_SEGMENTED;
    if (p.theme < PR_THEME_SYSTEM || p.theme > PR_THEME_DARK) p.theme = PR_THEME_SYSTEM;
    p.language[sizeof(p.language) - 1] = '\0';
    const std::string_view language(p.language);
    if (language != "zh-CN" && language != "en-US") copy_text(p.language, "auto");
    if (!valid_threshold(p.low_battery_threshold)) p.low_battery_threshold = 20;
    p.refresh_seconds = std::clamp(p.refresh_seconds, 15, 3600);
    p.popup_width = std::clamp(p.popup_width, 340, 1100);
    p.popup_height = p.popup_height <= 0 ? 0 : std::clamp(p.popup_height, 240, 1100);
    return p;
}

bool valid_device_id(std::string_view value) {
    return !trim(value).empty() && value.find('\0') == std::string_view::npos && json::valid_utf8(value);
}

bool supports_customization(std::string_view id) { return valid_device_id(id) && !id.starts_with("xinput:"); }

std::optional<std::string> normalize_alias(std::string_view value) {
    value = trim(value);
    const auto wide = widen(value);
    if (wide.empty() || wide.size() > 40 || value.size() >= sizeof(PrDevice::alias)) return std::nullopt;
    for (wchar_t c : wide) if (c < 0x20 || (c >= 0x7f && c <= 0x9f)) return std::nullopt;
    return std::string(value);
}

PreferencesStore PreferencesStore::load(const Path& file) {
    PreferencesStore result;
    const auto contents = read_file(file);
    if (!contents) return result;
    const auto document = json::parse(*contents);
    if (!document) return result;
    const auto& data = *document;
    auto& p = result.values;
    const auto style = data["TrayIconStyle"].string();
    if (style == "Concentric") p.tray_style = PR_TRAY_CONCENTRIC;
    else if (style == "DotRing" || style == "Number" ||
             (style != "Segmented" && !data["RingIcons"].boolean(true))) p.tray_style = PR_TRAY_DOT_RING;
    const auto theme = data["Theme"].string();
    if (theme == "Light") p.theme = PR_THEME_LIGHT;
    if (theme == "Dark") p.theme = PR_THEME_DARK;
    copy_text(p.language, data["Language"].string(p.language));
    p.concentric_color_rings = data["ConcentricColorRings"].boolean(p.concentric_color_rings);
    p.prefer_vendor_display = data["PreferVendorDisplay"].boolean(p.prefer_vendor_display);
    p.low_battery_alerts = data["LowBatteryAlerts"].boolean(p.low_battery_alerts);
    p.low_battery_threshold = int_field(data["LowBatteryThreshold"], p.low_battery_threshold);
    p.full_charge_alerts = data["FullChargeAlerts"].boolean(p.full_charge_alerts);
    p.fullscreen_dnd = data["FullscreenDnd"].boolean(p.fullscreen_dnd);
    p.auto_start = data["AutoStart"].boolean(p.auto_start);
    p.automatic_updates = data["AutomaticUpdates"].boolean(p.automatic_updates);
    p.debug_mode = data["DebugMode"].boolean(p.debug_mode);
    p.refresh_seconds = int_field(data["RefreshSeconds"], p.refresh_seconds);
    p.popup_width = static_cast<int>(std::clamp(data["PopupWidth"].number(p.popup_width), 340.0, 1100.0));
    p.popup_height = static_cast<int>(std::clamp(data["PopupHeight"].number(p.popup_height), 0.0, 1100.0));
    p = normalize_preferences(p);

    std::set<std::string, std::less<>> seen;
    for (const auto& value : data["DeviceOrder"].array())
        if (valid_device_id(value.string())) {
            auto id = stable_device_id(value.string());
            if (seen.insert(id).second) result.order.push_back(std::move(id));
        }
    for (const auto& value : data["HiddenDevices"].array())
        if (valid_device_id(value.string())) result.hidden.insert(stable_device_id(value.string()));
    for (const auto& value : data["PinnedDevices"].array())
        if (valid_device_id(value.string())) result.pinned.insert(stable_device_id(value.string()));
    for (const auto& [id, value] : data["DeviceAliases"].object())
        if (auto alias = normalize_alias(value.string()); supports_customization(id) && alias)
            result.aliases.emplace(stable_device_id(id), std::move(*alias));
    for (const auto& [id, value] : data["DeviceIcons"].object())
        if (const auto icon = value.integer(); valid_device_id(id) && icon > PR_ICON_AUTO && icon <= PR_ICON_GENERIC)
            result.icons.emplace(stable_device_id(id), static_cast<PrDeviceIcon>(icon));
    for (const auto& [id, value] : data["DeviceThresholds"].object())
        if (const auto threshold = int_field(value, 0); valid_device_id(id) && valid_custom_threshold(threshold))
            result.thresholds.emplace(stable_device_id(id), threshold);
    for (const auto& [id, value] : data["DeviceLinks"].object())
        if (supports_customization(id) && supports_customization(value.string()))
            result.links.emplace(stable_device_id(id), stable_device_id(value.string()));
    result.flatten_links();
    return result;
}

bool PreferencesStore::save(const Path& file) const {
    const auto p = normalize_preferences(values);
    Value::Object root{
        {"TrayIconStyle", tray_styles[p.tray_style]}, {"RingIcons", p.tray_style != PR_TRAY_DOT_RING},
        {"ConcentricColorRings", p.concentric_color_rings}, {"PreferVendorDisplay", p.prefer_vendor_display},
        {"Theme", themes[p.theme]}, {"Language", p.language}, {"LowBatteryAlerts", p.low_battery_alerts},
        {"LowBatteryThreshold", p.low_battery_threshold}, {"FullChargeAlerts", p.full_charge_alerts},
        {"FullscreenDnd", p.fullscreen_dnd}, {"AutoStart", p.auto_start}, {"AutomaticUpdates", p.automatic_updates},
        {"DebugMode", p.debug_mode}, {"RefreshSeconds", p.refresh_seconds}, {"PopupWidth", p.popup_width},
        {"PopupHeight", p.popup_height}, {"DeviceOrder", string_array(order)}, {"HiddenDevices", string_array(hidden)},
        {"PinnedDevices", string_array(pinned)}, {"DeviceAliases", mapped_values(aliases)},
        {"DeviceIcons", mapped_values(icons)}, {"DeviceThresholds", mapped_values(thresholds)},
        {"DeviceLinks", mapped_values(links)}
    };
    return atomic_write(file, json::serialize(root) + "\n");
}

std::string PreferencesStore::canonical(std::string_view id) const {
    std::set<std::string_view> visited;
    auto current = id;
    for (auto it = links.find(current); it != links.end(); it = links.find(current)) {
        if (!visited.insert(current).second) return std::string(id);
        current = it->second;
    }
    return std::string(current);
}

void PreferencesStore::flatten_links() {
    std::erase_if(links, [](const auto& row) {
        return row.first == row.second || !supports_customization(row.first) || !supports_customization(row.second);
    });
    decltype(links) flattened;
    for (const auto& [id, parent] : links) {
        const auto root = canonical(id);
        if (root != id) flattened.emplace(id, root);
    }
    links = std::move(flattened);
}

std::vector<std::string> PreferencesStore::linked_ids(std::string_view id) const {
    const auto root = canonical(id);
    std::vector<std::string> result{root};
    for (const auto& [secondary, primary] : links)
        if (canonical(primary) == root) result.push_back(secondary);
    return result;
}

bool PreferencesStore::link(std::string_view secondary, std::string_view primary) {
    if (!supports_customization(secondary) || !supports_customization(primary) || secondary == primary) return false;
    auto target = canonical(primary);
    if (secondary == target) return false;
    links.insert_or_assign(std::string(secondary), std::move(target));
    flatten_links();
    return true;
}

bool suggest_device_link(const PrDevice& a, const PrDevice& b) {
    if (a.transport == b.transport || a.transport == PR_TRANSPORT_UNKNOWN || b.transport == PR_TRANSPORT_UNKNOWN ||
        !a.supports_alias || !b.supports_alias) return false;
    const auto first = model_tokens(a.name);
    const auto second = model_tokens(b.name);
    // A shared generic name or manufacturer alone is too weak to propose a link.
    return first.size() >= 2 && first == second;
}

std::vector<PrDevice> PreferencesStore::present(std::span<const PrDevice> readings) const {
    struct Group { const PrDevice* best{}; const PrDevice* primary{}; };
    std::map<std::string, Group, std::less<>> groups;
    for (const auto& device : readings) {
        auto id = canonical(device.id);
        auto& group = groups[id];
        if (id == device.id) group.primary = &device;
        const auto rank = [&id](const PrDevice& d) {
            const bool has_battery = valid_level(d.battery) || valid_level(d.gauge);
            const bool present = d.connected || (d.is_cached && d.receiver_present);
            return std::tuple(d.connected && (has_battery || d.charging), d.connected,
                              present && (has_battery || d.charging), has_battery, id == d.id);
        };
        if (!group.best || rank(device) > rank(*group.best)) group.best = &device;
    }

    std::vector<PrDevice> result;
    for (const auto& [id, group] : groups) {
        auto device = *group.best;
        copy_text(device.id, id);
        if (group.primary) copy_text(device.name, group.primary->name);
        if (const auto it = aliases.find(id); it != aliases.end()) copy_text(device.alias, it->second);
        if (const auto it = icons.find(id); it != icons.end()) device.custom_icon = it->second;
        if (const auto it = thresholds.find(id); it != thresholds.end()) device.custom_low_threshold = it->second;
        device.hidden_from_tray = hidden.contains(id);
        device.pinned_to_taskbar = pinned.contains(id);
        result.push_back(device);
    }
    std::map<std::string, size_t, std::less<>> positions;
    for (size_t i = 0; i < order.size(); ++i) positions.try_emplace(canonical(order[i]), i);
    const auto index = [&](const char* id) {
        const auto it = positions.find(id);
        return it == positions.end() ? order.size() : it->second;
    };
    std::stable_sort(result.begin(), result.end(), [&](const PrDevice& a, const PrDevice& b) {
        const auto left = index(a.id), right = index(b.id);
        if (left != right) return left < right;
        const auto a_name = folded(a.name), b_name = folded(b.name);
        if (a_name != b_name) return a_name < b_name;
        return std::string_view(a.id) < b.id;
    });
    return result;
}

std::vector<PrLinkCandidate> PreferencesStore::candidates(std::string_view id, std::span<const PrDevice> readings) const {
    const auto root = canonical(id);
    if (!supports_customization(root)) return {};
    std::vector<PrLinkCandidate> result;
    std::set<std::string_view> seen;
    for (const auto& device : readings) {
        if (root == device.id || !device.supports_alias || !seen.insert(device.id).second) continue;
        PrLinkCandidate item{};
        copy_text(item.id, device.id);
        copy_text(item.label, device.alias[0] ? device.alias : device.name);
        item.transport = device.transport;
        item.is_linked = canonical(device.id) == root;
        item.is_suggested = !item.is_linked && std::any_of(readings.begin(), readings.end(), [&](const PrDevice& source) {
            return canonical(source.id) == root && suggest_device_link(source, device);
        });
        result.push_back(item);
    }
    for (const auto& secondary : linked_ids(root)) {
        if (secondary == root || seen.contains(secondary)) continue;
        PrLinkCandidate item{};
        copy_text(item.id, secondary);
        copy_text(item.label, secondary);
        item.is_linked = true;
        result.push_back(item);
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return std::tuple(!a.is_linked, !a.is_suggested, std::string_view(a.label), std::string_view(a.id)) <
               std::tuple(!b.is_linked, !b.is_suggested, std::string_view(b.label), std::string_view(b.id));
    });
    return result;
}

} // namespace pr

#include "hid_adapters.h"

#include "storage/json_mini.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace pr {
namespace {

struct HidppReply {
    std::optional<Report> payload;
    uint8_t error{};
};

class HidppChannel {
public:
    HidppChannel(IHidSession& main, IHidSession* secondary, HANDLE stop)
        : main_(main), secondary_(secondary), stop_(stop) {}

    HidppReply request(uint8_t slot, uint8_t feature, uint8_t function, Frame parameters = {}) {
        if (signaled(stop_)) return {};
        const auto tag = static_cast<uint8_t>((function << 4) | (0x0a + sequence_++ % 6));
        std::array<uint8_t, 20> frame{0x11, slot, feature, tag};
        std::copy_n(parameters.begin(), std::min<size_t>(16, parameters.size()), frame.begin() + 4);
        if (!main_.write(frame, 1000)) return {};
        const auto deadline = GetTickCount64() + 450;
        IHidSession* const sessions[]{&main_, secondary_};
        for (int reads = 0; reads < 32; ++reads) {
            for (auto* session : sessions) {
                if (!session) continue;
                const auto now = GetTickCount64();
                if (signaled(stop_) || now >= deadline) return {};
                const auto response = session->read(static_cast<DWORD>(std::min<ULONGLONG>(35, deadline - now)));
                if (!response || response->size() < 4) continue;
                const auto& r = *response;
                if ((r[0] != 0x10 && r[0] != 0x11) || r[1] != slot) continue;
                if (r[2] == feature && r[3] == tag) return {Report(r.begin() + 4, r.end()), 0};
                if (r.size() >= 6 && (r[2] == 0x8f || r[2] == 0xff) && r[3] == feature && r[4] == tag)
                    return {{}, r[5]};
            }
        }
        return {};
    }

    std::optional<Report> read_register(uint8_t slot, uint8_t reg) {
        const uint8_t request[]{0x10, slot, 0x81, reg, 0, 0, 0};
        if (!secondary_ || signaled(stop_) || !secondary_->write(request, 700)) return {};
        return read_until(*secondary_, stop_, 5, 70, [&](Frame r) -> std::optional<Report> {
            if (r.size() < 7 || r[0] != 0x10 || r[1] != slot || r[2] != 0x81 || r[3] != reg) return {};
            return Report(r.begin() + 4, r.end());
        });
    }

private:
    IHidSession& main_;
    IHidSession* secondary_;
    HANDLE stop_;
    unsigned sequence_{};
};

bool contains_receiver(std::string name) {
    for (auto& c : name) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return name.find("receiver") != std::string::npos;
}

int voltage_percent(int mv) {
    constexpr std::pair<int, int> curve[]{
        {4186, 100}, {4067, 90}, {3989, 80}, {3922, 70}, {3859, 60}, {3811, 50}, {3778, 40},
        {3751, 30}, {3717, 20}, {3671, 10}, {3646, 5}, {3579, 2}, {3500, 0}
    };
    if (mv >= curve[0].first) return 100;
    for (size_t i = 1; i < std::size(curve); ++i) {
        const auto [bottom_mv, bottom_level] = curve[i];
        const auto [top_mv, top_level] = curve[i - 1];
        if (mv >= bottom_mv) return bottom_level + (mv - bottom_mv) * (top_level - bottom_level) / (top_mv - bottom_mv);
    }
    return 0;
}

std::string_view tier(int gauge) {
    if (gauge <= 5) return "Critical";
    if (gauge <= 20) return "Low";
    if (gauge <= 50) return "Medium";
    return "High";
}

PrDevice slot_reading(const HidDescriptor& d, const CatalogRule& rule, uint8_t slot,
                      std::string_view source, int level, bool charging) {
    auto reading = hid_reading(d, rule, source, level, charging, slot == 255 ? std::string_view{} : std::string_view(d.name));
    copy_text(reading.id, stable_device_id(d.id + ":" + std::to_string(slot)));
    if (slot != 255) {
        reading.transport = PR_TRANSPORT_USB_24G;
        reading.auto_icon = infer_device_icon(reading.name, reading.transport);
    }
    return reading;
}

Reading legacy_registers(HidppChannel& channel, const HidDescriptor& d, const CatalogRule& rule, uint8_t slot) {
    if (const auto response = channel.read_register(slot, 0x0d); response && response->size() >= 3) {
        const auto status = (*response)[2] & 0xf0;
        if ((*response)[0] <= 100 && (status == 0x30 || status == 0x50 || status == 0x90))
            return slot_reading(d, rule, slot, "Logitech HID++ 1.0", (*response)[0], status != 0x30);
    }
    const auto response = channel.read_register(slot, 0x07);
    if (!response || response->size() < 2) return {};
    const auto& r = *response;
    int gauge{};
    switch (r[0]) {
    case 7: gauge = 90; break;
    case 5: gauge = 50; break;
    case 3: gauge = 20; break;
    case 1: gauge = 5; break;
    default: return {};
    }
    auto reading = slot_reading(d, rule, slot, "Logitech HID++ 1.0", -1,
                                (r[1] & 0x21) == 0x21 || (r[1] & 0x22) == 0x22);
    set_gauge(reading, gauge, tier(gauge), "Device reports battery tiers");
    return reading;
}

std::string get_device_name(HidppChannel& channel, uint8_t slot) {
    constexpr uint8_t name_feature[]{0, 5, 0};
    const auto root = channel.request(slot, 0, 0, name_feature);
    if (!root.payload || root.payload->empty() || !root.payload->front()) return {};
    const auto index = root.payload->front();
    const auto length = channel.request(slot, index, 0);
    if (!length.payload || length.payload->empty()) return {};
    const size_t count = std::min<size_t>(64, length.payload->front());
    std::string name;
    while (name.size() < count) {
        const uint8_t offset[]{static_cast<uint8_t>(name.size()), 0, 0};
        const auto fragment = channel.request(slot, index, 1, offset);
        if (!fragment.payload || fragment.payload->empty()) return {};
        name.append(reinterpret_cast<const char*>(fragment.payload->data()), std::min(count - name.size(), fragment.payload->size()));
    }
    name.resize(name.find('\0') == std::string::npos ? name.size() : name.find('\0'));
    const auto first = name.find_first_not_of(" \t\r\n");
    if (first == std::string::npos || !json::valid_utf8(name)) return {};
    return std::string(wire::logitech_name(std::string_view(name).substr(first, name.find_last_not_of(" \t\r\n") - first + 1)));
}

std::vector<RawDevice> read_logitech(const HidDescriptor& d, const CatalogRule& rule,
                                     std::span<const HidDescriptor> all, const HidSessionFactory& open, HANDLE stop) {
    auto main = open(d, false);
    if (!main) return {};
    std::unique_ptr<IHidSession> secondary;
    const auto sibling = std::ranges::find_if(all, [&](const auto& candidate) {
        return candidate.group == d.group && candidate.vendor == d.vendor && candidate.product == d.product &&
               candidate.usage_page == 0xff00 && candidate.usage == 1 &&
               candidate.input_length >= 7 && candidate.output_length >= 7;
    });
    if (sibling != all.end()) secondary = open(*sibling, false);
    HidppChannel channel(*main, secondary.get(), stop);
    std::vector<RawDevice> results;
    for (const auto slot : wire::logitech_slots(d, rule)) {
        if (signaled(stop)) break;
        Reading reading;
        for (const uint16_t feature : {0x1004, 0x1000, 0x1001, 0x1f20}) {
            const uint8_t params[]{static_cast<uint8_t>(feature >> 8), static_cast<uint8_t>(feature), 0};
            const auto root = channel.request(slot, 0, 0, params);
            if (!root.payload) {
                if (root.error == 1 && secondary) reading = legacy_registers(channel, d, rule, slot);
                // A missing root response indicates an absent slot or a HID++ 1.0 device.
                // Other errors can be feature-specific.
                if (root.error <= 1) break;
                continue;
            }
            if (root.payload->empty() || !root.payload->front()) continue;
            const auto status = channel.request(slot, root.payload->front(), feature == 0x1004 ? 1 : 0);
            if (status.payload) reading = wire::hidpp(feature, *status.payload, d, rule, slot);
            if (reading) break;
        }
        if (!reading || signaled(stop)) continue;
        if (slot != 255 || rule.name.empty()) {
            const auto name = get_device_name(channel, slot);
            if (!name.empty()) {
                copy_text(reading->name, name);
                reading->auto_icon = infer_device_icon(name, reading->transport);
            } else if (slot != 255) {
                copy_text(reading->name, "Logitech device " + std::to_string(slot));
            }
        }
        results.push_back({*reading, {}});
    }
    return results;
}

} // namespace

std::vector<uint8_t> wire::logitech_slots(const HidDescriptor& d, const CatalogRule& rule) {
    if (rule.receiver || contains_receiver(d.name)) return {1, 2, 3, 4, 5, 6};
    return {255};
}

std::string_view wire::logitech_name(std::string_view reported) {
    constexpr std::pair<std::string_view, std::string_view> aliases[]{
        {"G PRO WIRELESS GAMING MOUSE", "Logitech G PRO Wireless"}, {"PRO X WIRELESS", "Logitech G PRO X SUPERLIGHT"},
        {"PRO X 2", "Logitech G PRO X SUPERLIGHT 2"}, {"PRO X 2 DEX", "Logitech G PRO X SUPERLIGHT 2 DEX"},
        {"G502 GAMING MOUSE", "Logitech G502 LIGHTSPEED"}, {"G502 X LS", "Logitech G502 X LIGHTSPEED"}
    };
    std::string upper_name(reported);
    for (auto& c : upper_name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    for (const auto& [from, to] : aliases) if (upper_name == from) return to;
    return reported;
}

Reading wire::hidpp(uint16_t feature, Frame p, const HidDescriptor& d, const CatalogRule& rule, uint8_t slot) {
    if (p.size() < 3) return {};
    if (feature == 0x1004 || feature == 0x1000) {
        const bool charging = p[2] >= 1 && p[2] <= 4;
        if (p[0] > 0 && p[0] <= 100) return slot_reading(d, rule, slot, "Logitech HID++", p[0], charging);
        if (feature != 0x1004 || p[0] != 0) return {};
        int gauge{};
        switch (p[1]) {
        case 8: gauge = 90; break;
        case 4: gauge = 50; break;
        case 2: gauge = 20; break;
        case 1: gauge = 5; break;
        default: return {};
        }
        auto reading = slot_reading(d, rule, slot, "Logitech HID++", -1, charging);
        set_gauge(reading, gauge, tier(gauge), "Device reports battery tiers");
        return reading;
    }
    if (feature != 0x1001 && feature != 0x1f20) return {};
    const int mv = p[0] << 8 | p[1];
    if (mv < 2500 || mv > 5000 || (feature == 0x1f20 && (p[2] & 1) == 0)) return {};
    const int level = voltage_percent(mv);
    auto reading = slot_reading(d, rule, slot, "Logitech HID++ voltage", -1,
                                (p[2] & (feature == 0x1001 ? 0x80 : 2)) != 0);
    set_gauge(reading, level, "About " + std::to_string(level) + "%", "Estimated from battery voltage");
    reading.is_estimated = true;
    return reading;
}

const HidProtocol logitech{"logitech", "Logitech HID++", [](const auto& d, const auto&) {
    return d.output_length >= 20 && d.input_length >= 20 &&
           ((d.usage_page == 0xff00 && d.usage == 2) || (d.usage_page == 0xff43 && d.usage == 0x0202));
}, read_logitech};

} // namespace pr

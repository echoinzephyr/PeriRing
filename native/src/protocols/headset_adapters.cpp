#include "hid_adapters.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace pr {
namespace {

// Report formats from HeadsetControl and the Linux hid-corsair-void driver.
std::vector<RawDevice> query_corsair_headset(const HidDescriptor& d, const CatalogRule& rule,
                                            std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    if (rule.parameter == 0) {
        constexpr uint8_t request[]{0xc9, 0x64};
        if (!session->write(request, 600)) return {};
        return readings(read_until(*session, stop, 6, 150, [&](Frame r) { return wire::corsair_void(r, d, rule); }));
    }

    const auto target = static_cast<uint8_t>(rule.transport == PR_TRANSPORT_USB_WIRED ? 8 : 9);
    const auto get = [&](uint8_t property, int min, int max) -> std::optional<int> {
        const uint8_t request[]{0, 2, target, 2, property};
        std::optional<int> previous;
        for (int attempt = 0; attempt < 3 && !signaled(stop); ++attempt) {
            if (!session->write(request, 600)) break;
            const auto value = read_until(*session, stop, 4, 100, [&](Frame r) -> std::optional<int> {
                auto property_value = wire::corsair_bragi(r, target);
                if (!property_value || *property_value < min || *property_value > max) return {};
                return property_value;
            });
            if (value && value == previous) return value;
            previous = value;
        }
        return {};
    };
    const auto battery = get(0x0f, 1, 1000);
    if (!battery) return {};
    const auto charge = get(0x10, 1, 3);
    return readings(hid_reading(d, rule, "Corsair Headset HID", (*battery + 5) / 10, charge == 1));
}

using Point = std::pair<int, int>;
constexpr Point g533_curve[]{{4200, 100}, {3850, 50}, {3790, 30}, {3750, 20}, {3680, 5}, {3330, 0}};
constexpr Point g535_curve[]{{4175, 100}, {3817, 50}, {3766, 30}, {3730, 20}, {3664, 5}, {3310, 0}};
constexpr Point g733_curve[]{{4100, 100}, {3950, 80}, {3850, 60}, {3750, 40},
                             {3650, 20}, {3500, 10}, {3300, 5}, {3150, 0}};
constexpr Point gpro_curve[]{{4150, 100}, {3830, 50}, {3780, 30}, {3740, 20}, {3670, 5}, {3320, 0}};
constexpr Point g435_curve[]{{4200, 100}, {4150, 95}, {4100, 90}, {4050, 85}, {4000, 80}, {3950, 75},
                             {3900, 70}, {3850, 62}, {3800, 55}, {3750, 45}, {3700, 35}, {3650, 25},
                             {3600, 15}, {3550, 10}, {3500, 5}, {3400, 0}};

int interpolate(int mv, std::span<const Point> curve) {
    if (mv >= curve.front().first) return 100;
    for (size_t i = 1; i < curve.size(); ++i) {
        const auto [lo, p] = curve[i];
        const auto [hi, q] = curve[i - 1];
        if (mv >= lo) return p + (mv - lo) * (q - p) / (hi - lo);
    }
    return 0;
}

std::vector<RawDevice> read_astro(const HidDescriptor& d, const CatalogRule& rule, IHidSession& session, HANDLE stop) {
    const auto query = [&](uint8_t command) {
        const uint8_t request[64]{2, command};
        if (signaled(stop) || !session.write(request, 750)) return std::optional<uint8_t>{};
        return read_until(session, stop, 6, 150, [](Frame r) -> std::optional<uint8_t> {
            if (r.size() < 4 || r[0] != 2 || r[1] != 2 || !(r[2] & 0x3f)) return {};
            return r[3];
        });
    };
    const auto status = query(0x54);
    if (!status || (*status & 2) == 0) return {};
    const auto power = query(0x7c);
    if (!power || (*power & 127) > 100) return {};
    return readings(hid_reading(d, rule, "ASTRO Headset HID", *power & 127, (*power & 128) != 0));
}

Report g435_packet(uint8_t command, Frame data) {
    Report packet(65);
    packet[1] = command;
    packet[2] = static_cast<uint8_t>(data.size());
    std::copy(data.begin(), data.end(), packet.begin() + 5);
    uint16_t crc{};
    for (const auto byte : Frame(packet).subspan(1)) {
        crc ^= static_cast<uint16_t>(byte << 8);
        for (int bit = 0; bit < 8; ++bit)
            crc = static_cast<uint16_t>((crc << 1) ^ (crc & 0x8000 ? 0x1021 : 0));
    }
    packet[3] = static_cast<uint8_t>(crc);
    packet[4] = static_cast<uint8_t>(crc >> 8);
    return packet;
}

std::vector<RawDevice> read_g435(const HidDescriptor& d, const CatalogRule& rule, IHidSession& session, HANDLE stop) {
    // The 0ADF receiver has a dedicated CRC-framed battery channel
    // documented by github.com/portyporty/g435-battery-percentage.
    constexpr uint8_t one[]{1};
    const auto send = [&](uint8_t command, Frame payload, DWORD delay) {
        return !signaled(stop) && session.write(g435_packet(command, payload), 500) && wait_for_retry(stop, delay);
    };
    if (!send(0x84, one, 50)) return {};
    struct Close {
        IHidSession& session;
        ~Close() {
            constexpr uint8_t finish[]{2};
            session.write_cleanup(g435_packet(0x85, finish), 500);
        }
    } close{session};
    constexpr uint8_t init[]{0x50, 0x41, 6, 1, 0x0d, 0, 0x25, 0x34, 0x12, 0x5a, 0x5a, 1, 0, 0, 0, 0xf0, 0, 0, 0};
    constexpr uint8_t mode[]{0x50, 0x41, 0x0e, 2, 1, 0xe0};
    constexpr uint8_t route[]{0x50, 0x41, 0x0e, 3, 2, 0xe1, 1};
    constexpr uint8_t verify[]{0x50, 0x41, 0x0e, 4, 1, 0xe0};
    constexpr uint8_t battery[]{0x50, 0x41, 6, 5, 1, 0, 0x31};
    if (!send(0x85, one, 50) || !send(0x80, init, 450) || !send(0x80, mode, 120) ||
        !send(0x80, route, 120) || !send(0x80, verify, 120) || !send(0x80, battery, 0)) return {};
    const auto mv = read_until(session, stop, 12, 50, [](Frame r) -> std::optional<int> {
        for (size_t i = 0; i + 8 <= r.size(); ++i) {
            if (r[i] || r[i + 1] != 7 || r[i + 2] || r[i + 3] != 6 || (r[i + 4] & 0x80) == 0 || r[i + 5]) continue;
            const int voltage = r[i + 6] | r[i + 7] << 8;
            if (voltage >= 2500 && voltage <= 4500) return voltage;
        }
        return {};
    });
    if (!mv) return {};
    const int level = interpolate(*mv, g435_curve);
    auto reading = hid_reading(d, rule, "Logitech G435 HID");
    set_gauge(reading, level, "About " + std::to_string(level) + "%", "Estimated from battery voltage");
    reading.is_estimated = true;
    return readings(reading);
}

std::vector<RawDevice> query_logitech_headset(const HidDescriptor& d, const CatalogRule& rule,
                                             std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    if (rule.parameter == 4) return read_astro(d, rule, *session, stop);
    if (rule.parameter == 5) return read_g435(d, rule, *session, stop);
    static constexpr std::array<std::array<uint8_t, 2>, 4> commands{{
        {0x07, 0x01}, {0x05, 0x0d}, {0x08, 0x0a}, {0x06, 0x0d}
    }};
    const auto [index, command] = commands[rule.parameter];
    const uint8_t request[20]{0x11, 0xff, index, command};
    if (!session->write(request, 700)) return {};
    return readings(read_until(*session, stop, 8, 100, [&](Frame r) {
        return wire::logitech_headset(r, d, rule, index, command);
    }));
}

} // namespace

Reading wire::corsair_void(Frame r, const HidDescriptor& d, const CatalogRule& rule) {
    if (r.size() < 5 || r[0] != 0x64 || r[3] == 49 || r[3] == 51 || r[3] == 52 ||
        r[4] < 1 || r[4] > 5) return {};
    const int level = r[2] & 0x7f;
    if (level > 100 && r[4] != 5) return {};
    return hid_reading(d, rule, "Corsair Headset HID", std::min(100, level), r[4] >= 4);
}

std::optional<int> wire::corsair_bragi(Frame r, uint8_t target) {
    if (!r.empty() && !r[0]) r = r.subspan(1);
    if (r.size() < 8 || (r[0] != 1 && r[0] != 2) || r[1] != target - 8 || r[2] != 2 || r[3]) return {};
    const uint32_t value = r[4] | uint32_t(r[5]) << 8 | uint32_t(r[6]) << 16 | uint32_t(r[7]) << 24;
    if (value > 1000) return {};
    return static_cast<int>(value);
}

Reading wire::logitech_headset(Frame r, const HidDescriptor& d, const CatalogRule& rule,
                               uint8_t index, uint8_t command) {
    if (r.size() < 7 || r[0] != 0x11 || r[1] != 0xff || r[2] != index || r[3] != command) return {};
    const int mv = r[4] << 8 | r[5];
    const std::span<const Point> curves[]{g533_curve, g535_curve, g733_curve, gpro_curve};
    if (rule.parameter > 3 || mv > 4600 || r[6] == 0xff) return {};
    const auto curve = curves[rule.parameter];
    if (mv < curve.back().first) return {};
    const int level = interpolate(mv, curve);
    auto result = hid_reading(d, rule, "Logitech Headset HID", -1, r[6] == 3);
    result.is_estimated = true;
    set_gauge(result, level, "About " + std::to_string(level) + "%", "Estimated from battery voltage");
    return result;
}

const HidProtocol corsair_headset{"corsair-headset", "Corsair Headset HID", [](const auto& d, const auto& rule) {
    if (rule.parameter == 0) return d.usage_page == 0xffc5 && d.usage == 1 && d.input_length >= 5 && d.output_length >= 2;
    return rule.parameter == 1 && d.usage_page == 0xff42 && d.usage == 1 && d.input_length >= 9 && d.output_length >= 5;
}, query_corsair_headset};

const HidProtocol logitech_headset{"logitech-headset", "Logitech Headset HID", [](const auto& d, const auto& rule) {
    if (rule.parameter == 4) return d.usage_page == 0xff32 && d.usage == 0x74 && d.input_length >= 4 && d.output_length == 64;
    if (rule.parameter == 5) return d.usage_page == 0xff00 && d.usage == 1 && d.input_length == 65 && d.output_length == 65;
    if (rule.parameter > 5 || d.input_length < 7 || d.output_length < 20) return false;
    if (rule.parameter == 1) return d.usage_page == 0x0c && d.usage == 1 && contains_path(d, "&mi_03");
    return d.usage_page == 0xff43 && d.usage == 0x0202;
}, query_logitech_headset};

} // namespace pr

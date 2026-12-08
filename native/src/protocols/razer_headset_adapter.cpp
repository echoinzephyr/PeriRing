#include "hid_adapters.h"

#include <algorithm>
#include <array>
#include <numeric>

namespace pr {
namespace {

// Airoha replies differ across the BlackShark and Barracuda USB bridges. These are
// the battery/charging reads captured by blackshark-battery and barracuda-x-battery.
constexpr uint8_t get_battery = 0x21;
constexpr uint8_t get_charge = 0x2a;
using Packet = std::array<uint8_t, 64>;

uint8_t xor_bytes(Frame r) {
    return std::accumulate(r.begin(), r.end(), uint8_t{}, [](uint8_t a, uint8_t b) { return a ^ b; });
}

uint16_t xmodem(Frame r) {
    uint16_t crc{};
    for (const auto byte : r) {
        crc ^= static_cast<uint16_t>(byte << 8);
        for (int bit = 0; bit < 8; ++bit) {
            const int polynomial = crc & 0x8000 ? 0x1021 : 0;
            crc = static_cast<uint16_t>((crc << 1) ^ polynomial);
        }
    }
    return crc;
}

struct Relay {
    IHidSession& session;
    Packet close;
    ~Relay() { session.write_cleanup(close, 500); }
};

std::optional<int> stream_value(Frame r, uint8_t command) {
    if (r.size() < 14 || r[0] != 0x50 || r[1] != 0x49 || r[2] != 8 ||
        r[10] != command || r[11] != 1 || r[12] == 0) return {};
    return r[13];
}

class BarracudaX {
public:
    BarracudaX(IHidSession& session, HANDLE stop, bool macronix)
        : session_(session), stop_(stop), macronix_(macronix) {}

    ~BarracudaX() {
        if (remote_requested_) session_.write_cleanup(remote_off(), 500);
    }

    void handshake() {
        if (!macronix_) return;
        constexpr uint8_t request[]{1, 0x40};
        if (session_.write(request, 500))
            read_until(session_, stop_, 5, 100, [](Frame r) -> std::optional<bool> {
                if (r.size() >= 2 && r[0] == 1 && r[1] == 0x40) return true;
                return {};
            });
    }

    bool remote_on() {
        remote_requested_ = !signaled(stop_);
        constexpr uint8_t body[]{2, 0xe1, 1};
        return exchange(0x0e, body, [&](Frame r) -> std::optional<int> {
            if (r.size() < 13 || r[2] != 0x0e || r[10] != 0x0e || r[11] != (0x80 | sequence_) || r[12])
                return {};
            return 1;
        }).has_value();
    }

    Packet remote_off() {
        const uint8_t command[]{0x50, 0x41, 0x0e, advance(), 2, 0xe1, 0};
        return pack(command);
    }

    std::optional<int> get(uint8_t command) {
        const uint8_t body[]{3, command, 0, 0};
        return exchange(8, body, [=](Frame r) { return stream_value(r, command); });
    }

private:
    uint8_t advance() {
        sequence_ = static_cast<uint8_t>(sequence_ % 0x7e + 1);
        return sequence_;
    }

    Packet pack(Frame command) const {
        Packet request{static_cast<uint8_t>(macronix_ ? 1 : 2), 0x80, static_cast<uint8_t>(command.size())};
        std::copy(command.begin(), command.end(), request.begin() + (macronix_ ? 3 : 5));
        if (!macronix_) {
            const auto crc = xmodem(request);
            request[3] = static_cast<uint8_t>(crc);
            request[4] = static_cast<uint8_t>(crc >> 8);
        }
        return request;
    }

    template<class Parse>
    std::optional<int> exchange(uint8_t group, Frame body, Parse parse) {
        Report command{0x50, 0x41, group, advance()};
        command.insert(command.end(), body.begin(), body.end());
        const auto request = pack(command);
        bool sent = false;
        for (int retry = 0; retry < 5 && !signaled(stop_); ++retry) {
            if (retry && !wait_for_retry(stop_, 50)) break;
            if (!session_.write(request, 500)) return {};
            if (macronix_) { sent = true; break; }
            const auto ack = session_.get_input_report(2);
            if (!ack || ack->size() < 2 || (*ack)[0] != 2) return {};
            if ((*ack)[1] == 'O') { sent = true; break; }
            if ((*ack)[1] != 'F') return {};
        }
        if (!sent) return {};

        Report stream;
        const auto decode = [&](Frame r) -> std::optional<int> {
            const size_t start = macronix_ ? 3 : 2;
            if (r.size() < start || r[0] != (macronix_ ? 1 : 2) || (macronix_ && r[1] != 0x80)) return {};
            const size_t length = r[start - 1];
            if (length > r.size() - start) return {};
            stream.insert(stream.end(), r.begin() + start, r.begin() + start + length);
            constexpr uint8_t prefix[]{0x50, 0x49};
            for (;;) {
                const auto head = std::search(stream.begin(), stream.end(), std::begin(prefix), std::end(prefix));
                if (head == stream.end()) {
                    const bool trailing = !stream.empty() && stream.back() == prefix[0];
                    stream.assign(trailing ? 1 : 0, prefix[0]);
                    return {};
                }
                stream.erase(stream.begin(), head);
                if (stream.size() < 10) return {};
                const size_t size = 10 + (stream[8] | stream[9] << 8);
                if (size > 138) { stream.erase(stream.begin()); continue; }
                if (stream.size() < size) return {};
                if (const auto value = parse(Frame(stream).first(size))) return value;
                stream.erase(stream.begin(), stream.begin() + size);
            }
        };
        return read_until(session_, stop_, 12, 125, decode);
    }

    IHidSession& session_;
    HANDLE stop_;
    bool macronix_;
    bool remote_requested_{};
    uint8_t sequence_{};
};

std::vector<RawDevice> read_razer_headset(const HidDescriptor& d, const CatalogRule& rule,
                                          std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const auto layout = static_cast<uint8_t>(rule.parameter);
    if (layout == 2 || layout == 3) {
        BarracudaX bridge(*session, stop, layout == 3);
        bridge.handshake();
        if (!bridge.remote_on()) return {};
        const auto power = bridge.get(get_battery);
        const auto charge = power && valid_level(*power) ? bridge.get(get_charge) : std::nullopt;
        if (!power || !valid_level(*power)) return {};
        return readings(hid_reading(d, rule, "Razer Headset HID", *power, charge == 1));
    }

    Packet remote_on{}, remote_off{};
    if (layout == 0) {
        remote_on = {2, 0x80, 7, 0, 0, 0x50, 0x41, 0x0e, 0, 2, 0xe1, 1};
        remote_off = remote_on;
        remote_off[11] = 0;
    } else if (layout == 1) {
        remote_on = {1, 0x80, 7, 0x50, 0x41, 0x0e, 8, 2, 0xe1, 1};
        remote_off = remote_on;
        remote_off[9] = 0;
    }

    const auto get = [&](uint8_t command) -> std::optional<int> {
        Packet request{};
        if (layout == 0) request = {2, 0x80, 8, 0, 0, 0x50, 0x41, 8, 0, 3, command};
        else if (layout == 1) request = {1, 0x80, 8, 0x50, 0x41, 8, 8, 3, command};
        else {
            request = {2, 0, 0x60, 0, 0, 0, 4, 0, 0, 0x80, command};
            request[62] = xor_bytes(Frame(request).first(62));
        }
        for (int attempt = 0; attempt < 3 && !signaled(stop); ++attempt) {
            if (layout == 0 && !session->write(remote_on, 500)) continue;
            if (!session->write(request, 500)) continue;
            const auto value = read_until(*session, stop, 4, 150, [&](Frame r) { return wire::razer_headset(r, layout, command); }, true);
            if (value) return value;
        }
        return {};
    };

    const auto read_power = [&]() -> Reading {
        const auto power = get(get_battery);
        if (!power || !valid_level(*power)) return {};
        const auto charge = get(get_charge);
        return hid_reading(d, rule, "Razer Headset HID", *power, charge.value_or(0) != 0);
    };

    if (layout == 4) return readings(read_power());
    if (!session->write(remote_on, 500)) return {};
    Relay relay{*session, remote_off};
    if (!wait_for_retry(stop, 50)) return {};
    return readings(read_power());
}

} // namespace

std::optional<int> wire::razer_headset(Frame r, uint8_t layout, uint8_t command) {
    int value{};
    if (layout == 0) {
        if (r.size() < 16 || r[0] != 2 || r[1] != 0x0e || r[2] != 0x50 || r[3] != 0x49 ||
            r[12] != command || r[13] != 1 || !r[14]) return {};
        value = r[15];
    } else if (layout == 1) {
        if (r.size() < 17 || r[0] != 1 || r[1] != 0x80 || r[3] != 0x50 || r[4] != 0x49 || r[5] != 8 ||
            r[13] != command || (r[14] != 1 && r[14] != 2) || !r[15] || r[15] > 32) return {};
        value = r[16];
    } else if (layout == 4) {
        const uint8_t header[]{2, 2, 0x60, 0, 0, 0, 5, 0, 0x80, 0x80, command, 1, 1};
        if (r.size() != 64 || !std::equal(std::begin(header), std::end(header), r.begin()) ||
            r[62] != xor_bytes(r.subspan(1, 61))) return {};
        value = r[13];
        if (command == get_charge && value > 1) return {};
    } else {
        return stream_value(r, command);
    }
    if (command == get_battery && !valid_level(value)) return {};
    return value;
}

const HidProtocol razer_headset{"razer-headset", "Razer Headset HID", [](const auto& d, const auto& r) {
    if (r.parameter == 4) return d.usage_page == 0xff14 && d.usage == 1 && d.input_length == 64 && d.output_length == 64;
    return r.parameter < 4 && d.usage_page == 0xff00 && d.input_length >= 16 && d.output_length == 64;
}, read_razer_headset};

} // namespace pr

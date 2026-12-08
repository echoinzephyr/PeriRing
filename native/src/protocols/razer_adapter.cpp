#include "hid_adapters.h"

namespace pr {
namespace {

uint8_t checksum(Frame frame) {
    uint8_t crc{};
    for (size_t i = 3; i <= 88; ++i) crc ^= frame[i];
    return crc;
}

std::vector<RawDevice> read_razer(const HidDescriptor& d, const CatalogRule& rule,
                                  std::span<const HidDescriptor>, const HidSessionFactory& open, HANDLE stop) {
    auto session = open(d, false);
    if (!session) return {};
    const auto query = [&](uint8_t command) -> std::optional<int> {
        const auto request = wire::razer_request(static_cast<uint8_t>(rule.parameter), command);
        if (signaled(stop) || !session->set_feature(request)) return {};
        const DWORD delay = d.product == 0x0062 || d.product == 0x0094 ? 400 : 65;
        for (int attempt = 0; attempt < 5 && wait_for_retry(stop, delay); ++attempt) {
            const auto response = session->get_feature(0, 91);
            if (!response) continue;
            if (const auto value = wire::razer_reply(*response, command)) return value;
            if (response->size() >= 2 && ((*response)[1] == 4 || (*response)[1] == 5)) break;
        }
        return {};
    };
    const auto raw = query(0x80);
    if (!raw) return {};
    const auto charge = query(0x84);
    return readings(hid_reading(d, rule, "Razer HID", (*raw * 100 + 127) / 255, charge.value_or(0) > 0));
}

} // namespace

Report wire::razer_request(uint8_t transaction, uint8_t command, uint8_t command_class) {
    Report report(91);
    report[2] = transaction;
    report[6] = 2;
    report[7] = command_class;
    report[8] = command;
    report[89] = checksum(report);
    return report;
}

std::optional<int> wire::razer_reply(Frame r, uint8_t command, uint8_t command_class) {
    if (r.size() < 91 || r[0] || r[1] != 2 || r[6] < 2 || r[7] != command_class ||
        r[8] != command || r[89] != checksum(r)) return {};
    return r[10];
}

const HidProtocol razer{"razer", "Razer HID", [](const auto& d, const auto&) {
    return d.feature_length >= 91;
}, read_razer};

} // namespace pr

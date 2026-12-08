#pragma once

#include "catalog.h"
#include "core/win32_support.h"

namespace pr {

using Frame = std::span<const uint8_t>;
using Reading = std::optional<PrDevice>;

struct HidProtocol {
    std::string_view key;
    std::string_view label;
    bool (*matches)(const HidDescriptor&, const CatalogRule&);
    std::vector<RawDevice> (*read)(const HidDescriptor&, const CatalogRule&, std::span<const HidDescriptor>,
                                  const HidSessionFactory&, HANDLE);
};

extern const HidProtocol realtek_mouse, mchose_headset, mchose_keyboard;
extern const HidProtocol compx_mouse, sinowealth_mouse, nordic_mouse, telink_mouse, nzxt_mouse;
extern const HidProtocol asus_mouse, steelseries_headset, steelseries_peripheral, hyperx_headset, hyperx_extra;
extern const HidProtocol corsair_slipstream, corsair_headset, keychron_mouse, keychron_keyboard;
extern const HidProtocol sonix_keyboard, atk_keyboard, razer, razer_headset, logitech, logitech_headset, nearlink, sony_hid, wacom_bt;

PrDevice hid_reading(const HidDescriptor& d, const CatalogRule& rule, std::string_view source,
                     int level = -1, bool charging = false, std::string_view name = {});
void set_gauge(PrDevice& d, int level, std::string_view label, std::string_view note);
bool wait_for_retry(HANDLE stop, DWORD duration);
bool vendor_page(const HidDescriptor& d);
bool contains_path(const HidDescriptor& d, std::string_view fragment);

inline std::vector<RawDevice> readings(Reading reading) {
    return reading ? std::vector<RawDevice>{{*reading, {}}} : std::vector<RawDevice>{};
}

template<class Parse>
auto read_until(IHidSession& session, HANDLE stop, int attempts, DWORD timeout, Parse parse,
                bool stop_on_timeout = false) -> decltype(parse(Frame{})) {
    for (int attempt = 0; attempt < attempts && !signaled(stop); ++attempt) {
        const auto frame = session.read(timeout);
        if (!frame) {
            if (stop_on_timeout) break;
            continue;
        }
        if (auto result = parse(Frame(*frame))) return result;
    }
    return {};
}

namespace wire {

int mchose_vendor_display(int level);
Reading realtek(Frame r, const HidDescriptor& d, const CatalogRule& rule, uint8_t id = 0x11);
Reading mchose_v9(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading mchose_g87(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading compx(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading sinowealth(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading nordic(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading telink(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading nearlink(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading wacom_bt(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading nzxt(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Report razer_request(uint8_t transaction, uint8_t command, uint8_t command_class = 7);
std::optional<int> razer_reply(Frame r, uint8_t command, uint8_t command_class = 7);
Reading corsair_void(Frame r, const HidDescriptor& d, const CatalogRule& rule);
std::optional<int> corsair_bragi(Frame r, uint8_t target);
Reading logitech_headset(Frame r, const HidDescriptor& d, const CatalogRule& rule, uint8_t index, uint8_t command);
std::optional<int> razer_headset(Frame r, uint8_t layout, uint8_t command);
Reading asus(Frame r, const HidDescriptor& d, const CatalogRule& rule);
Reading steelseries(Frame r, const HidDescriptor& d, const CatalogRule& rule);
std::optional<int> hyperx(Frame r);
std::optional<int> corsair(Frame r);
std::optional<int> sonix(Frame r);
Reading atk(Frame r, const HidDescriptor& d, const CatalogRule& rule, uint16_t sequence);
Reading hidpp(uint16_t feature, Frame p, const HidDescriptor& d, const CatalogRule& rule, uint8_t slot);
std::vector<uint8_t> logitech_slots(const HidDescriptor& d, const CatalogRule& rule);
std::string_view logitech_name(std::string_view reported);

} // namespace wire
} // namespace pr

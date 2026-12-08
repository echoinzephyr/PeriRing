#include "protocol_types.h"

#include "core/debug_service.h"
#include "storage/paths.h"

#include <algorithm>
#include <initializer_list>

namespace pr {

PrDeviceIcon infer_device_icon(std::string_view name, PrTransport transport) {
    if (transport == PR_TRANSPORT_CONTROLLER) return PR_ICON_CONTROLLER;
    std::string lower(name);
    for (char& c : lower) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    auto contains = [&lower](std::initializer_list<std::string_view> words) {
        return std::any_of(words.begin(), words.end(), [&](auto word) { return lower.find(word) != std::string::npos; });
    };
    if (contains({"airpods", "earbud", "buds", "tws", "真无线", "入耳"})) return PR_ICON_EARBUDS;
    if (contains({"headset", "headphone", "arctis", "耳机", "wh-1000", "blackshark", "barracuda", "virtuoso", "hs80", "cloud ", "v9 turbo"})) return PR_ICON_HEADSET;
    if (contains({"keyboard", "mx keys", "keychron", "键盘", "g915", "rk61", "rk68", "rk75", "rk84", "rk87", "rk98", "valkyrie", "vk75", "vk87", "vk99", "g87", "v75", "blackwidow", "deathstalker", "k65", "apex pro", "nuphy", "akko", "lofree"})) return PR_ICON_KEYBOARD;
    if (contains({"mouse", "鼠标", "mx master", "mx anywhere", "magic mouse", "ax5", "mchose a7", "mchose m7", "mchose l7", "g pro", "superlight", "g502", "g304", "g903", "viper", "deathadder", "basilisk", "aerox", "harpe", "keris", "gladius", "beast x", "maya x", "pulsar", "dragonfly"})) return PR_ICON_MOUSE;
    if (contains({"controller", "dualsense", "dualshock", "gamepad", "xbox", "手柄"})) return PR_ICON_CONTROLLER;
    if (contains({"stylus", "surface pen", "apple pencil", "触控笔"})) return PR_ICON_STYLUS;
    if (contains({"speaker", "扬声器", "音箱"})) return PR_ICON_SPEAKER;
    return PR_ICON_GENERIC;
}

PrTransport parse_transport(std::string_view value) {
    if (value == "Bluetooth" || value == "蓝牙") return PR_TRANSPORT_BLUETOOTH;
    if (value == "NearLink" || value == "星闪") return PR_TRANSPORT_NEARLINK;
    if (value == "USB" || value == "USB Wired") return PR_TRANSPORT_USB_WIRED;
    if (value == "2.4G" || value == "USB / 2.4G" || value == "无线" ||
        value == "USB / 无线接收器") return PR_TRANSPORT_USB_24G;
    if (value == "Controller" || value == "手柄接口") return PR_TRANSPORT_CONTROLLER;
    return PR_TRANSPORT_UNKNOWN;
}

std::string stable_device_id(std::string_view id) {
    if (id.size() < sizeof(PrDevice::id)) return std::string(id);
    const auto digest = sha256(id);
    if (digest.empty()) return {};
    return std::string(utf8_prefix(id, sizeof(PrDevice::id) - digest.size() - 2)) + "#" + digest;
}

PrDevice make_device(std::string_view id, std::string_view name, std::string_view source, PrTransport transport) {
    PrDevice result{};
    copy_text(result.id, stable_device_id(id));
    copy_text(result.name, name);
    copy_text(result.source, source);
    result.transport = transport;
    result.auto_icon = infer_device_icon(name, transport);
    result.battery = result.gauge = result.vendor_display = result.secondary_battery = result.case_battery = -1;
    result.supports_alias = !id.starts_with("xinput:");
    return result;
}

PrProviderInfo provider_info(std::string_view name, std::string_view coverage, std::string_view verification) {
    PrProviderInfo result{};
    copy_text(result.name, name);
    copy_text(result.coverage, coverage);
    copy_text(result.verification, verification);
    return result;
}

PrDevice IHidAdapter::unavailable(const HidDescriptor& d) const {
    auto device = make_device(d.id, d.name, name(), d.transport);
    copy_text(device.note, "Waiting for a battery report");
    return device;
}

bool valid_level(int level) { return level >= 0 && level <= 100; }

int displayed_level(const PrDevice& device, bool prefer_vendor) {
    if (prefer_vendor && valid_level(device.vendor_display)) return device.vendor_display;
    return valid_level(device.battery) ? device.battery : device.gauge;
}

} // namespace pr

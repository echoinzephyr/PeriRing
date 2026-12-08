#include "bluetooth_provider.h"

#include "core/win32_support.h"
#include "hid_transport.h"
#include "storage/paths.h"

#include <bluetoothapis.h>
#include <bluetoothleapis.h>
#include <cfgmgr32.h>
#include <cfg.h>
#include <objbase.h>

#include <algorithm>
#include <set>

namespace pr {
namespace {

constexpr DEVPROPKEY bluetooth_battery{{0x104ea319, 0x6ee2, 0x4701, {0xbd, 0x47, 0x8d, 0xdb, 0xf4, 0x25, 0xbb, 0xe5}}, 2};
constexpr DEVPROPKEY device_address{{0x2bd67d8b, 0x8beb, 0x48d5, {0x87, 0xe0, 0x6c, 0xda, 0x34, 0x28, 0x04, 0x0a}}, 1};
constexpr GUID le_interface{0x781aee18, 0x7733, 0x4ce4, {0xad, 0xd0, 0x91, 0xf4, 0x1c, 0x67, 0xb5, 0x92}};
constexpr GUID bas_interface{0x0000180f, 0, 0x1000, {0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34, 0xfb}};

bool hex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'); }

uint64_t mac_value(std::wstring_view mac) {
    if (mac.size() != 12 || !std::all_of(mac.begin(), mac.end(), hex)) return 0;
    uint64_t value = 0;
    for (wchar_t c : mac) value = (value << 4) | static_cast<unsigned>(c <= L'9' ? c - L'0' : c - L'A' + 10);
    return value;
}

std::string mac_string(uint64_t mac) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string result(12, '0');
    for (auto it = result.rbegin(); it != result.rend(); ++it, mac >>= 4) *it = digits[mac & 15];
    return result;
}

uint64_t instance_mac(std::wstring_view path) {
    for (size_t i = 0; i + 12 <= path.size(); ++i) {
        if ((i >= 4 && path.substr(i - 4, 4) == L"DEV_") || (i && path[i - 1] == L'&')) {
            if (i + 12 < path.size() && std::wstring_view(L"\\_&#").find(path[i + 12]) == std::wstring_view::npos) continue;
            if (auto address = mac_value(path.substr(i, 12))) return address;
        }
    }
    return 0;
}

uint64_t property_mac(HDEVINFO set, SP_DEVINFO_DATA& info) {
    wchar_t string[32]{};
    DEVPROPTYPE type{};
    DWORD length{};
    if (!SetupDiGetDevicePropertyW(set, &info, &device_address, &type, reinterpret_cast<PBYTE>(string),
                                   sizeof(string), &length, 0) || type != DEVPROP_TYPE_STRING) return 0;
    string[std::size(string) - 1] = L'\0';
    auto address = upper(string);
    std::erase_if(address, [](wchar_t c) { return c == L':' || c == L'-'; });
    return mac_value(address);
}

std::string container_string(const GUID& id) {
    if (id == GUID{}) return {};
    wchar_t value[40]{};
    if (!StringFromGUID2(id, value, static_cast<int>(std::size(value)))) return {};
    auto result = narrow(std::wstring_view(value).substr(1, 36));
    for (char& c : result) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return result;
}

int native_level(HDEVINFO set, SP_DEVINFO_DATA& info) {
    DWORD value{};
    DEVPROPTYPE type{};
    DWORD length{};
    if (!SetupDiGetDevicePropertyW(set, &info, &bluetooth_battery, &type, reinterpret_cast<PBYTE>(&value),
                                   sizeof(value), &length, 0)) return -1;
    if ((length == 1 || length == sizeof(value)) && value <= 100) return static_cast<int>(value);
    return -1;
}

struct BluetoothNode {
    std::wstring instance;
    std::wstring name;
    std::string container;
    uint64_t address{};
    int level{-1};
    bool le{};
    bool active{};
    bool hfp{};
};

std::vector<BluetoothNode> read_nodes(HANDLE stop) {
    std::vector<BluetoothNode> result;
    std::set<std::wstring> seen;
    for (const wchar_t* enumerator : {L"BTHENUM", L"BTHLE", L"BTHLEDEVICE", L"BTHHFENUM"}) {
        if (signaled(stop)) break;
        const auto set = SetupDiGetClassDevsW(nullptr, enumerator, nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
        if (set == INVALID_HANDLE_VALUE) continue;
        struct Close { HDEVINFO set; ~Close() { SetupDiDestroyDeviceInfoList(set); } } close{set};
        for (DWORD i = 0; !signaled(stop); ++i) {
            SP_DEVINFO_DATA info{};
            info.cbSize = sizeof(info);
            if (!SetupDiEnumDeviceInfo(set, i, &info)) break;
            auto instance = upper(device_instance(set, info));
            if (!instance.starts_with(L"BTH") || !seen.insert(instance).second) continue;
            const int level = native_level(set, info);
            const bool le = instance.starts_with(L"BTHLE");
            const bool is_root = instance.starts_with(L"BTHLE\\DEV_") || instance.starts_with(L"BTHENUM\\DEV_");
            if (!is_root && level < 0) continue;
            auto address = property_mac(set, info);
            if (!address) address = instance_mac(instance);
            auto container = container_string(device_container(set, info));
            if (!address && container.empty() && !is_root) continue;
            ULONG status{}, problem{};
            const bool active = le && CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) == CR_SUCCESS &&
                                (status & DN_STARTED) && !(status & DN_HAS_PROBLEM);
            const bool hfp = instance.starts_with(L"BTHHFENUM\\") ||
                             instance.find(L"0000111E-0000-1000-8000-00805F9B34FB") != std::wstring::npos;
            result.push_back({std::move(instance), device_name(set, info), std::move(container), address, level, le, active, hfp});
        }
    }
    return result;
}

struct GatApi {
    HMODULE module = LoadLibraryExW(L"BluetoothApis.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    decltype(&BluetoothGATTGetServices) services = load_function<decltype(services)>(module, "BluetoothGATTGetServices");
    decltype(&BluetoothGATTGetCharacteristics) chars = load_function<decltype(chars)>(module, "BluetoothGATTGetCharacteristics");
    decltype(&BluetoothGATTGetCharacteristicValue) value = load_function<decltype(value)>(module, "BluetoothGATTGetCharacteristicValue");
    ~GatApi() { if (module) FreeLibrary(module); }
};

bool matches_uuid(const BTH_LE_UUID& uuid, uint16_t short_id) {
    if (uuid.IsShortUuid) return uuid.Value.ShortUuid == short_id;
    const GUID full{short_id, 0, 0x1000, {0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34, 0xfb}};
    return uuid.Value.LongUuid == full;
}

int gatt_level(const GatApi& api, const DeviceInterface& item, bool service_interface, HANDLE stop) {
    if (!api.services || !api.chars || !api.value || signaled(stop)) return -1;
    Handle file(CreateFileW(item.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, 0, nullptr));
    if (!file) return -1;
    USHORT count = 0;
    api.services(file.get(), 0, nullptr, &count, 0);
    std::vector<BTH_LE_GATT_SERVICE> services(count <= 128 ? count : 0);
    if (services.empty() || FAILED(api.services(file.get(), count, services.data(), &count, 0))) services.clear();
    if (service_interface && services.empty()) {
        api.chars(file.get(), nullptr, 0, nullptr, &count, 0);
        if (!count || count > 128) return -1;
        services.resize(1); // Service handles allow a null parent for characteristic enumeration.
    }
    for (auto& service : services) {
        if (!service_interface && !matches_uuid(service.ServiceUuid, 0x180f)) continue;
        if (signaled(stop)) break;
        auto* parent = service_interface ? nullptr : &service;
        count = 0;
        api.chars(file.get(), parent, 0, nullptr, &count, 0);
        if (!count || count > 128) continue;
        std::vector<BTH_LE_GATT_CHARACTERISTIC> chars(count);
        if (FAILED(api.chars(file.get(), parent, count, chars.data(), &count, 0))) continue;
        for (auto& characteristic : chars) {
            if (!matches_uuid(characteristic.CharacteristicUuid, 0x2a19) || !characteristic.IsReadable || signaled(stop))
                continue;
            alignas(BTH_LE_GATT_CHARACTERISTIC_VALUE) std::byte storage[32]{};
            auto* value = reinterpret_cast<PBTH_LE_GATT_CHARACTERISTIC_VALUE>(storage);
            USHORT required{};
            if (SUCCEEDED(api.value(file.get(), &characteristic, sizeof(storage), value, &required,
                                    BLUETOOTH_GATT_FLAG_FORCE_READ_FROM_DEVICE)) &&
                value->DataSize >= 1 && value->Data[0] <= 100) return value->Data[0];
        }
    }
    return -1;
}

} // namespace

std::optional<AirPodsBattery> parse_airpods_ble_payload(std::span<const uint8_t> payload) {
    if (payload.size() >= 2 && payload[0] == 0x4c && payload[1] == 0) payload = payload.subspan(2);
    if (payload.size() < 5 || payload[0] != 0x07 || payload[4] != 0x20) return std::nullopt;
    AirPodsBattery result;
    if (payload[2] == 0x01) {
        // Apple Proximity Pairing layout confirmed by OpenPods and CAPod captures.
        if (payload[1] != 0x19 || payload.size() != 27) return std::nullopt;
        const auto decode = [](int nibble) { return nibble <= 10 ? nibble * 10 : -1; };
        const bool flipped = (payload[5] & 0x20) == 0;
        int left = decode(payload[6] & 15), right = decode(payload[6] >> 4);
        if (flipped) std::swap(left, right);
        result.battery = left;
        result.secondary_battery = right;
        result.case_battery = decode(payload[7] & 15);
        const auto flags = payload[7] >> 4;
        result.charging = (left >= 0 && (flags & (flipped ? 2 : 1))) ||
                          (right >= 0 && (flags & (flipped ? 1 : 2)));
    } else if (payload[2] == 0x00) {
        if (payload.size() < 16 || static_cast<size_t>(payload[1]) + 2 != payload.size()) return std::nullopt;
        const auto decode = [](uint8_t b) { return valid_level(b & 127) ? b & 127 : -1; };
        result.battery = decode(payload[13]);
        result.secondary_battery = decode(payload[12]);
        result.case_battery = decode(payload[14]);
        result.charging = (result.battery >= 0 && (payload[13] & 0x80)) ||
                          (result.secondary_battery >= 0 && (payload[12] & 0x80));
    } else return std::nullopt;
    if (result.battery < 0 && result.secondary_battery < 0 && result.case_battery < 0) return std::nullopt;
    return result;
}

PrProviderInfo BluetoothProvider::info() const {
    return provider_info("Bluetooth", "Windows battery properties, classic HFP, BLE Battery Service and Apple TWS advertising",
                         "Windows Bluetooth stack and native GATT");
}

std::vector<RawDevice> BluetoothProvider::scan(HANDLE stop) {
    auto nodes = read_nodes(stop);
    struct Endpoint { PrDevice device; bool classic{}; bool classic_connected{}; bool has_hfp{}; };
    std::map<std::string, Endpoint, std::less<>> devices;
    std::map<std::string, uint64_t, std::less<>> addresses;
    std::map<uint64_t, std::string> address_aliases;
    for (const auto& node : nodes) if (!node.container.empty() && node.address) {
        const auto found = addresses.find(node.container);
        if (found == addresses.end() || !node.le) addresses[node.container] = node.address;
    }
    for (const auto& node : nodes) if (node.address && addresses.contains(node.container))
        address_aliases[node.address] = mac_string(addresses.at(node.container));

    const auto key_for = [&](uint64_t mac, const std::string& container, std::wstring_view instance) {
        if (const auto alias = address_aliases.find(mac); alias != address_aliases.end()) return alias->second;
        if (const auto found = addresses.find(container); found != addresses.end()) return mac_string(found->second);
        return mac ? mac_string(mac) : container.empty() ? narrow(instance) : container;
    };
    BLUETOOTH_DEVICE_SEARCH_PARAMS search{};
    search.dwSize = sizeof(search);
    search.fReturnAuthenticated = search.fReturnRemembered = search.fReturnConnected = TRUE;
    BLUETOOTH_DEVICE_INFO classic{};
    classic.dwSize = sizeof(classic);
    if (const auto find = BluetoothFindFirstDevice(&search, &classic)) {
        struct Close { HBLUETOOTH_DEVICE_FIND find; ~Close() { BluetoothFindDeviceClose(find); } } close{find};
        do {
            if (signaled(stop)) break;
            auto name = narrow(classic.szName);
            if (name.empty()) name = "Bluetooth device";
            const auto id = key_for(classic.Address.ullLong, {}, {});
            auto device = make_device(id, name, "Windows Bluetooth", PR_TRANSPORT_BLUETOOTH);
            device.connected = classic.fConnected != FALSE;
            devices.insert_or_assign(id, Endpoint{device, true, device.connected});
        } while (BluetoothFindNextDevice(find, &classic));
    }

    for (const auto& node : nodes) {
        const auto id = key_for(node.address, node.container, node.instance);
        if (id.empty()) continue;
        const auto name = node.name.empty() ? std::string("Bluetooth device") : narrow(node.name);
        auto& endpoint = devices.try_emplace(id, Endpoint{make_device(id, name, "Windows Bluetooth", PR_TRANSPORT_BLUETOOTH)}).first->second;
        auto& device = endpoint.device;
        endpoint.has_hfp |= node.hfp;
        if (node.hfp && device.auto_icon == PR_ICON_GENERIC) device.auto_icon = PR_ICON_HEADSET;
        device.connected |= node.active;
        if (valid_level(node.level) && (!valid_level(device.battery) || node.hfp)) device.battery = node.level;
    }

    const GatApi api;
    std::set<std::string> queried_services;
    for (const auto* kind : {&bas_interface, &le_interface}) {
        for (const auto& item : enumerate_interfaces(*kind, stop)) {
            if (signaled(stop)) break;
            auto mac = instance_mac(upper(item.instance));
            if (!mac) mac = instance_mac(upper(item.path));
            const auto id = key_for(mac, container_string(item.container), upper(item.instance));
            if (id.empty() || queried_services.contains(id)) continue;
            const auto existing = devices.find(id);
            if (existing != devices.end() && existing->second.device.connected && valid_level(existing->second.device.battery)) continue;
            const int level = gatt_level(api, item, kind == &bas_interface, stop);
            if (level < 0) continue;
            const auto name = item.name.empty() ? std::string("Bluetooth LE device") : narrow(item.name);
            auto& device = devices.try_emplace(id, Endpoint{make_device(id, name, "BLE Battery Service", PR_TRANSPORT_BLUETOOTH)}).first->second.device;
            device.connected = true;
            device.battery = level;
            copy_text(device.source, "BLE Battery Service");
            queried_services.insert(id);
        }
    }

    std::vector<uint64_t> audio;
    for (auto& [id, endpoint] : devices) {
        auto& device = endpoint.device;
        if (endpoint.classic && !endpoint.classic_connected && !queried_services.contains(id)) device.connected = false;
        if (endpoint.classic_connected && endpoint.has_hfp && valid_level(device.battery) && !queried_services.contains(id))
            copy_text(device.source, "Windows Bluetooth HFP");
        if (!device.connected || (device.auto_icon != PR_ICON_EARBUDS && device.auto_icon != PR_ICON_HEADSET)) continue;
        if (auto mac = mac_value(widen(id))) audio.push_back(mac);
    }
    for (const auto& [mac, id] : address_aliases) {
        const auto canonical_mac = mac_value(widen(id));
        if (std::find(audio.begin(), audio.end(), canonical_mac) != audio.end() &&
            std::find(audio.begin(), audio.end(), mac) == audio.end()) audio.push_back(mac);
    }
    for (const auto& [mac, battery] : read_apple_advertisements(audio, stop)) {
        const auto id = key_for(mac, {}, {});
        const auto endpoint = devices.find(id);
        if (endpoint == devices.end()) continue;
        auto& device = endpoint->second.device;
        if (battery.battery >= 0) device.battery = battery.battery;
        device.secondary_battery = battery.secondary_battery;
        device.case_battery = battery.case_battery;
        device.charging = battery.charging;
        copy_text(device.source, "Apple BLE");
    }

    std::vector<RawDevice> result;
    for (auto& [id, endpoint] : devices) result.push_back({endpoint.device, {}});
    return result;
}

} // namespace pr

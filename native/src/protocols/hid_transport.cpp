#include "hid_transport.h"

#include "core/win32_support.h"
#include "storage/paths.h"

extern "C" {
#include <hidsdi.h>
}

#include <algorithm>
#include <array>
#include <atomic>
#include <map>

namespace pr {
namespace {

constexpr DEVPROPKEY friendly_name{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 14};
constexpr DEVPROPKEY description{{0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 2};
constexpr DEVPROPKEY container_id{{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};

class DeviceSet {
public:
    explicit DeviceSet(HDEVINFO set) : set_(set) {}
    ~DeviceSet() { if (*this) SetupDiDestroyDeviceInfoList(set_); }
    HDEVINFO get() const { return set_; }
    explicit operator bool() const { return set_ != INVALID_HANDLE_VALUE; }
private:
    HDEVINFO set_;
};

std::wstring string_property(HDEVINFO set, SP_DEVINFO_DATA& device, const DEVPROPKEY& key) {
    wchar_t buffer[1024]{};
    DEVPROPTYPE type{};
    DWORD length{};
    if (!SetupDiGetDevicePropertyW(set, &device, &key, &type, reinterpret_cast<PBYTE>(buffer),
                                    sizeof(buffer), &length, 0) || type != DEVPROP_TYPE_STRING ||
        length < sizeof(wchar_t) || length % sizeof(wchar_t)) return {};
    buffer[std::size(buffer) - 1] = L'\0';
    return buffer;
}

bool hex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'); }

class HidSession final : public IHidSession {
public:
    HidSession(const HidDescriptor& desc, bool read_only, HANDLE stop)
        : descriptor_(desc), read_only_(read_only), stop_(stop),
          control_(CreateFileW(desc.path.c_str(), read_only ? 0 : GENERIC_READ | GENERIC_WRITE,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr)) {
        if (!control_ && !read_only && !signaled(stop_))
            control_.reset(CreateFileW(desc.path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                       OPEN_EXISTING, 0, nullptr));
    }

    std::optional<Report> read(DWORD timeout_ms) override {
        if (!descriptor_.input_length || descriptor_.input_length > 4096 || !stream()) return std::nullopt;
        Report bytes(descriptor_.input_length);
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) return std::nullopt;
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        DWORD count{};
        const bool immediate = ReadFile(stream_.get(), bytes.data(), static_cast<DWORD>(bytes.size()), &count, &operation) != 0;
        if (!overlapped_wait(stream_.get(), operation, immediate, timeout_ms, stop_, count) || !count) return std::nullopt;
        bytes.resize(count);
        return bytes;
    }

    bool write(std::span<const uint8_t> report, DWORD timeout_ms) override {
        return write_report(report, timeout_ms, stop_);
    }

    bool write_cleanup(std::span<const uint8_t> report, DWORD timeout_ms) override {
        // Close an existing command relay even when the scan has been cancelled.
        return stream_ && write_report(report, timeout_ms, nullptr);
    }

    bool write_report(std::span<const uint8_t> report, DWORD timeout_ms, HANDLE stop) {
        if (read_only_ || report.empty() || report.size() > descriptor_.output_length ||
            descriptor_.output_length > 4096 || (stop && signaled(stop)) || (!stream_ && !stream())) return false;
        Report padded(descriptor_.output_length);
        std::copy(report.begin(), report.end(), padded.begin());
        Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (!event) return false;
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        DWORD count{};
        const bool immediate = WriteFile(stream_.get(), padded.data(), static_cast<DWORD>(padded.size()), &count, &operation) != 0;
        return overlapped_wait(stream_.get(), operation, immediate, timeout_ms, stop, count) && count == padded.size();
    }

    bool set_output_report(std::span<const uint8_t> report) override {
        if (read_only_ || !control_ || report.empty() || report.size() > descriptor_.output_length ||
            descriptor_.output_length > 4096 || signaled(stop_)) return false;
        Report padded(descriptor_.output_length);
        std::copy(report.begin(), report.end(), padded.begin());
        if (descriptor_.input_length && !stream()) return false;
        return HidD_SetOutputReport(control_.get(), padded.data(), static_cast<ULONG>(padded.size())) != 0;
    }

    bool set_feature(std::span<const uint8_t> report) override {
        if (read_only_ || !control_ || report.empty() || report.size() > descriptor_.feature_length ||
            descriptor_.feature_length > 4096 || signaled(stop_)) return false;
        // Match Windows HID / legacy C# behavior: send exact report size first so firmware
        // like MCHOSE Realtek (21-byte 0xFF-filled report) is not corrupted by trailing zeros.
        Report exact(report.begin(), report.end());
        if (HidD_SetFeature(control_.get(), exact.data(), static_cast<ULONG>(exact.size()))) return true;
        if (report.size() >= descriptor_.feature_length || signaled(stop_)) return false;
        Report padded(descriptor_.feature_length);
        std::copy(report.begin(), report.end(), padded.begin());
        return HidD_SetFeature(control_.get(), padded.data(), static_cast<ULONG>(padded.size())) != 0;
    }

    std::optional<Report> get_input_report(uint8_t id) override {
        if (!control_ || !descriptor_.input_length || descriptor_.input_length > 4096 || signaled(stop_)) return {};
        Report bytes(descriptor_.input_length);
        bytes[0] = id;
        if (!HidD_GetInputReport(control_.get(), bytes.data(), static_cast<ULONG>(bytes.size()))) return {};
        return bytes;
    }

    std::optional<Report> get_feature(uint8_t id, size_t length) override {
        if (!control_ || !length || length > descriptor_.feature_length || descriptor_.feature_length > 4096 ||
            signaled(stop_)) return std::nullopt;
        Report exact(length, 0);
        exact[0] = id;
        if (HidD_GetFeature(control_.get(), exact.data(), static_cast<ULONG>(exact.size()))) return exact;
        if (length == descriptor_.feature_length || signaled(stop_)) return {};
        Report bytes(descriptor_.feature_length, 0);
        bytes[0] = id;
        if (!HidD_GetFeature(control_.get(), bytes.data(), static_cast<ULONG>(bytes.size()))) return {};
        bytes.resize(length);
        return bytes;
    }

private:
    bool stream() {
        if (signaled(stop_)) return false;
        if (!stream_)
            stream_.reset(CreateFileW(descriptor_.path.c_str(), GENERIC_READ | (read_only_ ? 0 : GENERIC_WRITE),
                                      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
        return static_cast<bool>(stream_);
    }

    HidDescriptor descriptor_;
    bool read_only_;
    HANDLE stop_;
    Handle control_;
    Handle stream_;
};

struct ProbeGroup {
    std::string id;
    std::vector<std::pair<const IHidAdapter*, std::vector<const HidDescriptor*>>> matches;
    std::vector<RawDevice> results;
};

struct ProbeWork {
    std::span<ProbeGroup> groups;
    std::span<const HidDescriptor> all;
    const HidSessionFactory& open;
    HANDLE stop;
    std::atomic<size_t> next{};
};

void probe_group(ProbeGroup& group, ProbeWork& work) {
    for (const auto& [adapter, choices] : group.matches) {
        bool found = false;
        for (const auto* device : choices) {
            if (signaled(work.stop)) return;
            try {
                auto readings = adapter->read(*device, work.all, work.open, work.stop);
                for (auto& reading : readings) {
                    if (device->transport != PR_TRANSPORT_BLUETOOTH) {
                        reading.device.receiver_present = true;
                        reading.connection_id = group.id;
                    }
                    group.results.push_back(std::move(reading));
                }
                if (!readings.empty()) { found = true; break; }
            } catch (const std::exception&) {
                // A failed interface can have another compatible collection.
            }
        }
        if (found || signaled(work.stop)) continue;
        const auto& device = *choices.front();
        auto offline = adapter->unavailable(device);
        offline.receiver_present = device.transport != PR_TRANSPORT_BLUETOOTH;
        group.results.push_back({offline, offline.receiver_present ? group.id : std::string{}});
    }
}

DWORD WINAPI probe_worker(void* context) noexcept {
    auto& work = *static_cast<ProbeWork*>(context);
    while (!signaled(work.stop)) {
        const auto index = work.next.fetch_add(1, std::memory_order_relaxed);
        if (index >= work.groups.size()) break;
        try { probe_group(work.groups[index], work); }
        catch (...) { }
    }
    return 0;
}

} // namespace

std::wstring upper(std::wstring value) {
    if (value.empty()) return value;
    std::wstring mapped(value.size(), L'\0');
    const auto size = static_cast<int>(value.size());
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, value.data(), size, mapped.data(), size,
                      nullptr, nullptr, 0) == size) return mapped;
    return value;
}

std::string physical_hid_group(std::wstring_view path) {
    auto key = upper(std::wstring(path));
    auto boundary = key.find(L"#{");
    if (boundary == std::wstring::npos) boundary = key.size();
    for (size_t offset = 0; (offset = key.find(L"&COL", offset)) < boundary;) {
        size_t end = offset + 4;
        while (end < boundary && hex(key[end])) ++end;
        if (end == offset + 4 || (end < boundary && key[end] != L'&' && key[end] != L'#')) {
            offset = end;
            continue;
        }
        key.erase(offset, end - offset);
        boundary -= end - offset;
    }
    if (boundary >= 5 && key[boundary - 5] == L'&' &&
        std::all_of(key.begin() + static_cast<ptrdiff_t>(boundary - 4),
                    key.begin() + static_cast<ptrdiff_t>(boundary), hex))
        key.erase(boundary - 5, 5);
    return narrow(key);
}

std::wstring device_instance(HDEVINFO set, SP_DEVINFO_DATA& device) {
    wchar_t value[1024]{};
    if (!SetupDiGetDeviceInstanceIdW(set, &device, value, static_cast<DWORD>(std::size(value)), nullptr)) return {};
    return value;
}

std::wstring device_name(HDEVINFO set, SP_DEVINFO_DATA& device) {
    auto name = string_property(set, device, friendly_name);
    return name.empty() ? string_property(set, device, description) : name;
}

GUID device_container(HDEVINFO set, SP_DEVINFO_DATA& device) {
    GUID value{};
    DEVPROPTYPE type{};
    DWORD length{};
    if (SetupDiGetDevicePropertyW(set, &device, &container_id, &type, reinterpret_cast<PBYTE>(&value),
                                  sizeof(value), &length, 0) && type == DEVPROP_TYPE_GUID && length == sizeof(value))
        return value;
    return {};
}

std::vector<DeviceInterface> enumerate_interfaces(const GUID& guid, HANDLE stop) {
    DeviceSet set(SetupDiGetClassDevsW(&guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE));
    std::vector<DeviceInterface> result;
    if (!set) return result;
    for (DWORD index = 0; !signaled(stop); ++index) {
        SP_DEVICE_INTERFACE_DATA item{};
        item.cbSize = sizeof(item);
        if (!SetupDiEnumDeviceInterfaces(set.get(), nullptr, &guid, index, &item)) break;
        DWORD size{};
        SetupDiGetDeviceInterfaceDetailW(set.get(), &item, nullptr, 0, &size, nullptr);
        if (size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W) || size > 64 * 1024) continue;
        std::vector<std::byte> storage(size);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(storage.data());
        detail->cbSize = sizeof(*detail);
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        if (!SetupDiGetDeviceInterfaceDetailW(set.get(), &item, detail, size, nullptr, &device)) continue;
        result.push_back({detail->DevicePath, device_instance(set.get(), device), device_name(set.get(), device),
                          device_container(set.get(), device), device.DevInst});
    }
    return result;
}

std::vector<HidDescriptor> enumerate_hid(HANDLE stop) {
    GUID hid{};
    HidD_GetHidGuid(&hid);
    std::vector<HidDescriptor> result;
    for (auto& item : enumerate_interfaces(hid, stop)) {
        if (signaled(stop)) break;
        Handle handle(CreateFileW(item.path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr));
        if (!handle) continue;
        HIDD_ATTRIBUTES attributes{};
        attributes.Size = sizeof(attributes);
        PHIDP_PREPARSED_DATA preparsed{};
        if (!HidD_GetAttributes(handle.get(), &attributes) || !HidD_GetPreparsedData(handle.get(), &preparsed)) continue;
        HIDP_CAPS caps{};
        const auto status = HidP_GetCaps(preparsed, &caps);
        HidD_FreePreparsedData(preparsed);
        if (status != HIDP_STATUS_SUCCESS) continue;
        wchar_t product[128]{};
        HidD_GetProductString(handle.get(), product, sizeof(product));
        product[std::size(product) - 1] = L'\0';
        auto path = upper(item.path);
        const auto transport = (path.find(L"BTH") != std::wstring::npos ||
                                path.find(L"00001124-0000-1000-8000-00805F9B34FB") != std::wstring::npos ||
                                path.find(L"00001812-0000-1000-8000-00805F9B34FB") != std::wstring::npos)
                                   ? PR_TRANSPORT_BLUETOOTH
                                   : PR_TRANSPORT_USB_24G;
        auto name = narrow(product[0] ? std::wstring_view(product) : std::wstring_view(item.name));
        if (name.empty()) name = "HID peripheral";
        auto id = stable_device_id("hid:" + narrow(path));
        auto group = physical_hid_group(path);
        result.push_back({std::move(item.path), std::move(id), std::move(group), std::move(name),
                          attributes.VendorID, attributes.ProductID, caps.UsagePage, caps.Usage,
                          caps.InputReportByteLength, caps.OutputReportByteLength, caps.FeatureReportByteLength, transport});
    }
    return result;
}

std::unique_ptr<IHidSession> open_hid(const HidDescriptor& descriptor, bool read_only, HANDLE stop) {
    return std::make_unique<HidSession>(descriptor, read_only, stop);
}

bool overlapped_wait(HANDLE file, OVERLAPPED& operation, bool immediate, DWORD timeout_ms, HANDLE stop, DWORD& count) {
    if (immediate) return true;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    const HANDLE events[]{operation.hEvent, stop};
    if (WaitForMultipleObjects(stop ? 2 : 1, events, FALSE, timeout_ms) == WAIT_OBJECT_0)
        return GetOverlappedResult(file, &operation, &count, FALSE) != 0;
    CancelIoEx(file, &operation);
    GetOverlappedResult(file, &operation, &count, TRUE);
    return false;
}

std::vector<RawDevice> probe_hid(std::span<const HidDescriptor> all, std::span<const IHidAdapter* const> adapters,
                                 const HidSessionFactory& open, HANDLE stop) {
    std::map<std::string, size_t, std::less<>> positions;
    std::vector<ProbeGroup> groups;
    for (const auto& descriptor : all) {
        if (signaled(stop)) break;
        for (const auto* adapter : adapters) {
            if (!adapter->matches(descriptor)) continue;
            auto [index, inserted] = positions.try_emplace(descriptor.group, groups.size());
            if (inserted) groups.push_back({descriptor.group, {}, {}});
            auto& matches = groups[index->second].matches;
            const auto found = std::find_if(matches.begin(), matches.end(), [adapter](const auto& m) { return m.first == adapter; });
            if (found == matches.end()) matches.push_back({adapter, {&descriptor}});
            else found->second.push_back(&descriptor);
        }
    }
    ProbeWork work{groups, all, open, stop};
    std::array<Handle, 3> threads{};
    for (size_t i = 1; i < std::min<size_t>(groups.size(), 4); ++i)
        threads[i - 1].reset(CreateThread(nullptr, 0, probe_worker, &work, 0, nullptr));
    probe_worker(&work);
    for (const auto& thread : threads) if (thread) WaitForSingleObject(thread.get(), INFINITE);
    std::vector<RawDevice> results;
    for (auto& group : groups)
        for (auto& device : group.results) results.push_back(std::move(device));
    return results;
}

} // namespace pr

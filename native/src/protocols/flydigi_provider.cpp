#include "flydigi_provider.h"

#include "core/win32_support.h"
#include "hid_transport.h"
#include "storage/json_mini.h"
#include "storage/paths.h"

#include <algorithm>
#include <array>
#include <stdexcept>

namespace pr {
namespace {

using Bytes = std::span<const uint8_t>;
constexpr std::string_view header = "FDG_PROTOCOL\n";
constexpr wchar_t pipe_path[] = LR"(\\.\pipe\fcs.sock)";

struct Field { unsigned number; unsigned wire; uint64_t integer; Bytes bytes; };

uint64_t varint(Bytes& input) {
    uint64_t value = 0;
    for (unsigned i = 0; i < 10 && !input.empty(); ++i) {
        const auto byte = input.front();
        input = input.subspan(1);
        if (i == 9 && byte > 1) break;
        value |= static_cast<uint64_t>(byte & 0x7f) << (7 * i);
        if (!(byte & 0x80)) return value;
    }
    throw std::invalid_argument("Invalid service integer");
}

std::vector<Field> fields(Bytes input) {
    std::vector<Field> result;
    while (!input.empty()) {
        const auto tag = varint(input);
        if (tag < 8 || (tag >> 3) > 536870911 || result.size() >= 10000)
            throw std::invalid_argument("Invalid service tag");
        Field field{static_cast<unsigned>(tag >> 3), static_cast<unsigned>(tag & 7), 0, {}};
        uint64_t size = 0;
        switch (field.wire) {
        case 0: field.integer = varint(input); break;
        case 1: size = 8; break;
        case 2: size = varint(input); break;
        case 5: size = 4; break;
        default: throw std::invalid_argument("Unsupported service field");
        }
        if (size > input.size()) throw std::invalid_argument("Truncated service field");
        field.bytes = input.first(static_cast<size_t>(size));
        input = input.subspan(static_cast<size_t>(size));
        result.push_back(field);
    }
    return result;
}

std::vector<RawDevice> parse_devices(const std::vector<Field>& payload) {
    std::vector<RawDevice> result;
    for (const auto& group : payload) {
        if (group.wire != 2 || (group.number != 5 && group.number != 6)) continue;
        for (const auto& message : fields(group.bytes)) {
            if (message.wire != 2 || message.number != 1) continue;
            const auto data = fields(message.bytes);
            const auto field = [&](unsigned number, unsigned wire) -> const Field* {
                const auto it = std::find_if(data.begin(), data.end(), [&](const auto& f) {
                    return f.number == number && f.wire == wire;
                });
                return it == data.end() ? nullptr : &*it;
            };
            const auto integer = [&](unsigned number) {
                const auto* f = field(number, 0);
                return f ? f->integer : UINT64_MAX;
            };
            const auto text = [&](unsigned number) -> std::string {
                const auto* f = field(number, 2);
                if (!f || f->bytes.empty()) return {};
                std::string value(reinterpret_cast<const char*>(f->bytes.data()), f->bytes.size());
                return json::valid_utf8(value) && value.find('\0') == std::string::npos ? value : std::string{};
            };
            if (integer(8) != 1) continue;
            auto name = text(1);
            if (name.empty()) name = "Flydigi controller";
            auto id = text(6);
            if (id.empty()) id = text(4) + ":" + name;
            auto device = make_device("flydigi:" + id, name, "Flydigi SpaceStation",
                                      integer(3) == 1 ? PR_TRANSPORT_USB_WIRED : PR_TRANSPORT_USB_24G);
            device.connected = true;
            device.auto_icon = PR_ICON_CONTROLLER;
            const auto level = integer(9);
            device.charging = level == 6;
            if (device.charging) copy_text(device.level_description, "Charging");
            else if (level <= 5) {
                device.gauge = static_cast<int>(level) * 20;
                copy_text(device.level_description, std::to_string(level) + "/5");
                copy_text(device.note, "Controller reports battery tiers");
            }
            result.push_back({device, {}});
        }
    }
    return result;
}

bool transfer(HANDLE pipe, std::span<uint8_t> bytes, bool write, ULONGLONG deadline, HANDLE stop) {
    Handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event) return false;
    while (!bytes.empty() && !signaled(stop)) {
        const auto now = GetTickCount64();
        if (now >= deadline) return false;
        ResetEvent(event.get());
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        DWORD count{};
        const auto size = static_cast<DWORD>(bytes.size());
        const bool immediate = write ? WriteFile(pipe, bytes.data(), size, &count, &operation) != 0
                                     : ReadFile(pipe, bytes.data(), size, &count, &operation) != 0;
        if (!overlapped_wait(pipe, operation, immediate, static_cast<DWORD>(deadline - now), stop, count) || !count)
            return false;
        bytes = bytes.subspan(count);
    }
    return bytes.empty();
}

} // namespace

std::vector<RawDevice> parse_flydigi_devices(Bytes response) {
    try { return parse_devices(fields(response)); }
    catch (const std::invalid_argument&) { return {}; }
}

PrProviderInfo FlydigiProvider::info() const {
    return provider_info("Flydigi controllers", "Apex, Vader and Direwolf through SpaceStationService", "Read-only service query");
}

std::vector<RawDevice> FlydigiProvider::scan(HANDLE stop) {
    if (signaled(stop) || !WaitNamedPipeW(pipe_path, 150)) return {};
    Handle pipe(CreateFileW(pipe_path, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
    if (!pipe) return {};
    const auto deadline = GetTickCount64() + 2000;
    Report request(header.begin(), header.end());
    constexpr uint8_t query[]{5, 0, 0, 0, 0x08, 0x81, 0x20, 0x1a, 0x00};
    request.insert(request.end(), std::begin(query), std::end(query));
    if (!transfer(pipe.get(), request, true, deadline, stop)) return {};
    for (int i = 0; i < 12 && !signaled(stop); ++i) {
        std::array<uint8_t, header.size() + 4> prefix{};
        if (!transfer(pipe.get(), prefix, false, deadline, stop)) return {};
        if (!std::equal(header.begin(), header.end(), prefix.begin())) throw std::runtime_error("Invalid Flydigi service frame");
        uint32_t size = 0;
        for (size_t j = 0; j < 4; ++j) size |= static_cast<uint32_t>(prefix[header.size() + j]) << (8 * j);
        if (size > 1024 * 1024) throw std::runtime_error("Flydigi service frame exceeds 1 MB");
        Report response(size);
        if (!transfer(pipe.get(), response, false, deadline, stop)) return {};
        const auto payload = fields(response);
        if (std::any_of(payload.begin(), payload.end(), [](const Field& f) {
            return f.number == 1 && f.wire == 0 && f.integer == 4097;
        })) return parse_devices(payload);
    }
    return {};
}

} // namespace pr

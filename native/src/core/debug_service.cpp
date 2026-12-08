#include "debug_service.h"

#include "win32_support.h"

#include <bcrypt.h>

#include <array>
#include <limits>

namespace pr {

std::string sha256(std::string_view bytes) {
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    struct Close { BCRYPT_ALG_HANDLE handle; ~Close() { BCryptCloseAlgorithmProvider(handle, 0); } } close{algorithm};
    BCRYPT_HASH_HANDLE hash{};
    if (BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) < 0) return {};
    struct Destroy { BCRYPT_HASH_HANDLE handle; ~Destroy() { BCryptDestroyHash(handle); } } destroy{hash};
    while (!bytes.empty()) {
        const auto size = static_cast<ULONG>(std::min<size_t>(bytes.size(), 1 << 20));
        if (BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())), size, 0) < 0) return {};
        bytes.remove_prefix(size);
    }
    std::array<uint8_t, 32> digest{};
    if (BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) < 0) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (const auto b : digest) {
        result += hex[b >> 4];
        result += hex[b & 15];
    }
    return result;
}

std::string device_key(std::string_view id) { return sha256(id).substr(0, 16); }

namespace {

constexpr auto crc_table = [] {
    std::array<uint32_t, 256> table{};
    for (uint32_t i = 0; i < table.size(); ++i) {
        uint32_t crc = i;
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
        table[i] = crc;
    }
    return table;
}();

uint32_t crc32(std::string_view bytes) {
    uint32_t crc = 0xffffffffu;
    for (unsigned char b : bytes) crc = (crc >> 8) ^ crc_table[(crc ^ b) & 0xff];
    return ~crc;
}

void put16(std::string& out, uint16_t value) {
    out += static_cast<char>(value);
    out += static_cast<char>(value >> 8);
}

void put32(std::string& out, uint32_t value) {
    put16(out, static_cast<uint16_t>(value));
    put16(out, static_cast<uint16_t>(value >> 16));
}

void zip_fields(std::string& out, uint32_t crc, uint32_t length, uint16_t name) {
    put16(out, 20);     // Version needed
    put16(out, 0x800);  // UTF-8 names
    put16(out, 0);      // Stored
    put16(out, 0);
    put16(out, 0x21);   // 1980-01-01
    put32(out, crc);
    put32(out, length);
    put32(out, length);
    put16(out, name);
    put16(out, 0);
}

Path log_path(const Path& dir, int index) {
    return dir / (index ? L"session.jsonl." + std::to_wstring(index) : L"session.jsonl");
}

constexpr size_t log_limit = 2 * 1024 * 1024;

} // namespace

std::optional<std::string> store_zip(std::span<const ZipEntry> entries) {
    if (entries.size() >= UINT16_MAX) return std::nullopt;
    std::string output, central;
    for (const auto& entry : entries) {
        if (entry.name.empty() || entry.name.size() > UINT16_MAX || entry.name.find_first_of("/\\:") != std::string::npos ||
            entry.name.find('\0') != std::string::npos || entry.name == "." || entry.name == ".." || !json::valid_utf8(entry.name) ||
            entry.bytes.size() >= UINT32_MAX || 30ULL + output.size() + entry.name.size() + entry.bytes.size() >= UINT32_MAX)
            return std::nullopt;
        const auto crc = crc32(entry.bytes);
        const auto length = static_cast<uint32_t>(entry.bytes.size());
        const auto name = static_cast<uint16_t>(entry.name.size());
        put32(central, 0x02014b50);
        put16(central, 20);
        zip_fields(central, crc, length, name);
        put16(central, 0);
        put16(central, 0);
        put16(central, 0);
        put32(central, 0);
        put32(central, static_cast<uint32_t>(output.size()));
        central += entry.name;
        put32(output, 0x04034b50);
        zip_fields(output, crc, length, name);
        output += entry.name;
        output += entry.bytes;
    }
    if (22ULL + output.size() + central.size() >= UINT32_MAX) return std::nullopt;
    const auto offset = static_cast<uint32_t>(output.size());
    output += central;
    put32(output, 0x06054b50);
    put16(output, 0);
    put16(output, 0);
    put16(output, static_cast<uint16_t>(entries.size()));
    put16(output, static_cast<uint16_t>(entries.size()));
    put32(output, static_cast<uint32_t>(central.size()));
    put32(output, offset);
    put16(output, 0);
    return output;
}

void DebugService::log(int64_t time, std::string_view area, std::string_view action, const json::Value& details) {
    if (data_.empty()) return;
    const auto dir = data_ / L"debug";
    if (!plain_path(dir, true)) return;
    std::error_code error;
    std::filesystem::create_directories(dir, error);
    if (error) return;
    json::Value::Object record{{"TimestampUnixMs", time}, {"Area", area}, {"Action", action}};
    record.emplace("Details", details);
    auto line = json::serialize(record) + "\n";
    if (line.size() > 64 * 1024) {
        record.erase("Details");
        record.emplace("Truncated", true);
        line = json::serialize(record) + "\n";
    }
    const auto file = log_path(dir, 0);
    if (!plain_path(file, true)) return;
    const auto size = std::filesystem::file_size(file, error);
    if (!error && size + line.size() > log_limit) {
        for (int i = 3; i > 0; --i) {
            const auto source = log_path(dir, i - 1), dest = log_path(dir, i);
            if (!plain_path(source) || !plain_path(dest, true)) continue;
            if (!MoveFileExW(source.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
        }
    }
    Handle handle(CreateFileW(file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    DWORD written = 0;
    if (handle) WriteFile(handle.get(), line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
}

bool DebugService::write(const Path& destination, const json::Value& report) const {
    return atomic_write(destination, json::serialize(report) + "\n");
}

Path DebugService::export_zip(const json::Value& report) const {
    if (data_.empty()) return {};
    const auto dir = data_ / L"diagnostics";
    const auto token = unique_token();
    if (token.empty() || !plain_path(dir, true)) return {};
    const auto path = dir / (L"PeriRing-diagnostics-" + token + L".zip");
    std::vector<ZipEntry> entries{
        {"report.json", json::serialize(report) + "\n"},
        {"README.txt", "PeriRing diagnostics. Device identifiers and names are hashed. "
                       "The archive is generated locally for manual sharing.\n"}
    };
    for (int i = 0; i < 4; ++i) {
        const auto log = log_path(data_ / L"debug", i);
        if (!plain_path(log)) continue;
        if (auto bytes = read_file(log, log_limit))
            entries.push_back({narrow(log.filename().native()), std::move(*bytes)});
    }
    const auto zip = store_zip(entries);
    return zip && atomic_write(path, *zip) ? path : Path{};
}

} // namespace pr

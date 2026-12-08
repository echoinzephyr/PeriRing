#pragma once

#include "storage/json_mini.h"
#include "storage/paths.h"

#include <span>

namespace pr {

std::string sha256(std::string_view bytes);
std::string device_key(std::string_view id);

struct ZipEntry {
    std::string name;
    std::string bytes;
};

std::optional<std::string> store_zip(std::span<const ZipEntry> entries);

class DebugService {
public:
    explicit DebugService(Path data) : data_(std::move(data)) {}
    void log(int64_t time, std::string_view area, std::string_view action, const json::Value& details = {});
    bool write(const Path& destination, const json::Value& report) const;
    Path export_zip(const json::Value& report) const;

private:
    Path data_;
};

} // namespace pr

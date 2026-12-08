#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace pr {

using Path = std::filesystem::path;
inline constexpr int64_t hour_ms = 3600000;
inline constexpr int64_t day_ms = 24 * hour_ms;

std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view utf16);
std::string_view utf8_prefix(std::string_view value, size_t limit);
bool copy_text(char* output, size_t capacity, std::string_view value);
template<size_t N>
void copy_text(char (&output)[N], std::string_view value) { copy_text(output, N, value); }

Path executable_path();
Path resolve_data_dir(const Path& app_dir);
std::optional<std::string> read_file(const Path& path, size_t limit = 32 * 1024 * 1024);
bool atomic_write(const Path& path, std::string_view bytes);
std::wstring unique_token();
int64_t now_ms();
int64_t parse_legacy_timestamp(std::string_view text);
bool plain_path(const Path& path, bool allow_missing = false);

} // namespace pr

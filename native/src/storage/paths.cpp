#include "paths.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <limits>

namespace pr {

std::wstring widen(std::string_view value) {
    if (value.empty() || value.size() > INT_MAX) return {};
    const int size = static_cast<int>(value.size());
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, nullptr, 0);
    if (!count) return {};
    std::wstring result(static_cast<size_t>(count), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), size, result.data(), count);
    return result;
}

std::string narrow(std::wstring_view value) {
    if (value.empty() || value.size() > INT_MAX) return {};
    const int size = static_cast<int>(value.size());
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, nullptr, 0, nullptr, nullptr);
    if (!count) return {};
    std::string result(static_cast<size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), size, result.data(), count, nullptr, nullptr);
    return result;
}

std::string_view utf8_prefix(std::string_view value, size_t limit) {
    if (value.size() <= limit) return value;
    while (limit && (static_cast<unsigned char>(value[limit]) & 0xc0) == 0x80) --limit;
    return value.substr(0, limit);
}

bool copy_text(char* output, size_t capacity, std::string_view value) {
    if (!output || !capacity) return false;
    const auto prefix = utf8_prefix(value, capacity - 1);
    if (!prefix.empty()) std::memmove(output, prefix.data(), prefix.size());
    output[prefix.size()] = '\0';
    return prefix.size() == value.size();
}

Path executable_path() {
    std::wstring path(32768, L'\0');
    const auto count = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!count || count == path.size()) return {};
    path.resize(count);
    return path;
}

Path resolve_data_dir(const Path& app_dir) {
    const DWORD flags = GetFileAttributesW((app_dir / L"portable.txt").c_str());
    if (flags != INVALID_FILE_ATTRIBUTES && !(flags & FILE_ATTRIBUTE_DIRECTORY)) return app_dir / L"data";
    const DWORD count = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
    if (count) {
        std::wstring value(count, L'\0');
        const auto used = GetEnvironmentVariableW(L"LOCALAPPDATA", value.data(), count);
        if (used && used < count) {
            value.resize(used);
            if (Path(value).is_absolute()) return Path(value) / L"PeriRing";
        }
    }
    wchar_t local[MAX_PATH]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local)))
        return Path(local) / L"PeriRing";
    return {};
}

std::optional<std::string> read_file(const Path& path, size_t limit) {
    if (path.empty()) return std::nullopt;
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return std::nullopt;
    struct Close { HANDLE file; ~Close() { CloseHandle(file); } } close{file};
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 ||
        static_cast<uint64_t>(length.QuadPart) > limit) return std::nullopt;
    std::string bytes(static_cast<size_t>(length.QuadPart), '\0');
    size_t offset = 0;
    while (offset < bytes.size()) {
        DWORD read = 0;
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes.size() - offset, 1 << 20));
        if (!ReadFile(file, bytes.data() + offset, chunk, &read, nullptr) || !read) return std::nullopt;
        offset += read;
    }
    return bytes;
}

std::wstring unique_token() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return {};
    wchar_t buffer[40]{};
    StringFromGUID2(guid, buffer, static_cast<int>(std::size(buffer)));
    std::wstring result;
    for (const wchar_t c : std::wstring_view(buffer))
        if (c != L'{' && c != L'}' && c != L'-') result += c;
    return result;
}

bool atomic_write(const Path& path, std::string_view bytes) {
    if (path.empty()) return false;
    std::error_code error;
    if (!path.parent_path().empty()) std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    const auto token = unique_token();
    if (token.empty()) return false;
    Path temp = path;
    temp += L"." + token + L".tmp";
    const HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    while (!bytes.empty() && ok) {
        DWORD written = 0;
        const auto chunk = static_cast<DWORD>(std::min<size_t>(bytes.size(), 1 << 20));
        ok = WriteFile(file, bytes.data(), chunk, &written, nullptr) && written != 0;
        bytes.remove_prefix(written);
    }
    ok = ok && FlushFileBuffers(file);
    CloseHandle(file);
    ok = ok && MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(temp.c_str());
    return ok;
}

bool plain_path(const Path& path, bool allow_missing) {
    if (path.empty()) return false;
    std::error_code error;
    auto full = std::filesystem::absolute(path, error).lexically_normal();
    if (error) return false;
    for (;;) {
        const DWORD flags = GetFileAttributesW(full.c_str());
        if (flags == INVALID_FILE_ATTRIBUTES) {
            const DWORD failure = GetLastError();
            if (!allow_missing || (failure != ERROR_FILE_NOT_FOUND && failure != ERROR_PATH_NOT_FOUND)) return false;
        } else if (flags & FILE_ATTRIBUTE_REPARSE_POINT) return false;
        const auto parent = full.parent_path();
        if (parent.empty() || parent == full) return true;
        full = parent;
    }
}

int64_t now_ms() {
    FILETIME time{};
    GetSystemTimeAsFileTime(&time);
    const ULARGE_INTEGER ticks{{time.dwLowDateTime, time.dwHighDateTime}};
    return static_cast<int64_t>(ticks.QuadPart / 10000) - 11644473600000LL;
}

int64_t parse_legacy_timestamp(std::string_view text) {
    if (text.size() < 20 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':') return 0;
    auto digits = [text](size_t pos, size_t count) -> WORD {
        unsigned value = 0;
        for (size_t i = pos; i < pos + count; ++i) {
            if (text[i] < '0' || text[i] > '9') return 65535;
            value = value * 10 + static_cast<unsigned>(text[i] - '0');
        }
        return static_cast<WORD>(value);
    };
    SYSTEMTIME time{};
    time.wYear = digits(0, 4);
    time.wMonth = digits(5, 2);
    time.wDay = digits(8, 2);
    time.wHour = digits(11, 2);
    time.wMinute = digits(14, 2);
    time.wSecond = digits(17, 2);
    size_t pos = 19;
    if (text[pos] == '.') {
        size_t fraction = 0;
        while (++pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            if (fraction < 3) time.wMilliseconds += static_cast<WORD>((text[pos] - '0') * std::array{100, 10, 1}[fraction]);
            ++fraction;
        }
        if (!fraction) return 0;
    }
    int offset_minutes = 0;
    if (text.size() - pos == 6 && (text[pos] == '+' || text[pos] == '-') && text[pos + 3] == ':') {
        const auto hour = digits(pos + 1, 2);
        const auto minute = digits(pos + 4, 2);
        if (hour > 14 || minute > 59) return 0;
        offset_minutes = (hour * 60 + minute) * (text[pos] == '+' ? 1 : -1);
    } else if (text.substr(pos) != "Z") return 0;
    FILETIME file{};
    if (!SystemTimeToFileTime(&time, &file)) return 0;
    const ULARGE_INTEGER ticks{{file.dwLowDateTime, file.dwHighDateTime}};
    return static_cast<int64_t>(ticks.QuadPart / 10000) - 11644473600000LL - offset_minutes * 60000LL;
}

} // namespace pr

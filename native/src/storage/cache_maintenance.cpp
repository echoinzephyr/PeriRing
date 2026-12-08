#include "cache_maintenance.h"

#include "core/win32_support.h"

#include <algorithm>
#include <vector>

namespace pr {
namespace {

constexpr auto reparse = FILE_ATTRIBUTE_REPARSE_POINT;
constexpr auto directory = FILE_ATTRIBUTE_DIRECTORY;

struct FileEntry {
    Path path;
    DWORD attributes;
    int64_t modified;
    uint64_t bytes;
};

std::vector<FileEntry> list(const Path& root) {
    std::vector<FileEntry> result;
    WIN32_FIND_DATAW data{};
    const auto search = FindFirstFileW((root / L"*").c_str(), &data);
    if (search == INVALID_HANDLE_VALUE) return result;
    struct Close { HANDLE search; ~Close() { FindClose(search); } } close{search};
    do {
        const std::wstring_view name(data.cFileName);
        if (name == L"." || name == L"..") continue;
        ULARGE_INTEGER ticks{};
        ticks.LowPart = data.ftLastWriteTime.dwLowDateTime;
        ticks.HighPart = data.ftLastWriteTime.dwHighDateTime;
        result.push_back({root / name, data.dwFileAttributes,
                          static_cast<int64_t>(ticks.QuadPart / 10000) - 11644473600000LL,
                          (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow});
    } while (FindNextFileW(search, &data));
    return result;
}

bool owned_name(std::wstring_view name, std::wstring_view prefix, std::wstring_view suffix) {
    if (name.size() != prefix.size() + 32 + suffix.size() || !name.starts_with(prefix) || !name.ends_with(suffix))
        return false;
    const auto token = name.substr(prefix.size(), 32);
    return std::all_of(token.begin(), token.end(), [](wchar_t c) {
        return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F');
    });
}

bool collect_tree(const Path& root, std::vector<FileEntry>& files, unsigned depth) {
    if (depth > 32 || !plain_path(root)) return false;
    for (auto& entry : list(root)) {
        if (entry.attributes & reparse) return false;
        if ((entry.attributes & directory) && !collect_tree(entry.path, files, depth + 1)) return false;
        files.push_back(std::move(entry));
    }
    return true;
}

} // namespace

bool remove_update_stage(const Path& stage, const Path& root) {
    if (stage.parent_path() != root || !owned_name(stage.filename().native(), L"PeriRing-update-", L"") ||
        !plain_path(stage) || !(GetFileAttributesW(stage.c_str()) & directory)) return false;
    const auto lock_path = stage / L"active.lock";
    Handle lease(CreateFileW(lock_path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    BY_HANDLE_FILE_INFORMATION info{};
    if (!lease || !GetFileInformationByHandle(lease.get(), &info) || (info.dwFileAttributes & reparse)) return false;
    std::vector<FileEntry> files;
    if (!collect_tree(stage, files, 0)) return false;
    for (const auto& entry : files) {
        if (entry.path == lock_path) continue;
        if (!plain_path(entry.path)) return false;
        const bool removed = entry.attributes & directory ? RemoveDirectoryW(entry.path.c_str()) != 0
                                                          : DeleteFileW(entry.path.c_str()) != 0;
        if (!removed) return false;
    }
    lease.reset();
    return DeleteFileW(lock_path.c_str()) && RemoveDirectoryW(stage.c_str());
}

void maintain_cache(const Path& data, int64_t now, bool clear_diagnostics) {
    if (data.empty()) return;
    const auto debug = data / L"debug";
    if (plain_path(debug)) {
        for (const auto& file : list(debug)) {
            const auto name = file.path.filename().native();
            const bool session = name == L"session.jsonl" || name == L"session.jsonl.1" ||
                                 name == L"session.jsonl.2" || name == L"session.jsonl.3";
            if (session && !(file.attributes & (reparse | directory)) &&
                (clear_diagnostics || file.modified < now - 7 * day_ms) && plain_path(file.path))
                DeleteFileW(file.path.c_str());
        }
    }
    const auto diagnostics = data / L"diagnostics";
    if (plain_path(diagnostics)) {
        auto files = list(diagnostics);
        std::sort(files.begin(), files.end(), [](const auto& a, const auto& b) { return a.modified > b.modified; });
        uint64_t retained = 0;
        size_t count = 0;
        for (const auto& file : files) {
            if (file.attributes & (reparse | directory)) continue;
            const auto name = file.path.filename().native();
            const bool partial = owned_name(name, L"PeriRing-diagnostics-", L".zip.partial");
            if (!partial && !owned_name(name, L"PeriRing-diagnostics-", L".zip")) continue;
            const bool expired = file.modified < now - (partial ? day_ms : 7 * day_ms);
            const bool over_quota = !partial && (count >= 3 || retained + file.bytes > 50ULL * 1024 * 1024);
            if (expired || over_quota || clear_diagnostics) {
                if (plain_path(file.path)) DeleteFileW(file.path.c_str());
            } else if (!partial) {
                ++count;
                retained += file.bytes;
            }
        }
    }
    const auto updates = data / L"updates";
    if (plain_path(updates)) {
        for (const auto& entry : list(updates)) {
            if ((entry.attributes & directory) && !(entry.attributes & reparse) && entry.modified < now - 7 * day_ms)
                remove_update_stage(entry.path, updates);
        }
    }
}

} // namespace pr

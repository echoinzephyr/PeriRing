#include "updater.h"

#include "debug_service.h"
#include "storage/cache_maintenance.h"
#include "storage/json_mini.h"
#include "update_archive.h"

#include <winhttp.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <mutex>
#include <stdexcept>

namespace pr {
namespace {

constexpr std::string_view repository = "https://github.com/echoinzephyr/PeriRing";
constexpr std::string_view api_url = "https://api.github.com/repos/echoinzephyr/PeriRing/releases/latest";
constexpr size_t download_limit = 128 * 1024 * 1024;
#if defined(_M_ARM64) || defined(__aarch64__)
constexpr std::string_view architecture = "arm64";
#elif defined(_M_IX86) || defined(__i386__)
constexpr std::string_view architecture = "x86";
#else
constexpr std::string_view architecture = "x64";
#endif

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1);
}

std::string digest(std::string_view text) {
    if (text.size() != 64) return {};
    std::string result;
    for (char c : text) {
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return {};
        result += c;
    }
    return result;
}

std::string label(const Version& version) {
    auto result = std::to_string(version[0]) + "." + std::to_string(version[1]) + "." + std::to_string(version[2]);
    if (version[3]) result += "." + std::to_string(version[3]);
    return result;
}

class InternetHandle {
public:
    explicit InternetHandle(HINTERNET handle) : handle_(handle) {}
    ~InternetHandle() { if (handle_) WinHttpCloseHandle(handle_); }
    HINTERNET get() const { return handle_; }
private:
    HINTERNET handle_;
};

struct Request {
    HINTERNET handle{};
    Handle ready{CreateEventW(nullptr, FALSE, FALSE, nullptr)};
    Handle closed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<DWORD> status{};
    std::atomic<DWORD> bytes{};
    bool registered{};

    ~Request() {
        if (!handle) return;
        if (WinHttpCloseHandle(handle) && registered) WaitForSingleObject(closed.get(), INFINITE);
    }

    static void CALLBACK callback(HINTERNET, DWORD_PTR data, DWORD result, LPVOID, DWORD length) noexcept {
        if (!data) return;
        auto& request = *reinterpret_cast<Request*>(data);
        if (result == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            SetEvent(request.closed.get());
            return;
        }
        if (result != WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE && result != WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE &&
            result != WINHTTP_CALLBACK_STATUS_READ_COMPLETE && result != WINHTTP_CALLBACK_STATUS_REQUEST_ERROR) return;
        request.bytes.store(length, std::memory_order_relaxed);
        request.status.store(result, std::memory_order_release);
        SetEvent(request.ready.get());
    }

    bool wait(HANDLE stop, ULONGLONG deadline, DWORD expected) {
        const auto now = GetTickCount64();
        if (now >= deadline) return false;
        const HANDLE events[]{stop, ready.get()};
        return WaitForMultipleObjects(2, events, FALSE, static_cast<DWORD>(deadline - now)) == WAIT_OBJECT_0 + 1 &&
               status.load(std::memory_order_acquire) == expected;
    }
};

struct HttpResponse { DWORD status{}; std::string bytes; };

std::optional<HttpResponse> download(std::string_view address, size_t limit, HANDLE stop, bool api,
                                     const std::function<void(size_t)>& progress = {}) {
    const auto url = widen(address);
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (url.empty() || !WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
        return std::nullopt;
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    const InternetHandle session(WinHttpOpen(L"PeriRing/" PR_VERSION_STRING, WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                             WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session.get()) return std::nullopt;
    WinHttpSetTimeouts(session.get(), 5000, 5000, 8000, 8000);
    const InternetHandle connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection.get()) return std::nullopt;
    std::array<char, 32 * 1024> buffer{};
    Request request;
    request.handle = WinHttpOpenRequest(connection.get(), L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request.handle || !request.ready || !request.closed) return std::nullopt;
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP;
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect))) return std::nullopt;
    DWORD_PTR context = reinterpret_cast<DWORD_PTR>(&request);
    if (!WinHttpSetOption(request.handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))) return std::nullopt;
    if (WinHttpSetStatusCallback(request.handle, Request::callback, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS |
                                                                  WINHTTP_CALLBACK_FLAG_HANDLES, 0) ==
        WINHTTP_INVALID_STATUS_CALLBACK) return std::nullopt;
    request.registered = true;
    const auto deadline = GetTickCount64() + (api ? 12000 : 120000);
    const auto* headers = api ? L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n" : nullptr;
    if (signaled(stop) ||
        !WinHttpSendRequest(request.handle, headers, headers ? static_cast<DWORD>(-1) : 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, context) ||
        !request.wait(stop, deadline, WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE) ||
        !WinHttpReceiveResponse(request.handle, nullptr) ||
        !request.wait(stop, deadline, WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return std::nullopt;
    HttpResponse response;
    DWORD status_size = sizeof(response.status);
    if (!WinHttpQueryHeaders(request.handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &response.status, &status_size, WINHTTP_NO_HEADER_INDEX))
        return std::nullopt;
    if (response.status != 200) return response;

    do {
        if (signaled(stop) || !WinHttpReadData(request.handle, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr) ||
            !request.wait(stop, deadline, WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return std::nullopt;
        const auto size = request.bytes.load(std::memory_order_relaxed);
        if (!size) return response;
        if (size > buffer.size() || size > limit - response.bytes.size()) return std::nullopt;
        response.bytes.append(buffer.data(), size);
        if (progress) progress(response.bytes.size());
    } while (!signaled(stop));
    return std::nullopt;
}

bool health_check(const Path& candidate, const Version& expected, HANDLE stop) {
    const auto root = candidate.parent_path();
    const auto marker = root / L"healthy";
    if (!atomic_write(root / L"portable.txt", "PeriRing update health check\n")) return false;
    std::wstring command = L"\"" + candidate.native() + L"\" --update-health \"" + marker.native() + L"\" --diagnose";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(candidate.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, root.c_str(), &startup, &child)) return false;
    Handle process(child.hProcess);
    Handle thread(child.hThread);
    const HANDLE events[]{stop, process.get()};
    if (WaitForMultipleObjects(2, events, FALSE, 22000) != WAIT_OBJECT_0 + 1) {
        if (TerminateProcess(process.get(), ERROR_CANCELLED))
            WaitForSingleObject(process.get(), 2000);
        return false;
    }
    DWORD exit_code{};
    const auto version = read_file(marker, 64);
    return GetExitCodeProcess(process.get(), &exit_code) && exit_code == 0 && version &&
           parse_version(*version) == expected;
}

bool is_app_image(const Path& path) {
    return CompareStringOrdinal(path.filename().c_str(), -1, L"PeriRing.exe", -1, TRUE) == CSTR_EQUAL;
}

void prune_previous_images(const Path& target) {
    if (!is_app_image(target) || !plain_path(target)) return;
    const auto dir = target.parent_path();
    WIN32_FIND_DATAW item{};
    const auto find = FindFirstFileW((dir / L".PeriRing-*.old").c_str(), &item);
    if (find == INVALID_HANDLE_VALUE) return;
    struct Close { HANDLE find; ~Close() { FindClose(find); } } close{find};
    constexpr std::wstring_view prefix = L".PeriRing-";
    do {
        if (item.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        const std::wstring_view name(item.cFileName);
        if (name.size() != prefix.size() + 32 + 4 || !name.starts_with(prefix) || !name.ends_with(L".old")) continue;
        const auto token = name.substr(prefix.size(), 32);
        if (!std::all_of(token.begin(), token.end(), [](wchar_t c) {
            return (c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F') || (c >= L'a' && c <= L'f');
        })) continue;
        ULARGE_INTEGER modified{};
        modified.LowPart = item.ftLastWriteTime.dwLowDateTime;
        modified.HighPart = item.ftLastWriteTime.dwHighDateTime;
        const auto milliseconds = static_cast<int64_t>(modified.QuadPart / 10000) - 11644473600000LL;
        const auto path = dir / name;
        if (milliseconds < now_ms() - 7 * day_ms && plain_path(path)) DeleteFileW(path.c_str());
    } while (FindNextFileW(find, &item));
}

} // namespace

bool commit_update_executable(const Path& target, std::string_view bytes, HANDLE stop) {
    if (!is_app_image(target) || !plain_path(target) || !bytes.starts_with("MZ") || signaled(stop)) return false;
    const auto target_name = target.native();
    std::wstring folded(target_name.size(), L'\0');
    const int length = static_cast<int>(target_name.size());
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_UPPERCASE, target_name.data(), length,
                       folded.data(), length, nullptr, nullptr, 0)) folded = target_name;
    const auto key = widen(sha256(narrow(folded)));
    const Handle mutex(CreateMutexW(nullptr, FALSE, (L"Local\\PeriRing.Update." + key).c_str()));
    if (!mutex) return false;
    const auto lock = WaitForSingleObject(mutex.get(), 0);
    if (lock != WAIT_OBJECT_0 && lock != WAIT_ABANDONED) return false;
    struct Release { HANDLE mutex; ~Release() { ReleaseMutex(mutex); } } release{mutex.get()};

    const auto token = unique_token();
    if (token.empty()) return false;
    const auto stem = target.parent_path() / (L".PeriRing-" + token);
    auto neighbor = stem;
    neighbor += L".new";
    auto previous = stem;
    previous += L".old";
    if (!atomic_write(neighbor, bytes)) return false;
    struct Remove { const Path& path; ~Remove() { DeleteFileW(path.c_str()); } } remove{neighbor};
    if (signaled(stop)) return false;
    if (MoveFileExW(neighbor.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;

    // Windows allows an executing image to be renamed to an unused name.
    // Keep the old image intact and restore it if committing the new name fails.
    if (!MoveFileExW(target.c_str(), previous.c_str(), MOVEFILE_WRITE_THROUGH)) return false;
    if (MoveFileExW(neighbor.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) return true;
    MoveFileExW(previous.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH);
    return false;
}

std::optional<Version> parse_version(std::string_view text) {
    text = trim(text);
    if (text.starts_with("v") || text.starts_with("V")) text.remove_prefix(1);
    Version version{};
    for (size_t i = 0; i < version.size(); ++i) {
        const auto end = text.find('.');
        const auto part = text.substr(0, end);
        if (part.empty() || part.front() < '0' || part.front() > '9') return std::nullopt;
        const auto parsed = std::from_chars(part.data(), part.data() + part.size(), version[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size()) return std::nullopt;
        if (end == std::string_view::npos) return i >= 2 ? std::optional(version) : std::nullopt;
        text.remove_prefix(end + 1);
    }
    return std::nullopt;
}

std::optional<Release> parse_release(std::string_view response, const Version& current, std::string_view arch) {
    const auto data = json::parse(response);
    if (!data || !std::holds_alternative<json::Value::Object>(data->data)) return std::nullopt;
    Release result;
    result.page = std::string(repository) + "/releases";
    if ((*data)["draft"].boolean() || (*data)["prerelease"].boolean()) return result;
    const auto tag = (*data)["tag_name"].string();
    const auto version = parse_version(tag);
    if (!version) return std::nullopt;
    if (tag.find_first_not_of("vV0123456789.") != std::string_view::npos) return std::nullopt;
    result.version = label(*version);
    result.available = *version > current;
    const auto release_page = result.page + "/tag/" + std::string(tag);
    if ((*data)["html_url"].string() == release_page) result.page = release_page;
    const auto prefix = std::string(repository) + "/releases/download/" + std::string(tag) + "/";
    const auto file = "PeriRing-v" + result.version + "-win-" + std::string(arch) + ".zip";
    const auto portable_file = "PeriRing-v" + result.version + "-portable-win-" + std::string(arch) + ".zip";
    const auto sha = "PeriRing-v" + result.version + "-SHA256.txt";
    for (const auto& item : (*data)["assets"].array()) {
        const auto name = item["name"].string();
        if (name != file && name != portable_file && name != sha && name != "PeriRing.exe") continue;
        const auto url = item["browser_download_url"].string();
        const auto size = item["size"].integer();
        if (size <= 0 || size > static_cast<int64_t>(download_limit) || url != prefix + std::string(name)) continue;
        const auto hash = item["digest"].string();
        ReleaseAsset asset{std::string(name), std::string(url), hash.starts_with("sha256:") ? digest(hash.substr(7)) : "",
                           static_cast<size_t>(size)};
        if (name == sha) result.checksums = std::move(asset);
        else if (name == file || (name == portable_file && result.asset.name != file) || result.asset.name.empty()) result.asset = std::move(asset);
    }
    return result;
}

std::string read_release_digest(std::string_view checksums, std::string_view filename) {
    while (!checksums.empty()) {
        const auto newline = checksums.find('\n');
        const auto line = trim(checksums.substr(0, newline));
        const auto space = line.find_first_of(" \t");
        if (space != std::string_view::npos) {
            auto file = trim(line.substr(space));
            if (file.starts_with('*')) file.remove_prefix(1);
            if (file == filename) if (auto hash = digest(line.substr(0, space)); !hash.empty()) return hash;
        }
        if (newline == std::string_view::npos) break;
        checksums.remove_prefix(newline + 1);
    }
    return {};
}

Updater::Updater(Path data, bool preview, std::function<void(const PrUpdateInfo&)> notify)
    : data_(std::move(data)), preview_(preview), notify_(std::move(notify)) {
    copy_text(info_.current_version, PR_VERSION_STRING);
}

Updater::~Updater() { shutdown(); }

bool Updater::start() {
    if (!preview_) prune_previous_images(executable_path());
    wake_.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    canceled_.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!wake_ || !canceled_) return false;
    thread_.reset(CreateThread(nullptr, 0, worker, this, 0, nullptr));
    return static_cast<bool>(thread_);
}

void Updater::shutdown() {
    {
        std::lock_guard lock(mutex_);
        shutting_down_ = true;
        if (canceled_) SetEvent(canceled_.get());
        if (wake_) SetEvent(wake_.get());
    }
    if (thread_) { WaitForSingleObject(thread_.get(), INFINITE); thread_.reset(); }
}

PrUpdateInfo Updater::info() const { std::lock_guard lock(mutex_); return info_; }
bool Updater::check(bool auto_install) { return queue(auto_install ? Action::check_and_install : Action::check); }
void Updater::install() { queue(Action::install); }

bool Updater::queue(Action action) {
    std::lock_guard lock(mutex_);
    if (!thread_ || pending_ != Action::none || shutting_down_) return false;
    if (running_ && (action != Action::install || info_.state != PR_UPDATE_AVAILABLE)) return false;
    if (!running_) ResetEvent(canceled_.get());
    pending_ = action;
    if (SetEvent(wake_.get())) return true;
    pending_ = Action::none;
    return false;
}

void Updater::cancel() {
    std::lock_guard lock(mutex_);
    if (canceled_) SetEvent(canceled_.get());
}

void Updater::publish(PrUpdateState state, std::string_view message, int progress) {
    PrUpdateInfo info;
    {
        std::lock_guard lock(mutex_);
        if (shutting_down_) return;
        info_.state = state;
        info_.progress_percent = progress;
        info_.has_update = release_.available;
        copy_text(info_.latest_version, release_.version);
        copy_text(info_.release_url, release_.page);
        copy_text(info_.message, message);
        info = info_;
    }
    if (notify_) notify_(info);
}

DWORD WINAPI Updater::worker(void* self) noexcept {
    try { static_cast<Updater*>(self)->run(); }
    catch (...) { return 1; }
    return 0;
}

void Updater::run() {
    for (;;) {
        if (WaitForSingleObject(wake_.get(), INFINITE) != WAIT_OBJECT_0) break;
        Action action;
        {
            std::lock_guard lock(mutex_);
            if (shutting_down_) break;
            action = std::exchange(pending_, Action::none);
            running_ = action != Action::none;
        }
        try {
            if (restart_pending_) publish(PR_UPDATE_UP_TO_DATE, "Update installed. Restart PeriRing to use it.", 100);
            else if (action == Action::install && release_.available) install_release();
            else if (action != Action::none) check_release(action == Action::install || action == Action::check_and_install);
        } catch (...) {
            publish(PR_UPDATE_ERROR, "The update could not be completed.");
        }
        if (!restart_pending_ && signaled(canceled_.get()))
            publish(release_.available ? PR_UPDATE_AVAILABLE : PR_UPDATE_IDLE, "Update canceled.");
        std::lock_guard lock(mutex_);
        running_ = false;
    }
}

void Updater::check_release(bool auto_install) {
    publish(PR_UPDATE_CHECKING, "Checking for updates");
    if (signaled(canceled_.get())) return;
    if (preview_) {
        publish(PR_UPDATE_UP_TO_DATE, "Preview mode uses the bundled version.");
        return;
    }
    const auto response = download(api_url, 1024 * 1024, canceled_.get(), true);
    if (signaled(canceled_.get())) return;
    if (response && response->status == 404) {
        release_ = {};
        publish(PR_UPDATE_UP_TO_DATE, "No stable release is published.");
        return;
    }
    if (!response || response->status != 200) {
        publish(PR_UPDATE_ERROR, "Could not reach the GitHub Releases API.");
        return;
    }
    auto release = parse_release(response->bytes, *parse_version(PR_VERSION_STRING), architecture);
    if (!release) {
        publish(PR_UPDATE_ERROR, "GitHub returned unrecognized release information.");
        return;
    }
    release_ = std::move(*release);
    if (!release_.available) {
        publish(PR_UPDATE_UP_TO_DATE, "PeriRing is up to date.");
    } else {
        publish(PR_UPDATE_AVAILABLE, "PeriRing " + release_.version + " is available.");
        if (auto_install && !signaled(canceled_.get())) install_release();
    }
}

void Updater::install_release() {
    if (signaled(canceled_.get())) return;
    const auto& asset = release_.asset;
    if (asset.url.empty() || data_.empty()) {
        publish(PR_UPDATE_ERROR, "A native update package is unavailable for this installation.");
        return;
    }
    auto hash = asset.sha256;
    if (hash.empty() && !release_.checksums.url.empty()) {
        const auto response = download(release_.checksums.url, 8192, canceled_.get(), false);
        if (response && response->status == 200 && response->bytes.size() == release_.checksums.size &&
            (release_.checksums.sha256.empty() || sha256(response->bytes) == release_.checksums.sha256))
            hash = read_release_digest(response->bytes, asset.name);
    }
    if (signaled(canceled_.get())) return;
    if (hash.empty()) {
        publish(PR_UPDATE_ERROR, "The release is missing a valid SHA-256 digest.");
        return;
    }
    publish(PR_UPDATE_DOWNLOADING, "Downloading the update");
    int reported = 0;
    auto response = download(asset.url, asset.size, canceled_.get(), false, [&](size_t received) {
        const int progress = static_cast<int>(received * 100ULL / asset.size);
        if (progress > reported) {
            reported = progress;
            publish(PR_UPDATE_DOWNLOADING, "Downloading the update", progress);
        }
    });
    if (signaled(canceled_.get())) return;
    if (!response || response->status != 200 || response->bytes.size() != asset.size) {
        publish(PR_UPDATE_ERROR, "The update download did not match the release size.");
        return;
    }
    publish(PR_UPDATE_VERIFYING, "Verifying SHA-256", 100);
    if (sha256(response->bytes) != hash) {
        publish(PR_UPDATE_ERROR, "The update failed SHA-256 verification.");
        return;
    }
    auto bytes = asset.name == "PeriRing.exe" ? std::optional(std::move(response->bytes)) :
                 extract_update_executable(response->bytes, canceled_.get());
    if (signaled(canceled_.get())) return;
    if (!bytes || !bytes->starts_with("MZ")) {
        publish(PR_UPDATE_ERROR, "The package does not contain a native PeriRing executable.");
        return;
    }
    const auto root = data_ / L"updates";
    const auto token = unique_token();
    const auto stage = root / (L"PeriRing-update-" + token);
    if (token.empty() || !plain_path(root, true)) {
        publish(PR_UPDATE_ERROR, "Could not create a safe staging directory.");
        return;
    }
    std::error_code error;
    std::filesystem::create_directories(root, error);
    if (error || !CreateDirectoryW(stage.c_str(), nullptr)) {
        publish(PR_UPDATE_ERROR, "Could not create the update staging directory.");
        return;
    }
    struct Cleanup {
        const Path& stage;
        const Path& root;
        ~Cleanup() { try { remove_update_stage(stage, root); } catch (...) { } }
    } cleanup{stage, root};
    Handle lease(CreateFileW((stage / L"active.lock").c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                             CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
    const auto candidate = stage / L"PeriRing.exe";
    const auto version = parse_version(release_.version);
    if (!lease || !version || !atomic_write(candidate, *bytes) || !health_check(candidate, *version, canceled_.get())) {
        if (!signaled(canceled_.get())) publish(PR_UPDATE_ERROR, "The staged update failed its startup health check.");
        return;
    }
    if (signaled(canceled_.get())) return;
    publish(PR_UPDATE_INSTALLING, "Installing the verified update", 100);
    if (!commit_update_executable(executable_path(), *bytes, canceled_.get())) {
        if (!signaled(canceled_.get())) publish(PR_UPDATE_ERROR, "Windows could not replace PeriRing.exe. Use the release package to update.");
        return;
    }
    restart_pending_ = true;
    release_.available = false;
    publish(PR_UPDATE_UP_TO_DATE, "Update installed. Restart PeriRing to use it.", 100);
}

} // namespace pr

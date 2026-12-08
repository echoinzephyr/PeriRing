#include "ui/ipc_server.h"

#include "i18n/i18n.h"
#include "storage/json_mini.h"

#include <bcrypt.h>
#include <sddl.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

namespace pr::ui {

namespace {

constexpr uint32_t kMaxFrameBytes = 4 * 1024 * 1024;

std::string RandomHex(size_t num_bytes) {
    std::vector<uint8_t> buf(num_bytes, 0);
    if (BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
        ULONGLONG t = GetTickCount64();
        DWORD pid = GetCurrentProcessId();
        for (size_t i = 0; i < num_bytes; ++i) {
            buf[i] = static_cast<uint8_t>((t >> ((i % 8) * 8)) ^ (pid >> ((i % 4) * 8)) ^ (i * 131));
        }
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(num_bytes * 2);
    for (uint8_t b : buf) {
        out.push_back(kHex[b >> 4]);
        out.push_back(kHex[b & 0x0F]);
    }
    return out;
}

bool CreateCurrentUserSecurityDescriptor(PSECURITY_DESCRIPTOR* out_sd) {
    *out_sd = nullptr;
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;

    DWORD is_app_container = 0;
    DWORD ac_len = sizeof(is_app_container);
    if (GetTokenInformation(token, TokenIsAppContainer, &is_app_container, sizeof(is_app_container), &ac_len) &&
        is_app_container != 0) {
        CloseHandle(token);
        return false; // Use default OS DACL so AppContainer package SID retains access.
    }

    DWORD needed = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
    if (needed == 0) { CloseHandle(token); return false; }
    std::vector<uint8_t> storage(needed);
    bool ok = GetTokenInformation(token, TokenUser, storage.data(), needed, &needed) != FALSE;
    CloseHandle(token);
    if (!ok) return false;

    auto* user = reinterpret_cast<TOKEN_USER*>(storage.data());
    LPWSTR sid_str = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sid_str) || !sid_str) return false;
    std::wstring sddl = L"D:(A;;GA;;;" + std::wstring(sid_str) + L")";
    LocalFree(sid_str);

    return ConvertStringSecurityDescriptorToSecurityDescriptorW(
               sddl.c_str(), SDDL_REVISION_1, out_sd, nullptr) != FALSE;
}

const char* TransportName(PrTransport t) {
    switch (t) {
        case PR_TRANSPORT_BLUETOOTH: return "bluetooth";
        case PR_TRANSPORT_USB_24G: return "usb_24g";
        case PR_TRANSPORT_USB_WIRED: return "usb_wired";
        case PR_TRANSPORT_NEARLINK: return "nearlink";
        case PR_TRANSPORT_CONTROLLER: return "controller";
        default: return "unknown";
    }
}

const char* IconCode(PrDeviceIcon ic) {
    switch (ic) {
        case PR_ICON_MOUSE: return "mouse";
        case PR_ICON_KEYBOARD: return "keyboard";
        case PR_ICON_HEADSET: return "headset";
        case PR_ICON_EARBUDS: return "earbuds";
        case PR_ICON_CONTROLLER: return "controller";
        case PR_ICON_STYLUS: return "stylus";
        case PR_ICON_SPEAKER: return "speaker";
        case PR_ICON_GENERIC: return "generic";
        default: return "auto";
    }
}

PrDeviceIcon ParseIconCode(std::string_view s) {
    if (s == "mouse") return PR_ICON_MOUSE;
    if (s == "keyboard") return PR_ICON_KEYBOARD;
    if (s == "headset") return PR_ICON_HEADSET;
    if (s == "earbuds") return PR_ICON_EARBUDS;
    if (s == "controller") return PR_ICON_CONTROLLER;
    if (s == "stylus") return PR_ICON_STYLUS;
    if (s == "speaker") return PR_ICON_SPEAKER;
    if (s == "generic") return PR_ICON_GENERIC;
    return PR_ICON_AUTO;
}

const char* TrayStyleCode(PrTrayStyle s) {
    switch (s) {
        case PR_TRAY_CONCENTRIC: return "Concentric";
        case PR_TRAY_DOT_RING: return "DotRing";
        default: return "Segmented";
    }
}

PrTrayStyle ParseTrayStyleCode(std::string_view s) {
    if (s == "Concentric") return PR_TRAY_CONCENTRIC;
    if (s == "DotRing") return PR_TRAY_DOT_RING;
    return PR_TRAY_SEGMENTED;
}

const char* ThemeCode(PrThemeMode m) {
    switch (m) {
        case PR_THEME_LIGHT: return "Light";
        case PR_THEME_DARK: return "Dark";
        default: return "System";
    }
}

PrThemeMode ParseThemeCode(std::string_view s) {
    if (s == "Light") return PR_THEME_LIGHT;
    if (s == "Dark") return PR_THEME_DARK;
    return PR_THEME_SYSTEM;
}

const char* UpdateStateCode(PrUpdateState s) {
    switch (s) {
        case PR_UPDATE_CHECKING: return "checking";
        case PR_UPDATE_UP_TO_DATE: return "up_to_date";
        case PR_UPDATE_AVAILABLE: return "available";
        case PR_UPDATE_DOWNLOADING: return "downloading";
        case PR_UPDATE_VERIFYING: return "verifying";
        case PR_UPDATE_INSTALLING: return "installing";
        case PR_UPDATE_ERROR: return "error";
        default: return "idle";
    }
}

json::Value DeviceToJson(const PrDevice& d) {
    return json::Value::Object{
        {"id", std::string(d.id)},
        {"name", std::string(d.name)},
        {"alias", std::string(d.alias)},
        {"source", std::string(d.source)},
        {"levelDescription", std::string(d.level_description)},
        {"note", std::string(d.note)},
        {"transport", std::string(TransportName(d.transport))},
        {"autoIcon", std::string(IconCode(d.auto_icon))},
        {"customIcon", std::string(IconCode(d.custom_icon))},
        {"battery", static_cast<int64_t>(d.battery)},
        {"gauge", static_cast<int64_t>(d.gauge)},
        {"vendorDisplay", static_cast<int64_t>(d.vendor_display)},
        {"secondaryBattery", static_cast<int64_t>(d.secondary_battery)},
        {"caseBattery", static_cast<int64_t>(d.case_battery)},
        {"connected", d.connected},
        {"receiverPresent", d.receiver_present},
        {"charging", d.charging},
        {"isCached", d.is_cached},
        {"isEstimated", d.is_estimated},
        {"hiddenFromTray", d.hidden_from_tray},
        {"pinnedToTaskbar", d.pinned_to_taskbar},
        {"supportsAlias", d.supports_alias},
        {"customLowThreshold", static_cast<int64_t>(d.custom_low_threshold)},
        {"updatedUnixMs", d.updated_unix_ms}
    };
}

json::Value PreferencesToJson(const PrPreferences& p) {
    return json::Value::Object{
        {"trayStyle", std::string(TrayStyleCode(p.tray_style))},
        {"concentricColorRings", p.concentric_color_rings},
        {"preferVendorDisplay", p.prefer_vendor_display},
        {"theme", std::string(ThemeCode(p.theme))},
        {"language", std::string(p.language)},
        {"lowBatteryAlerts", p.low_battery_alerts},
        {"lowBatteryThreshold", static_cast<int64_t>(p.low_battery_threshold)},
        {"fullChargeAlerts", p.full_charge_alerts},
        {"fullscreenDnd", p.fullscreen_dnd},
        {"autoStart", pr_core_get_autostart()},
        {"automaticUpdates", p.automatic_updates},
        {"debugMode", p.debug_mode},
        {"refreshSeconds", static_cast<int64_t>(p.refresh_seconds)},
        {"popupWidth", static_cast<int64_t>(p.popup_width)},
        {"popupHeight", static_cast<int64_t>(p.popup_height)}
    };
}

bool OverlappedIoWait(HANDLE pipe, OVERLAPPED& ov, bool immediate, HANDLE stop_event, DWORD& transferred) {
    if (immediate) return GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
    if (GetLastError() != ERROR_IO_PENDING) return false;
    HANDLE waits[2] = {ov.hEvent, stop_event};
    DWORD count = stop_event ? 2 : 1;
    DWORD r = WaitForMultipleObjects(count, waits, FALSE, INFINITE);
    if (r == WAIT_OBJECT_0) {
        return GetOverlappedResult(pipe, &ov, &transferred, FALSE) != FALSE;
    }
    CancelIoEx(pipe, &ov);
    GetOverlappedResult(pipe, &ov, &transferred, TRUE);
    return false;
}

bool ReadExact(HANDLE pipe, void* dst, size_t len, HANDLE stop_event) {
    auto* bytes = static_cast<uint8_t*>(dst);
    size_t got = 0;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return false;
    while (got < len) {
        ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD n = 0;
        BOOL imm = ReadFile(pipe, bytes + got, static_cast<DWORD>(len - got), &n, &ov);
        if (!OverlappedIoWait(pipe, ov, imm != FALSE, stop_event, n) || n == 0) {
            CloseHandle(ev);
            return false;
        }
        got += n;
    }
    CloseHandle(ev);
    return true;
}

bool WriteExact(HANDLE pipe, const void* src, size_t len, HANDLE stop_event) {
    const auto* bytes = static_cast<const uint8_t*>(src);
    size_t sent = 0;
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ev) return false;
    while (sent < len) {
        ResetEvent(ev);
        OVERLAPPED ov{};
        ov.hEvent = ev;
        DWORD n = 0;
        BOOL imm = WriteFile(pipe, bytes + sent, static_cast<DWORD>(len - sent), &n, &ov);
        if (!OverlappedIoWait(pipe, ov, imm != FALSE, stop_event, n) || n == 0) {
            CloseHandle(ev);
            return false;
        }
        sent += n;
    }
    CloseHandle(ev);
    return true;
}

std::wstring QuoteArg(const std::wstring& s) {
    std::wstring out = L"\"";
    for (wchar_t c : s) {
        if (c == L'"') out += L"\\\"";
        else out.push_back(c);
    }
    out.push_back(L'"');
    return out;
}

} // namespace

IpcServer::IpcServer(PrCore* core, bool preview_mode, IpcHostCallbacks callbacks)
    : core_(core), preview_mode_(preview_mode), callbacks_(std::move(callbacks)) {
    std::string suffix = RandomHex(8);
    wchar_t name_buf[128];
    std::swprintf(name_buf, 128, L"\\\\.\\pipe\\PeriRing.Ipc.%lu.%ls",
                  static_cast<unsigned long>(GetCurrentProcessId()),
                  i18n::Utf8ToWide(suffix).c_str());
    pipe_name_ = name_buf;
    auth_token_ = RandomHex(16);
}

IpcServer::~IpcServer() { Stop(); }

bool IpcServer::Start() {
    if (thread_) return true;
    stop_event_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_event_) return false;
    thread_ = CreateThread(nullptr, 0, ServerThreadProc, this, 0, nullptr);
    if (!thread_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
        return false;
    }
    return true;
}

void IpcServer::Stop() {
    SendShutdown();
    if (stop_event_) SetEvent(stop_event_);
    {
        std::lock_guard lock(pipe_mutex_);
        if (active_pipe_ != INVALID_HANDLE_VALUE) {
            CancelIoEx(active_pipe_, nullptr);
        }
    }
    if (thread_) {
        WaitForSingleObject(thread_, 3000);
        CloseHandle(thread_);
        thread_ = nullptr;
    }
    if (stop_event_) {
        CloseHandle(stop_event_);
        stop_event_ = nullptr;
    }
    {
        std::lock_guard lock(proc_mutex_);
        if (ui_process_) {
            CloseHandle(ui_process_);
            ui_process_ = nullptr;
        }
    }
}

DWORD WINAPI IpcServer::ServerThreadProc(void* ctx) noexcept {
    try { static_cast<IpcServer*>(ctx)->RunServer(); }
    catch (...) {}
    return 0;
}

void IpcServer::RunServer() {
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    SECURITY_ATTRIBUTES* sa_ptr = nullptr;
    if (CreateCurrentUserSecurityDescriptor(&sd) && sd) {
        sa.nLength = sizeof(sa);
        sa.lpSecurityDescriptor = sd;
        sa.bInheritHandle = FALSE;
        sa_ptr = &sa;
    }

    HANDLE connect_ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    while (stop_event_ && WaitForSingleObject(stop_event_, 0) != WAIT_OBJECT_0) {
        HANDLE pipe = CreateNamedPipeW(
            pipe_name_.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            1, 65536, 65536, 0, sa_ptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            if (WaitForSingleObject(stop_event_, 200) == WAIT_OBJECT_0) break;
            continue;
        }

        ResetEvent(connect_ev);
        OVERLAPPED ov{};
        ov.hEvent = connect_ev;
        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            } else if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {connect_ev, stop_event_};
                DWORD r = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (r == WAIT_OBJECT_0) {
                    DWORD dummy = 0;
                    connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                } else {
                    CancelIoEx(pipe, &ov);
                    CloseHandle(pipe);
                    break;
                }
            }
        }

        if (connected) {
            HandleClient(pipe);
            FlushFileBuffers(pipe);
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }

    if (connect_ev) CloseHandle(connect_ev);
    if (sd) LocalFree(sd);
}

bool IpcServer::ReadFrame(HANDLE pipe, std::string& out_json) {
    uint32_t len = 0;
    if (!ReadExact(pipe, &len, sizeof(len), stop_event_)) return false;
    if (len == 0 || len > kMaxFrameBytes) return false;
    out_json.resize(len);
    return ReadExact(pipe, out_json.data(), len, stop_event_);
}

bool IpcServer::WriteFrameLocked(HANDLE pipe, const std::string& json_payload) {
    if (pipe == INVALID_HANDLE_VALUE || json_payload.empty() || json_payload.size() > kMaxFrameBytes) return false;
    uint32_t len = static_cast<uint32_t>(json_payload.size());
    if (!WriteExact(pipe, &len, sizeof(len), stop_event_)) return false;
    return WriteExact(pipe, json_payload.data(), json_payload.size(), stop_event_);
}

void IpcServer::PushEvent(const std::string& json_payload) {
    std::lock_guard lock(pipe_mutex_);
    if (active_pipe_ != INVALID_HANDLE_VALUE && client_connected_.load(std::memory_order_acquire)) {
        WriteFrameLocked(active_pipe_, json_payload);
    }
}

void IpcServer::HandleClient(HANDLE pipe) {
    bool authed = false;
    bool should_close = false;
    std::string req;
    while (ReadFrame(pipe, req)) {
        bool was_authed = authed;
        std::string resp = HandleCommand(req, authed, should_close);
        if (!was_authed && authed) {
            {
                std::lock_guard lock(pipe_mutex_);
                active_pipe_ = pipe;
                client_connected_.store(true, std::memory_order_release);
            }
            ui_visible_.store(true, std::memory_order_release);
        }
        if (!resp.empty()) {
            std::lock_guard lock(pipe_mutex_);
            if (!WriteFrameLocked(pipe, resp)) break;
        }
        if (!was_authed && authed) {
            std::string nav_ev;
            {
                std::lock_guard lock(proc_mutex_);
                if (has_pending_nav_) {
                    has_pending_nav_ = false;
                    nav_ev = json::serialize(json::Value::Object{
                        {"type", "event"},
                        {"event", "navigate"},
                        {"page", pending_page_},
                        {"deviceId", pending_device_},
                        {"anchorX", static_cast<int64_t>(pending_anchor_.x)},
                        {"anchorY", static_cast<int64_t>(pending_anchor_.y)}
                    });
                }
            }
            if (!nav_ev.empty()) PushEvent(nav_ev);
        }
        if (!authed || should_close) break;
    }

    {
        std::lock_guard lock(pipe_mutex_);
        if (active_pipe_ == pipe) {
            active_pipe_ = INVALID_HANDLE_VALUE;
            client_connected_.store(false, std::memory_order_release);
        }
    }
    bool was_visible = ui_visible_.exchange(false, std::memory_order_acq_rel);
    if (was_visible) {
        last_hide_tick_.store(GetTickCount64(), std::memory_order_release);
        if (callbacks_.on_ui_hidden) callbacks_.on_ui_hidden();
    }
}

std::string IpcServer::BuildSnapshotPayload() const {
    PrPreferences prefs{};
    pr_core_get_preferences(core_, &prefs);

    size_t n_dev = pr_core_get_devices(core_, nullptr, 0);
    std::vector<PrDevice> devices(n_dev);
    if (n_dev > 0) pr_core_get_devices(core_, devices.data(), n_dev);
    json::Value::Array dev_arr;
    dev_arr.reserve(devices.size());
    for (const auto& d : devices) dev_arr.push_back(DeviceToJson(d));

    size_t n_prov = pr_core_get_providers(core_, nullptr, 0);
    std::vector<PrProviderInfo> providers(n_prov);
    if (n_prov > 0) pr_core_get_providers(core_, providers.data(), n_prov);
    json::Value::Array prov_arr;
    prov_arr.reserve(providers.size());
    for (const auto& p : providers) {
        prov_arr.push_back(json::Value::Object{
            {"name", std::string(p.name)},
            {"coverage", std::string(p.coverage)},
            {"verification", std::string(p.verification)},
            {"deviceCount", static_cast<int64_t>(p.device_count)},
            {"warning", std::string(p.warning)}
        });
    }

    size_t n_j = pr_core_get_journal_devices(core_, nullptr, 0);
    std::vector<PrJournalDevice> journal(n_j);
    if (n_j > 0) pr_core_get_journal_devices(core_, journal.data(), n_j);
    json::Value::Array j_arr;
    j_arr.reserve(journal.size());
    for (const auto& j : journal) {
        j_arr.push_back(json::Value::Object{
            {"id", std::string(j.id)},
            {"name", std::string(j.name)},
            {"alias", std::string(j.alias)},
            {"transport", std::string(TransportName(j.transport))},
            {"icon", std::string(IconCode(j.icon))},
            {"lastBattery", static_cast<int64_t>(j.last_battery)},
            {"lastSeenUnixMs", j.last_seen_unix_ms},
            {"sampleCount", static_cast<int64_t>(j.sample_count)}
        });
    }

    PrCatalogStats cs{};
    pr_core_get_catalog_stats(core_, &cs);
    PrUpdateInfo upd{};
    pr_core_get_update_info(core_, &upd);

    char err[256] = {};
    pr_core_get_last_error(core_, err, sizeof(err));
    char data_dir[512] = {};
    pr_core_get_data_dir(core_, data_dir, sizeof(data_dir));

    json::Value snap = json::Value::Object{
        {"version", std::string(pr_core_version())},
        {"preview", preview_mode_},
        {"refreshing", pr_core_is_refreshing(core_)},
        {"lastUpdatedUnixMs", pr_core_last_updated_unix_ms(core_)},
        {"lastError", std::string(err)},
        {"dataDir", std::string(data_dir)},
        {"preferences", PreferencesToJson(prefs)},
        {"devices", std::move(dev_arr)},
        {"providers", std::move(prov_arr)},
        {"journalDevices", std::move(j_arr)},
        {"catalogStats", json::Value::Object{
            {"brandCount", static_cast<int64_t>(cs.brand_count)},
            {"deviceEntryCount", static_cast<int64_t>(cs.device_entry_count)},
            {"oemPlatformCount", static_cast<int64_t>(cs.oem_platform_count)},
            {"customEntryCount", static_cast<int64_t>(cs.custom_entry_count)}
        }},
        {"updateInfo", json::Value::Object{
            {"state", std::string(UpdateStateCode(upd.state))},
            {"currentVersion", std::string(upd.current_version)},
            {"latestVersion", std::string(upd.latest_version)},
            {"releaseUrl", std::string(upd.release_url)},
            {"message", std::string(upd.message)},
            {"progressPercent", static_cast<int64_t>(upd.progress_percent)},
            {"hasUpdate", upd.has_update}
        }}
    };
    return json::serialize(snap);
}

std::string IpcServer::HandleCommand(const std::string& request_json, bool& authed, bool& should_close) {
    auto parsed = json::parse(request_json);
    if (!parsed || !std::holds_alternative<json::Value::Object>(parsed->data)) {
        should_close = true;
        return {};
    }
    const auto& req = *parsed;
    int64_t id = req["id"].integer(0);
    std::string_view cmd = req["cmd"].string();

    auto reply = [id](bool ok, json::Value data = nullptr) {
        return json::serialize(json::Value::Object{
            {"type", "response"},
            {"id", id},
            {"ok", ok},
            {"data", std::move(data)}
        });
    };

    if (!authed) {
        if (cmd == "auth" && req["token"].string() == auth_token_) {
            authed = true;
            auto snap = json::parse(BuildSnapshotPayload());
            return reply(true, snap ? std::move(*snap) : json::Value{nullptr});
        }
        should_close = true;
        return reply(false, "unauthorized");
    }

    if (cmd == "get_snapshot") {
        auto snap = json::parse(BuildSnapshotPayload());
        return reply(true, snap ? std::move(*snap) : json::Value{nullptr});
    }
    if (cmd == "get_history") {
        std::string dev_id(req["deviceId"].string());
        int32_t hours = static_cast<int32_t>(req["hours"].integer(168));
        size_t ns = pr_core_get_history(core_, dev_id.c_str(), hours, nullptr, 0);
        std::vector<PrSample> samples(ns);
        if (ns > 0) pr_core_get_history(core_, dev_id.c_str(), hours, samples.data(), ns);
        json::Value::Array s_arr;
        s_arr.reserve(samples.size());
        for (const auto& s : samples) {
            s_arr.push_back(json::Value::Object{
                {"timestampUnixMs", s.timestamp_unix_ms},
                {"battery", static_cast<int64_t>(s.battery)},
                {"vendorDisplay", static_cast<int64_t>(s.vendor_display)},
                {"charging", s.charging},
                {"gapBefore", s.gap_before}
            });
        }
        PrEnduranceStats es{};
        pr_core_get_endurance(core_, dev_id.c_str(), &es);
        return reply(true, json::Value::Object{
            {"samples", std::move(s_arr)},
            {"endurance", json::Value::Object{
                {"valid", es.valid},
                {"lastChargedUnixMs", es.last_charged_unix_ms},
                {"drainPctPerHour", es.drain_pct_per_hour},
                {"estimatedHoursLeft", es.estimated_hours_left}
            }}
        });
    }
    if (cmd == "get_link_candidates") {
        std::string dev_id(req["deviceId"].string());
        size_t nc = pr_core_get_link_candidates(core_, dev_id.c_str(), nullptr, 0);
        std::vector<PrLinkCandidate> cands(nc);
        if (nc > 0) pr_core_get_link_candidates(core_, dev_id.c_str(), cands.data(), nc);
        json::Value::Array arr;
        arr.reserve(cands.size());
        for (const auto& c : cands) {
            arr.push_back(json::Value::Object{
                {"id", std::string(c.id)},
                {"label", std::string(c.label)},
                {"transport", std::string(TransportName(c.transport))},
                {"isLinked", c.is_linked},
                {"isSuggested", c.is_suggested}
            });
        }
        return reply(true, std::move(arr));
    }
    if (cmd == "request_scan") {
        pr_core_request_scan(core_, req["forceNow"].boolean(true));
        return reply(true);
    }
    if (cmd == "save_preferences") {
        PrPreferences p{};
        pr_core_get_preferences(core_, &p);
        const auto& obj = req["preferences"];
        if (obj.object().contains("trayStyle")) p.tray_style = ParseTrayStyleCode(obj["trayStyle"].string());
        if (obj.object().contains("concentricColorRings")) p.concentric_color_rings = obj["concentricColorRings"].boolean(p.concentric_color_rings);
        if (obj.object().contains("preferVendorDisplay")) p.prefer_vendor_display = obj["preferVendorDisplay"].boolean(p.prefer_vendor_display);
        if (obj.object().contains("theme")) p.theme = ParseThemeCode(obj["theme"].string());
        if (obj.object().contains("language")) {
            std::string lang(obj["language"].string());
            std::strncpy(p.language, lang.c_str(), sizeof(p.language) - 1);
            p.language[sizeof(p.language) - 1] = '\0';
        }
        if (obj.object().contains("lowBatteryAlerts")) p.low_battery_alerts = obj["lowBatteryAlerts"].boolean(p.low_battery_alerts);
        if (obj.object().contains("lowBatteryThreshold")) p.low_battery_threshold = static_cast<int32_t>(obj["lowBatteryThreshold"].integer(p.low_battery_threshold));
        if (obj.object().contains("fullChargeAlerts")) p.full_charge_alerts = obj["fullChargeAlerts"].boolean(p.full_charge_alerts);
        if (obj.object().contains("fullscreenDnd")) p.fullscreen_dnd = obj["fullscreenDnd"].boolean(p.fullscreen_dnd);
        if (obj.object().contains("automaticUpdates")) p.automatic_updates = obj["automaticUpdates"].boolean(p.automatic_updates);
        if (obj.object().contains("debugMode")) p.debug_mode = obj["debugMode"].boolean(p.debug_mode);
        if (obj.object().contains("refreshSeconds")) p.refresh_seconds = static_cast<int32_t>(obj["refreshSeconds"].integer(p.refresh_seconds));
        if (obj.object().contains("popupWidth")) p.popup_width = static_cast<int32_t>(obj["popupWidth"].integer(p.popup_width));
        if (obj.object().contains("popupHeight")) p.popup_height = static_cast<int32_t>(obj["popupHeight"].integer(p.popup_height));
        bool ok = pr_core_save_preferences(core_, &p);
        if (ok) {
            i18n::SetCurrentLanguage(i18n::ResolveLanguage(p.language));
            if (callbacks_.on_state_changed) callbacks_.on_state_changed();
        }
        return reply(ok);
    }
    if (cmd == "set_alias") {
        std::string dev_id(req["deviceId"].string());
        std::string alias(req["alias"].string());
        bool ok = pr_core_set_device_alias(core_, dev_id.c_str(), alias.c_str());
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "set_icon") {
        std::string dev_id(req["deviceId"].string());
        PrDeviceIcon icon = ParseIconCode(req["icon"].string());
        bool ok = pr_core_set_device_icon(core_, dev_id.c_str(), icon);
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "set_hidden") {
        std::string dev_id(req["deviceId"].string());
        bool hidden = req["hidden"].boolean(false);
        bool ok = pr_core_set_device_hidden(core_, dev_id.c_str(), hidden);
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "set_pinned") {
        std::string dev_id(req["deviceId"].string());
        bool pinned = req["pinned"].boolean(false);
        bool ok = pr_core_set_device_pinned(core_, dev_id.c_str(), pinned);
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "set_threshold") {
        std::string dev_id(req["deviceId"].string());
        int32_t threshold = static_cast<int32_t>(req["threshold"].integer(0));
        bool ok = pr_core_set_device_threshold(core_, dev_id.c_str(), threshold);
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "reorder_devices") {
        std::vector<std::string> owned;
        std::vector<const char*> ptrs;
        for (const auto& item : req["ids"].array()) {
            owned.emplace_back(item.string());
        }
        ptrs.reserve(owned.size());
        for (const auto& s : owned) ptrs.push_back(s.c_str());
        bool ok = pr_core_reorder_devices(core_, ptrs.data(), ptrs.size());
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "link_device") {
        std::string sec(req["secondaryId"].string());
        std::string pri(req["primaryId"].string());
        bool ok = pr_core_link_device(core_, sec.c_str(), pri.c_str());
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "unlink_device") {
        std::string sec(req["secondaryId"].string());
        bool ok = pr_core_unlink_device(core_, sec.c_str());
        if (ok && callbacks_.on_state_changed) callbacks_.on_state_changed();
        return reply(ok);
    }
    if (cmd == "set_autostart") {
        bool enabled = req["enabled"].boolean(false);
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        bool ok = pr_core_set_autostart(enabled, i18n::WideToUtf8(exe).c_str());
        return reply(ok);
    }
    if (cmd == "test_notification") {
        if (callbacks_.on_test_notification) callbacks_.on_test_notification();
        return reply(true);
    }
    if (cmd == "export_diagnostics") {
        char path[512] = {};
        bool ok = pr_core_export_diagnostics(core_, path, sizeof(path));
        return reply(ok, ok ? json::Value(std::string(path)) : json::Value{nullptr});
    }
    if (cmd == "cleanup_diagnostics") {
        pr_core_cleanup_diagnostics(core_);
        return reply(true);
    }
    if (cmd == "check_updates") {
        pr_core_check_updates_async(core_, req["autoInstall"].boolean(false));
        return reply(true);
    }
    if (cmd == "install_update") {
        pr_core_install_update_async(core_);
        return reply(true);
    }
    if (cmd == "cancel_update") {
        pr_core_cancel_update(core_);
        return reply(true);
    }
    if (cmd == "notify_hidden") {
        ui_visible_.store(false, std::memory_order_release);
        last_hide_tick_.store(GetTickCount64(), std::memory_order_release);
        if (callbacks_.on_ui_hidden) callbacks_.on_ui_hidden();
        return reply(true);
    }
    if (cmd == "quit_app") {
        should_close = true;
        if (callbacks_.on_quit_app) callbacks_.on_quit_app();
        return reply(true);
    }

    return reply(false, "unknown_command");
}

void IpcServer::NotifySnapshotChanged() {
    if (!client_connected_.load(std::memory_order_acquire)) return;
    auto snap = json::parse(BuildSnapshotPayload());
    if (!snap) return;
    std::string payload = json::serialize(json::Value::Object{
        {"type", "event"},
        {"event", "snapshot_changed"},
        {"snapshot", std::move(*snap)}
    });
    PushEvent(payload);
}

void IpcServer::SendShutdown() {
    if (!client_connected_.load(std::memory_order_acquire)) return;
    PushEvent(json::serialize(json::Value::Object{
        {"type", "event"},
        {"event", "shutdown"}
    }));
}

std::wstring IpcServer::FindUiExecutable() const {
    wchar_t exe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::filesystem::path dir = std::filesystem::path(exe).parent_path();

    const std::array<std::filesystem::path, 7> candidates = {
        dir / L"PeriRingUI.exe",
        dir / L"ui" / L"PeriRingUI.exe",
        dir / L"BatteryDisplay.exe",
        dir / L"ui" / L"BatteryDisplay.exe",
        dir / L".." / L".." / L"dist-winui" / L"BatteryDisplay.exe",
        dir / L".." / L".." / L"bin" / L"x64" / L"Release" / L"net10.0-windows10.0.19041.0" / L"win-x64" / L"PeriRingUI.exe",
        dir / L".." / L".." / L"bin" / L"x64" / L"Release" / L"net10.0-windows10.0.19041.0" / L"win-x64" / L"BatteryDisplay.exe"
    };
    for (const auto& c : candidates) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(c, ec)) {
            return std::filesystem::weakly_canonical(c, ec).wstring();
        }
    }
    return {};
}

bool IpcServer::SpawnUiProcess(const std::string& page, const std::string& device_id, POINT anchor) {
    std::wstring ui_exe = FindUiExecutable();
    if (ui_exe.empty()) return false;

    std::wstring cmd = QuoteArg(ui_exe) +
                       L" --ipc-pipe " + QuoteArg(pipe_name_) +
                       L" --ipc-token " + QuoteArg(i18n::Utf8ToWide(auth_token_)) +
                       L" --page " + QuoteArg(i18n::Utf8ToWide(page.empty() ? "devices" : page));
    if (!device_id.empty()) {
        cmd += L" --device " + QuoteArg(i18n::Utf8ToWide(device_id));
    }
    wchar_t anchor_buf[64];
    std::swprintf(anchor_buf, 64, L" --anchor %ld,%ld", anchor.x, anchor.y);
    cmd += anchor_buf;
    if (preview_mode_) {
        cmd += L" --ui-preview";
    }

    std::wstring work_dir = std::filesystem::path(ui_exe).parent_path().wstring();
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');

    if (!CreateProcessW(ui_exe.c_str(), cmd_mut.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, work_dir.c_str(), &si, &pi)) {
        return false;
    }
    AllowSetForegroundWindow(pi.dwProcessId);
    CloseHandle(pi.hThread);
    {
        std::lock_guard lock(proc_mutex_);
        if (ui_process_) CloseHandle(ui_process_);
        ui_process_ = pi.hProcess;
        last_launch_tick_ = GetTickCount64();
        has_pending_nav_ = false;
    }
    return true;
}

bool IpcServer::ShowOrToggleUi(const std::string& page,
                               const std::string& device_id,
                               POINT anchor_screen,
                               bool is_toggle) {
    if (is_toggle) {
        if (ui_visible_.load(std::memory_order_acquire)) {
            PushEvent(json::serialize(json::Value::Object{
                {"type", "event"},
                {"event", "hide"}
            }));
            return true;
        }
        ULONGLONG hidden_at = last_hide_tick_.load(std::memory_order_acquire);
        if (hidden_at != 0 && (GetTickCount64() - hidden_at) < 300) {
            return true;
        }
    }

    if (client_connected_.load(std::memory_order_acquire)) {
        ui_visible_.store(true, std::memory_order_release);
        PushEvent(json::serialize(json::Value::Object{
            {"type", "event"},
            {"event", "navigate"},
            {"page", page.empty() ? "devices" : page},
            {"deviceId", device_id},
            {"anchorX", static_cast<int64_t>(anchor_screen.x)},
            {"anchorY", static_cast<int64_t>(anchor_screen.y)}
        }));
        return true;
    }

    {
        std::lock_guard lock(proc_mutex_);
        if (ui_process_) {
            DWORD exit_code = 0;
            if (GetExitCodeProcess(ui_process_, &exit_code) && exit_code == STILL_ACTIVE) {
                if ((GetTickCount64() - last_launch_tick_) < 4000) {
                    has_pending_nav_ = true;
                    pending_page_ = page.empty() ? "devices" : page;
                    pending_device_ = device_id;
                    pending_anchor_ = anchor_screen;
                    return true;
                }
            } else {
                CloseHandle(ui_process_);
                ui_process_ = nullptr;
            }
        }
    }

    return SpawnUiProcess(page, device_id, anchor_screen);
}

} // namespace pr::ui

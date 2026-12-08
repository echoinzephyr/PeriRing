#include "periring_core.h"

#include "alert_engine.h"
#include "debug_service.h"
#include "updater.h"
#include "win32_support.h"
#include "protocols/bluetooth_provider.h"
#include "protocols/controller_provider.h"
#include "protocols/flydigi_provider.h"
#include "protocols/protocol_registry.h"
#include "protocols/standard_battery_provider.h"
#include "storage/battery_cache.h"
#include "storage/battery_journal.h"
#include "storage/cache_maintenance.h"
#include "storage/preferences_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <mutex>
#include <tuple>

namespace {

using namespace pr;
constexpr ULONGLONG hotplug_delay = 1500;
constexpr ULONGLONG update_interval = 6 * hour_ms;
constexpr ULONGLONG never = UINT64_MAX;
constexpr wchar_t run_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t run_value[] = L"PeriRing";

class CallbackMutex {
public:
    CallbackMutex() { InitializeCriticalSection(&lock_); }
    ~CallbackMutex() { DeleteCriticalSection(&lock_); }
    void lock() { EnterCriticalSection(&lock_); }
    void unlock() { LeaveCriticalSection(&lock_); }
private:
    CRITICAL_SECTION lock_{};
};

struct Callbacks {
    CallbackMutex mutex;
    PrSnapshotCallback snapshot{};
    PrAlertCallback alert{};
    std::atomic<bool> has_alert{};
    PrUpdateCallback update{};
    std::atomic<bool> has_update{};
    void* user{};

    void on_snapshot() {
        std::lock_guard lock(mutex);
        if (snapshot) snapshot(user);
    }
    void on_alert(const PrAlertEvent& event) {
        std::lock_guard lock(mutex);
        if (alert) alert(&event, user);
    }
    void on_update(const PrUpdateInfo& info) {
        std::lock_guard lock(mutex);
        if (update) update(&info, user);
    }
};

struct FileStamp {
    bool exists{};
    uint64_t size{};
    uint64_t mtime{};
    bool operator==(const FileStamp&) const = default;
};

FileStamp file_stamp(const Path& path) {
    if (path.empty()) return {};
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data) ||
        (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    ULARGE_INTEGER sz{{data.nFileSizeLow, data.nFileSizeHigh}};
    ULARGE_INTEGER mt{{data.ftLastWriteTime.dwLowDateTime, data.ftLastWriteTime.dwHighDateTime}};
    return {true, sz.QuadPart, mt.QuadPart};
}

struct ProviderResult {
    IBatteryProvider* provider{};
    HANDLE stop{};
    std::vector<RawDevice> devices;
    PrProviderInfo info{};
};

void run_provider(ProviderResult& result) noexcept {
    try {
        result.info = result.provider->info();
        result.devices = result.provider->scan(result.stop);
        result.info.device_count = static_cast<int32_t>(result.devices.size());
    } catch (...) {
        copy_text(result.info.warning, "The provider could not complete its scan.");
    }
}

void CALLBACK scan_provider_work(PTP_CALLBACK_INSTANCE, void* context, PTP_WORK) noexcept {
    run_provider(*static_cast<ProviderResult*>(context));
}

std::vector<PrDevice> deduplicate(std::vector<PrDevice> readings) {
    const auto rank = [](const PrDevice& d) {
        return std::tuple(d.connected, !d.is_cached, valid_level(d.battery), valid_level(d.gauge), d.charging);
    };
    std::map<std::string, PrDevice, std::less<>> unique;
    for (const auto& d : readings) {
        if (!d.id[0]) continue;
        auto [it, inserted] = unique.try_emplace(d.id, d);
        if (!inserted && rank(d) > rank(it->second)) it->second = d;
    }
    const auto lower_name = [](const char* s) {
        std::string out(s ? s : "");
        for (char& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        return out;
    };
    std::set<std::string, std::less<>> bt_with_battery;
    for (const auto& [id, d] : unique) {
        if (d.transport == PR_TRANSPORT_BLUETOOTH &&
            (valid_level(d.battery) || valid_level(d.gauge) || d.charging)) {
            auto key = lower_name(d.name);
            if (!key.empty()) bt_with_battery.insert(std::move(key));
        }
    }
    readings.clear();
    for (const auto& [id, d] : unique) {
        if (d.transport == PR_TRANSPORT_BLUETOOTH &&
            !valid_level(d.battery) && !valid_level(d.gauge) && !d.charging &&
            bt_with_battery.contains(lower_name(d.name))) {
            continue;
        }
        readings.push_back(d);
    }
    return readings;
}

json::Value inventory_json(std::span<const HidDescriptor> descriptors, const Catalog& catalog) {
    json::Value::Array result;
    for (const auto& d : descriptors) {
        json::Value::Array matches;
        for (const auto* protocol : get_all_hid_protocols()) {
            const CatalogHidAdapter adapter(catalog, *protocol);
            if (adapter.matches(d)) matches.emplace_back(adapter.name());
        }
        const auto* identity = catalog.find(d, "identify");
        result.emplace_back(json::Value::Object{
            {"Key", device_key(narrow(d.path))}, {"NameKey", device_key(d.name)},
            {"Vendor", d.vendor}, {"Product", d.product}, {"UsagePage", d.usage_page}, {"Usage", d.usage},
            {"InputLength", d.input_length}, {"OutputLength", d.output_length}, {"FeatureLength", d.feature_length},
            {"CatalogIdentity", identity && !identity->custom && identity->matches_collection(d)
                                ? identity->name : std::string{}},
            {"Adapters", std::move(matches)}
        });
    }
    return result;
}

template<typename T>
size_t query_array(const std::vector<T>& source, T* output, size_t capacity) {
    if (output && capacity) std::copy_n(source.begin(), std::min(capacity, source.size()), output);
    return source.size();
}

template<typename F>
bool guarded(F&& function) noexcept {
    try { return function(); }
    catch (...) { return false; }
}

} // namespace

struct PrCore {
    PrCore(Path app, Path data, bool is_preview)
        : app_dir(std::move(app)), data_dir(std::move(data)), preview(is_preview), debug(data_dir),
          updater(data_dir, preview, [this](const PrUpdateInfo& info) { callbacks.on_update(info); }) {}

    ~PrCore() {
        if (stop) SetEvent(stop.get());
        updater.shutdown();
        if (thread) WaitForSingleObject(thread.get(), INFINITE);
    }

    static DWORD WINAPI worker(void* context) noexcept;
    bool start();
    void run();
    void scan();
    void seed_preview();
    json::Value diagnostic_report() const;
    std::vector<PrJournalDevice> journal_devices(int64_t now) const;
    std::vector<PrLinkCandidate> link_candidates(std::string_view id, int64_t now) const;

    template<typename Change>
    bool edit_preferences(Change change) {
        return guarded([&] {
            {
                std::lock_guard lock(state);
                auto updated = prefs;
                if (!change(updated)) return false;
                auto presented = updated.present(raw_devices);
                if (!preview && !updated.save(data_dir / L"settings.json")) return false;
                prefs = std::move(updated);
                devices = std::move(presented);
                pause_until = 0;
                SetEvent(wake.get());
            }
            callbacks.on_snapshot();
            return true;
        });
    }

    const Path app_dir;
    const Path data_dir;
    Catalog cached_catalog;
    FileStamp app_catalog_stamp{};
    FileStamp custom_catalog_stamp{};
    bool catalog_loaded{};
    PrCatalogStats catalog_stats{};

    const Catalog& ensure_catalog() {
        const auto app_stamp = file_stamp(app_dir / L"data" / L"devices.json");
        const auto custom_stamp = file_stamp(data_dir / L"custom-devices.json");
        if (!catalog_loaded || app_stamp != app_catalog_stamp || custom_stamp != custom_catalog_stamp) {
            cached_catalog = Catalog::load(app_dir, data_dir);
            app_catalog_stamp = app_stamp;
            custom_catalog_stamp = custom_stamp;
            catalog_loaded = true;
        }
        return cached_catalog;
    }
    const bool preview;
    mutable Mutex state;
    Mutex debug_lock;
    Callbacks callbacks;
    PreferencesStore prefs;
    BatteryCache cache;
    BatteryJournal journal;
    AlertEngine alerts;
    DebugService debug;
    Updater updater;
    std::vector<PrDevice> raw_devices;
    std::vector<PrDevice> devices;
    std::vector<PrProviderInfo> providers;
    json::Value inventory;
    int64_t last_updated{};
    std::string last_error;
    bool session_locked{};
    bool scanning{};
    bool dnd_paused{};
    bool force_requested{};
    ULONGLONG last_poll{};
    ULONGLONG request_due{never};
    ULONGLONG hotplug_due{never};
    ULONGLONG pause_until{};
    ULONGLONG next_update_check{};
    uint64_t continuity_epoch{};
    Handle stop;
    Handle wake;
    Handle thread;
};

bool PrCore::start() {
    if (data_dir.empty()) return false;
    const auto& catalog = ensure_catalog();
    catalog_stats = catalog.stats();
    stop.reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    wake.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!stop || !wake) return false;
    if (preview) seed_preview();
    else {
        const auto now = now_ms();
        prefs = PreferencesStore::load(data_dir / L"settings.json");
        cache = BatteryCache::load(data_dir / L"battery-cache.json");
        journal = BatteryJournal::load(data_dir / L"battery-history.json", now);
        maintain_cache(data_dir, now);
        request_due = GetTickCount64();
        providers = {BluetoothProvider().info(), UsbProvider(catalog).info(), ControllerProvider().info(),
                     FlydigiProvider().info(), StandardBatteryProvider().info()};
    }
    if (!updater.start()) return false;
    thread.reset(CreateThread(nullptr, 0, worker, this, 0, nullptr));
    return static_cast<bool>(thread);
}

DWORD WINAPI PrCore::worker(void* context) noexcept {
    try { static_cast<PrCore*>(context)->run(); }
    catch (...) { return 1; }
    return 0;
}

void PrCore::run() {
    const HANDLE events[]{stop.get(), wake.get()};
    while (!signaled(stop.get())) {
        DWORD timeout = INFINITE;
        bool should_scan = false;
        {
            std::lock_guard lock(state);
            if (!session_locked) {
                const auto now = GetTickCount64();
                const auto interval = static_cast<ULONGLONG>(prefs.values.refresh_seconds) * 1000;
                const bool forced = force_requested && request_due <= now;
                const auto due = forced ? now : std::max(pause_until,
                    std::min({last_poll ? last_poll + interval : now, request_due, hotplug_due}));
                if (due > now) {
                    timeout = static_cast<DWORD>(due - now);
                } else if (!forced && !preview && prefs.values.fullscreen_dnd && is_fullscreen_busy()) {
                    journal.break_continuity();
                    dnd_paused = true;
                    pause_until = now + interval;
                    timeout = static_cast<DWORD>(interval);
                } else {
                    should_scan = true;
                    scanning = true;
                    dnd_paused = false;
                    pause_until = 0;
                    if (request_due <= now) {
                        request_due = never;
                        force_requested = false;
                    }
                    if (hotplug_due <= now) hotplug_due = never;
                }
            }
        }
        if (should_scan) {
            try { scan(); }
            catch (...) {
                std::lock_guard lock(state);
                last_error = "The scan could not be completed.";
            }
            {
                std::lock_guard lock(state);
                last_poll = GetTickCount64();
                scanning = false;
            }
            if (!signaled(stop.get())) callbacks.on_snapshot();
        } else {
            const auto status = WaitForMultipleObjects(2, events, FALSE, timeout);
            if (status == WAIT_OBJECT_0 || status == WAIT_FAILED) break;
        }
    }
}

void PrCore::scan() {
    const auto& catalog = ensure_catalog();
    if (preview) {
        std::lock_guard lock(state);
        catalog_stats = catalog.stats();
        last_updated = now_ms();
        for (auto& device : raw_devices) if (device.connected) device.updated_unix_ms = last_updated;
        devices = prefs.present(raw_devices);
        return;
    }
    uint64_t epoch;
    {
        std::lock_guard lock(state);
        epoch = continuity_epoch;
    }
    BluetoothProvider bluetooth;
    UsbProvider hid(catalog);
    ControllerProvider controller;
    FlydigiProvider flydigi;
    StandardBatteryProvider battery;
    std::array<IBatteryProvider*, 5> sources{&bluetooth, &hid, &controller, &flydigi, &battery};
    std::array<ProviderResult, sources.size()> batches{};
    std::array<PTP_WORK, sources.size() - 1> works{};
    for (size_t i = 0; i < sources.size(); ++i) {
        batches[i].provider = sources[i];
        batches[i].stop = stop.get();
        if (i < works.size()) {
            works[i] = CreateThreadpoolWork(scan_provider_work, &batches[i], nullptr);
            if (works[i]) SubmitThreadpoolWork(works[i]);
        }
        if (i == works.size() || !works[i]) run_provider(batches[i]);
    }
    for (PTP_WORK work : works) {
        if (work) {
            WaitForThreadpoolWorkCallbacks(work, FALSE);
            CloseThreadpoolWork(work);
        }
    }
    if (signaled(stop.get())) return;

    std::vector<RawDevice> readings;
    std::vector<PrProviderInfo> statuses;
    std::string error;
    for (auto& batch : batches) {
        if (batch.info.warning[0] && error.empty()) error = std::string(batch.info.name) + ": " + batch.info.warning;
        statuses.push_back(batch.info);
        for (auto& reading : batch.devices) readings.push_back(std::move(reading));
    }
    const auto updated = now_ms();
    auto interfaces = inventory_json(hid.inventory(), catalog);
    std::vector<PrAlertEvent> notifications;
    bool debug_enabled{};
    bool inventory_changed{};
    bool check_updates{};
    {
        std::lock_guard lock(state);
        if (session_locked || epoch != continuity_epoch) return;
        auto fresh = deduplicate(cache.apply(readings, updated));
        const bool busy = prefs.values.fullscreen_dnd && is_fullscreen_busy();
        if (busy) journal.break_continuity();
        else journal.observe(fresh, updated);
        auto presented = prefs.present(fresh);
        raw_devices = std::move(fresh);
        devices = std::move(presented);
        providers = std::move(statuses);
        catalog_stats = catalog.stats();
        last_updated = updated;
        last_error = std::move(error);
        debug_enabled = prefs.values.debug_mode;
        check_updates = !busy && prefs.values.automatic_updates && GetTickCount64() >= next_update_check &&
                        callbacks.has_update.load(std::memory_order_relaxed);
        inventory_changed = inventory.data != interfaces.data;
        inventory = interfaces;
        if (!cache.save(data_dir / L"battery-cache.json") && last_error.empty())
            last_error = "Could not save battery-cache.json.";
        if (!journal.save(data_dir / L"battery-history.json") && last_error.empty())
            last_error = "Could not save battery-history.json.";
        if (callbacks.has_alert.load(std::memory_order_relaxed))
            notifications = alerts.observe(devices, prefs.values, busy);
    }
    if (check_updates && !signaled(stop.get()) && updater.check(true)) next_update_check = GetTickCount64() + update_interval;
    if (debug_enabled) {
        std::lock_guard lock(debug_lock);
        for (const auto& batch : batches)
            debug.log(updated, batch.info.name, "scan-complete", json::Value::Object{
                {"Count", batch.info.device_count}, {"HasWarning", batch.info.warning[0] != '\0'}
            });
        if (inventory_changed) debug.log(updated, "HID", "inventory-changed", interfaces);
    }
    for (const auto& event : notifications) {
        if (signaled(stop.get())) break;
        callbacks.on_alert(event);
    }
}

void PrCore::seed_preview() {
    const auto now = now_ms();
    auto add = [&](std::string_view id, std::string_view name, std::string_view source, PrDeviceIcon icon,
                   PrTransport transport, int battery) -> PrDevice& {
        auto device = make_device(id, name, source, transport);
        device.auto_icon = icon;
        device.battery = device.gauge = battery;
        device.connected = battery >= 0;
        device.updated_unix_ms = device.connected ? now : 0;
        raw_devices.push_back(device);
        prefs.order.emplace_back(id);
        return raw_devices.back();
    };
    auto& mouse = add("demo:mouse-ax5", "MCHOSE AX5 V2", "MCHOSE 2.4G", PR_ICON_MOUSE, PR_TRANSPORT_USB_24G, 78);
    mouse.vendor_display = 80;
    mouse.receiver_present = true;
    prefs.pinned.insert(mouse.id);
    auto& headset = add("demo:headset-v9", "MCHOSE V9 Turbo+", "2.4G receiver", PR_ICON_HEADSET, PR_TRANSPORT_USB_24G, 16);
    headset.receiver_present = true;
    prefs.pinned.insert(headset.id);
    auto& keyboard = add("demo:kbd-g87", "MCHOSE G87", "NearLink", PR_ICON_KEYBOARD, PR_TRANSPORT_NEARLINK, 92);
    keyboard.charging = true;
    keyboard.receiver_present = true;
    auto& airpods = add("demo:airpods-pro", "AirPods Pro", "Bluetooth LE", PR_ICON_EARBUDS, PR_TRANSPORT_BLUETOOTH, 64);
    airpods.secondary_battery = 68;
    airpods.case_battery = 85;
    auto& controller = add("demo:pad-ds", "Sony DualSense", "Sony HID", PR_ICON_CONTROLLER, PR_TRANSPORT_BLUETOOTH, -1);
    copy_text(controller.note, "Disconnected");
    devices = prefs.present(raw_devices);
    providers = {
        pr::provider_info("Bluetooth", "Windows Bluetooth and BLE battery data", "Preview readings"),
        pr::provider_info("HID peripherals", "2.4G, NearLink and Sony controllers", "Preview readings")
    };
    providers[0].device_count = 1;
    providers[1].device_count = 4;
    constexpr int steps = 7 * 24 * 4;
    constexpr int samples_per_cycle = 48;
    auto samples = raw_devices;
    for (int step = steps; step >= 0; --step) {
        for (size_t i = 0; i < samples.size(); ++i) {
            const auto& device = raw_devices[i];
            auto& sample = samples[i];
            if (!device.connected && i != 4) continue;
            const int phase = (steps - step + static_cast<int>(i) * 8) % samples_per_cycle;
            sample.charging = phase < 5;
            sample.battery = sample.charging ? 60 + phase * 10 : 100 - (phase - 4) * (i == 1 ? 2 : 1);
            sample.vendor_display = i == 0 ? (sample.battery + 5) / 10 * 10 : -1;
            if (step < 24 && i < 4) {
                sample.charging = device.charging;
                sample.battery = std::clamp(device.battery + (device.charging ? -step : step) / 2, 0, 100);
                sample.vendor_display = i == 0 ? (sample.battery + 5) / 10 * 10 : -1;
            }
            if (i == 4) sample.connected = step > 4;
        }
        if (step % 97 == 0 && step > 24) journal.break_continuity();
        journal.observe(samples, now - step * (hour_ms / 4));
    }
    last_updated = now;
    last_poll = GetTickCount64();
    inventory = json::Value::Array{};
}

std::vector<PrJournalDevice> PrCore::journal_devices(int64_t now) const {
    std::vector<PrJournalDevice> result;
    std::set<std::string, std::less<>> seen;
    const auto entries = journal.devices(now);
    for (auto item : entries) {
        const auto id = prefs.canonical(item.id);
        if (!seen.insert(id).second) continue;
        const auto primary = std::find_if(entries.begin(), entries.end(), [&id](const auto& entry) { return id == entry.id; });
        if (primary != entries.end()) copy_text(item.name, primary->name);
        if (const auto it = prefs.aliases.find(id); it != prefs.aliases.end()) copy_text(item.alias, it->second);
        if (const auto it = prefs.icons.find(id); it != prefs.icons.end()) item.icon = it->second;
        if (!prefs.links.empty()) {
            const auto ids = prefs.linked_ids(id);
            if (ids.size() > 1) item.sample_count = static_cast<int32_t>(journal.history(ids, now).size());
        }
        copy_text(item.id, id);
        result.push_back(item);
    }
    return result;
}

std::vector<PrLinkCandidate> PrCore::link_candidates(std::string_view id, int64_t now) const {
    auto available = raw_devices;
    for (const auto& item : journal.devices(now)) {
        if (std::none_of(available.begin(), available.end(), [&](const PrDevice& d) { return std::string_view(item.id) == d.id; }))
            available.push_back(make_device(item.id, item.name, "", item.transport));
    }
    for (auto& item : available)
        if (const auto it = prefs.aliases.find(item.id); it != prefs.aliases.end()) copy_text(item.alias, it->second);
    return prefs.candidates(id, available);
}

json::Value PrCore::diagnostic_report() const {
    std::lock_guard lock(state);
    json::Value::Array device_rows, provider_rows;
    for (const auto& device : devices) {
        device_rows.emplace_back(json::Value::Object{
            {"Key", device_key(device.id)}, {"NameKey", device_key(device.name)}, {"Source", device.source},
            {"Transport", static_cast<int>(device.transport)}, {"Connected", device.connected}, {"Battery", device.battery},
            {"Gauge", device.gauge}, {"SecondaryBattery", device.secondary_battery}, {"CaseBattery", device.case_battery},
            {"IsCached", device.is_cached}, {"Charging", device.charging}
        });
    }
    for (const auto& provider : providers) {
        provider_rows.emplace_back(json::Value::Object{
            {"Name", provider.name}, {"Count", provider.device_count}, {"Warning", provider.warning}
        });
    }
    return json::Value::Object{
        {"Version", PR_VERSION_STRING}, {"TimestampUnixMs", now_ms()}, {"LastScanUnixMs", last_updated},
        {"Devices", std::move(device_rows)}, {"Providers", std::move(provider_rows)}, {"Interfaces", inventory},
        {"Preview", preview}, {"LastError", last_error}
    };
}

extern "C" {

PrCore* pr_core_create(const char* app_dir_utf8, bool preview_mode) {
    try {
        Path app_dir = executable_path().parent_path();
        if (app_dir_utf8 && *app_dir_utf8) {
            app_dir = widen(app_dir_utf8);
            if (app_dir.empty()) return nullptr;
        }
        std::error_code error;
        app_dir = std::filesystem::absolute(app_dir, error).lexically_normal();
        if (error) return nullptr;
        auto core = std::make_unique<PrCore>(app_dir, resolve_data_dir(app_dir), preview_mode);
        return core->start() ? core.release() : nullptr;
    } catch (...) { return nullptr; }
}

void pr_core_destroy(PrCore* core) { delete core; }

void pr_core_set_callbacks(PrCore* core, PrSnapshotCallback snapshot, PrAlertCallback alert, PrUpdateCallback update, void* user) {
    if (!core) return;
    std::lock_guard lock(core->callbacks.mutex);
    core->callbacks.snapshot = snapshot;
    core->callbacks.alert = alert;
    core->callbacks.has_alert.store(alert != nullptr, std::memory_order_relaxed);
    core->callbacks.update = update;
    core->callbacks.has_update.store(update != nullptr, std::memory_order_relaxed);
    core->callbacks.user = user;
}

const char* pr_core_version() { return PR_VERSION_STRING; }

bool pr_core_get_data_dir(const PrCore* core, char* output, size_t capacity) {
    return guarded([&] { return copy_text(output, capacity, core ? narrow(core->data_dir.native()) : "") && core; });
}

void pr_core_request_scan(PrCore* core, bool force_now) {
    if (!core) return;
    std::lock_guard lock(core->state);
    if (core->scanning && !core->session_locked) return;
    const auto now = GetTickCount64();
    const auto due = force_now ? now : std::max(now, core->last_poll + hotplug_delay);
    core->request_due = std::min(core->request_due, due);
    core->force_requested |= force_now;
    SetEvent(core->wake.get());
}

void pr_core_notify_device_change(PrCore* core) {
    if (!core) return;
    std::lock_guard lock(core->state);
    core->hotplug_due = GetTickCount64() + hotplug_delay;
    SetEvent(core->wake.get());
}

void pr_core_set_session_locked(PrCore* core, bool locked) {
    if (!core) return;
    std::lock_guard lock(core->state);
    if (core->session_locked == locked) return;
    core->session_locked = locked;
    ++core->continuity_epoch;
    core->journal.break_continuity();
    if (!locked) {
        core->request_due = GetTickCount64();
        core->pause_until = 0;
    }
    SetEvent(core->wake.get());
}

bool pr_core_is_refreshing(const PrCore* core) {
    if (!core) return false;
    std::lock_guard lock(core->state);
    return core->scanning || (!core->session_locked && (!core->dnd_paused || core->force_requested) &&
                              core->request_due <= GetTickCount64());
}

int64_t pr_core_last_updated_unix_ms(const PrCore* core) {
    if (!core) return 0;
    std::lock_guard lock(core->state);
    return core->last_updated;
}

bool pr_core_get_last_error(const PrCore* core, char* output, size_t capacity) {
    if (!core) { copy_text(output, capacity, {}); return false; }
    std::lock_guard lock(core->state);
    copy_text(output, capacity, core->last_error);
    return !core->last_error.empty();
}

bool pr_core_is_fullscreen_busy() { return is_fullscreen_busy(); }

size_t pr_core_get_devices(const PrCore* core, PrDevice* output, size_t capacity) {
    if (!core) return 0;
    std::lock_guard lock(core->state);
    return query_array(core->devices, output, capacity);
}

size_t pr_core_get_providers(const PrCore* core, PrProviderInfo* output, size_t capacity) {
    if (!core) return 0;
    std::lock_guard lock(core->state);
    return query_array(core->providers, output, capacity);
}

size_t pr_core_get_journal_devices(const PrCore* core, PrJournalDevice* output, size_t capacity) {
    if (!core) return 0;
    try {
        std::lock_guard lock(core->state);
        return query_array(core->journal_devices(now_ms()), output, capacity);
    } catch (...) { return 0; }
}

size_t pr_core_get_history(const PrCore* core, const char* id, int32_t hours, PrSample* output, size_t capacity) {
    if (!core || !id || !*id) return 0;
    try {
        std::lock_guard lock(core->state);
        return query_array(core->journal.history(core->prefs.linked_ids(stable_device_id(id)), now_ms(), hours),
                           output, capacity);
    } catch (...) { return 0; }
}

void pr_core_get_endurance(const PrCore* core, const char* id, PrEnduranceStats* output) {
    if (!output) return;
    *output = {};
    if (!core || !id || !*id) return;
    try {
        std::lock_guard lock(core->state);
        const auto history = core->journal.history(core->prefs.linked_ids(stable_device_id(id)), now_ms());
        *output = BatteryJournal::summarize(history, core->prefs.values.prefer_vendor_display);
    } catch (...) { }
}

size_t pr_core_get_link_candidates(const PrCore* core, const char* id, PrLinkCandidate* output, size_t capacity) {
    if (!core || !id || !*id) return 0;
    try {
        std::lock_guard lock(core->state);
        return query_array(core->link_candidates(stable_device_id(id), now_ms()), output, capacity);
    } catch (...) { return 0; }
}

void pr_core_get_catalog_stats(const PrCore* core, PrCatalogStats* output) {
    if (!output) return;
    if (!core) { *output = {}; return; }
    std::lock_guard lock(core->state);
    *output = core->catalog_stats;
}

void pr_core_get_preferences(const PrCore* core, PrPreferences* output) {
    if (!output) return;
    if (!core) { *output = default_preferences(); return; }
    std::lock_guard lock(core->state);
    *output = core->prefs.values;
}

bool pr_core_save_preferences(PrCore* core, const PrPreferences* prefs) {
    return core && prefs && core->edit_preferences([&](PreferencesStore& store) {
        store.values = normalize_preferences(*prefs);
        return true;
    });
}

bool pr_core_set_device_alias(PrCore* core, const char* id, const char* alias) {
    return core && id && core->edit_preferences([&](PreferencesStore& store) {
        if (!supports_customization(id)) return false;
        auto key = store.canonical(stable_device_id(id));
        if (!alias || !*alias || std::string_view(alias).find_first_not_of(" \t\r\n") == std::string_view::npos)
            store.aliases.erase(key);
        else {
            auto normalized = normalize_alias(alias);
            if (!normalized) return false;
            store.aliases.insert_or_assign(std::move(key), std::move(*normalized));
        }
        return true;
    });
}

bool pr_core_set_device_icon(PrCore* core, const char* id, PrDeviceIcon icon) {
    return core && id && valid_device_id(id) && icon >= PR_ICON_AUTO && icon <= PR_ICON_GENERIC &&
        core->edit_preferences([&](PreferencesStore& store) {
            auto key = store.canonical(stable_device_id(id));
            if (icon == PR_ICON_AUTO) store.icons.erase(key);
            else store.icons.insert_or_assign(std::move(key), icon);
            return true;
        });
}

bool pr_core_set_device_hidden(PrCore* core, const char* id, bool hidden) {
    return core && id && valid_device_id(id) && core->edit_preferences([&](PreferencesStore& store) {
        auto key = store.canonical(stable_device_id(id));
        if (hidden) store.hidden.insert(std::move(key));
        else store.hidden.erase(key);
        return true;
    });
}

bool pr_core_set_device_pinned(PrCore* core, const char* id, bool pinned) {
    return core && id && valid_device_id(id) && core->edit_preferences([&](PreferencesStore& store) {
        auto key = store.canonical(stable_device_id(id));
        if (pinned) store.pinned.insert(std::move(key));
        else store.pinned.erase(key);
        return true;
    });
}

bool pr_core_set_device_threshold(PrCore* core, const char* id, int32_t threshold) {
    return core && id && valid_device_id(id) && (!threshold || valid_custom_threshold(threshold)) &&
        core->edit_preferences([&](PreferencesStore& store) {
            auto key = store.canonical(stable_device_id(id));
            if (!threshold) store.thresholds.erase(key);
            else store.thresholds.insert_or_assign(std::move(key), threshold);
            return true;
        });
}

bool pr_core_reorder_devices(PrCore* core, const char* const* ids, size_t count) {
    return core && (ids || !count) && core->edit_preferences([&](PreferencesStore& store) {
        store.order.clear();
        std::set<std::string, std::less<>> seen;
        for (size_t i = 0; i < count; ++i) {
            if (!ids[i] || !valid_device_id(ids[i])) return false;
            auto id = store.canonical(stable_device_id(ids[i]));
            if (seen.insert(id).second) store.order.push_back(std::move(id));
        }
        return true;
    });
}

bool pr_core_link_device(PrCore* core, const char* secondary, const char* primary) {
    return core && secondary && primary && core->edit_preferences([&](PreferencesStore& store) {
        return store.link(stable_device_id(secondary), stable_device_id(primary));
    });
}

bool pr_core_unlink_device(PrCore* core, const char* secondary) {
    return core && secondary && valid_device_id(secondary) && core->edit_preferences([&](PreferencesStore& store) {
        return store.links.erase(stable_device_id(secondary)) != 0;
    });
}

bool pr_core_get_autostart() {
    DWORD size{};
    return RegGetValueW(HKEY_CURRENT_USER, run_key, run_value, RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS &&
           size > sizeof(wchar_t);
}

bool pr_core_set_autostart(bool enabled, const char* exe_path_utf8) {
    return guarded([&] {
        if (!enabled) {
            const auto status = RegDeleteKeyValueW(HKEY_CURRENT_USER, run_key, run_value);
            return status == ERROR_SUCCESS || status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
        }
        const Path path = exe_path_utf8 ? Path(widen(exe_path_utf8)) : executable_path();
        if (!path.is_absolute() || path.native().find_first_of(L"\"\r\n") != std::wstring::npos ||
            path.native().size() > 257 || path.extension().empty() ||
            CompareStringOrdinal(path.extension().c_str(), -1, L".exe", -1, TRUE) != CSTR_EQUAL)
            return false;
        const auto command = L"\"" + path.native() + L"\"";
        HKEY key{};
        if (RegCreateKeyExW(HKEY_CURRENT_USER, run_key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
            return false;
        const auto size = static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t));
        const auto result = RegSetValueExW(key, run_value, 0, REG_SZ, reinterpret_cast<const BYTE*>(command.c_str()), size);
        RegCloseKey(key);
        return result == ERROR_SUCCESS;
    });
}

bool pr_core_export_diagnostics(PrCore* core, char* output, size_t capacity) {
    if (output && capacity) output[0] = '\0';
    return core && output && capacity && guarded([&] {
        const auto report = core->diagnostic_report();
        std::lock_guard lock(core->debug_lock);
        const auto path = core->debug.export_zip(report);
        if (path.empty()) return false;
        const auto text = narrow(path.native());
        if (text.empty() || text.size() >= capacity) {
            DeleteFileW(path.c_str());
            return false;
        }
        maintain_cache(core->data_dir, now_ms());
        return copy_text(output, capacity, text);
    });
}

bool pr_core_write_diagnose_json(PrCore* core, const char* output) {
    return core && output && *output && guarded([&] {
        return core->debug.write(widen(output), core->diagnostic_report());
    });
}

void pr_core_cleanup_diagnostics(PrCore* core) {
    if (!core) return;
    guarded([&] {
        std::lock_guard lock(core->debug_lock);
        maintain_cache(core->data_dir, now_ms(), true);
        return true;
    });
}

void pr_core_get_update_info(const PrCore* core, PrUpdateInfo* output) {
    if (output) *output = core ? core->updater.info() : PrUpdateInfo{};
}

void pr_core_check_updates_async(PrCore* core, bool auto_install) { if (core) core->updater.check(auto_install); }
void pr_core_install_update_async(PrCore* core) { if (core) core->updater.install(); }
void pr_core_cancel_update(PrCore* core) { if (core) core->updater.cancel(); }

} // extern "C"

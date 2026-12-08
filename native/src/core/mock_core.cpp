#include "periring_core.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int64_t NowUnixMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

void CopyStr(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    std::strncpy(dst, src, cap - 1);
    dst[cap - 1] = '\0';
}

} // namespace

struct PrCore {
    std::string app_dir;
    PrPreferences prefs{};
    std::vector<PrDevice> devices;
    std::vector<PrProviderInfo> providers;
    std::vector<PrSample> demo_samples;
    PrUpdateInfo update_info{};
    PrSnapshotCallback on_snapshot = nullptr;
    PrAlertCallback on_alert = nullptr;
    PrUpdateCallback on_update = nullptr;
    void* user_data = nullptr;
    int64_t last_updated = 0;
    bool refreshing = false;
    bool auto_start = false;
};

extern "C" {

PrCore* pr_core_create(const char* app_dir_utf8, bool /*preview_mode*/) {
    auto* c = new PrCore();
    c->app_dir = app_dir_utf8 ? app_dir_utf8 : ".";
    c->prefs.tray_style = PR_TRAY_SEGMENTED;
    c->prefs.concentric_color_rings = false;
    c->prefs.prefer_vendor_display = true;
    c->prefs.theme = PR_THEME_SYSTEM;
    CopyStr(c->prefs.language, sizeof(c->prefs.language), "auto");
    c->prefs.low_battery_alerts = true;
    c->prefs.low_battery_threshold = 20;
    c->prefs.full_charge_alerts = true;
    c->prefs.fullscreen_dnd = true;
    c->prefs.auto_start = false;
    c->prefs.automatic_updates = true;
    c->prefs.debug_mode = false;
    c->prefs.refresh_seconds = 60;
    c->prefs.popup_width = 400;
    c->prefs.popup_height = 540;

    int64_t now = NowUnixMs();
    c->last_updated = now;

    PrDevice mouse{};
    CopyStr(mouse.id, sizeof(mouse.id), "demo:mouse-ax5");
    CopyStr(mouse.name, sizeof(mouse.name), "MCHOSE AX5 V2");
    CopyStr(mouse.source, sizeof(mouse.source), "MCHOSE 2.4G");
    mouse.transport = PR_TRANSPORT_USB_24G;
    mouse.auto_icon = PR_ICON_MOUSE;
    mouse.custom_icon = PR_ICON_AUTO;
    mouse.battery = 78;
    mouse.gauge = 78;
    mouse.vendor_display = 80;
    mouse.secondary_battery = -1;
    mouse.case_battery = -1;
    mouse.connected = true;
    mouse.receiver_present = true;
    mouse.pinned_to_taskbar = true;
    mouse.supports_alias = true;
    mouse.updated_unix_ms = now;
    c->devices.push_back(mouse);

    PrDevice headset{};
    CopyStr(headset.id, sizeof(headset.id), "demo:headset-v9");
    CopyStr(headset.name, sizeof(headset.name), "MCHOSE V9 Turbo+");
    CopyStr(headset.source, sizeof(headset.source), "2.4G Receiver");
    headset.transport = PR_TRANSPORT_USB_24G;
    headset.auto_icon = PR_ICON_HEADSET;
    headset.custom_icon = PR_ICON_AUTO;
    headset.battery = 16;
    headset.gauge = 16;
    headset.vendor_display = -1;
    headset.secondary_battery = -1;
    headset.case_battery = -1;
    headset.connected = true;
    headset.receiver_present = true;
    headset.pinned_to_taskbar = true;
    headset.supports_alias = true;
    headset.updated_unix_ms = now;
    c->devices.push_back(headset);

    PrDevice keyboard{};
    CopyStr(keyboard.id, sizeof(keyboard.id), "demo:kbd-g87");
    CopyStr(keyboard.name, sizeof(keyboard.name), "MCHOSE G87");
    CopyStr(keyboard.source, sizeof(keyboard.source), "NearLink");
    keyboard.transport = PR_TRANSPORT_NEARLINK;
    keyboard.auto_icon = PR_ICON_KEYBOARD;
    keyboard.custom_icon = PR_ICON_AUTO;
    keyboard.battery = 92;
    keyboard.gauge = 92;
    keyboard.vendor_display = -1;
    keyboard.secondary_battery = -1;
    keyboard.case_battery = -1;
    keyboard.connected = true;
    keyboard.receiver_present = true;
    keyboard.charging = true;
    keyboard.supports_alias = true;
    keyboard.updated_unix_ms = now;
    c->devices.push_back(keyboard);

    PrDevice earbuds{};
    CopyStr(earbuds.id, sizeof(earbuds.id), "demo:airpods-pro");
    CopyStr(earbuds.name, sizeof(earbuds.name), "AirPods Pro");
    CopyStr(earbuds.source, sizeof(earbuds.source), "Bluetooth BLE");
    earbuds.transport = PR_TRANSPORT_BLUETOOTH;
    earbuds.auto_icon = PR_ICON_EARBUDS;
    earbuds.custom_icon = PR_ICON_AUTO;
    earbuds.battery = 64;
    earbuds.gauge = 64;
    earbuds.vendor_display = -1;
    earbuds.secondary_battery = 68;
    earbuds.case_battery = 85;
    earbuds.connected = true;
    earbuds.supports_alias = true;
    earbuds.updated_unix_ms = now;
    c->devices.push_back(earbuds);

    PrDevice pad{};
    CopyStr(pad.id, sizeof(pad.id), "demo:pad-ds");
    CopyStr(pad.name, sizeof(pad.name), "DualSense Wireless Controller");
    CopyStr(pad.source, sizeof(pad.source), "Sony HID");
    pad.transport = PR_TRANSPORT_BLUETOOTH;
    pad.auto_icon = PR_ICON_CONTROLLER;
    pad.custom_icon = PR_ICON_AUTO;
    pad.battery = 40;
    pad.gauge = 40;
    pad.vendor_display = -1;
    pad.secondary_battery = -1;
    pad.case_battery = -1;
    pad.connected = false;
    pad.is_cached = false;
    pad.supports_alias = true;
    pad.updated_unix_ms = now - 3600000LL;
    c->devices.push_back(pad);

    const int64_t hour = 3600000LL;
    int pts[] = {100, 96, 91, 88, 84, 81, 78};
    for (int i = 0; i < 7; ++i) {
        PrSample s{};
        s.timestamp_unix_ms = now - (6 - i) * 3 * hour;
        s.battery = pts[i];
        s.vendor_display = ((pts[i] + 5) / 10) * 10;
        s.charging = (i == 0);
        s.gap_before = false;
        c->demo_samples.push_back(s);
    }

    PrProviderInfo p1{};
    CopyStr(p1.name, sizeof(p1.name), "USB / 2.4G / NearLink");
    CopyStr(p1.coverage, sizeof(p1.coverage), "80+ Brands, 5 OEM Platforms, NearLink");
    CopyStr(p1.verification, sizeof(p1.verification), "Native HID Engine");
    p1.device_count = 3;
    c->providers.push_back(p1);

    PrProviderInfo p2{};
    CopyStr(p2.name, sizeof(p2.name), "Bluetooth / BLE / HFP");
    CopyStr(p2.coverage, sizeof(p2.coverage), "DEVPKEY, BLE GATT 0x180F, HFP, AirPods/TWS");
    CopyStr(p2.verification, sizeof(p2.verification), "Native Windows Bluetooth API");
    p2.device_count = 2;
    c->providers.push_back(p2);

    c->update_info.state = PR_UPDATE_UP_TO_DATE;
    CopyStr(c->update_info.current_version, sizeof(c->update_info.current_version), PR_VERSION_STRING);
    CopyStr(c->update_info.latest_version, sizeof(c->update_info.latest_version), PR_VERSION_STRING);
    return c;
}

void pr_core_destroy(PrCore* core) { delete core; }

void pr_core_set_callbacks(PrCore* core, PrSnapshotCallback on_snapshot, PrAlertCallback on_alert, PrUpdateCallback on_update, void* user_data) {
    if (!core) return;
    core->on_snapshot = on_snapshot;
    core->on_alert = on_alert;
    core->on_update = on_update;
    core->user_data = user_data;
}

const char* pr_core_version(void) { return PR_VERSION_STRING; }

bool pr_core_get_data_dir(const PrCore* core, char* out_utf8, size_t out_cap) {
    if (!core) return false;
    CopyStr(out_utf8, out_cap, (core->app_dir + "\\data").c_str());
    return true;
}

void pr_core_request_scan(PrCore* core, bool /*force_now*/) {
    if (!core) return;
    core->last_updated = NowUnixMs();
    if (core->on_snapshot) core->on_snapshot(core->user_data);
}

void pr_core_notify_device_change(PrCore* core) { pr_core_request_scan(core, false); }
void pr_core_set_session_locked(PrCore* /*core*/, bool /*locked*/) {}
bool pr_core_is_refreshing(const PrCore* core) { return core && core->refreshing; }
int64_t pr_core_last_updated_unix_ms(const PrCore* core) { return core ? core->last_updated : 0; }
bool pr_core_get_last_error(const PrCore* /*core*/, char* out_utf8, size_t out_cap) { CopyStr(out_utf8, out_cap, ""); return false; }
bool pr_core_is_fullscreen_busy(void) { return false; }

size_t pr_core_get_devices(const PrCore* core, PrDevice* out_buf, size_t capacity) {
    if (!core) return 0;
    size_t n = std::min(core->devices.size(), capacity);
    for (size_t i = 0; i < n; ++i) out_buf[i] = core->devices[i];
    return core->devices.size();
}

size_t pr_core_get_providers(const PrCore* core, PrProviderInfo* out_buf, size_t capacity) {
    if (!core) return 0;
    size_t n = std::min(core->providers.size(), capacity);
    for (size_t i = 0; i < n; ++i) out_buf[i] = core->providers[i];
    return core->providers.size();
}

size_t pr_core_get_journal_devices(const PrCore* core, PrJournalDevice* out_buf, size_t capacity) {
    if (!core) return 0;
    size_t n = std::min(core->devices.size(), capacity);
    for (size_t i = 0; i < n; ++i) {
        PrJournalDevice j{};
        CopyStr(j.id, sizeof(j.id), core->devices[i].id);
        CopyStr(j.name, sizeof(j.name), core->devices[i].name);
        CopyStr(j.alias, sizeof(j.alias), core->devices[i].alias);
        j.transport = core->devices[i].transport;
        j.icon = core->devices[i].custom_icon != PR_ICON_AUTO ? core->devices[i].custom_icon : core->devices[i].auto_icon;
        j.last_battery = core->devices[i].battery;
        j.last_seen_unix_ms = core->devices[i].updated_unix_ms;
        j.sample_count = static_cast<int32_t>(core->demo_samples.size());
        out_buf[i] = j;
    }
    return core->devices.size();
}

size_t pr_core_get_history(const PrCore* core, const char* /*canonical_id*/, int32_t /*window_hours*/, PrSample* out_buf, size_t capacity) {
    if (!core) return 0;
    size_t n = std::min(core->demo_samples.size(), capacity);
    for (size_t i = 0; i < n; ++i) out_buf[i] = core->demo_samples[i];
    return core->demo_samples.size();
}

void pr_core_get_endurance(const PrCore* core, const char* /*canonical_id*/, PrEnduranceStats* out_stats) {
    if (!out_stats) return;
    *out_stats = {};
    if (!core) return;
    out_stats->valid = true;
    out_stats->last_charged_unix_ms = NowUnixMs() - 18LL * 3600000LL;
    out_stats->drain_pct_per_hour = 1.2;
    out_stats->estimated_hours_left = 65.0;
}

size_t pr_core_get_link_candidates(const PrCore* core, const char* canonical_id, PrLinkCandidate* out_buf, size_t capacity) {
    if (!core || !canonical_id) return 0;
    size_t count = 0;
    for (const auto& d : core->devices) {
        if (std::strcmp(d.id, canonical_id) == 0) continue;
        if (count < capacity) {
            PrLinkCandidate c{};
            CopyStr(c.id, sizeof(c.id), d.id);
            CopyStr(c.label, sizeof(c.label), d.name);
            c.transport = d.transport;
            c.is_linked = false;
            c.is_suggested = false;
            out_buf[count] = c;
        }
        ++count;
    }
    return count;
}

void pr_core_get_catalog_stats(const PrCore* /*core*/, PrCatalogStats* out_stats) {
    if (!out_stats) return;
    out_stats->brand_count = 85;
    out_stats->device_entry_count = 420;
    out_stats->oem_platform_count = 5;
    out_stats->custom_entry_count = 0;
}

void pr_core_get_preferences(const PrCore* core, PrPreferences* out_prefs) {
    if (core && out_prefs) *out_prefs = core->prefs;
}

bool pr_core_save_preferences(PrCore* core, const PrPreferences* prefs) {
    if (!core || !prefs) return false;
    core->prefs = *prefs;
    if (core->on_snapshot) core->on_snapshot(core->user_data);
    return true;
}

bool pr_core_set_device_alias(PrCore* core, const char* id, const char* alias_utf8) {
    if (!core || !id) return false;
    for (auto& d : core->devices) {
        if (std::strcmp(d.id, id) == 0) {
            CopyStr(d.alias, sizeof(d.alias), alias_utf8 ? alias_utf8 : "");
            if (core->on_snapshot) core->on_snapshot(core->user_data);
            return true;
        }
    }
    return false;
}

bool pr_core_set_device_icon(PrCore* core, const char* id, PrDeviceIcon icon) {
    if (!core || !id) return false;
    for (auto& d : core->devices) {
        if (std::strcmp(d.id, id) == 0) {
            d.custom_icon = icon;
            if (core->on_snapshot) core->on_snapshot(core->user_data);
            return true;
        }
    }
    return false;
}

bool pr_core_set_device_hidden(PrCore* core, const char* id, bool hidden) {
    if (!core || !id) return false;
    for (auto& d : core->devices) {
        if (std::strcmp(d.id, id) == 0) {
            d.hidden_from_tray = hidden;
            if (core->on_snapshot) core->on_snapshot(core->user_data);
            return true;
        }
    }
    return false;
}

bool pr_core_set_device_pinned(PrCore* core, const char* id, bool pinned) {
    if (!core || !id) return false;
    for (auto& d : core->devices) {
        if (std::strcmp(d.id, id) == 0) {
            d.pinned_to_taskbar = pinned;
            if (core->on_snapshot) core->on_snapshot(core->user_data);
            return true;
        }
    }
    return false;
}

bool pr_core_set_device_threshold(PrCore* core, const char* id, int32_t threshold) {
    if (!core || !id) return false;
    for (auto& d : core->devices) {
        if (std::strcmp(d.id, id) == 0) {
            d.custom_low_threshold = threshold;
            if (core->on_snapshot) core->on_snapshot(core->user_data);
            return true;
        }
    }
    return false;
}

bool pr_core_reorder_devices(PrCore* core, const char* const* ordered_ids, size_t count) {
    if (!core || !ordered_ids) return false;
    std::vector<PrDevice> reordered;
    for (size_t i = 0; i < count; ++i) {
        for (const auto& d : core->devices) {
            if (std::strcmp(d.id, ordered_ids[i]) == 0) reordered.push_back(d);
        }
    }
    for (const auto& d : core->devices) {
        bool exists = false;
        for (const auto& r : reordered) if (std::strcmp(r.id, d.id) == 0) { exists = true; break; }
        if (!exists) reordered.push_back(d);
    }
    core->devices = std::move(reordered);
    if (core->on_snapshot) core->on_snapshot(core->user_data);
    return true;
}

bool pr_core_link_device(PrCore* /*core*/, const char* /*secondary_id*/, const char* /*primary_id*/) { return true; }
bool pr_core_unlink_device(PrCore* /*core*/, const char* /*secondary_id*/) { return true; }
bool pr_core_get_autostart(void) { return false; }
bool pr_core_set_autostart(bool /*enabled*/, const char* /*exe_path_utf8*/) { return true; }

bool pr_core_export_diagnostics(PrCore* core, char* out_path_utf8, size_t out_cap) {
    if (!core) return false;
    CopyStr(out_path_utf8, out_cap, (core->app_dir + "\\data\\diagnostics\\demo.zip").c_str());
    return true;
}

bool pr_core_write_diagnose_json(PrCore* /*core*/, const char* /*out_path_utf8*/) { return true; }
void pr_core_cleanup_diagnostics(PrCore* /*core*/) {}

void pr_core_get_update_info(const PrCore* core, PrUpdateInfo* out_info) {
    if (core && out_info) *out_info = core->update_info;
}

void pr_core_check_updates_async(PrCore* core, bool /*auto_install*/) {
    if (!core) return;
    core->update_info.state = PR_UPDATE_UP_TO_DATE;
    if (core->on_update) core->on_update(&core->update_info, core->user_data);
}

void pr_core_install_update_async(PrCore* /*core*/) {}
void pr_core_cancel_update(PrCore* /*core*/) {}

} // extern "C"

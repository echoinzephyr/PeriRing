#include "test_runner.h"

#include "core/alert_engine.h"
#include "core/debug_service.h"
#include "core/update_archive.h"
#include "core/updater.h"
#include "protocols/bluetooth_provider.h"
#include "protocols/controller_provider.h"
#include "protocols/flydigi_provider.h"
#include "protocols/hid_transport.h"
#include "protocols/protocol_registry.h"
#include "protocols/standard_battery_provider.h"
#include "storage/battery_cache.h"
#include "storage/battery_journal.h"
#include "storage/cache_maintenance.h"
#include "storage/preferences_store.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>

namespace {

using namespace pr;

struct TempDir {
    Path path = std::filesystem::current_path() / (L"periring-test-" + unique_token());
    TempDir() { std::filesystem::create_directory(path); }
    ~TempDir() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

PrDevice reading(std::string_view id, int battery, PrTransport transport = PR_TRANSPORT_USB_24G,
                 std::string_view name = "Logitech MX Master 3S Mouse") {
    auto result = make_device(id, name, "Test fixtures", transport);
    result.battery = battery;
    result.connected = true;
    return result;
}

void json_paths(Tests& t) {
    using json::Value;
    const auto parsed = json::parse(R"({"i":-9223372036854775808,"u":9223372036854775807,"d":2.125e-2,"s":"\u73af\u7535 \ud83d\udd0b\b\f\n\t\r\\\"\/\u0000","a":[true,false,null]})");
    t.check(parsed.has_value(), "JSON accepts every DOM type");
    if (parsed) {
        t.check((*parsed)["i"].integer() == INT64_MIN && (*parsed)["u"].integer() == INT64_MAX, "Integer bounds are exact");
        t.check(std::abs((*parsed)["d"].number() - 0.02125) < 1e-12, "Exponents parse as double");
        t.check((*parsed)["s"].string().starts_with("环电 🔋\b\f\n\t\r\\\"/"), "Strings decode escapes and surrogate pairs");
        t.check(!(*parsed)["s"].string().empty() && (*parsed)["s"].string().back() == '\0', "Escaped NUL preserved");
        t.check((*parsed)["a"].array().size() == 3 && (*parsed)["a"].array()[0].boolean(), "Array and boolean parsing");
        t.check(json::parse(json::serialize(*parsed)) == parsed, "JSON round trip preserves types");
    }
    const std::string_view invalid[] = {"", "1e", "-.3", "01", "[1,]", R"({"x":1,})", "{} true",
        R"("\uD800")", R"("\uDC00")", R"("\x01")", "\"\xff\"", "\"\xf0\x80\x80\x80\""};
    for (const auto value : invalid) t.check(!json::parse(value), "Malformed JSON rejected");
    const auto bom = json::parse("\xef\xbb\xbf true");
    t.check(bom && bom->boolean(), "Legacy UTF-8 BOM is accepted");
    t.check(json::parse(json::serialize(Value(-0.0))) == Value(-0.0), "Integral-valued double retains its type");
    t.check(parse_legacy_timestamp("2025-11-15T12:00:00.1234567+08:00") ==
            parse_legacy_timestamp("2025-11-15T04:00:00.123Z"), "Legacy timestamp applies its offset");
    t.check(parse_legacy_timestamp("2025-02-31T04:00:00Z") == 0, "Invalid date is rejected");

    TempDir temp;
    const auto local = resolve_data_dir(temp.path);
    t.check(local.is_absolute() && local.filename() == L"PeriRing", "Installed path uses local application data");
    t.check(atomic_write(temp.path / L"portable.txt", ""), "Portable marker is created");
    const auto portable = resolve_data_dir(temp.path);
    t.check(portable == temp.path / L"data", "Portable marker selects app-local data directory");
    const auto file = portable / L"环电.json";
    t.check(atomic_write(file, "old") && atomic_write(file, "new"), "Replacement writes atomically");
    t.check(read_file(file) == "new" && !read_file(file, 2), "File round trip and bounded read");
    t.check(std::distance(std::filesystem::directory_iterator(portable), std::filesystem::directory_iterator{}) == 1,
            "Successful replacements leave no temporary files");
    t.check(narrow(widen("环电 🔋")) == "环电 🔋", "UTF-8 and UTF-16 round trip");
    char short_buffer[4]{};
    t.check(!copy_text(short_buffer, sizeof(short_buffer), "🔋") && !short_buffer[0], "Truncation respects UTF-8 boundaries");
}

void preferences(Tests& t) {
    TempDir temp;
    const auto file = temp.path / L"settings.json";
    t.check(atomic_write(file, R"({
      "TrayIconStyle":"Number","RingIcons":true,"Language":"zh-CN","RefreshSeconds":300,"PopupWidth":9999,"PopupHeight":123,
      "LowBatteryThreshold":23,"DeviceOrder":["a","a","b"],"DeviceAliases":{"a":" 办公鼠标 ","xinput:0":"No"},
      "DeviceLinks":{"bt":"middle","middle":"usb","a":"b","b":"a","feed":"a","self":"self","xinput:0":"usb"}
    })"), "Legacy preference fixture written");
    auto store = PreferencesStore::load(file);
    t.check(store.values.low_battery_threshold == 20 && store.values.refresh_seconds == 300 &&
            store.values.popup_width == 1100 && store.values.popup_height == 240, "Legacy preference bounds");
    t.check(store.values.tray_style == PR_TRAY_DOT_RING && std::string_view(store.values.language) == "zh-CN",
            "Legacy preference style and language");
    t.check(store.aliases.size() == 1 && store.aliases.at("a") == "办公鼠标" && store.order.size() == 2,
            "Legacy aliases and order normalized");
    t.check(store.links.size() == 2 && store.canonical("bt") == "usb" && store.canonical("feed") == "feed",
            "Chains flatten and links feeding cycles are removed");
    t.check(!store.link("usb", "bt") && !store.link("a", "a") && !store.link("xinput:0", "usb"), "Cycle and transient links rejected");
    t.check(store.link("bt", "usb") && store.linked_ids("bt").size() == 3, "Canonical IDs and linked peers");

    auto usb = reading("usb", 65);
    auto bt = reading("bt", 66, PR_TRANSPORT_BLUETOOTH, "LOGITECH MX-Master 3S Bluetooth");
    auto other = reading("other", 50, PR_TRANSPORT_BLUETOOTH, "Logitech MX Master 2S Bluetooth");
    usb.connected = false;
    t.check(suggest_device_link(usb, bt) && !suggest_device_link(usb, other), "Cross-transport brand and model matching");
    bt.transport = usb.transport;
    t.check(!suggest_device_link(usb, bt), "Same-transport devices excluded from suggestions");
    bt.transport = PR_TRANSPORT_BLUETOOTH;
    const std::array modes{usb, bt, other};
    store.aliases["usb"] = "Work mouse";
    store.hidden.insert("usb");
    store.pinned.insert("usb");
    store.thresholds["usb"] = 33;
    store.icons["usb"] = PR_ICON_STYLUS;
    store.order = {"usb", "other"};
    const auto merged = store.present(modes);
    t.check(merged.size() == 2 && std::string_view(merged[0].id) == "usb" && merged[0].battery == 66 &&
            merged[0].connected && merged[0].transport == PR_TRANSPORT_BLUETOOTH, "Linked selection prefers live reading");
    t.check(merged.size() == 2 && merged[0].hidden_from_tray && merged[0].pinned_to_taskbar &&
            merged[0].custom_low_threshold == 33 && merged[0].custom_icon == PR_ICON_STYLUS &&
            std::string_view(merged[0].alias) == "Work mouse", "Canonical group owns presentation settings");
    auto candidates = store.candidates("usb", modes);
    t.check(std::any_of(candidates.begin(), candidates.end(), [](const auto& c) {
        return std::string_view(c.id) == "bt" && c.is_linked && !c.is_suggested;
    }), "Existing link appears in the candidates");
    store.links.erase("bt");
    candidates = store.candidates("usb", modes);
    t.check(std::any_of(candidates.begin(), candidates.end(), [](const auto& c) {
        return std::string_view(c.id) == "bt" && !c.is_linked && c.is_suggested;
    }), "Suggestion is flagged and leaves links unchanged");
    t.check(!normalize_alias("line\nbreak") && !normalize_alias(std::string(41, 'x')), "Invalid aliases are rejected");

    auto& p = store.values;
    p.tray_style = PR_TRAY_CONCENTRIC;
    p.concentric_color_rings = true;
    p.prefer_vendor_display = false;
    p.theme = PR_THEME_DARK;
    copy_text(p.language, "en-US");
    p.low_battery_alerts = false;
    p.low_battery_threshold = 40;
    p.full_charge_alerts = false;
    p.fullscreen_dnd = false;
    p.auto_start = true;
    p.automatic_updates = false;
    p.debug_mode = true;
    p.refresh_seconds = 30;
    p.popup_width = 609;
    p.popup_height = 621;
    t.check(store.save(file), "Preferences save");
    const auto loaded = PreferencesStore::load(file);
    const auto& saved = loaded.values;
    t.check(saved.tray_style == p.tray_style && saved.concentric_color_rings == p.concentric_color_rings &&
            saved.prefer_vendor_display == p.prefer_vendor_display && saved.theme == p.theme &&
            std::string_view(saved.language) == p.language, "Visual preferences survive reload");
    t.check(saved.low_battery_alerts == p.low_battery_alerts && saved.low_battery_threshold == p.low_battery_threshold &&
            saved.full_charge_alerts == p.full_charge_alerts && saved.fullscreen_dnd == p.fullscreen_dnd &&
            saved.auto_start == p.auto_start && saved.automatic_updates == p.automatic_updates && saved.debug_mode == p.debug_mode,
            "Behavior preferences survive reload");
    t.check(saved.refresh_seconds == p.refresh_seconds && saved.popup_width == p.popup_width && saved.popup_height == p.popup_height,
            "Timing and window dimensions survive reload");
    t.check(loaded.order == store.order && loaded.hidden == store.hidden && loaded.pinned == store.pinned &&
            loaded.aliases == store.aliases && loaded.icons == store.icons && loaded.thresholds == store.thresholds &&
            loaded.links == store.links, "Every device setting survives reload");
}

void cache_and_journal(Tests& t) {
    TempDir temp;
    const auto cache_file = temp.path / "battery-cache.json";
    const auto journal_file = temp.path / "battery-history.json";
    const int64_t now = now_ms();
    BatteryCache cache;
    auto mouse = reading("mouse-a", 74);
    mouse.receiver_present = true;
    mouse.charging = true;
    mouse.vendor_display = 70;
    copy_text(mouse.level_description, "Charging");
    auto result = cache.apply(std::array{RawDevice{mouse, "receiver1"}}, now);
    t.check(result.size() == 1 && result[0].updated_unix_ms == now && !result[0].is_cached, "Fresh battery is timestamped");
    auto asleep = mouse;
    asleep.connected = false;
    asleep.battery = -1;
    result = cache.apply(std::array{RawDevice{asleep, "receiver1"}}, now + 55);
    t.check(result.size() == 1 && result[0].is_cached && !result[0].connected && result[0].receiver_present &&
            !result[0].charging && result[0].battery == 74 && result[0].vendor_display == 70 &&
            result[0].updated_unix_ms == now && !result[0].level_description[0], "Sleeping receiver retains its last battery");
    result = cache.apply(std::array{RawDevice{asleep, "receiver2"}}, now);
    t.check(result.size() == 1 && result[0].battery == -1 && !result[0].is_cached, "Separate receiver cannot borrow battery");
    t.check(cache.apply({}, now).empty(), "Missing receiver disappears");
    asleep.receiver_present = false;
    result = cache.apply(std::array{RawDevice{asleep, "receiver1"}}, now);
    t.check(result.size() == 1 && !result[0].is_cached, "Absent receiver cannot restore a cached value");
    t.check(cache.save(cache_file), "Receiver cache is written");
    auto reloaded = BatteryCache::load(cache_file);
    asleep.receiver_present = true;
    result = reloaded.apply(std::array{RawDevice{asleep, "receiver1"}}, now);
    t.check(result.size() == 1 && result[0].battery == 74 && result[0].is_cached && !result[0].charging, "Cache survives restart");
    mouse.battery = 0;
    result = reloaded.apply(std::array{RawDevice{mouse, "receiver1"}, RawDevice{asleep, "receiver1"}}, now + 1);
    t.check(result.size() == 1 && result[0].battery == 0 && !result[0].is_cached, "Fresh zero beats a cached reading");
    result = reloaded.apply(std::array{RawDevice{asleep, "receiver1"}}, now + 2);
    t.check(result.size() == 1 && result[0].battery == 0 && result[0].is_cached, "Zero survives sleep");

    BatteryJournal journal;
    constexpr int64_t quarter = hour_ms / 4;
    const auto start = now - 2 * hour_ms;
    const std::array<std::string, 1> ids{"mouse-a"};
    mouse.charging = true;
    mouse.battery = 100;
    journal.observe(std::span(&mouse, 1), start);
    journal.observe(std::span(&mouse, 1), start + 1000);
    t.check(journal.history(ids, now).size() == 1, "Unchanged readings are coalesced within 15 minutes");
    mouse.charging = false;
    for (int i = 1; i <= 6; ++i) {
        mouse.battery = 100 - i;
        mouse.vendor_display = 90;
        journal.observe(std::span(&mouse, 1), start + i * quarter);
    }
    const auto history = journal.history(ids, now);
    const auto stats = BatteryJournal::summarize(history, false);
    t.check(history.size() == 7 && history[0].gap_before && !history[1].gap_before && history.back().vendor_display == 90,
            "Journal preserves order, continuity and vendor readings");
    t.check(stats.valid && stats.last_charged_unix_ms == start && stats.drain_pct_per_hour == 4 &&
            stats.estimated_hours_left == 23.5, "Endurance uses sustained observed discharge only");
    t.check(!BatteryJournal::summarize(history, true).valid, "Binned levels require enough observed change");
    auto bt = reading("mouse-bt", 93, PR_TRANSPORT_BLUETOOTH);
    journal.observe(std::span(&bt, 1), start + 7 * quarter);
    const std::array<std::string, 2> linked{"mouse-a", "mouse-bt"};
    const auto merged = journal.history(linked, now, 4);
    t.check(merged.size() == 8 && !merged.back().gap_before && merged.back().battery == 93, "Nearby mode switch merges continuity");
    mouse.battery = 87;
    journal.observe(std::span(&mouse, 1), now + hour_ms);
    const auto with_gap = journal.history(linked, now + hour_ms);
    t.check(with_gap.size() == 9 && with_gap.back().gap_before, "Long gap breaks continuity across modes");
    t.check(journal.save(journal_file), "Journal writes atomically");
    auto loaded = BatteryJournal::load(journal_file, now + hour_ms);
    t.check(loaded.history(linked, now + hour_ms).size() == with_gap.size(), "Persisted journal reloads");
    loaded.observe(std::span(&mouse, 1), now + hour_ms + 1);
    const auto restarted = loaded.history(ids, now + hour_ms + 1, 1);
    t.check(restarted.size() == 2 && restarted.back().gap_before, "Restart breaks continuity and query honors window");
    t.check(loaded.devices(now + 8 * day_ms).empty() &&
            BatteryJournal::load(journal_file, now + 8 * day_ms).devices(now + 8 * day_ms).empty(), "Journal enforces seven-day retention");

    BatteryJournal bounded;
    for (size_t i = 0; i < BatteryJournal::max_samples + 7; ++i) {
        mouse.battery = static_cast<int>(i % 100);
        bounded.observe(std::span(&mouse, 1), now + static_cast<int64_t>(i));
    }
    t.check(bounded.history(ids, now + hour_ms).size() == BatteryJournal::max_samples, "Journal caps samples per device");
    std::vector<PrDevice> many;
    for (size_t i = 0; i < BatteryJournal::max_devices + 4; ++i) many.push_back(reading("sample:" + std::to_string(i), 10));
    bounded.observe(many, now + hour_ms);
    t.check(bounded.devices(now + hour_ms).size() == BatteryJournal::max_devices, "Journal caps device count");

    t.check(atomic_write(journal_file, R"([{"Id":"legacy","Name":"Legacy","Transport":"蓝牙","Samples":[
    {"Time":"2025-11-15T12:00:00+00:00","Percent":93,"VendorPercent":90,"Charging":false,"StartsSegment":true}]}])"),
            "Legacy journal fixture written");
    const auto legacy_day = parse_legacy_timestamp("2025-11-15T12:00:00Z");
    const auto legacy = BatteryJournal::load(journal_file, legacy_day).devices(legacy_day);
    t.check(legacy.size() == 1 && legacy[0].transport == PR_TRANSPORT_BLUETOOTH, "Legacy ISO timestamp and transport imported");
}

void alerts(Tests& t) {
    AlertEngine engine;
    auto p = default_preferences();
    auto mouse = reading("one", 21);
    const auto observe = [&](bool busy = false) { return engine.observe(std::span(&mouse, 1), p, busy); };
    t.check(observe().empty(), "Reading above the default threshold is quiet");
    mouse.custom_low_threshold = 30;
    t.check(observe(true).empty(), "Fullscreen DND suppresses alert delivery");
    t.check(observe().size() == 1 && observe().empty(), "Leaving DND delivers an unsent low alert once");
    mouse.battery = 35;
    t.check(observe().empty(), "Exact hysteresis boundary is quiet");
    mouse.battery = 30;
    t.check(observe().empty(), "Exact hysteresis boundary does not rearm");
    mouse.battery = 36;
    observe();
    mouse.battery = 30;
    auto events = observe();
    t.check(events.size() == 1 && events[0].level == 30 && !events[0].is_full_charge, "Recovery beyond +5 rearms per device");
    mouse.charging = true;
    mouse.battery = 99;
    mouse.vendor_display = 100;
    t.check(observe().empty(), "Binned 100% is not a confirmed full charge");
    mouse.battery = 100;
    events = observe();
    t.check(events.size() == 1 && events[0].is_full_charge && observe().empty(), "Full charge is delivered once per charging cycle");
    mouse.battery = 96;
    observe();
    mouse.battery = 100;
    t.check(observe().empty(), "96% does not rearm the full-charge alert");
    mouse.battery = 95;
    observe();
    mouse.battery = 100;
    t.check(observe().size() == 1, "95% rearms the full-charge alert");
    mouse.charging = false;
    observe();
    mouse.charging = true;
    t.check(observe().size() == 1, "Stopping charging rearms the next charge cycle");
    mouse = reading("cached", 10);
    mouse.is_cached = true;
    t.check(observe().empty(), "Cached batteries cannot create alerts");
    mouse.is_cached = false;
    mouse.connected = false;
    t.check(observe().empty(), "Disconnected batteries cannot create alerts");
    mouse.connected = true;
    p.low_battery_alerts = false;
    t.check(observe().empty(), "Low battery notifications can be disabled");
    p.low_battery_alerts = true;
    p.fullscreen_dnd = false;
    t.check(observe(true).size() == 1, "Disabling DND permits delivery during fullscreen");
}


void protocols(Tests& t) {
    std::array<uint8_t, 27> payload{};
    payload[0] = 0x07;
    payload[1] = 0x19;
    payload[2] = 0x01;
    payload[3] = 0x0e;
    payload[4] = 0x20;
    payload[5] = 0x20;
    payload[6] = 0x87;
    payload[7] = 0x19;
    auto airpods = parse_airpods_ble_payload(payload);
    t.check(airpods && airpods->battery == 70 && airpods->secondary_battery == 80 && airpods->case_battery == 90 &&
            airpods->charging, "Apple paired advertisement decodes L/R/case and charging");
    payload[5] = 0;
    payload[6] = 0xf8;
    payload[7] = 0x2f;
    airpods = parse_airpods_ble_payload(payload);
    t.check(airpods && airpods->battery == -1 && airpods->secondary_battery == 80 && airpods->case_battery == -1 &&
            !airpods->charging, "Apple orientation swaps pod levels and charging flags");
    Report manufacturer{0x4c, 0};
    manufacturer.insert(manufacturer.end(), payload.begin(), payload.end());
    t.check(parse_airpods_ble_payload(manufacturer).has_value(), "Optional Apple company ID prefix accepted");
    t.check(!parse_airpods_ble_payload(std::span(payload).first(20)), "Truncated advertisement rejected");
    payload[1] = 0x11;
    t.check(!parse_airpods_ble_payload(payload), "Other Apple proximity message excluded");

    HidDescriptor sony{};
    sony.id = "sony:1";
    sony.vendor = 0x054c;
    sony.usage_page = 1;
    sony.usage = 5;
    sony.product = 0x0ce6;
    Report report(64);
    report[0] = 1;
    report[53] = 0x17;
    auto controller = parse_sony_report(report, sony);
    t.check(controller && controller->charging && controller->gauge == 70 && controller->battery == -1 &&
            controller->transport == PR_TRANSPORT_USB_WIRED, "DualSense USB charging and coarse battery tier");
    report[0] = 0x31;
    report[54] = 0x2a;
    sony.product = 0x0df2;
    controller = parse_sony_report(report, sony);
    t.check(controller && controller->charging && controller->gauge == 100 &&
            controller->transport == PR_TRANSPORT_BLUETOOTH && std::string_view(controller->name).ends_with("Edge"),
            "DualSense Edge Bluetooth offset and identity");
    sony.product = 0x09cc;
    report[0] = 0x11;
    report[32] = 0x16;
    controller = parse_sony_report(report, sony);
    t.check(controller && controller->charging && controller->gauge == 60, "DualShock 4 Bluetooth status offset");
    report[32] = 0x0f;
    t.check(!parse_sony_report(report, sony), "Invalid Sony battery tiers rejected");
    t.check(!parse_sony_report(std::span(report).first(30), sony), "Truncated Sony report rejected");
    sony.product = 0x0ba0;
    report[0] = 1;
    report[30] = 0x07;
    report[31] = 4;
    t.check(!parse_sony_report(report, sony), "Sony receiver with disconnected controller rejected");
    report[31] = 0;
    controller = parse_sony_report(report, sony);
    t.check(controller && controller->transport == PR_TRANSPORT_USB_24G && controller->gauge == 70,
            "Sony USB dongle retains its transport");

    t.check(!from_xinput(0, 0, 0) && !from_xinput(4, 2, 3), "Disconnected and out-of-range XInput slots excluded");
    const auto wired = from_xinput(0, 1, 3);
    t.check(wired && wired->gauge == -1 && !wired->supports_alias, "Wired XInput avoids synthetic full reading");
    const auto wireless = from_xinput(2, 3, 2);
    t.check(wireless && wireless->gauge == 66 && wireless->battery == -1 && std::string_view(wireless->id) == "xinput:2",
            "XInput wireless slots map independently");
    const auto unknown = from_xinput(1, 0xff, 0);
    t.check(unknown && unknown->connected && unknown->gauge == -1, "Unknown XInput battery type remains connected");
    t.check(battery_capacity_percent(0, 50) == 0 && battery_capacity_percent(25, 50) == 50 &&
            battery_capacity_percent(101, 100) == -1 && battery_capacity_percent(1, 0) == -1,
            "Standard class battery validates capacity");

    constexpr auto hid_a = LR"(\\?\hid#vid_054c&pid_0ce6&col01#9&abcd0001&0&0000#{guid})";
    constexpr auto hid_b = LR"(\\?\hid#vid_054c&pid_0ce6&col03#9&abcd0001&0&0002#{guid})";
    constexpr auto hid_c = LR"(\\?\hid#vid_054c&pid_0ce6&col01#9&abcd0002&0&0000#{guid})";
    t.check(physical_hid_group(hid_a) == physical_hid_group(hid_b) &&
            physical_hid_group(hid_a) != physical_hid_group(hid_c), "HID collections group by physical receiver");

    struct Session final : IHidSession {
        std::optional<Report> read(DWORD) override {
            Report data(64);
            data[0] = 1;
            data[30] = 0x06;
            return data;
        }
        bool write(std::span<const uint8_t>, DWORD) override { return false; }
        bool set_feature(std::span<const uint8_t>) override { return false; }
        std::optional<Report> get_feature(uint8_t, size_t) override { return std::nullopt; }
    };
    std::atomic<int> opens{};
    const HidSessionFactory mock = [&opens](const HidDescriptor&, bool read_only) -> std::unique_ptr<IHidSession> {
        if (!read_only) return {};
        ++opens;
        return std::make_unique<Session>();
    };
    sony.group = "one";
    auto second = sony;
    second.id = "same-receiver";
    auto third = sony;
    third.id = "other-receiver";
    third.group = "two";
    const auto device_catalog = Catalog::load();
    const CatalogHidAdapter sony_route(device_catalog, sony_hid);
    const IHidAdapter* const adapters[]{&sony_route};
    const auto probe = probe_hid(std::array{sony, second, third}, adapters, mock, nullptr);
    t.check(probe.size() == 2 && opens == 2 && probe[0].device.gauge == 60 &&
            probe[0].connection_id != probe[1].connection_id, "Registry probes once per receiver with mock sessions");

    const std::array<uint8_t, 18> flydigi{0x08, 0x81, 0x20, 0x2a, 13, 0x0a, 11, 0x0a, 3, 'P', 'a', 'd',
                                           0x18, 1, 0x40, 1, 0x48, 5};
    const auto fly = parse_flydigi_devices(flydigi);
    t.check(fly.size() == 1 && fly[0].device.gauge == 100 && fly[0].device.battery == -1 &&
            fly[0].device.transport == PR_TRANSPORT_USB_WIRED, "Flydigi decodes connected controller tier");
    t.check(parse_flydigi_devices(std::span(flydigi).first(16)).empty(), "Malformed Flydigi frame rejected");
}

void update_commit(Tests& t) {
    TempDir temp;
    const auto image = temp.path / L"PeriRing.exe";
    const auto original = read_file(executable_path());
    t.check(original && atomic_write(image, *original), "Create an isolated test executable");
    if (!original || !std::filesystem::exists(image)) return;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    const bool opened = CreateProcessW(image.c_str(), nullptr, nullptr, nullptr, FALSE,
                                       CREATE_SUSPENDED | CREATE_NO_WINDOW, nullptr,
                                       temp.path.c_str(), &startup, &child) != 0;
    t.check(opened, "Load the test executable with its image still mapped");
    if (!opened) return;
    struct Child {
        Handle process;
        ~Child() {
            TerminateProcess(process.get(), 0);
            WaitForSingleObject(process.get(), 2000);
        }
    } running{Handle(child.hProcess)};
    const Handle thread(child.hThread);
    Handle cancel(CreateEventW(nullptr, TRUE, TRUE, nullptr));
    t.check(!commit_update_executable(image, "MZreplacement", cancel.get()) && read_file(image) == original,
            "Cancel leaves the installed image intact");
    ResetEvent(cancel.get());
    t.check(commit_update_executable(image, "MZreplacement", cancel.get()) && read_file(image) == "MZreplacement",
            "Updater replaces a mapped executable while preserving the old image");
    bool kept = false;
    for (const auto& item : std::filesystem::directory_iterator(temp.path)) {
        if (item.path().extension() == L".old" && read_file(item.path()) == original) kept = true;
    }
    t.check(kept, "Previous running image remains available for recovery");
}

void diagnostics_updates(Tests& t) {
    t.check(sha256("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad" &&
            sha256("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "CNG SHA-256 known vectors");
    t.check(device_key("abc") == "ba7816bf8f01cfea" && device_key("abc") != device_key("abd"), "Device keys are stable");

    const auto stored = store_zip(std::array{ZipEntry{"report.json", "123456789"}});
    t.check(stored && stored->starts_with("PK\x03\x04") && stored->find("PK\x01\x02") != std::string::npos &&
            stored->find("PK\x05\x06") != std::string::npos && stored->substr(14, 4) == "\x26\x39\xf4\xcb",
            "ZIP contains local header, CRC32, central directory and end record");
    t.check(!store_zip(std::array{ZipEntry{"../escape", "bytes"}}), "ZIP exporter rejects paths");
    const auto stored_exe = store_zip(std::array{ZipEntry{"PeriRing.exe", "MZsample"}});
    t.check(stored_exe && extract_update_executable(*stored_exe) == "MZsample", "Stored update executable unpacked");
    t.check(stored && !extract_update_executable(*stored), "Update ZIP requires the exact native executable name");
    constexpr std::string_view compressed_hex =
        "504b0304140000000800fd94875dd6bd127d28000000021c00000c0000005065726952696e672e657865"
        "edc5310d00300800308518d8070906161edccfc7d23e8d5339d377254992244992244992247dd003"
        "504b01021400140000000800fd94875dd6bd127d28000000021c00000c0000000000000000000000800100000000"
        "5065726952696e672e657865504b050600000000010001003a000000520000000000";
    const auto hex = [](char c) { return c >= 'a' ? c - 'a' + 10 : c - '0'; };
    std::string compressed, expected = "MZ";
    for (size_t i = 0; i < compressed_hex.size(); i += 2)
        compressed += static_cast<char>((hex(compressed_hex[i]) << 4) | hex(compressed_hex[i + 1]));
    for (int i = 0; i < 1024; ++i) expected += "battery";
    t.check(extract_update_executable(compressed) == expected, "Deflated portable update ZIP decoded");
    t.check(!extract_update_executable(compressed.substr(0, compressed.size() - 2)), "Truncated ZIP rejected");
    Handle canceled(CreateEventW(nullptr, TRUE, TRUE, nullptr));
    t.check(!extract_update_executable(compressed, canceled.get()), "Archive decoding obeys cancellation");

    t.check(parse_version("v2.10.0") > parse_version("2.9.9") && parse_version(" V2.0.0.0 ") == parse_version("2.0.0"),
            "Numeric comparison accepts v prefix and optional revision");
    for (const auto* invalid : {"2.0", "2.0.0-rc1", "2.0.0.", "2.-1.0", "2.999999999999999999.0", "2.0.0.0.0"})
        t.check(!parse_version(invalid), "Malformed or unstable versions rejected");
    const auto parse = [](std::string_view body) { return parse_release(body, Version{2, 0, 0, 0}, "x64"); };
    const auto release = parse(R"({"tag_name":"v2.1.0","assets":[
      {"name":"PeriRing-v2.1.0-portable-win-arm64.zip","size":42,"browser_download_url":"https://github.com/echoinzephyr/PeriRing/releases/download/v2.1.0/PeriRing-v2.1.0-portable-win-arm64.zip"},
      {"name":"PeriRing-v2.1.0-portable-win-x64.zip","size":1234,"digest":"sha256:aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa","browser_download_url":"https://github.com/echoinzephyr/PeriRing/releases/download/v2.1.0/PeriRing-v2.1.0-portable-win-x64.zip"}]})");
    t.check(release && release->available && release->asset.size == 1234 && release->asset.sha256.size() == 64,
            "Release parser selects native asset for the target architecture");
    const auto wrong = parse(R"({"tag_name":"v2.1.0","assets":[{"name":"PeriRing.exe","size":1234,
      "browser_download_url":"https://github.com/echoinzephyr/PeriRing/releases/download/v2.0.0/PeriRing.exe"}]})");
    t.check(wrong && wrong->available && wrong->asset.url.empty(), "Release URL must match tag");
    const auto draft = parse(R"({"tag_name":"v2.1.0","draft":true})");
    t.check(draft && !draft->available, "Draft release excluded");
    const auto older = parse(R"({"tag_name":"v1.9.0"})");
    t.check(older && !older->available, "Older release excluded");
    t.check(!parse(R"({"tag_name":"latest"})"), "Malformed GitHub version rejected");
    t.check(read_release_digest(std::string(64, 'A') + "  *PeriRing.exe\r\n", "PeriRing.exe") == std::string(64, 'a'),
            "Standard release checksum file formats accepted");

    TempDir temp;
    DebugService debug(temp.path);
    const auto present = now_ms();
    const auto log = temp.path / L"debug" / L"session.jsonl";
    t.check(atomic_write(log, std::string(2 * 1024 * 1024, 'x')), "Log rotation fixture written");
    debug.log(present, "test", "rotation");
    t.check(std::filesystem::file_size(log) < 512 && std::filesystem::exists(temp.path / L"debug" / L"session.jsonl.1"),
            "Log rotates before exceeding 2 MB");
    debug.log(present, "test", "truncated", std::string(66000, 'b'));
    const auto log_text = read_file(log);
    t.check(log_text && log_text->find("\"Truncated\":true") != std::string::npos, "Oversized diagnostic event is bounded");
    const auto archive = debug.export_zip(json::Value::Object{{"Test", true}});
    const auto zip_bytes = read_file(archive);
    t.check(zip_bytes && zip_bytes->starts_with("PK\x03\x04"), "Diagnostic ZIP persists");
    const auto dir = temp.path / L"diagnostics";
    const auto unrelated = dir / L"manual.zip";
    t.check(atomic_write(unrelated, "retained"), "Unrelated file fixture written");
    const auto expired = dir / (L"PeriRing-diagnostics-" + unique_token() + L".zip");
    t.check(atomic_write(expired, "expired"), "Aged archive fixture written");
    const auto old_ticks = static_cast<uint64_t>(present - 8 * day_ms + 11644473600000LL) * 10000;
    const FILETIME old{static_cast<DWORD>(old_ticks), static_cast<DWORD>(old_ticks >> 32)};
    {
        Handle file(CreateFileW(expired.c_str(), FILE_WRITE_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        t.check(file && SetFileTime(file.get(), nullptr, nullptr, &old), "Expired archive timestamp set");
    }
    maintain_cache(temp.path, present);
    t.check(std::filesystem::exists(archive) && !std::filesystem::exists(expired), "Cleanup applies seven-day retention");
    const auto updates = temp.path / L"updates";
    const auto stage = updates / (L"PeriRing-update-" + unique_token());
    t.check(atomic_write(stage / L"nested" / L"child.txt", "owned"), "Update cleanup fixture written");
    {
        Handle lease(CreateFileW((stage / L"active.lock").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr));
        t.check(lease && !remove_update_stage(stage, updates), "Active update lease protects the stage");
    }
    const auto target = temp.path / L"reparse-target";
    const auto link = stage / L"reparse-link";
    t.check(atomic_write(target / L"keep.txt", "keep"), "Reparse target fixture written");
    if (CreateSymbolicLinkW(link.c_str(), target.c_str(),
                            SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        t.check(!plain_path(link) && !remove_update_stage(stage, updates) && std::filesystem::exists(target / L"keep.txt"),
                "Cleanup refuses to traverse a reparse point");
        t.check(RemoveDirectoryW(link.c_str()) != 0, "Test link removed directly");
    }
    t.check(remove_update_stage(stage, updates) && !std::filesystem::exists(stage), "Owned inactive stage is reclaimed");
    maintain_cache(temp.path, present, true);
    t.check(!std::filesystem::exists(log) && !std::filesystem::exists(archive) && read_file(unrelated) == "retained",
            "Manual cleanup preserves unrelated files");
}


struct CoreEvents {
    PrCore* core{};
    Handle snapshot{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    Handle update{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    std::atomic<bool> cancel_check{};
};

void callbacks_snapshot(void* state) {
    const auto* events = static_cast<CoreEvents*>(state);
    if (pr_core_get_devices(events->core, nullptr, 0)) SetEvent(events->snapshot.get());
}

void callbacks_update(const PrUpdateInfo* info, void* state) {
    auto* events = static_cast<CoreEvents*>(state);
    if (info->state == PR_UPDATE_CHECKING && events->cancel_check.load()) pr_core_cancel_update(events->core);
    if (info->state != PR_UPDATE_CHECKING) SetEvent(events->update.get());
}

using CorePtr = std::unique_ptr<PrCore, decltype(&pr_core_destroy)>;

void integration(Tests& t) {
    TempDir temp;
    t.check(atomic_write(temp.path / L"portable.txt", "portable"), "Initialize portable integration fixture");
    const auto app = narrow(temp.path.native());
    CoreEvents events;
    CorePtr core(pr_core_create(app.c_str(), true), pr_core_destroy);
    t.check(core != nullptr, "Preview core created");
    if (!core) return;
    events.core = core.get();
    pr_core_set_callbacks(core.get(), callbacks_snapshot, nullptr, callbacks_update, &events);
    auto* c = core.get();
    char path[512]{};
    t.check(std::string_view(pr_core_version()) == PR_VERSION_STRING && pr_core_get_data_dir(c, path, sizeof(path)) &&
            Path(widen(path)) == temp.path / L"data", "ABI version and portable data directory");
    t.check(!pr_core_get_data_dir(c, path, 3) && !pr_core_get_last_error(c, path, sizeof(path)), "ABI short output and empty error");
    std::array<PrDevice, 5> devices{};
    t.check(pr_core_get_devices(c, nullptr, 40) == 5 && pr_core_get_devices(c, devices.data(), devices.size()) == 5,
            "ABI reports count for null or limited buffers");
    t.check(std::count_if(devices.begin(), devices.end(), [](const auto& d) { return d.connected; }) == 4 &&
            devices[1].battery == 16 && devices[2].transport == PR_TRANSPORT_NEARLINK && devices[2].charging &&
            devices[3].secondary_battery == 68 && devices[3].case_battery == 85 &&
            std::string_view(devices[4].name) == "Sony DualSense", "Preview contains expected online and offline devices");
    PrProviderInfo provider{};
    t.check(pr_core_get_providers(c, &provider, 1) == 2 && provider.name[0], "Provider ABI honors small capacity");
    PrCatalogStats catalog{};
    pr_core_get_catalog_stats(c, &catalog);
    t.check(catalog.device_entry_count == Catalog::load().stats().device_entry_count, "ABI reports registry catalog counts");
    t.check(pr_core_get_journal_devices(c, nullptr, 0) == 5, "Preview supplies online and historical devices");
    t.check(pr_core_get_history(c, "demo:mouse-ax5", 168, nullptr, 0) > 600 &&
            pr_core_get_history(c, "demo:mouse-ax5", 24, nullptr, 0) < 100 &&
            !pr_core_get_history(c, "unsampled", 168, nullptr, 0), "Preview history respects identity and query window");
    PrEnduranceStats endurance{};
    pr_core_get_endurance(c, "demo:mouse-ax5", &endurance);
    t.check(endurance.valid && endurance.last_charged_unix_ms && endurance.drain_pct_per_hour > 0, "Preview exposes endurance");
    t.check(pr_core_get_link_candidates(c, "demo:mouse-ax5", nullptr, 0) == 4, "ABI lists other modes");
    t.check(pr_core_set_device_alias(c, "demo:mouse-ax5", "Office mouse") &&
            pr_core_set_device_icon(c, "demo:mouse-ax5", PR_ICON_STYLUS) &&
            pr_core_set_device_hidden(c, "demo:mouse-ax5", true) &&
            pr_core_set_device_pinned(c, "demo:mouse-ax5", false) &&
            pr_core_set_device_threshold(c, "demo:mouse-ax5", 45), "ABI setters accept valid customizations");
    t.check(WaitForSingleObject(events.snapshot.get(), 100) == WAIT_OBJECT_0, "Snapshot callback can query the core");
    pr_core_get_devices(c, devices.data(), devices.size());
    t.check(std::string_view(devices[0].alias) == "Office mouse" && devices[0].custom_icon == PR_ICON_STYLUS &&
            devices[0].hidden_from_tray && !devices[0].pinned_to_taskbar && devices[0].custom_low_threshold == 45,
            "ABI setters publish a consistent snapshot");
    const std::array<const char*, 2> order{"demo:airpods-pro", "demo:mouse-ax5"};
    t.check(pr_core_reorder_devices(c, order.data(), order.size()), "ABI sets explicit ordering");
    pr_core_get_devices(c, devices.data(), devices.size());
    t.check(std::string_view(devices[0].id) == order[0], "Ordering applies immediately");
    t.check(pr_core_link_device(c, "demo:headset-v9", "demo:mouse-ax5") &&
            pr_core_get_devices(c, nullptr, 0) == 4 &&
            !pr_core_link_device(c, "demo:mouse-ax5", "demo:headset-v9"), "ABI links canonicalize and reject cycles");
    t.check(pr_core_unlink_device(c, "demo:headset-v9") && pr_core_get_devices(c, nullptr, 0) == 5,
            "ABI unlink restores both devices");
    PrPreferences prefs{};
    pr_core_get_preferences(c, &prefs);
    prefs.theme = PR_THEME_LIGHT;
    prefs.refresh_seconds = 15;
    t.check(pr_core_save_preferences(c, &prefs), "ABI saves revised preferences");
    pr_core_get_preferences(c, &prefs);
    t.check(prefs.theme == PR_THEME_LIGHT && prefs.refresh_seconds == 15, "ABI returns updated preferences");

    ResetEvent(events.snapshot.get());
    pr_core_set_session_locked(c, true);
    pr_core_request_scan(c, true);
    t.check(!pr_core_is_refreshing(c) && WaitForSingleObject(events.snapshot.get(), 150) == WAIT_TIMEOUT,
            "Session lock pauses polling");
    const auto prior = pr_core_last_updated_unix_ms(c);
    pr_core_set_session_locked(c, false);
    t.check(WaitForSingleObject(events.snapshot.get(), 3000) == WAIT_OBJECT_0 &&
            pr_core_last_updated_unix_ms(c) >= prior && !pr_core_is_refreshing(c), "Unlock releases a pending scan");
    ResetEvent(events.snapshot.get());
    pr_core_notify_device_change(c);
    t.check(WaitForSingleObject(events.snapshot.get(), 600) == WAIT_TIMEOUT, "Hotplug waits for debounce interval");
    pr_core_notify_device_change(c);
    t.check(WaitForSingleObject(events.snapshot.get(), 1050) == WAIT_TIMEOUT &&
            WaitForSingleObject(events.snapshot.get(), 1700) == WAIT_OBJECT_0, "Latest hotplug resets debounce timer");

    PrUpdateInfo info{};
    pr_core_get_update_info(c, &info);
    t.check(info.state == PR_UPDATE_IDLE && std::string_view(info.current_version) == PR_VERSION_STRING, "Updater initial state");
    events.cancel_check.store(true);
    pr_core_check_updates_async(c, false);
    t.check(WaitForSingleObject(events.update.get(), 2000) == WAIT_OBJECT_0, "Updater cancellation completes asynchronously");
    pr_core_get_update_info(c, &info);
    t.check(info.state == PR_UPDATE_IDLE && std::string_view(info.message) == "Update canceled.", "Cancel stops a queued check");
    t.check(!pr_core_set_autostart(true, "relative.exe"), "Autostart rejects relative executable paths");
    static_cast<void>(pr_core_get_autostart());
    static_cast<void>(pr_core_is_fullscreen_busy());

    const auto report = temp.path / L"report.json";
    t.check(pr_core_write_diagnose_json(c, narrow(report.native()).c_str()), "ABI writes diagnostic JSON");
    const auto json_bytes = read_file(report);
    t.check(json_bytes && json_bytes->find("demo:mouse-ax5") == std::string::npos &&
            json_bytes->find("Office mouse") == std::string::npos && json::parse(*json_bytes).has_value(),
            "Diagnostic output uses hashed keys and omits aliases");
    t.check(pr_core_export_diagnostics(c, path, sizeof(path)), "ABI exports diagnostic ZIP");
    const Path zip(widen(path));
    t.check(read_file(zip).has_value(), "Diagnostic ZIP exists at returned path");
    pr_core_cleanup_diagnostics(c);
    t.check(!std::filesystem::exists(zip) && !std::filesystem::exists(temp.path / L"data" / L"settings.json"),
            "Cleanup reclaims export and preview settings stay in memory");
    pr_core_set_callbacks(c, nullptr, nullptr, nullptr, nullptr);
}

void production_settings(Tests& t) {
    TempDir temp;
    t.check(atomic_write(temp.path / L"portable.txt", ""), "Initialize production settings fixture");
    const auto app = narrow(temp.path.native());
    CorePtr core(pr_core_create(app.c_str(), false), pr_core_destroy);
    t.check(core != nullptr, "Production core starts");
    if (!core) return;
    pr_core_set_session_locked(core.get(), true);
    PrPreferences prefs{};
    pr_core_get_preferences(core.get(), &prefs);
    prefs.debug_mode = true;
    prefs.theme = PR_THEME_DARK;
    t.check(pr_core_save_preferences(core.get(), &prefs) && pr_core_set_device_alias(core.get(), "retained", "Test label"),
            "Production ABI records a preferences transaction");
    core.reset();
    const auto saved = PreferencesStore::load(temp.path / L"data" / L"settings.json");
    const auto alias = saved.aliases.find("retained");
    t.check(saved.values.debug_mode && saved.values.theme == PR_THEME_DARK &&
            alias != saved.aliases.end() && alias->second == "Test label", "Production core flushes persisted settings");
}

} // namespace

void run_storage_alert_tests(Tests& tests) {
    tests.section("JSON and paths", json_paths);
    tests.section("Preferences and device links", preferences);
    tests.section("Battery cache and journal", cache_and_journal);
    tests.section("Alerts", alerts);
    tests.section("Protocol parsers and sessions", protocols);
    tests.section("Diagnostics and updater", diagnostics_updates);
    tests.section("Native update commit", update_commit);
    tests.section("Preview C ABI", integration);
    tests.section("Production settings C ABI", production_settings);
}


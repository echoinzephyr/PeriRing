#include "battery_cache.h"

#include "json_mini.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace pr {
namespace {

int level(const json::Value& value) {
    const auto n = value.integer(-1);
    return n >= 0 && n <= 100 ? static_cast<int>(n) : -1;
}

} // namespace

BatteryCache BatteryCache::load(const Path& file) {
    BatteryCache cache;
    const auto text = read_file(file);
    if (!text) return cache;
    const auto data = json::parse(*text);
    if (!data) return cache;
    for (const auto& item : data->array()) {
        const auto id = item["Id"].string();
        const auto connection = item["ConnectionId"].string();
        if (id.empty() || connection.empty()) continue;
        auto transport = parse_transport(item["Transport"].string());
        const auto enum_value = item["Transport"].integer(-1);
        if (enum_value >= PR_TRANSPORT_UNKNOWN && enum_value <= PR_TRANSPORT_CONTROLLER)
            transport = static_cast<PrTransport>(enum_value);
        auto device = make_device(id, item["Name"].string(), item["Source"].string(), transport);
        device.battery = level(item["Battery"]);
        device.gauge = level(item["Gauge"]);
        device.vendor_display = level(item["VendorDisplay"]);
        device.secondary_battery = level(item["SecondaryBattery"]);
        device.case_battery = level(item["CaseBattery"]);
        device.is_estimated = item["IsEstimated"].boolean();
        copy_text(device.level_description, item["LevelDescription"].string());
        device.updated_unix_ms = item["UpdatedUnixMs"].integer();
        if (!device.updated_unix_ms) device.updated_unix_ms = parse_legacy_timestamp(item["BatteryUpdatedAt"].string());
        if (device.updated_unix_ms <= 0 || (!valid_level(device.battery) && !valid_level(device.gauge))) continue;
        cache.readings_.try_emplace({std::string(connection), device.id}, device);
    }
    cache.prune();
    return cache;
}

std::vector<PrDevice> BatteryCache::apply(std::span<const RawDevice> snapshot, int64_t now) {
    std::vector<PrDevice> result;
    std::set<std::string_view> fresh_ids;
    for (const auto& reading : snapshot) {
        auto device = reading.device;
        if (!device.connected) continue;
        fresh_ids.insert(reading.device.id);
        device.is_cached = false;
        if (valid_level(device.battery) || valid_level(device.gauge)) {
            device.updated_unix_ms = now;
            if (device.receiver_present && !reading.connection_id.empty()) {
                const auto key = std::pair{reading.connection_id, std::string(device.id)};
                const auto it = readings_.find(key);
                const bool changed = it == readings_.end() ||
                    it->second.battery != device.battery ||
                    it->second.gauge != device.gauge ||
                    it->second.vendor_display != device.vendor_display ||
                    it->second.secondary_battery != device.secondary_battery ||
                    it->second.case_battery != device.case_battery ||
                    it->second.charging != device.charging ||
                    it->second.transport != device.transport ||
                    std::strcmp(it->second.name, device.name) != 0 ||
                    std::strcmp(it->second.source, device.source) != 0 ||
                    std::strcmp(it->second.level_description, device.level_description) != 0 ||
                    (now - it->second.updated_unix_ms) >= 5 * 60 * 1000LL;
                if (changed) {
                    readings_.insert_or_assign(key, device);
                    dirty_ = true;
                }
            }
        }
        result.push_back(device);
    }
    std::set<std::string> emitted;
    for (const auto& reading : snapshot) {
        const auto& device = reading.device;
        if (device.connected || fresh_ids.contains(device.id)) continue;
        bool restored = false;
        if (device.receiver_present && !reading.connection_id.empty()) {
            auto it = readings_.lower_bound({reading.connection_id, {}});
            for (; it != readings_.end() && it->first.first == reading.connection_id; ++it) {
                restored = true;
                if (fresh_ids.contains(it->second.id) || !emitted.insert(it->second.id).second) continue;
                auto cached = it->second;
                cached.connected = false;
                cached.receiver_present = true;
                cached.is_cached = true;
                cached.charging = false;
                cached.note[0] = '\0';
                const std::string_view description(cached.level_description);
                if (description.find("充电") != std::string_view::npos ||
                    description.find("Charging") != std::string_view::npos) cached.level_description[0] = '\0';
                result.push_back(cached);
            }
        }
        if (!restored && emitted.insert(device.id).second) result.push_back(device);
    }
    prune();
    return result;
}

void BatteryCache::prune() {
    constexpr size_t limit = 256;
    if (readings_.size() <= limit) return;
    std::vector<decltype(readings_)::iterator> ordered;
    for (auto it = readings_.begin(); it != readings_.end(); ++it) ordered.push_back(it);
    std::stable_sort(ordered.begin(), ordered.end(), [](auto a, auto b) {
        return a->second.updated_unix_ms > b->second.updated_unix_ms;
    });
    for (size_t i = limit; i < ordered.size(); ++i) readings_.erase(ordered[i]);
    dirty_ = true;
}

bool BatteryCache::save(const Path& file) {
    if (!dirty_) return true;
    json::Value::Array data;
    for (const auto& [key, d] : readings_) {
        data.emplace_back(json::Value::Object{
            {"Id", d.id}, {"ConnectionId", key.first}, {"Name", d.name}, {"Source", d.source},
            {"Transport", static_cast<int>(d.transport)}, {"Battery", d.battery}, {"Gauge", d.gauge},
            {"VendorDisplay", d.vendor_display}, {"SecondaryBattery", d.secondary_battery}, {"CaseBattery", d.case_battery},
            {"IsEstimated", d.is_estimated}, {"LevelDescription", d.level_description}, {"UpdatedUnixMs", d.updated_unix_ms}
        });
    }
    if (!atomic_write(file, json::serialize(data))) return false;
    dirty_ = false;
    return true;
}

} // namespace pr

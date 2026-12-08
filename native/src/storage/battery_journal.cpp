#include "battery_journal.h"

#include "json_mini.h"
#include "protocols/protocol_types.h"

#include <algorithm>
#include <tuple>

namespace pr {
namespace {

constexpr int64_t sample_interval_ms = 15 * 60 * 1000;

bool sample_in_range(const PrSample& sample, int64_t now) {
    return sample.timestamp_unix_ms >= now - BatteryJournal::retention_ms && sample.timestamp_unix_ms <= now;
}

int read_level(const json::Value& value, int fallback) {
    const auto n = value.integer(fallback);
    return n >= -1 && n <= 100 ? static_cast<int>(n) : -2;
}

} // namespace

BatteryJournal BatteryJournal::load(const Path& file, int64_t now) {
    BatteryJournal journal;
    const auto text = read_file(file);
    if (!text) return journal;
    const auto data = json::parse(*text);
    if (!data) return journal;
    for (const auto& item : data->array()) {
        const auto id = stable_device_id(item["Id"].string());
        if (id.empty()) continue;
        auto& entry = journal.entries_[id];
        copy_text(entry.device.id, id);
        copy_text(entry.device.name, item["Name"].string());
        entry.device.transport = parse_transport(item["Transport"].string());
        const auto transport = item["Transport"].integer(-1);
        if (transport >= PR_TRANSPORT_UNKNOWN && transport <= PR_TRANSPORT_CONTROLLER)
            entry.device.transport = static_cast<PrTransport>(transport);
        const auto icon = item["Icon"].integer();
        entry.device.icon = icon > PR_ICON_AUTO && icon <= PR_ICON_GENERIC
            ? static_cast<PrDeviceIcon>(icon) : infer_device_icon(entry.device.name, entry.device.transport);
        for (const auto& value : item["Samples"].array()) {
            PrSample s{};
            s.timestamp_unix_ms = value["TimestampUnixMs"].integer();
            if (!s.timestamp_unix_ms) s.timestamp_unix_ms = parse_legacy_timestamp(value["Time"].string());
            s.battery = read_level(value["Percent"], -1);
            s.vendor_display = read_level(value["VendorPercent"], -1);
            s.charging = value["Charging"].boolean();
            s.gap_before = value["StartsSegment"].boolean();
            if (s.timestamp_unix_ms > 0 && valid_level(s.battery) && s.vendor_display >= -1)
                entry.samples.push_back(s);
            else journal.dirty_ = true;
        }
        std::stable_sort(entry.samples.begin(), entry.samples.end(), [](const auto& a, const auto& b) {
            return a.timestamp_unix_ms < b.timestamp_unix_ms;
        });
    }
    journal.prune(now);
    journal.save(file);
    return journal;
}

bool BatteryJournal::save(const Path& file) {
    if (!dirty_) return true;
    json::Value::Array data;
    for (const auto& [id, entry] : entries_) {
        json::Value::Array samples;
        for (const auto& s : entry.samples) {
            samples.emplace_back(json::Value::Object{
                {"TimestampUnixMs", s.timestamp_unix_ms}, {"Percent", s.battery}, {"VendorPercent", s.vendor_display},
                {"Charging", s.charging}, {"StartsSegment", s.gap_before}
            });
        }
        data.emplace_back(json::Value::Object{
            {"Id", id}, {"Name", entry.device.name}, {"Transport", static_cast<int>(entry.device.transport)},
            {"Icon", static_cast<int>(entry.device.icon)}, {"Samples", std::move(samples)}
        });
    }
    if (!atomic_write(file, json::serialize(data))) return false;
    dirty_ = false;
    return true;
}

void BatteryJournal::observe(std::span<const PrDevice> snapshot, int64_t now) {
    prune(now);
    if (now < last_scan_ || now - last_scan_ > maximum_gap_ms) break_continuity();
    std::set<std::string, std::less<>> seen;
    for (const auto& device : snapshot) {
        if (!device.id[0] || !device.connected || device.is_cached || !valid_level(device.battery) ||
            !seen.insert(device.id).second) continue;
        auto& entry = entries_[device.id];
        auto& samples = entry.samples;
        const int vendor = valid_level(device.vendor_display) ? device.vendor_display : -1;
        const bool gap = samples.empty() || !continuous_.contains(device.id);
        if (gap || samples.back().battery != device.battery || samples.back().vendor_display != vendor ||
            samples.back().charging != device.charging || now - samples.back().timestamp_unix_ms >= sample_interval_ms) {
            samples.push_back({now, device.battery, vendor, device.charging, gap});
            dirty_ = true;
        }
        if (std::string_view(entry.device.name) != device.name || entry.device.transport != device.transport ||
            entry.device.icon != device.auto_icon) dirty_ = true;
        copy_text(entry.device.id, device.id);
        copy_text(entry.device.name, device.name);
        entry.device.transport = device.transport;
        entry.device.icon = device.auto_icon;
    }
    continuous_ = std::move(seen);
    last_scan_ = now;
    prune(now);
}

void BatteryJournal::break_continuity() { continuous_.clear(); }

void BatteryJournal::prune(int64_t now) {
    std::vector<decltype(entries_)::iterator> ordered;
    for (auto it = entries_.begin(); it != entries_.end();) {
        auto& samples = it->second.samples;
        if (std::erase_if(samples, [now](const auto& sample) { return !sample_in_range(sample, now); })) dirty_ = true;
        if (samples.size() > max_samples) {
            samples.erase(samples.begin(), samples.end() - static_cast<ptrdiff_t>(max_samples));
            dirty_ = true;
        }
        if (samples.empty()) {
            continuous_.erase(it->first);
            it = entries_.erase(it);
            dirty_ = true;
        } else {
            ordered.push_back(it++);
        }
    }
    std::stable_sort(ordered.begin(), ordered.end(), [](auto a, auto b) {
        return a->second.samples.back().timestamp_unix_ms > b->second.samples.back().timestamp_unix_ms;
    });
    for (size_t i = max_devices; i < ordered.size(); ++i) {
        continuous_.erase(ordered[i]->first);
        entries_.erase(ordered[i]);
        dirty_ = true;
    }
}

std::vector<PrJournalDevice> BatteryJournal::devices(int64_t now) const {
    std::vector<PrJournalDevice> result;
    for (const auto& [id, entry] : entries_) {
        auto device = entry.device;
        for (const auto& s : entry.samples) {
            if (!sample_in_range(s, now)) continue;
            ++device.sample_count;
            device.last_seen_unix_ms = s.timestamp_unix_ms;
            device.last_battery = s.battery;
        }
        if (device.sample_count) result.push_back(device);
    }
    std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.last_seen_unix_ms > b.last_seen_unix_ms;
    });
    return result;
}

std::vector<PrSample> BatteryJournal::history(std::span<const std::string> ids, int64_t now, int window_hours) const {
    struct Observation { std::string_view id; PrSample sample; };
    std::vector<Observation> readings;
    const auto window_ms = window_hours > 0 ? std::min(retention_ms, window_hours * hour_ms) : retention_ms;
    for (const auto& id : ids) {
        const auto it = entries_.find(id);
        if (it == entries_.end()) continue;
        for (const auto& sample : it->second.samples)
            if (sample.timestamp_unix_ms >= now - window_ms && sample.timestamp_unix_ms <= now)
                readings.push_back({id, sample});
    }
    std::stable_sort(readings.begin(), readings.end(), [](const auto& a, const auto& b) {
        return std::tie(a.sample.timestamp_unix_ms, a.id) < std::tie(b.sample.timestamp_unix_ms, b.id);
    });
    std::vector<PrSample> result;
    std::string_view previous_id;
    for (const auto& reading : readings) {
        auto sample = reading.sample;
        if (!result.empty()) {
            const auto& previous = result.back();
            const auto gap = sample.timestamp_unix_ms - previous.timestamp_unix_ms;
            if (!gap && sample.battery == previous.battery && sample.charging == previous.charging) continue;
            sample.gap_before = gap > maximum_gap_ms || (reading.id == previous_id && sample.gap_before);
        } else sample.gap_before = true;
        result.push_back(sample);
        previous_id = reading.id;
    }
    return result;
}

PrEnduranceStats BatteryJournal::summarize(std::span<const PrSample> samples, bool prefer_vendor) {
    PrEnduranceStats result{};
    if (samples.empty()) return result;
    auto level = [prefer_vendor](const PrSample& sample) {
        return prefer_vendor && valid_level(sample.vendor_display) ? sample.vendor_display : sample.battery;
    };
    double discharge_hours = 0;
    double drop_total = 0;
    for (size_t i = 0; i < samples.size(); ++i) {
        const auto& current = samples[i];
        // A vendor bin of 100 can represent a partially charged battery.
        if (current.charging || current.battery == 100) result.last_charged_unix_ms = current.timestamp_unix_ms;
        if (!i || current.gap_before) continue;
        const auto& previous = samples[i - 1];
        if (previous.charging || current.charging || !valid_level(level(previous)) || !valid_level(level(current))) continue;
        const auto elapsed = current.timestamp_unix_ms - previous.timestamp_unix_ms;
        const int drop = level(previous) - level(current);
        if (elapsed > 0 && elapsed <= maximum_gap_ms && drop >= 0) {
            discharge_hours += static_cast<double>(elapsed) / hour_ms;
            drop_total += drop;
        }
    }
    if (discharge_hours < 1 || drop_total < 2) return result;
    result.valid = true;
    result.drain_pct_per_hour = drop_total / discharge_hours;
    if (result.drain_pct_per_hour > 0.05 && !samples.back().charging && valid_level(level(samples.back())))
        result.estimated_hours_left = std::min(720.0, level(samples.back()) / result.drain_pct_per_hour);
    return result;
}

} // namespace pr

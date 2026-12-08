#pragma once

#include "paths.h"
#include "periring_core.h"

#include <map>
#include <set>
#include <span>
#include <vector>

namespace pr {

class BatteryJournal {
public:
    static constexpr int64_t retention_ms = 7 * day_ms;
    static constexpr int64_t maximum_gap_ms = 30 * 60 * 1000;
    static constexpr size_t max_devices = 32;
    static constexpr size_t max_samples = 1024;

    static BatteryJournal load(const Path& file, int64_t now);
    bool save(const Path& file);
    void observe(std::span<const PrDevice> snapshot, int64_t now);
    void break_continuity();
    std::vector<PrJournalDevice> devices(int64_t now) const;
    std::vector<PrSample> history(std::span<const std::string> ids, int64_t now, int window_hours = 0) const;
    static PrEnduranceStats summarize(std::span<const PrSample> samples, bool prefer_vendor);

private:
    struct Entry { PrJournalDevice device{}; std::vector<PrSample> samples; };
    std::map<std::string, Entry, std::less<>> entries_;
    std::set<std::string, std::less<>> continuous_;
    int64_t last_scan_{};
    bool dirty_{};

    void prune(int64_t now);
};

} // namespace pr

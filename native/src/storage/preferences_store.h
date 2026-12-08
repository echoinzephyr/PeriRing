#pragma once

#include "paths.h"
#include "periring_core.h"

#include <map>
#include <set>
#include <span>
#include <vector>

namespace pr {

PrPreferences default_preferences();
PrPreferences normalize_preferences(PrPreferences preferences);
bool valid_threshold(int value);
bool valid_custom_threshold(int value);
bool valid_device_id(std::string_view value);
bool supports_customization(std::string_view id);
std::optional<std::string> normalize_alias(std::string_view value);
bool suggest_device_link(const PrDevice& a, const PrDevice& b);

struct PreferencesStore {
    PrPreferences values = default_preferences();
    std::vector<std::string> order;
    std::set<std::string, std::less<>> hidden;
    std::set<std::string, std::less<>> pinned;
    std::map<std::string, std::string, std::less<>> aliases;
    std::map<std::string, PrDeviceIcon, std::less<>> icons;
    std::map<std::string, int, std::less<>> thresholds;
    std::map<std::string, std::string, std::less<>> links;

    static PreferencesStore load(const Path& file);
    bool save(const Path& file) const;
    void flatten_links();
    std::string canonical(std::string_view id) const;
    std::vector<std::string> linked_ids(std::string_view id) const;
    bool link(std::string_view secondary, std::string_view primary);
    std::vector<PrDevice> present(std::span<const PrDevice> readings) const;
    std::vector<PrLinkCandidate> candidates(std::string_view id, std::span<const PrDevice> readings) const;
};

} // namespace pr

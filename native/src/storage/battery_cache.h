#pragma once

#include "paths.h"
#include "protocols/protocol_types.h"

#include <map>

namespace pr {

class BatteryCache {
public:
    static BatteryCache load(const Path& file);
    std::vector<PrDevice> apply(std::span<const RawDevice> snapshot, int64_t now);
    bool save(const Path& file);

private:
    std::map<std::pair<std::string, std::string>, PrDevice> readings_;
    bool dirty_{};
    void prune();
};

} // namespace pr

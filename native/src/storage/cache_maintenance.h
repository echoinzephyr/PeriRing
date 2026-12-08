#pragma once

#include "paths.h"

namespace pr {

bool remove_update_stage(const Path& stage, const Path& root);
void maintain_cache(const Path& data, int64_t now, bool clear_diagnostics = false);

} // namespace pr

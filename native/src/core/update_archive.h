#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <windows.h>

namespace pr {

std::optional<std::string> extract_update_executable(std::string_view zip, HANDLE stop = nullptr);

} // namespace pr

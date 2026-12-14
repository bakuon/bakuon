#pragma once

#include <string>

namespace bakuon::core {

std::wstring utf8_to_wide(const std::string &text);
std::wstring quote_argument(const std::wstring_view &arg);

} // namespace bakuon::core

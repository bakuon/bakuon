#pragma once

#include <string>

namespace bakuon::platform {

[[nodiscard]] std::string make_local_endpoint();
[[nodiscard]] std::string default_endpoint_for_runtime(const std::string& runtime_id);

} // namespace bakuon::platform

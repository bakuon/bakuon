#include <bakuon/platform/endpoint.hpp>
#include <bakuon/platform/platform.hpp>

namespace bakuon::platform {

std::string make_local_endpoint()
{
    return default_endpoint_for_runtime(platform::make_process_instance_id());
}

std::string default_endpoint_for_runtime(const std::string& id)
{
#if defined(_WIN32)
    return R"(\\.\pipe\bakuon-)" + id;
#else
    return "/tmp/bakuon-" + id + ".sock";
#endif
}

} // namespace bakuon::platform

#include <bakuon/platform/filesystem.hpp>

#if defined(_WIN32)
#    define NOMINMAX
#    include <windows.h>
#else
#    include <unistd.h>
#endif

namespace bakuon::platform {

} // namespace bakuon::platform

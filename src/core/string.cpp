#include <bakuon/core/string.h>

#include <stdexcept>

#if defined(_WIN32)
#    define NOMINMAX
#    include <string>
#    include <windows.h>
#else

#endif

namespace bakuon::core {

std::wstring utf8_to_wide(const std::string &text)
{
#if defined(_WIN32)
    if (text.empty())
        return {};

    const int count = MultiByteToWideChar(CP_UTF8,
                                          MB_ERR_INVALID_CHARS,
                                          text.data(),
                                          static_cast<int>(text.size()),
                                          nullptr,
                                          0);
    if (count <= 0) {
        throw std::runtime_error("Invalid UTF-8 process argument");
    }

    std::wstring result(static_cast<std::size_t>(count), L'\0');
    if (MultiByteToWideChar(CP_UTF8,
                            MB_ERR_INVALID_CHARS,
                            text.data(),
                            static_cast<int>(text.size()),
                            result.data(),
                            count)
        != count) {
        throw std::runtime_error("UTF-8 conversion failed");
    }
    return result;
#endif
    /// TODO: Implement
    return {};
}

// quote slashs / quote path // normalize path
std::wstring quote_argument(const std::wstring_view &arg)
{
#if defined(_WIN32)
    std::wstring out     = L"\"";
    std::size_t  slashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++slashes;
            continue;
        }
        if (ch == L'\"') {
            out.append(slashes * 2 + 1, L'\\');
            out.push_back(L'\"');
            slashes = 0;
            continue;
        }
        out.append(slashes, L'\\');
        slashes = 0;
        out.push_back(ch);
    }
    out.append(slashes * 2, L'\\');
    out.push_back(L'\"');
    return out;
#endif
    /// TODO: Implement
    return {};
}

} // namespace bakuon::core

#include <bakuon/platform/runtime_lock.hpp>

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace {

void require(bool condition, std::string_view message)
{
    if (!condition) {
        std::cerr << message << '\n';
        std::exit(EXIT_FAILURE);
    }
}

} // namespace

int main()
{
    bakuon::platform::RuntimeLock first;
    bakuon::platform::RuntimeLock second;

    const auto first_status = first.acquire("runtime-lock-unit-test");
    require(static_cast<bool>(first_status), "first Runtime lock acquisition failed");
    require(first.owns_lock(), "first Runtime lock does not report ownership");

    const auto duplicate_status = first.acquire("runtime-lock-unit-test");
    require(!duplicate_status, "same object unexpectedly acquired the lock twice");

    const auto second_status = second.acquire("runtime-lock-unit-test");
    require(!second_status, "second Runtime lock acquisition was not excluded");
    require(!second.owns_lock(), "second Runtime lock reports ownership after rejection");

    first.release();
    require(!first.owns_lock(), "released Runtime lock still reports ownership");

    const auto reacquire_status = second.acquire("runtime-lock-unit-test");
    require(static_cast<bool>(reacquire_status),
            "Runtime lock could not be acquired after release");
    require(second.owns_lock(), "reacquired Runtime lock does not report ownership");

    bakuon::platform::RuntimeLock invalid;
    const auto invalid_status = invalid.acquire("../invalid");
    require(!invalid_status, "invalid Runtime lock name was accepted");

    return EXIT_SUCCESS;
}

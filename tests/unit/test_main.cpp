#include <bakuon/core/version.hpp>
#include <bakuon/ipc/local_channel.hpp>
#include <bakuon/platform/platform.hpp>
#include <bakuon/platform/shared_memory.hpp>

#include <cstdlib>
#include <cstring>
#include <iostream>

#define CHECK(x) \
    do { \
        if (!(x)) { \
            std::cerr << "FAIL: " #x << " at " << __LINE__ << '\n'; \
            return EXIT_FAILURE; \
        } \
    } while (false)

int main()
{
    CHECK(bakuon::core::version() == "0.1.0");
    const auto info = bakuon::platform::query_platform();
    CHECK(!info.os.empty());
    CHECK(!info.architecture.empty());
    CHECK(!info.compiler.empty());

    auto a = bakuon::platform::make_process_instance_id(),
         b = bakuon::platform::make_process_instance_id();
    CHECK(!a.empty() && a != b);

    bakuon::platform::SharedMemoryError error{};
    auto shm = bakuon::platform::SharedMemory::create("bakuon_unit_test_segment", 1024, error);
    CHECK(shm);
    CHECK(error == bakuon::platform::SharedMemoryError::None);
    CHECK(shm.contains(0, 1024));
    CHECK(shm.contains(1024, 0));
    CHECK(!shm.contains(1023, 2));

    constexpr char payload[] = "shared-memory-ok";
    std::memcpy(shm.data(), payload, sizeof(payload));
    CHECK(std::strcmp(static_cast<const char*>(shm.data()), payload) == 0);
    auto second_mapping = bakuon::platform::SharedMemory::open("bakuon_unit_test_segment",
                                                               1024,
                                                               error);
    CHECK(second_mapping);
    CHECK(std::strcmp(static_cast<const char*>(second_mapping.data()), payload) == 0);

    auto duplicate = bakuon::platform::SharedMemory::create("bakuon_unit_test_segment", 1024, error);
    CHECK(!duplicate);
    CHECK(error == bakuon::platform::SharedMemoryError::AlreadyExists);

    auto e = bakuon::ipc::make_envelope();
    e.mutable_command()->set_kind(bakuon::protocol::v1::Command::PING);
    std::string bytes;
    CHECK(e.SerializeToString(&bytes));
    bakuon::protocol::v1::Envelope decoded;
    CHECK(decoded.ParseFromString(bytes));
    CHECK(decoded.command().kind() == bakuon::protocol::v1::Command::PING);

    std::cout << "All unit checks passed\n";
    return EXIT_SUCCESS;
}

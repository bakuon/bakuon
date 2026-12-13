cmake_minimum_required(VERSION 3.25)

project(
    bakuon
    VERSION 0.1.0
    LANGUAGES CXX
)

option(BAKUON_BUILD_TESTS "Build tests" ON)
option(BAKUON_ENABLE_WARNINGS "Enable strict project warnings" ON)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(CTest)

find_package(Threads REQUIRED)
find_package(Boost 1.86 REQUIRED)
find_package(Protobuf 5.27 REQUIRED)

add_library(bakuon_warnings INTERFACE)
add_library(bakuon::warnings ALIAS bakuon_warnings)
if(BAKUON_ENABLE_WARNINGS)
    if(MSVC)
        target_compile_options(bakuon_warnings INTERFACE /W4 /permissive- /Zc:__cplusplus)
    else()
        target_compile_options(
            bakuon_warnings
            INTERFACE -Wall
                      -Wextra
                      -Wpedantic
                      -Wconversion
                      -Wsign-conversion
        )
    endif()
endif()

# bakuon protocol
set(PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(GLOB_RECURSE PROTO_FILES ${CMAKE_CURRENT_SOURCE_DIR}/protocols/bakuon/protocol/v1/*.proto)
add_library(bakuon_protocol)
add_library(bakuon::protocol ALIAS bakuon_protocol)
protobuf_generate(
    TARGET
    bakuon_protocol
    LANGUAGE
    cpp
    PROTOC_OUT_DIR
    ${PROTO_GEN_DIR}
    IMPORT_DIRS
    ${CMAKE_CURRENT_SOURCE_DIR}/protocols
    PROTOS
    ${PROTO_FILES}
)
message(STATUS "protos generated dir: " ${PROTO_GEN_DIR})
target_include_directories(
    bakuon_protocol
    PUBLIC $<BUILD_INTERFACE:${PROTO_GEN_DIR}>
)
target_link_libraries(
    bakuon_protocol
    PUBLIC protobuf::libprotobuf
)

# bakuon core
add_library(bakuon_core src/core/version.cpp)
add_library(bakuon::core ALIAS bakuon_core)
target_include_directories(
    bakuon_core
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(
    bakuon_core
    PRIVATE bakuon::warnings
)

# bakuon platform
add_library(
    bakuon_platform
    src/platform/clock.cpp
    src/platform/endpoint.cpp
    src/platform/platform.cpp
    src/platform/process.cpp
    src/platform/shared_memory.cpp
)
add_library(bakuon::platform ALIAS bakuon_platform)
target_include_directories(
    bakuon_platform
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(
    bakuon_platform
    PUBLIC bakuon::core Threads::Threads
    PRIVATE bakuon::warnings
)

# bakuon ipc
add_library(bakuon_ipc src/ipc/framing.cpp src/ipc/local_channel.cpp)
add_library(bakuon::ipc ALIAS bakuon_ipc)
target_include_directories(
    bakuon_ipc
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(
    bakuon_ipc
    PUBLIC bakuon::protocol bakuon::platform Boost::headers
)

# bakuon supervisor
add_library(bakuon_supervisor src/process/supervisor.cpp)
add_library(bakuon::supervisor ALIAS bakuon_supervisor)
target_include_directories(
    bakuon_supervisor
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(
    bakuon_supervisor
    PUBLIC bakuon::ipc bakuon::platform
)

# bakuon cli executable
add_executable(bakuon-cli apps/cli/main.cpp)
target_link_libraries(
    bakuon-cli
    PRIVATE bakuon::core
            bakuon::supervisor
            bakuon::ipc
            bakuon::platform
            bakuon::warnings
)

# bakuon supervisor executable
add_executable(bakuon_process_supervisor apps/supervisor/main.cpp)
set_target_properties(bakuon_process_supervisor PROPERTIES OUTPUT_NAME bakuon)
target_link_libraries(
    bakuon_process_supervisor
    PRIVATE bakuon::supervisor bakuon::warnings
)

# bakuon worker executable
add_executable(bakuon_worker apps/worker/main.cpp)
set_target_properties(bakuon_worker PROPERTIES OUTPUT_NAME worker)
target_link_libraries(
    bakuon_worker
    PRIVATE bakuon::ipc bakuon::warnings
)

if(BAKUON_BUILD_TESTS)
    add_executable(bakuon-tests tests/unit/test_main.cpp)
    target_link_libraries(
        bakuon-tests
        PRIVATE bakuon::core
                bakuon::protocol
                bakuon::ipc
                bakuon::platform
                bakuon::warnings
    )
    add_test(NAME bakuon.unit COMMAND bakuon-tests)
endif()

install(
    TARGETS bakuon_core bakuon_platform bakuon-cli
)
install(
    DIRECTORY include/
    DESTINATION include
)

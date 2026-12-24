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

set(PROTO_GEN_DIR ${CMAKE_CURRENT_BINARY_DIR}/protocols)
file(GLOB_RECURSE PROTO_FILES ${CMAKE_CURRENT_SOURCE_DIR}/protocols/bakuon/protocol/v1/*.proto)
add_library(bakuon_protocol)
add_library(bakuon::protocol ALIAS bakuon_protocol)
protobuf_generate(
    TARGET bakuon_protocol
    LANGUAGE cpp
    PROTOC_OUT_DIR ${PROTO_GEN_DIR}
    IMPORT_DIRS ${CMAKE_CURRENT_SOURCE_DIR}/protocols
    PROTOS ${PROTO_FILES}
)
target_include_directories(bakuon_protocol PUBLIC $<BUILD_INTERFACE:${PROTO_GEN_DIR}>)
target_link_libraries(bakuon_protocol PUBLIC protobuf::libprotobuf)

add_library(bakuon_core src/core/version.cpp)
add_library(bakuon::core ALIAS bakuon_core)
target_include_directories(
    bakuon_core
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_core PRIVATE bakuon::warnings)

add_library(
    bakuon_platform
    src/platform/clock.cpp
    src/platform/endpoint.cpp
    src/platform/platform.cpp
    src/platform/process.cpp
    src/platform/process_liveness_token.cpp
    src/platform/process_termination.cpp
    src/platform/runtime_lock.cpp
    src/platform/native_handle.cpp
    src/platform/handle_broker.cpp
    src/platform/native_handle_registry.cpp
    src/platform/native_handle_sideband.cpp
    src/platform/shared_memory.cpp
)
add_library(bakuon::platform ALIAS bakuon_platform)
target_include_directories(
    bakuon_platform
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_platform PUBLIC bakuon::core Threads::Threads PRIVATE bakuon::warnings)

add_library(bakuon_memory src/memory/shared_memory_segment.cpp src/memory/data_plane.cpp)
add_library(bakuon::memory ALIAS bakuon_memory)
target_include_directories(
    bakuon_memory
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_memory PUBLIC bakuon::platform PRIVATE bakuon::warnings)

add_library(bakuon_resource src/resource/resource_registry.cpp)
add_library(bakuon::resource ALIAS bakuon_resource)
target_include_directories(
    bakuon_resource
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_resource PUBLIC Threads::Threads PRIVATE bakuon::warnings)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_link_libraries(bakuon_memory PUBLIC atomic)
endif()

if(WIN32)
    set(BAKUON_IPC_PLATFORM_SOURCE src/ipc/local_channel_windows.cpp)
else()
    set(BAKUON_IPC_PLATFORM_SOURCE src/ipc/local_channel_posix.cpp)
endif()

add_library(
    bakuon_ipc
    src/ipc/async_framed_channel.cpp
    src/ipc/framing.cpp
    src/ipc/local_channel.cpp
    src/ipc/native_handle_revocation.cpp
    ${BAKUON_IPC_PLATFORM_SOURCE}
)
add_library(bakuon::ipc ALIAS bakuon_ipc)
target_include_directories(
    bakuon_ipc
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_ipc PUBLIC bakuon::protocol bakuon::platform Boost::headers)
target_link_libraries(bakuon_ipc PRIVATE bakuon::warnings)

add_library(
    bakuon_supervisor
    src/process/supervisor.cpp
    src/process/restart_policy.cpp
    src/process/native_handle_transfer_registry.cpp
    src/process/recovery_manifest.cpp
)
add_library(bakuon::supervisor ALIAS bakuon_supervisor)
target_include_directories(
    bakuon_supervisor
    PUBLIC $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include> $<INSTALL_INTERFACE:include>
)
target_link_libraries(bakuon_supervisor PUBLIC bakuon::ipc bakuon::platform bakuon::resource)
target_link_libraries(bakuon_supervisor PRIVATE bakuon::memory bakuon::warnings)

add_executable(bakuon-cli apps/cli/main.cpp)
target_link_libraries(
    bakuon-cli
    PRIVATE bakuon::core bakuon::supervisor bakuon::ipc bakuon::platform bakuon::warnings
)

add_executable(bakuon_process_supervisor apps/supervisor/main.cpp)
set_target_properties(bakuon_process_supervisor PROPERTIES OUTPUT_NAME bakuon)
target_link_libraries(bakuon_process_supervisor PRIVATE bakuon::supervisor bakuon::warnings)

add_executable(bakuon_worker apps/worker/main.cpp)
set_target_properties(bakuon_worker PROPERTIES OUTPUT_NAME worker)
target_link_libraries(bakuon_worker PRIVATE bakuon::ipc bakuon::warnings)

if(BAKUON_BUILD_TESTS)
    target_compile_definitions(bakuon_supervisor PRIVATE BAKUON_TEST_FAULT_INJECTION=1)

    add_executable(bakuon-recovery-manifest-tests tests/unit/test_recovery_manifest.cpp)
    target_link_libraries(bakuon-recovery-manifest-tests PRIVATE bakuon::supervisor bakuon::warnings)
    add_test(NAME bakuon.supervisor.recovery_manifest COMMAND bakuon-recovery-manifest-tests)
    set_tests_properties(bakuon.supervisor.recovery_manifest PROPERTIES TIMEOUT 10)

    add_executable(bakuon-supervisor-hard-crash-recovery-integration
                   tests/integration/test_supervisor_hard_crash_recovery.cpp)
    target_link_libraries(
        bakuon-supervisor-hard-crash-recovery-integration
        PRIVATE bakuon::supervisor bakuon::memory bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-hard-crash-recovery-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.hard_crash_recovery.integration
        COMMAND bakuon-supervisor-hard-crash-recovery-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(
        bakuon.supervisor.hard_crash_recovery.integration
        PROPERTIES TIMEOUT 120
    )

    add_executable(bakuon-supervisor-runtime-lock-integration
                   tests/integration/test_supervisor_runtime_lock.cpp)
    target_link_libraries(bakuon-supervisor-runtime-lock-integration
                          PRIVATE bakuon::supervisor bakuon::warnings)
    add_dependencies(bakuon-supervisor-runtime-lock-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.runtime_lock.integration
        COMMAND bakuon-supervisor-runtime-lock-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(bakuon.supervisor.runtime_lock.integration PROPERTIES TIMEOUT 30)

    add_executable(bakuon-process-identity-tests tests/unit/test_process_identity.cpp)
    target_link_libraries(bakuon-process-identity-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.process_identity COMMAND bakuon-process-identity-tests)
    set_tests_properties(bakuon.platform.process_identity PROPERTIES TIMEOUT 10)

    add_executable(bakuon-process-liveness-token-tests tests/unit/test_process_liveness_token.cpp)
    target_link_libraries(bakuon-process-liveness-token-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.process_liveness_token COMMAND bakuon-process-liveness-token-tests)
    set_tests_properties(bakuon.platform.process_liveness_token PROPERTIES TIMEOUT 15)

    add_executable(bakuon-process-termination-tests tests/unit/test_process_termination.cpp)
    target_link_libraries(bakuon-process-termination-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.process_termination COMMAND bakuon-process-termination-tests)
    set_tests_properties(bakuon.platform.process_termination PROPERTIES TIMEOUT 10)

    add_executable(bakuon-runtime-lock-tests tests/unit/test_runtime_lock.cpp)
    target_link_libraries(bakuon-runtime-lock-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.runtime_lock COMMAND bakuon-runtime-lock-tests)
    set_tests_properties(bakuon.platform.runtime_lock PROPERTIES TIMEOUT 10)

    add_executable(bakuon-restart-policy-tests tests/unit/test_restart_policy.cpp)
    target_link_libraries(bakuon-restart-policy-tests PRIVATE bakuon::supervisor bakuon::warnings)
    add_test(NAME bakuon.restart_policy COMMAND bakuon-restart-policy-tests)

    add_executable(bakuon-native-handle-transfer-registry-tests
                   tests/unit/test_native_handle_transfer_registry.cpp)
    target_link_libraries(bakuon-native-handle-transfer-registry-tests
                          PRIVATE bakuon::supervisor bakuon::warnings)
    add_test(NAME bakuon.supervisor.native_handle_transfer_registry
             COMMAND bakuon-native-handle-transfer-registry-tests)
    set_tests_properties(bakuon.supervisor.native_handle_transfer_registry
                         PROPERTIES TIMEOUT 15)

    add_executable(bakuon-tests tests/unit/test_main.cpp)
    target_link_libraries(
        bakuon-tests
        PRIVATE bakuon::core bakuon::protocol bakuon::ipc bakuon::platform bakuon::memory bakuon::warnings
    )
    add_test(NAME bakuon.unit COMMAND bakuon-tests)

    add_executable(bakuon-async-ipc-tests tests/unit/test_async_framed_channel.cpp)
    target_link_libraries(bakuon-async-ipc-tests PRIVATE bakuon::ipc bakuon::warnings)
    add_test(NAME bakuon.async_ipc COMMAND bakuon-async-ipc-tests)

    add_executable(bakuon-async-ipc-stress-tests
                   tests/unit/test_async_framed_channel_stress.cpp)
    target_link_libraries(bakuon-async-ipc-stress-tests
                          PRIVATE bakuon::ipc bakuon::warnings)
    add_test(NAME bakuon.async_ipc.stress COMMAND bakuon-async-ipc-stress-tests)
    set_tests_properties(bakuon.async_ipc.stress PROPERTIES TIMEOUT 30)

    add_executable(bakuon_test_drop_heartbeat_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_drop_heartbeat_worker
                               PRIVATE BAKUON_TEST_DROP_HEARTBEATS=1)
    target_link_libraries(bakuon_test_drop_heartbeat_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_stale_generation_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_stale_generation_worker
                               PRIVATE BAKUON_TEST_STALE_HEARTBEAT_GENERATION=1)
    target_link_libraries(bakuon_test_stale_generation_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_disconnect_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_disconnect_worker
                               PRIVATE BAKUON_TEST_DISCONNECT_ON_FIRST_PING=1)
    target_link_libraries(bakuon_test_disconnect_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_wrong_handshake_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_wrong_handshake_worker
                               PRIVATE BAKUON_TEST_WRONG_HANDSHAKE_GENERATION=1)
    target_link_libraries(bakuon_test_wrong_handshake_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_exit_on_ping_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_exit_on_ping_worker
                               PRIVATE BAKUON_TEST_EXIT_ON_PING=1)
    target_link_libraries(bakuon_test_exit_on_ping_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_delayed_ping_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_delayed_ping_worker
                               PRIVATE BAKUON_TEST_DELAY_PING_RESPONSE=1)
    target_link_libraries(bakuon_test_delayed_ping_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_bad_replacement_handshake_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_bad_replacement_handshake_worker
                               PRIVATE BAKUON_TEST_WRONG_REPLACEMENT_HANDSHAKE=1)
    target_link_libraries(bakuon_test_bad_replacement_handshake_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_ignore_shutdown_worker apps/worker/main.cpp)
    target_compile_definitions(bakuon_test_ignore_shutdown_worker
                               PRIVATE BAKUON_TEST_IGNORE_SHUTDOWN=1)
    target_link_libraries(bakuon_test_ignore_shutdown_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_ambiguous_handle_worker apps/worker/main.cpp)
    target_compile_definitions(
        bakuon_test_ambiguous_handle_worker
        PRIVATE BAKUON_TEST_EXIT_AFTER_HANDLE_IMPORT_ON_FIRST_GENERATION=1
    )
    target_link_libraries(bakuon_test_ambiguous_handle_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon_test_consumer_crash_worker apps/worker/main.cpp)
    target_compile_definitions(
        bakuon_test_consumer_crash_worker
        PRIVATE BAKUON_TEST_EXIT_AFTER_HANDLE_ACK_ON_FIRST_GENERATION=1
    )
    target_link_libraries(bakuon_test_consumer_crash_worker
                          PRIVATE bakuon::ipc bakuon::warnings)

    add_executable(bakuon-shared-memory-integration
                   tests/integration/test_shared_memory_segment.cpp)
    target_link_libraries(
        bakuon-shared-memory-integration
        PRIVATE bakuon::memory bakuon::platform bakuon::warnings
    )
    add_test(NAME bakuon.shared_memory.integration COMMAND bakuon-shared-memory-integration)
    set_tests_properties(bakuon.shared_memory.integration PROPERTIES TIMEOUT 15)

    add_executable(bakuon-memory-data-plane-tests tests/unit/test_memory_data_plane.cpp)
    target_link_libraries(
        bakuon-memory-data-plane-tests
        PRIVATE bakuon::memory bakuon::platform bakuon::warnings
    )
    add_test(NAME bakuon.memory.data_plane.unit COMMAND bakuon-memory-data-plane-tests)
    set_tests_properties(bakuon.memory.data_plane.unit PROPERTIES TIMEOUT 15)

    add_executable(bakuon-resource-registry-tests tests/unit/test_resource_registry.cpp)
    target_link_libraries(bakuon-resource-registry-tests PRIVATE bakuon::resource bakuon::warnings)
    add_test(NAME bakuon.resource.registry COMMAND bakuon-resource-registry-tests)
    set_tests_properties(bakuon.resource.registry PROPERTIES TIMEOUT 15)

    add_executable(bakuon-supervisor-resource-recovery-integration
                   tests/integration/test_supervisor_resource_recovery.cpp)
    target_link_libraries(
        bakuon-supervisor-resource-recovery-integration
        PRIVATE bakuon::supervisor bakuon::resource bakuon::memory bakuon::platform bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-resource-recovery-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.resource_recovery.integration
        COMMAND bakuon-supervisor-resource-recovery-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(bakuon.supervisor.resource_recovery.integration PROPERTIES TIMEOUT 20)

    add_executable(bakuon-supervisor-manifest-failure-integration
                   tests/integration/test_supervisor_manifest_failure.cpp)
    target_link_libraries(
        bakuon-supervisor-manifest-failure-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-manifest-failure-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.manifest_failure.integration
        COMMAND bakuon-supervisor-manifest-failure-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(bakuon.supervisor.manifest_failure.integration PROPERTIES TIMEOUT 20)

    add_executable(bakuon-supervisor-corrupt-manifest-integration
                   tests/integration/test_supervisor_corrupt_manifest.cpp)
    target_link_libraries(
        bakuon-supervisor-corrupt-manifest-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-corrupt-manifest-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.corrupt_manifest.integration
        COMMAND bakuon-supervisor-corrupt-manifest-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(bakuon.supervisor.corrupt_manifest.integration PROPERTIES TIMEOUT 20)

    add_executable(bakuon-resource-crash-recovery-integration
                   tests/integration/test_resource_crash_recovery.cpp)
    target_link_libraries(
        bakuon-resource-crash-recovery-integration
        PRIVATE bakuon::resource bakuon::platform bakuon::warnings
    )
    add_test(
        NAME bakuon.resource.crash_recovery.integration
        COMMAND bakuon-resource-crash-recovery-integration
    )
    set_tests_properties(bakuon.resource.crash_recovery.integration PROPERTIES TIMEOUT 15)

    add_executable(bakuon-handle-broker-tests tests/unit/test_handle_broker.cpp)
    target_link_libraries(bakuon-handle-broker-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.handle_broker COMMAND bakuon-handle-broker-tests)
    set_tests_properties(bakuon.platform.handle_broker PROPERTIES TIMEOUT 15)

    add_executable(bakuon-native-handle-sideband-tests tests/unit/test_native_handle_sideband.cpp)
    target_link_libraries(bakuon-native-handle-sideband-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.native_handle_sideband COMMAND bakuon-native-handle-sideband-tests)
    set_tests_properties(bakuon.platform.native_handle_sideband PROPERTIES TIMEOUT 15)

    add_executable(bakuon-native-handle-registry-tests tests/unit/test_native_handle_registry.cpp)
    target_link_libraries(bakuon-native-handle-registry-tests PRIVATE bakuon::platform bakuon::warnings)
    add_test(NAME bakuon.platform.native_handle_registry COMMAND bakuon-native-handle-registry-tests)
    set_tests_properties(bakuon.platform.native_handle_registry PROPERTIES TIMEOUT 15)

    add_executable(bakuon-native-handle-revocation-tests tests/unit/test_native_handle_revocation.cpp)
    target_link_libraries(bakuon-native-handle-revocation-tests PRIVATE bakuon::ipc bakuon::warnings)
    add_test(NAME bakuon.platform.native_handle_revocation COMMAND bakuon-native-handle-revocation-tests)
    set_tests_properties(bakuon.platform.native_handle_revocation PROPERTIES TIMEOUT 15)

    add_executable(bakuon-supervisor-native-handle-transfer-integration
                   tests/integration/test_supervisor_native_handle_transfer.cpp)
    target_link_libraries(
        bakuon-supervisor-native-handle-transfer-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-native-handle-transfer-integration bakuon_worker)
    add_test(
        NAME bakuon.supervisor.native_handle_transfer.integration
        COMMAND bakuon-supervisor-native-handle-transfer-integration $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(
        bakuon.supervisor.native_handle_transfer.integration
        PROPERTIES TIMEOUT 30
    )

    add_executable(bakuon-supervisor-ambiguous-handle-transfer-integration
                   tests/integration/test_supervisor_ambiguous_handle_transfer.cpp)
    target_link_libraries(
        bakuon-supervisor-ambiguous-handle-transfer-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(
        bakuon-supervisor-ambiguous-handle-transfer-integration
        bakuon_test_ambiguous_handle_worker
    )
    add_test(
        NAME bakuon.supervisor.ambiguous_handle_transfer.integration
        COMMAND bakuon-supervisor-ambiguous-handle-transfer-integration
                $<TARGET_FILE:bakuon_test_ambiguous_handle_worker>
    )
    set_tests_properties(
        bakuon.supervisor.ambiguous_handle_transfer.integration
        PROPERTIES TIMEOUT 30
    )

    add_executable(bakuon-supervisor-consumer-crash-recovery-integration
                   tests/integration/test_supervisor_consumer_crash_recovery.cpp)
    target_link_libraries(
        bakuon-supervisor-consumer-crash-recovery-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(
        bakuon-supervisor-consumer-crash-recovery-integration
        bakuon_test_consumer_crash_worker
    )
    add_test(
        NAME bakuon.supervisor.consumer_crash_recovery.integration
        COMMAND bakuon-supervisor-consumer-crash-recovery-integration
                $<TARGET_FILE:bakuon_test_consumer_crash_worker>
    )
    set_tests_properties(
        bakuon.supervisor.consumer_crash_recovery.integration
        PROPERTIES TIMEOUT 30
    )

    add_executable(bakuon-supervisor-multi-consumer-crash-recovery-integration
                   tests/integration/test_supervisor_multi_consumer_crash_recovery.cpp)
    target_link_libraries(
        bakuon-supervisor-multi-consumer-crash-recovery-integration
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(
        bakuon-supervisor-multi-consumer-crash-recovery-integration
        bakuon_test_consumer_crash_worker
    )
    add_test(
        NAME bakuon.supervisor.multi_consumer_crash_recovery.integration
        COMMAND bakuon-supervisor-multi-consumer-crash-recovery-integration
                $<TARGET_FILE:bakuon_test_consumer_crash_worker>
    )
    set_tests_properties(
        bakuon.supervisor.multi_consumer_crash_recovery.integration
        PROPERTIES TIMEOUT 35
    )

    add_executable(bakuon-supervisor-multi-owner-transfer-revoke-stress
                   tests/integration/test_supervisor_multi_owner_transfer_revoke_stress.cpp)
    target_link_libraries(
        bakuon-supervisor-multi-owner-transfer-revoke-stress
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-multi-owner-transfer-revoke-stress bakuon_worker)
    add_test(
        NAME bakuon.supervisor.multi_owner_transfer_revoke_stress.integration
        COMMAND bakuon-supervisor-multi-owner-transfer-revoke-stress
                $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(
        bakuon.supervisor.multi_owner_transfer_revoke_stress.integration
        PROPERTIES TIMEOUT 45
    )

    add_executable(bakuon-supervisor-transfer-lifecycle-soak
                   tests/integration/test_supervisor_transfer_lifecycle_soak.cpp)
    target_link_libraries(
        bakuon-supervisor-transfer-lifecycle-soak
        PRIVATE bakuon::supervisor bakuon::platform bakuon::resource bakuon::warnings
    )
    add_dependencies(bakuon-supervisor-transfer-lifecycle-soak bakuon_worker)
    add_test(
        NAME bakuon.supervisor.transfer_lifecycle_soak.integration
        COMMAND bakuon-supervisor-transfer-lifecycle-soak $<TARGET_FILE:bakuon_worker>
    )
    set_tests_properties(
        bakuon.supervisor.transfer_lifecycle_soak.integration
        PROPERTIES TIMEOUT 120
    )

    add_executable(bakuon-memory-slot-recovery-integration
                   tests/integration/test_shared_memory_slot_recovery.cpp)
    target_link_libraries(
        bakuon-memory-slot-recovery-integration
        PRIVATE bakuon::memory bakuon::platform bakuon::warnings
    )
    add_test(
        NAME bakuon.memory.slot_recovery.integration
        COMMAND bakuon-memory-slot-recovery-integration
    )
    set_tests_properties(bakuon.memory.slot_recovery.integration PROPERTIES TIMEOUT 15)

    add_executable(bakuon-memory-data-plane-integration
                   tests/integration/test_shared_memory_data_plane.cpp)
    target_link_libraries(
        bakuon-memory-data-plane-integration
        PRIVATE bakuon::memory bakuon::platform bakuon::warnings
    )
    add_test(
        NAME bakuon.memory.data_plane.integration
        COMMAND bakuon-memory-data-plane-integration
    )
    set_tests_properties(bakuon.memory.data_plane.integration PROPERTIES TIMEOUT 15)

    add_executable(bakuon-control-integration tests/integration/test_control_runtime.cpp)
    target_link_libraries(
        bakuon-control-integration
        PRIVATE bakuon::supervisor bakuon::ipc bakuon::platform bakuon::warnings
    )
    add_dependencies(bakuon-control-integration bakuon_worker
                     bakuon_test_drop_heartbeat_worker
                     bakuon_test_stale_generation_worker
                     bakuon_test_disconnect_worker
                     bakuon_test_wrong_handshake_worker
                     bakuon_test_exit_on_ping_worker
                     bakuon_test_delayed_ping_worker
                     bakuon_test_bad_replacement_handshake_worker
                     bakuon_test_ignore_shutdown_worker)
    add_test(
        NAME bakuon.control.integration
        COMMAND bakuon-control-integration $<TARGET_FILE:bakuon_worker>
                $<TARGET_FILE:bakuon_test_drop_heartbeat_worker>
                $<TARGET_FILE:bakuon_test_stale_generation_worker>
                $<TARGET_FILE:bakuon_test_disconnect_worker>
                $<TARGET_FILE:bakuon_test_wrong_handshake_worker>
                $<TARGET_FILE:bakuon_test_exit_on_ping_worker>
                $<TARGET_FILE:bakuon_test_delayed_ping_worker>
                $<TARGET_FILE:bakuon_test_bad_replacement_handshake_worker>
                $<TARGET_FILE:bakuon_test_ignore_shutdown_worker>
    )
    set_tests_properties(bakuon.control.integration PROPERTIES TIMEOUT 30)
endif()

install(TARGETS bakuon_core bakuon_platform bakuon_memory bakuon_resource bakuon-cli)
install(DIRECTORY include/ DESTINATION include)

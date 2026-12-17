#include <bakuon/process/restart_policy.hpp>

#include <chrono>
#include <cstdlib>
#include <iostream>

#define CHECK(expression) \
    do { \
        if (!(expression)) { \
            std::cerr << "FAIL: " #expression << " at line " << __LINE__ << '\\n'; \
            return EXIT_FAILURE; \
        } \
    } while (false)

using namespace std::chrono_literals;
using bakuon::supervisor::RestartPolicy;
using bakuon::supervisor::RestartPolicyConfig;

int main()
{
    auto invalid = RestartPolicyConfig{};
    invalid.max_backoff = 100ms;
    invalid.initial_backoff = 200ms;
    CHECK(!RestartPolicy::create(invalid));

    const auto epoch = RestartPolicy::TimePoint{};
    auto config = RestartPolicyConfig{
        .initial_backoff = 100ms,
        .max_backoff = 350ms,
        .restart_window = 60s,
        .max_restarts = 8,
        .jitter_ratio = 0.0,
        .jitter_seed = 42
    };
    auto policy = RestartPolicy::create(config);
    CHECK(policy.has_value());
    CHECK(policy->record_failure(epoch).delay == 100ms);
    CHECK(policy->record_failure(epoch + 1ms).delay == 200ms);
    CHECK(policy->record_failure(epoch + 2ms).delay == 350ms);
    CHECK(policy->record_failure(epoch + 3ms).delay == 350ms);
    policy->reset_backoff();
    CHECK(policy->record_failure(epoch + 4ms).delay == 100ms);
    CHECK(policy->restart_count(epoch + 4ms) == 5U);

    auto budget_config = config;
    budget_config.restart_window = 10s;
    budget_config.max_restarts = 2;
    auto budget = RestartPolicy::create(budget_config);
    CHECK(budget.has_value());
    CHECK(budget->record_failure(epoch).allowed);
    CHECK(budget->record_failure(epoch + 1s).allowed);
    const auto exhausted = budget->record_failure(epoch + 2s);
    CHECK(!exhausted.allowed);
    CHECK(exhausted.restarts_in_window == 2U);
    CHECK(budget->record_failure(epoch + 11s).allowed);
    CHECK(budget->restart_count(epoch + 11s) == 1U);

    auto jitter_config = config;
    jitter_config.initial_backoff = 1000ms;
    jitter_config.max_backoff = 1000ms;
    jitter_config.jitter_ratio = 0.25;
    jitter_config.max_restarts = 64;
    jitter_config.jitter_seed = 7;
    auto jitter = RestartPolicy::create(jitter_config);
    CHECK(jitter.has_value());
    for (int index = 0; index < 32; ++index) {
        const auto decision = jitter->record_failure(epoch + index * 1ms);
        CHECK(decision.allowed);
        CHECK(decision.delay >= 750ms);
        CHECK(decision.delay <= 1000ms);
    }

    std::cout << "Restart policy checks passed\\n";
    return EXIT_SUCCESS;
}

#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <random>

namespace bakuon::supervisor {

struct RestartPolicyConfig final {
    std::chrono::milliseconds initial_backoff{250};
    std::chrono::milliseconds max_backoff{30000};
    std::chrono::milliseconds restart_window{300000};
    std::size_t max_restarts{5};
    double jitter_ratio{0.2};
    std::uint64_t jitter_seed{};
};

struct RestartDecision final {
    bool allowed{};
    std::chrono::milliseconds delay{};
    std::size_t restarts_in_window{};
};

class RestartPolicy final {
public:
    using Clock = std::chrono::steady_clock;
    using TimePoint = Clock::time_point;

    [[nodiscard]] static std::optional<RestartPolicy> create(
        RestartPolicyConfig config);

    [[nodiscard]] RestartDecision record_failure(TimePoint now);
    void reset_backoff() noexcept;
    [[nodiscard]] std::size_t restart_count(TimePoint now) const noexcept;

private:
    explicit RestartPolicy(RestartPolicyConfig config, std::uint64_t seed);

    void discard_expired(TimePoint now);
    [[nodiscard]] std::chrono::milliseconds next_delay();

    RestartPolicyConfig config_;
    std::deque<TimePoint> restart_times_;
    std::uint64_t consecutive_failures_{};
    std::mt19937_64 random_;
};

} // namespace bakuon::supervisor

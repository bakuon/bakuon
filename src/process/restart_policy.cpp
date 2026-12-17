#include <bakuon/process/restart_policy.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <thread>
#include <utility>

namespace bakuon::supervisor {
namespace {

[[nodiscard]] std::uint64_t make_seed() noexcept
{
    const auto time_seed = static_cast<std::uint64_t>(
        RestartPolicy::Clock::now().time_since_epoch().count());
    const auto thread_seed = static_cast<std::uint64_t>(
        std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return time_seed ^ (thread_seed + 0x9E3779B97F4A7C15ULL);
}

} // namespace

RestartPolicy::RestartPolicy(RestartPolicyConfig config, std::uint64_t seed)
    : config_(std::move(config)), random_(seed)
{
}

std::optional<RestartPolicy> RestartPolicy::create(RestartPolicyConfig config)
{
    if (config.initial_backoff.count() <= 0
        || config.max_backoff < config.initial_backoff
        || config.restart_window.count() <= 0
        || config.max_restarts == 0
        || !std::isfinite(config.jitter_ratio)
        || config.jitter_ratio < 0.0
        || config.jitter_ratio > 1.0) {
        return std::nullopt;
    }

    const auto seed = config.jitter_seed == 0 ? make_seed() : config.jitter_seed;
    return RestartPolicy{std::move(config), seed};
}

void RestartPolicy::discard_expired(TimePoint now)
{
    while (!restart_times_.empty()
           && now >= restart_times_.front()
           && now - restart_times_.front() >= config_.restart_window) {
        restart_times_.pop_front();
    }
}

RestartDecision RestartPolicy::record_failure(TimePoint now)
{
    discard_expired(now);
    if (restart_times_.size() >= config_.max_restarts) {
        return {false, std::chrono::milliseconds::zero(), restart_times_.size()};
    }

    restart_times_.push_back(now);
    if (consecutive_failures_ < std::numeric_limits<std::uint64_t>::max())
        ++consecutive_failures_;

    return {true, next_delay(), restart_times_.size()};
}

void RestartPolicy::reset_backoff() noexcept
{
    consecutive_failures_ = 0;
}

std::size_t RestartPolicy::restart_count(TimePoint now) const noexcept
{
    return static_cast<std::size_t>(std::ranges::count_if(
        restart_times_, [this, now](TimePoint restart_time) {
            return now < restart_time || now - restart_time < config_.restart_window;
        }));
}

std::chrono::milliseconds RestartPolicy::next_delay()
{
    auto delay = config_.initial_backoff;
    for (std::uint64_t attempt = 1;
         attempt < consecutive_failures_ && delay < config_.max_backoff;
         ++attempt) {
        if (delay.count() > config_.max_backoff.count() / 2) {
            delay = config_.max_backoff;
        } else {
            delay = std::chrono::milliseconds{delay.count() * 2};
        }
    }

    if (config_.jitter_ratio == 0.0)
        return delay;

    std::uniform_real_distribution<double> distribution{
        -config_.jitter_ratio, config_.jitter_ratio};
    const auto factor = 1.0 + distribution(random_);
    const auto jittered_count =
        static_cast<double>(delay.count()) * factor;
    const auto bounded_count = std::clamp(
        jittered_count, 0.0, static_cast<double>(config_.max_backoff.count()));
    return std::chrono::milliseconds{
        static_cast<std::chrono::milliseconds::rep>(std::llround(bounded_count))};
}

} // namespace bakuon::supervisor

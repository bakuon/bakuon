#pragma once

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/executor_work_guard.hpp>

#include <future>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>

namespace bakuon::supervisor::detail {

class ControlStrand final
{
public:
    ControlStrand()
        : strand_(boost::asio::make_strand(io_)),
          work_(boost::asio::make_work_guard(io_)),
          thread_([this] { io_.run(); })
    {
    }

    ~ControlStrand()
    {
        work_.reset();
        if (thread_.joinable())
            thread_.join();
    }

    ControlStrand(const ControlStrand&) = delete;
    ControlStrand& operator=(const ControlStrand&) = delete;
    ControlStrand(ControlStrand&&) = delete;
    ControlStrand& operator=(ControlStrand&&) = delete;

    template <typename Handler>
    void post(Handler&& handler)
    {
        boost::asio::post(strand_, std::forward<Handler>(handler));
    }

    template <typename Function>
    [[nodiscard]] auto invoke(Function&& function)
        -> std::invoke_result_t<Function>
    {
        using Result = std::invoke_result_t<Function>;
        if (strand_.running_in_this_thread())
            return std::forward<Function>(function)();

        auto task = std::make_shared<std::packaged_task<Result()>>(
            std::forward<Function>(function));
        auto result = task->get_future();
        post([task] { (*task)(); });
        return result.get();
    }

private:
    boost::asio::io_context io_;
    boost::asio::strand<boost::asio::io_context::executor_type> strand_;
    boost::asio::executor_work_guard<boost::asio::io_context::executor_type> work_;
    std::jthread thread_;
};

} // namespace bakuon::supervisor::detail

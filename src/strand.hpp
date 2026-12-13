// Private to the weave library: the Asio types behind detail::Executor.
// Never installed and never included by a public header.
#pragma once

#include "weave/runtime.hpp"

#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>

#include <condition_variable>
#include <cstddef>
#include <exception>
#include <memory>
#include <mutex>
#include <utility>

namespace weave::detail {

namespace asio = boost::asio;

void print_error(const std::exception_ptr &error) noexcept;
std::size_t resolve_threads(std::size_t requested);

/// State shared by every strand of one runtime.
struct Core {
    explicit Core(RuntimeOptions options)
        : threads(resolve_threads(options.threads)), pool(threads), on_error(std::move(options.on_error)) {}

    std::size_t threads;
    asio::thread_pool pool;

    std::mutex error_mutex;
    Function<void(std::exception_ptr)> on_error;

    std::mutex idle_mutex;
    std::condition_variable idle_cv;
    std::size_t roots = 0;

    void report(const std::exception_ptr &error) {
        std::scoped_lock lock(error_mutex);
        if (on_error) {
            try {
                on_error(error);
            } catch (...) {
                print_error(std::current_exception());
            }
        } else {
            print_error(error);
        }
    }
};

class StrandImpl : public std::enable_shared_from_this<StrandImpl> {
  public:
    explicit StrandImpl(std::shared_ptr<Core> core) : core_(std::move(core)), strand_(asio::make_strand(core_->pool)) {}

    Core &core() const noexcept { return *core_; }
    const std::shared_ptr<Core> &core_ptr() const noexcept { return core_; }
    auto &strand() noexcept { return strand_; }

    /// Marks the calling thread as running on a strand for the guard's scope.
    class Current {
      public:
        explicit Current(StrandImpl *strand) noexcept : previous_(std::exchange(active(), strand)) {}
        ~Current() { active() = previous_; }
        Current(const Current &) = delete;
        Current &operator=(const Current &) = delete;
        Current(Current &&) = delete;
        Current &operator=(Current &&) = delete;

      private:
        StrandImpl *previous_;
    };

    /// The strand behind an executor handle.
    static const std::shared_ptr<StrandImpl> &of(const Executor &executor) noexcept { return executor.impl_; }

    /// The strand the calling thread is running on (null outside the runtime).
    static StrandImpl *&active() noexcept {
        thread_local StrandImpl *running = nullptr;
        return running;
    }

  private:
    std::shared_ptr<Core> core_;
    asio::strand<asio::thread_pool::executor_type> strand_;
};

} // namespace weave::detail

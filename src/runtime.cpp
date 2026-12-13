// The only file that knows the runtime is Boost.Asio.
#include "weave/runtime.hpp"

#include "strand.hpp"

#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>

#include <algorithm>
#include <exception>
#include <format>
#include <iostream>
#include <thread>

namespace weave::detail {

void print_error(const std::exception_ptr &error) noexcept {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception &e) {
        std::cerr << std::format("weave: unhandled error: {}\n", e.what());
    } catch (...) {
        std::cerr << "weave: unhandled error of unknown type\n";
    }
}

void Core::report(const std::exception_ptr &error) noexcept {
    const std::scoped_lock lock(error_mutex);
    if (!on_error) {
        print_error(error);
        return;
    }
    try {
        on_error(error);
    } catch (const std::exception &e) {
        std::cerr << std::format("weave: the error handler threw: {}\n", e.what());
    } catch (...) {
        std::cerr << "weave: the error handler threw an exception of unknown type\n";
    }
}

std::size_t resolve_threads(std::size_t requested) {
    if (requested != 0) {
        return requested;
    }
    return std::max<std::size_t>(1, std::thread::hardware_concurrency());
}

void Executor::post(Function<void()> work) const {
    asio::post(impl_->strand(), [self = impl_, work = std::move(work)]() mutable {
        const StrandImpl::Current running(self.get());
        work();
    });
}

void Executor::post_after(Duration delay, Function<void()> work) const {
    auto timer = std::make_shared<asio::steady_timer>(impl_->strand(), delay);
    timer->async_wait([timer, self = impl_, work = std::move(work)](const boost::system::error_code &) mutable {
        const StrandImpl::Current running(self.get());
        work();
    });
}

void Executor::offload(Function<void()> work) const {
    asio::post(impl_->core().pool, [work = std::move(work)]() mutable {
        const StrandImpl::Current running(nullptr);
        work();
    });
}

Executor Executor::fork() const { return Executor{std::make_shared<StrandImpl>(impl_->core_ptr())}; }

void Executor::report(const std::exception_ptr &error) const { impl_->core().report(error); }

void Executor::root_started() const {
    Core &core = impl_->core();
    std::scoped_lock lock(core.idle_mutex);
    ++core.roots;
}

void Executor::root_finished() const {
    Core &core = impl_->core();
    std::scoped_lock lock(core.idle_mutex);
    if (--core.roots == 0) {
        core.idle_cv.notify_all();
    }
}

Executor Executor::current() noexcept {
    StrandImpl *active = StrandImpl::active();
    if (active == nullptr) {
        return Executor{};
    }
    return Executor{active->shared_from_this()};
}

Executor Executor::current_or_throw() {
    Executor here = current();
    if (!here) {
        throw UsageError("weave: this operation must run inside a weave::Runtime "
                         "(use Runtime::spawn or Runtime::block_on)");
    }
    return here;
}

} // namespace weave::detail

namespace weave {

Runtime::Runtime() : Runtime(RuntimeOptions{}) {}

Runtime::Runtime(RuntimeOptions options)
    : root_(std::make_shared<detail::StrandImpl>(std::make_shared<detail::Core>(std::move(options)))) {}

Runtime::~Runtime() {
    try {
        wait_idle();
    } catch (...) {
        // Only a failing mutex or condition variable can throw here; report
        // it and still join, so no thread outlives the runtime.
        detail::print_error(std::current_exception());
    }
    // Every task has finished. Joining lets queued handlers that no task waits
    // for (such as a socket's close) run before the threads exit.
    root_.impl_->core().pool.join();
}

void Runtime::spawn(Task<void> task) const {
    detail::Executor on = root_.fork();
    detail::start_root(on, std::move(task), [on](const std::exception_ptr &error) {
        if (error) {
            on.report(error);
        }
    });
}

void Runtime::run_blocking(Task<void> task, Function<void(std::exception_ptr)> done) const {
    if (detail::Executor::current()) {
        throw UsageError("weave: Runtime::block_on called from inside the runtime; co_await the task instead");
    }
    detail::start_root(root_.fork(), std::move(task), std::move(done));
}

void Runtime::wait_idle() const {
    if (detail::Executor::current()) {
        throw UsageError("weave: Runtime::wait_idle called from inside the runtime");
    }
    detail::Core &core = root_.impl_->core();
    std::unique_lock lock(core.idle_mutex);
    core.idle_cv.wait(lock, [&core] { return core.roots == 0; });
}

std::size_t Runtime::thread_count() const noexcept { return root_.impl_->core().threads; }

} // namespace weave

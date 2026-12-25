#include "task_thread_pool.h"

#include <algorithm>
#include <atomic>
#include <exception>
#include <stdexcept>

namespace inspire {
namespace {

std::mutex g_pool_mutex;
std::shared_ptr<TaskThreadPool> g_pool;
size_t g_configured_threads = 0;
bool g_pool_started = false;

size_t DefaultThreadCount() {
    const unsigned int count = std::thread::hardware_concurrency();
    return count == 0 ? 4 : static_cast<size_t>(count);
}

size_t ConfiguredThreadCount() {
    return g_configured_threads == 0 ? DefaultThreadCount() : g_configured_threads;
}

}  // namespace

std::shared_ptr<TaskThreadPool> TaskThreadPool::Instance() {
    std::lock_guard<std::mutex> lock(g_pool_mutex);
    if (!g_pool) {
        g_pool = std::make_shared<TaskThreadPool>(ConfiguredThreadCount());
        g_pool_started = true;
    }
    return g_pool;
}

int32_t TaskThreadPool::SetConfiguredThreadCount(int32_t thread_count) {
    if (thread_count < 0 || thread_count > 256) {
        return 1;
    }
    std::lock_guard<std::mutex> lock(g_pool_mutex);
    if (g_pool_started) {
        return 2;
    }
    g_configured_threads = static_cast<size_t>(thread_count);
    return 0;
}

int32_t TaskThreadPool::GetConfiguredThreadCount() {
    std::lock_guard<std::mutex> lock(g_pool_mutex);
    const size_t count = ConfiguredThreadCount();
    return count > static_cast<size_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(count);
}

int32_t TaskThreadPool::GetActiveThreadCount() {
    std::lock_guard<std::mutex> lock(g_pool_mutex);
    if (g_pool) {
        const size_t count = g_pool->Size();
        return count > static_cast<size_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(count);
    }
    const size_t count = ConfiguredThreadCount();
    return count > static_cast<size_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(count);
}

void TaskThreadPool::Shutdown() {
    std::shared_ptr<TaskThreadPool> pool;
    {
        std::lock_guard<std::mutex> lock(g_pool_mutex);
        pool = std::move(g_pool);
        g_pool_started = false;
    }
    if (pool) {
        pool->StopAndJoin();
    }
}

TaskThreadPool::TaskThreadPool(size_t thread_count) : stopping_(false) {
    workers_.reserve(thread_count);
    for (size_t index = 0; index < thread_count; ++index) {
        workers_.emplace_back([this] { WorkerMain(); });
    }
    worker_ids_.reserve(workers_.size());
    worker_thread_ids_.reserve(workers_.size());
    for (auto& worker : workers_) {
        worker_thread_ids_.push_back(worker.get_id());
        worker_ids_.insert(worker.get_id());
    }
}

TaskThreadPool::~TaskThreadPool() {
    StopAndJoin();
}

size_t TaskThreadPool::Size() const {
    return workers_.size();
}

bool TaskThreadPool::IsWorkerThread() const {
    return worker_ids_.find(std::this_thread::get_id()) != worker_ids_.end();
}

void TaskThreadPool::ParallelFor(size_t task_count, size_t max_parallel, const std::function<void(size_t)>& function,
                                 size_t affinity_offset) {
    if (!function || task_count == 0) {
        return;
    }
    if (IsWorkerThread()) {
        throw std::logic_error("nested TaskThreadPool::ParallelFor is not allowed");
    }
    if (max_parallel <= 1 || task_count == 1) {
        for (size_t index = 0; index < task_count; ++index) {
            function(index);
        }
        return;
    }

    auto pool = Instance();
    const size_t worker_count = std::min(std::min(max_parallel, task_count), pool->Size());
    if (worker_count <= 1) {
        for (size_t index = 0; index < task_count; ++index) {
            function(index);
        }
        return;
    }

    std::atomic<size_t> next_index{0};
    std::exception_ptr first_exception;
    std::mutex exception_mutex;
    std::mutex completion_mutex;
    std::condition_variable completion_cv;
    size_t completed_workers = 0;

    for (size_t worker = 0; worker < worker_count; ++worker) {
        QueuedTask task;
        task.function = [&] {
            while (true) {
                const size_t index = next_index.fetch_add(1);
                if (index >= task_count) {
                    break;
                }
                try {
                    function(index);
                } catch (...) {
                    std::lock_guard<std::mutex> exception_lock(exception_mutex);
                    if (!first_exception) {
                        first_exception = std::current_exception();
                    }
                }
            }
            {
                std::lock_guard<std::mutex> lock(completion_mutex);
                ++completed_workers;
            }
            completion_cv.notify_one();
        };
        const size_t slot = affinity_offset + worker;
        task.target_worker = pool->worker_thread_ids_[slot % pool->worker_thread_ids_.size()];
        task.affinitized = true;
        pool->Enqueue(std::move(task));
    }

    std::unique_lock<std::mutex> lock(completion_mutex);
    completion_cv.wait(lock, [&] { return completed_workers == worker_count; });
    if (first_exception) {
        std::rethrow_exception(first_exception);
    }
}

void TaskThreadPool::StopAndJoin() {
    if (IsWorkerThread()) {
        throw std::logic_error("TaskThreadPool cannot be stopped from one of its workers");
    }
    {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        if (stopping_) {
            return;
        }
        stopping_ = true;
    }
    tasks_cv_.notify_all();
    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    worker_ids_.clear();
}

void TaskThreadPool::WorkerMain() {
    const std::thread::id self_id = std::this_thread::get_id();
    auto find_runnable = [&](std::list<QueuedTask>::iterator* result) {
        for (auto it = tasks_.begin(); it != tasks_.end(); ++it) {
            if (!it->affinitized || it->target_worker == self_id) {
                *result = it;
                return true;
            }
        }
        return false;
    };

    while (true) {
        std::function<void()> task;
        {
            std::unique_lock<std::mutex> lock(tasks_mutex_);
            tasks_cv_.wait(lock, [this, &find_runnable] {
                std::list<QueuedTask>::iterator it;
                return stopping_ || find_runnable(&it);
            });
            std::list<QueuedTask>::iterator runnable;
            if (!find_runnable(&runnable)) {
                return;
            }
            task = std::move(runnable->function);
            tasks_.erase(runnable);
        }
        task();
    }
}

void TaskThreadPool::Enqueue(QueuedTask task) {
    {
        std::lock_guard<std::mutex> lock(tasks_mutex_);
        if (stopping_) {
            throw std::logic_error("TaskThreadPool is stopped");
        }
        tasks_.push_back(std::move(task));
    }
    tasks_cv_.notify_all();
}

}  // namespace inspire

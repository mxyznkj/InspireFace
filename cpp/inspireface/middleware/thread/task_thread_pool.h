#ifndef INSPIRE_TASK_THREAD_POOL_H
#define INSPIRE_TASK_THREAD_POOL_H

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <vector>

namespace inspire {

class TaskThreadPool {
public:
    static std::shared_ptr<TaskThreadPool> Instance();
    static int32_t SetConfiguredThreadCount(int32_t thread_count);
    static int32_t GetConfiguredThreadCount();
    static int32_t GetActiveThreadCount();
    static void Shutdown();

    explicit TaskThreadPool(size_t thread_count);
    ~TaskThreadPool();

    TaskThreadPool(const TaskThreadPool&) = delete;
    TaskThreadPool& operator=(const TaskThreadPool&) = delete;

    size_t Size() const;
    bool IsWorkerThread() const;
    void ParallelFor(size_t task_count, size_t max_parallel, const std::function<void(size_t)>& function,
                     size_t affinity_offset = 0);
    void StopAndJoin();

private:
    struct QueuedTask {
        std::function<void()> function;
        std::thread::id target_worker;
        bool affinitized;
    };

    void WorkerMain();
    void Enqueue(QueuedTask task);

private:
    std::vector<std::thread> workers_;
    std::vector<std::thread::id> worker_thread_ids_;
    std::unordered_set<std::thread::id> worker_ids_;
    std::list<QueuedTask> tasks_;
    mutable std::mutex tasks_mutex_;
    std::condition_variable tasks_cv_;
    bool stopping_;
};

}  // namespace inspire

#endif  // INSPIRE_TASK_THREAD_POOL_H

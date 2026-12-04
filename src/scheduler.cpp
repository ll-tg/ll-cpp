#include <llcpp.hpp>

namespace llcpp {

IntervalScheduler::~IntervalScheduler() { stop(); }

bool IntervalScheduler::add(std::chrono::milliseconds every,
                            Callback callback) {
  if (every.count() <= 0 || !callback) return false;
  std::lock_guard<std::mutex> lock(mutex_);
  if (running_) return false;
  tasks_.push_back(Task{every, std::move(callback)});
  return true;
}

bool IntervalScheduler::start() {
  std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
  std::vector<Task> tasks;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return false;
    running_ = true;
    tasks = tasks_;
  }
  try {
    for (const auto& task : tasks)
      threads_.emplace_back([this, task] { run_task(task); });
  } catch (...) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      running_ = false;
    }
    cv_.notify_all();
    for (auto& thread : threads_)
      if (thread.joinable()) thread.join();
    threads_.clear();
    throw;
  }
  return true;
}

void IntervalScheduler::stop() {
  std::lock_guard<std::mutex> lifecycle_lock(lifecycle_mutex_);
  std::vector<std::thread> threads;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_ && threads_.empty()) return;
    running_ = false;
    threads.swap(threads_);
  }
  cv_.notify_all();
  for (auto& thread : threads)
    if (thread.joinable()) thread.join();
}

bool IntervalScheduler::running() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return running_;
}

void IntervalScheduler::run_task(Task task) {
  for (;;) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (cv_.wait_for(lock, task.every, [this] { return !running_; })) return;
    lock.unlock();
    try {
      task.callback();
    } catch (...) {
      // A failed task does not terminate later repetitions.
    }
  }
}

}  // namespace llcpp

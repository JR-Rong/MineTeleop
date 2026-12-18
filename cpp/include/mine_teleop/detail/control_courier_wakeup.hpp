#pragma once

#include <chrono>
#include <condition_variable>
#include <mutex>

namespace mine_teleop::detail {

// One desktop courier consumes both the latest outbound slot and the inbound
// mailbox. A wake is only a hint to recheck both, never permission to send.
class ControlCourierWakeup {
 public:
  void notify() {
    {
      std::lock_guard lock(mutex_);
      pending_ = true;
    }
    changed_.notify_one();
  }

  bool wait_for(std::chrono::milliseconds fallback) {
    std::unique_lock lock(mutex_);
    if (!changed_.wait_for(lock, fallback, [&] { return pending_; })) return false;
    pending_ = false;
    return true;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  bool pending_{false};
};

}  // namespace mine_teleop::detail

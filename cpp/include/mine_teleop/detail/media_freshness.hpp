#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <optional>

namespace mine_teleop::detail {

inline std::optional<std::int64_t> checked_device_timestamp_us(
    std::int64_t seconds, std::int64_t microseconds) {
  if (seconds < 0 || microseconds < 0 || microseconds >= 1000000 ||
      seconds > (std::numeric_limits<std::int64_t>::max() - microseconds) / 1000000) return std::nullopt;
  return seconds * 1000000 + microseconds;
}

struct CaptureSteadyTime {
  std::chrono::steady_clock::time_point value;
  bool used_device_timestamp{false};
};

inline CaptureSteadyTime select_capture_steady_time(
    std::chrono::steady_clock::time_point read_started,
    std::chrono::steady_clock::time_point read_finished,
    std::optional<std::int64_t> device_monotonic_us) {
  using Clock = std::chrono::steady_clock;
  const auto largest_us = std::chrono::duration_cast<std::chrono::microseconds>(Clock::duration::max()).count();
  if (device_monotonic_us && *device_monotonic_us > 0 && *device_monotonic_us <= largest_us) {
    const auto device_time = Clock::time_point(std::chrono::duration_cast<Clock::duration>(
        std::chrono::microseconds(*device_monotonic_us)));
    if (device_time <= read_finished) return {device_time, true};
  }
  return {read_started, false};
}

}  // namespace mine_teleop::detail

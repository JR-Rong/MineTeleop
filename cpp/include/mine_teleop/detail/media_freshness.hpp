#pragma once

#include <algorithm>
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

struct CalibratedDeviceTimestamp {
  std::int64_t steady_us{0};
  std::int64_t offset_us{0};
  bool offset_applied{false};
};

// Some V4L2 drivers (such as NVIDIA Jetson Tegra VI5 / RTCPU) advertise
// V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC while stamping buffers in an uncalibrated
// hardware TSC / CLOCK_MONOTONIC_RAW domain that lags or leads CLOCK_MONOTONIC
// by seconds and drifts under NTP slew. Re-anchor the offset only when:
//   (1) the timestamp is physically impossible in CLOCK_MONOTONIC (earlier than
//       VIDIOC_STREAMON or later than VIDIOC_DQBUF completion), or
//   (2) non-blocking poll() proved the V4L2 capture queue was empty before
//       blocking, yet the timestamp predates poll entry by more than the
//       bounded sensor exposure/readout window.
// When buffers were already queued before poll(), plausible past timestamps are
// preserved verbatim so stalled V4L2 ring buffers are never relabelled fresh.
inline CalibratedDeviceTimestamp calibrate_device_monotonic_timestamp_us(
    std::int64_t device_timestamp_us,
    std::chrono::steady_clock::time_point streamon_at,
    std::chrono::steady_clock::time_point poll_started_at,
    std::chrono::steady_clock::time_point dqbuf_finished_at,
    bool queued_before_poll,
    int nominal_fps,
    std::int64_t current_offset_us,
    bool offset_active) {
  const auto to_us = [](std::chrono::steady_clock::time_point tp) {
    return std::chrono::duration_cast<std::chrono::microseconds>(tp.time_since_epoch()).count();
  };
  const auto streamon_us = to_us(streamon_at);
  const auto poll_us = to_us(poll_started_at);
  const auto done_us = std::max(streamon_us, to_us(dqbuf_finished_at));
  const std::int64_t fps = std::max(1, nominal_fps);
  const std::int64_t frame_period_us = 1000000LL / fps;
  const std::int64_t max_in_flight_us = std::max<std::int64_t>(100000LL, 2LL * frame_period_us);

  const auto add_checked = [](std::int64_t a, std::int64_t b) -> std::optional<std::int64_t> {
    if ((b > 0 && a > std::numeric_limits<std::int64_t>::max() - b) ||
        (b < 0 && a < std::numeric_limits<std::int64_t>::min() - b)) {
      return std::nullopt;
    }
    return a + b;
  };

  const std::int64_t active_offset = offset_active ? current_offset_us : 0;
  const auto adjusted = add_checked(device_timestamp_us, active_offset);
  const bool impossible_on_monotonic =
      !adjusted || *adjusted < streamon_us || *adjusted > done_us;
  const bool unqueued_clock_drift =
      !queued_before_poll && adjusted && (*adjusted < poll_us - max_in_flight_us);

  if (impossible_on_monotonic || unqueued_clock_drift) {
    const std::int64_t anchor_us = std::max(streamon_us, done_us - frame_period_us);
    const std::int64_t new_offset_us = anchor_us - device_timestamp_us;
    return {anchor_us, new_offset_us, new_offset_us != 0};
  }
  return {*adjusted, active_offset, offset_active};
}

}  // namespace mine_teleop::detail

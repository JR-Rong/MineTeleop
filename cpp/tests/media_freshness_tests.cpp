#include "mine_teleop/detail/latency_histogram.hpp"
#include "mine_teleop/detail/media_freshness.hpp"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {
using namespace mine_teleop::detail;
void expect(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}

void test_capture_timestamp_age() {
  using Clock = std::chrono::steady_clock;
  const auto begin = Clock::time_point(std::chrono::milliseconds(1000));
  const auto finish = Clock::time_point(std::chrono::milliseconds(1100));
  const auto old = select_capture_steady_time(begin, finish, 500000);
  expect(old.used_device_timestamp && old.value == Clock::time_point(std::chrono::milliseconds(500)),
      "queued device buffer was relabelled from callback arrival");
  const auto waiting = select_capture_steady_time(begin, finish, std::nullopt);
  expect(!waiting.used_device_timestamp && waiting.value == begin, "fallback hid 100ms acquisition wait");
  for (const auto invalid : {0LL, -1LL, 2000000LL, std::numeric_limits<long long>::max()}) {
    const auto fallback = select_capture_steady_time(begin, finish, invalid);
    expect(!fallback.used_device_timestamp && fallback.value == begin, "invalid/future device time became fresh");
  }
  expect(checked_device_timestamp_us(1, 500000) == 1500000, "valid device timestamp conversion changed");
  expect(!checked_device_timestamp_us(-1, 0) && !checked_device_timestamp_us(1, 1000000) &&
      !checked_device_timestamp_us(std::numeric_limits<std::int64_t>::max(), 0),
      "malformed device timestamp overflowed or became valid");

  // Tegra VI5 / RTCPU non-CLOCK_MONOTONIC timestamp domain: 3603ms behind
  // CLOCK_MONOTONIC at VIDIOC_STREAMON must be calibrated without hiding a
  // subsequent genuinely queued stale ring buffer.
  const auto streamon = Clock::time_point(std::chrono::milliseconds(10000));
  const auto poll_start_1 = Clock::time_point(std::chrono::milliseconds(10002));
  const auto dqbuf_done_1 = Clock::time_point(std::chrono::milliseconds(10035));
  const auto first_cal = calibrate_device_monotonic_timestamp_us(
      6432000, streamon, poll_start_1, dqbuf_done_1, false, 30, 0, false);
  expect(first_cal.offset_applied && first_cal.steady_us == 10001667,
      "pre-STREAMON Tegra RTCPU clock domain was not calibrated on first frame");

  // Next normal frame 33.333ms later keeps exact calibrated cadence.
  const auto poll_start_2 = Clock::time_point(std::chrono::milliseconds(10036));
  const auto dqbuf_done_2 = Clock::time_point(std::chrono::milliseconds(10068));
  const auto second_cal = calibrate_device_monotonic_timestamp_us(
      6465333, streamon, poll_start_2, dqbuf_done_2, false, 30,
      first_cal.offset_us, first_cal.offset_applied);
  expect(second_cal.offset_us == first_cal.offset_us && second_cal.steady_us == 10035000,
      "calibrated V4L2 clock did not preserve hardware frame interval");

  // Consumer stalls for 600ms so an old buffer sits queued before poll():
  // queued_before_poll=true MUST preserve its 600ms stale age!
  const auto poll_start_stalled = Clock::time_point(std::chrono::milliseconds(10668));
  const auto dqbuf_done_stalled = Clock::time_point(std::chrono::milliseconds(10669));
  const auto stalled_cal = calibrate_device_monotonic_timestamp_us(
      6498666, streamon, poll_start_stalled, dqbuf_done_stalled, true, 30,
      second_cal.offset_us, second_cal.offset_applied);
  expect(stalled_cal.offset_us == second_cal.offset_us && stalled_cal.steady_us == 10068333,
      "stalled V4L2 ring buffer was relabelled fresh by offset calibration");
}
} // namespace

int main() {
  try {
    LatencyHistogram histogram;
    expect(histogram.json()["p99_ms"].is_null(), "empty histogram must not report zero latency");
    for (unsigned ms = 1; ms <= 100; ++ms) histogram.add(ms);
    auto stats = histogram.json();
    expect(stats["count"] == 100 && stats["p50_ms"] == 50 && stats["p95_ms"] == 95 &&
        stats["p99_ms"] == 99 && stats["max_ms"] == 100, "millisecond histogram quantiles incorrect");
    for (unsigned i = 0; i < 3; ++i) histogram.add(3000);
    stats = histogram.json();
    expect(stats["p99_ms"].is_null() && stats["overflow"] == 3 && stats["max_ms"] == 3000,
        "histogram must not clip unobserved quantile tails");
    std::cout << "[PASS] bounded latency histogram preserves tails and unknown/overflow\n";
    test_capture_timestamp_age();
    std::cout << "[PASS] monotonic device capture keeps queued age, fallback keeps acquisition wait\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
  return 0;
}

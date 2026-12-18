#pragma once

#include "mine_teleop/detail/media_freshness.hpp"

#include <gst/gst.h>
#include <gst/video/video-event.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>

namespace mine_teleop::detail {

inline std::int64_t media_steady_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline std::optional<std::uint64_t> encoded_running_time_age_ms(
    const GstSegment& segment, GstClockTime pts, std::int64_t elapsed_ms) {
  if (segment.format != GST_FORMAT_TIME || !GST_CLOCK_TIME_IS_VALID(pts) || elapsed_ms < 0) {
    return std::nullopt;
  }
  const auto running_time = gst_segment_to_running_time(&segment, GST_FORMAT_TIME, pts);
  if (!GST_CLOCK_TIME_IS_VALID(running_time) ||
      running_time / GST_MSECOND > static_cast<std::uint64_t>(elapsed_ms)) return std::nullopt;
  return static_cast<std::uint64_t>(elapsed_ms) - running_time / GST_MSECOND;
}

struct EncodedSendFreshness {
  explicit EncodedSendFreshness(std::uint64_t max_age_ms_value)
      : max_age_ms(max_age_ms_value) {
    gst_segment_init(&segment, GST_FORMAT_UNDEFINED);
  }
  bool invalid_fault_event_latched{false};
  bool waiting_keyframe{false};
  bool keyframe_requested_for_gap{false};
  GstSegment segment{};
  std::atomic<std::uint64_t> max_age_ms;
  std::int64_t origin_steady_ms{0};
  std::function<std::int64_t()> now_ms{media_steady_now_ms};
  std::atomic<bool> blocked{false};
  std::atomic<bool> invalid_sample_blocked{false};
  std::atomic<GstClockTime> last_sample_id_ns{GST_CLOCK_TIME_NONE};
  std::atomic<std::int64_t> last_fresh_frame_ms{0};
  std::atomic<std::uint64_t> fresh_frames{0};
  std::atomic<std::uint64_t> dropped_stale{0};
  std::atomic<std::uint64_t> dropped_invalid{0};
  std::atomic<std::uint64_t> dropped_waiting_idr{0};
  std::atomic<std::uint64_t> key_unit_requests{0};
  std::atomic<std::uint64_t> invalid_brake_revision{0};
  std::atomic<std::uint64_t> last_forwarded_age_ms{0};
};

inline GstPadProbeReturn encoded_send_freshness_probe(
    GstPad* pad, GstPadProbeInfo* info, gpointer user_data) {
  auto& state = *static_cast<EncodedSendFreshness*>(user_data);
  if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) != 0) {
    auto* event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
      const GstSegment* segment = nullptr;
      gst_event_parse_segment(event, &segment);
      gst_segment_copy_into(segment, &state.segment);
    } else if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP) {
      gst_segment_init(&state.segment, GST_FORMAT_UNDEFINED);
      state.blocked = true;
      state.waiting_keyframe = true;
      state.keyframe_requested_for_gap = false;
      state.last_sample_id_ns = GST_CLOCK_TIME_NONE;
    }
    return GST_PAD_PROBE_OK;
  }
  if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) == 0) return GST_PAD_PROBE_OK;
  const auto request_keyframe_on_drop = [&]() {
    state.waiting_keyframe = true;
    if (!state.keyframe_requested_for_gap && pad != nullptr) {
      state.keyframe_requested_for_gap = true;
      const auto count = static_cast<guint>(++state.key_unit_requests);
      gst_pad_send_event(
          pad, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, count));
    }
  };
  auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
  const auto now_ms = state.now_ms();
  const auto age = buffer == nullptr ? std::nullopt : encoded_running_time_age_ms(
      state.segment, GST_BUFFER_PTS(buffer), now_ms - state.origin_steady_ms);
  const bool corrupted = buffer == nullptr || GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_CORRUPTED);
  if (corrupted || !age) {
    state.blocked = true;
    state.invalid_sample_blocked = true;
    ++state.dropped_invalid;
    if (!state.invalid_fault_event_latched) {
      state.invalid_fault_event_latched = true;
      ++state.invalid_brake_revision;
    }
    request_keyframe_on_drop();
    return GST_PAD_PROBE_DROP;
  }
  if (*age >= state.max_age_ms.load()) {
    state.blocked = true;
    ++state.dropped_stale;
    request_keyframe_on_drop();
    return GST_PAD_PROBE_DROP;
  }
  if (state.waiting_keyframe && GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT)) {
    state.blocked = true;
    ++state.dropped_waiting_idr;
    return GST_PAD_PROBE_DROP;
  }
  state.waiting_keyframe = false;
  state.keyframe_requested_for_gap = false;
  const auto sample_id = gst_segment_to_running_time(&state.segment, GST_FORMAT_TIME, GST_BUFFER_PTS(buffer));
  const auto prev_id = state.last_sample_id_ns.load();
  if (GST_CLOCK_TIME_IS_VALID(sample_id) && (!GST_CLOCK_TIME_IS_VALID(prev_id) || sample_id > prev_id)) {
    state.last_sample_id_ns = sample_id;
    state.invalid_fault_event_latched = false;
    state.invalid_sample_blocked = false;
    state.last_forwarded_age_ms = *age;
    state.last_fresh_frame_ms = now_ms - static_cast<std::int64_t>(*age);
    ++state.fresh_frames;
    state.blocked = false;
  }
  return GST_PAD_PROBE_OK;
}

inline gulong attach_encoded_send_freshness(GstPad* pad, EncodedSendFreshness& state) {
  if (pad == nullptr) throw std::invalid_argument("encoded send source pad is missing");
  return gst_pad_add_probe(pad, static_cast<GstPadProbeType>(
      GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
      encoded_send_freshness_probe, &state, nullptr);
}

}  // namespace mine_teleop::detail

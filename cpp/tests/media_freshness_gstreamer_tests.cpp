#include "mine_teleop/detail/gstreamer_freshness.hpp"
#include "mine_teleop/media.hpp"
#include "mine_teleop/video.hpp"

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace mine_teleop::detail;
using Bytes = std::vector<std::uint8_t>;
void expect(bool condition, std::string_view message) {
  if (!condition) throw std::runtime_error(std::string(message));
}
class Pipeline {
 public:
  explicit Pipeline(const std::string& description) {
    GError* error = nullptr;
    value_ = gst_parse_launch(description.c_str(), &error);
    const std::string detail = error == nullptr ? "" : error->message;
    if (error != nullptr) g_error_free(error);
    if (value_ == nullptr || !detail.empty()) {
      if (value_ != nullptr) gst_object_unref(value_);
      throw std::runtime_error("offline pipeline parse failed: " + detail);
    }
  }
  ~Pipeline() {
    gst_element_set_state(value_, GST_STATE_NULL);
    gst_object_unref(value_);
  }
  GstElement* get() const { return value_; }
  void play() { expect(gst_element_set_state(value_, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "offline pipeline did not play"); }
 private:
  GstElement* value_{};
};
struct StopStreaming {
  GstElement* pipeline;
  ~StopStreaming() { gst_element_set_state(pipeline, GST_STATE_NULL); }
};
struct ObjectUnref { void operator()(GstElement* value) const { if (value) gst_object_unref(value); } };
using Element = std::unique_ptr<GstElement, ObjectUnref>;
Element element(Pipeline& pipeline, const char* name) {
  Element value(gst_bin_get_by_name(GST_BIN(pipeline.get()), name));
  expect(value != nullptr, "offline pipeline element missing");
  return value;
}
void push(GstElement* source, const Bytes& bytes, GstClockTime pts, bool corrupted = false, bool delta = false) {
  auto* buffer = gst_buffer_new_allocate(nullptr, bytes.size(), nullptr);
  gst_buffer_fill(buffer, 0, bytes.data(), bytes.size());
  GST_BUFFER_PTS(buffer) = pts;
  GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
  GST_BUFFER_DURATION(buffer) = 50 * GST_MSECOND;
  if (corrupted) GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_CORRUPTED);
  if (delta) GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DELTA_UNIT);
  expect(gst_app_src_push_buffer(GST_APP_SRC(source), buffer) == GST_FLOW_OK, "offline appsrc rejected test buffer");
}
template <typename Predicate> void eventually(Predicate predicate, std::string_view message) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (!predicate() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  expect(predicate(), message);
}
GstClockTime pull_pts(GstElement* sink) {
  auto* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 3 * GST_SECOND);
  expect(sample != nullptr, "offline appsink did not receive expected buffer");
  const auto pts = GST_BUFFER_PTS(gst_sample_get_buffer(sample));
  gst_sample_unref(sample);
  return pts;
}

void test_send_freshness_probe() {
  Pipeline pipeline("appsrc name=input is-live=true format=time caps=video/x-h264,stream-format=byte-stream,alignment=au ! "
      + mine_teleop::build_encoded_frame_queue("send", 2)
      + "! appsink name=output sync=false async=false max-buffers=4 drop=false");
  auto input = element(pipeline, "input");
  auto send = element(pipeline, "send");
  auto output = element(pipeline, "output");
  EncodedSendFreshness state(500);
  std::atomic<std::int64_t> now_ms{1000};
  state.origin_steady_ms = 1000;
  state.now_ms = [&] { return now_ms.load(); };
  auto* send_src = gst_element_get_static_pad(send.get(), "src");
  attach_encoded_send_freshness(send_src, state);
  gst_object_unref(send_src);
  StopStreaming stop{pipeline.get()};
  pipeline.play();
  const Bytes frame{0, 0, 0, 1, 0x65, 0x80};
  now_ms = 1020;
  push(input.get(), frame, 0);
  expect(pull_pts(output.get()) == 0, "fresh initial frame dropped");
  expect(state.fresh_frames == 1 && !state.blocked && state.last_fresh_frame_ms == 1000, "freshness timestamp incorrect");
  now_ms = 1600;
  push(input.get(), frame, 50 * GST_MSECOND);
  eventually([&] { return state.dropped_stale.load() == 1; }, "stale frame was not dropped");
  expect(state.blocked.load(), "stale drop did not mark blocked");
  now_ms = 1620;
  push(input.get(), frame, 600 * GST_MSECOND, true);
  eventually([&] { return state.dropped_invalid.load() == 1; }, "corrupted frame was not dropped");
  expect(state.invalid_sample_blocked.load() && state.invalid_brake_revision.load() == 1,
      "corrupted frame did not latch invalid brake revision");
  expect(state.key_unit_requests.load() >= 1, "drop did not request upstream keyframe");
  now_ms = 1640;
  push(input.get(), frame, 630 * GST_MSECOND, false, true);
  eventually([&] { return state.dropped_waiting_idr.load() == 1; }, "delta frame after drop was forwarded before IDR");
  expect(state.blocked.load(), "delta frame after drop cleared blocked state before keyframe");
  now_ms = 1660;
  push(input.get(), frame, 650 * GST_MSECOND);
  expect(pull_pts(output.get()) == 650 * GST_MSECOND, "recovered fresh frame did not pass");
  expect(!state.blocked.load() && !state.invalid_sample_blocked.load() && state.fresh_frames.load() == 2,
      "fresh frame did not clear blocked state");
}
} // namespace

int main(int argc, char** argv) {
  gst_init(&argc, &argv);
  try {
    test_send_freshness_probe();
    std::cout << "[PASS] gstreamer encoded send freshness probe drops stale/corrupt frames and recovers\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
  return 0;
}

#pragma once
// Shared, opt-in media bench core. No control input or scan-out claims.
#define GST_USE_UNSTABLE_API
#include "mine_teleop/server.hpp"
#include "mine_teleop/detail/gstreamer_ice_servers.hpp"
#include "mine_teleop/detail/ice_diagnostics.hpp"
#include "mine_teleop/bench/gstreamer_decoder.hpp"
#include "mine_teleop/bench/native_control_channel.hpp"
#include "mine_teleop/bench/dtls_record_trace.hpp"
#include "mine_teleop/detail/rtp_marker.hpp"
#include "mine_teleop/bench/owned_callback_guard.hpp"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/sdp/sdp.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/video/videooverlay.h>
#include <gst/webrtc/webrtc.h>
#include <agent.h>  // libnice's pkg-config include directory is include/nice
#if defined(__APPLE__) || defined(_WIN32)
#include <gst/gl/gl.h>
#endif
#ifdef __APPLE__
#include <gst/gstmacos.h>
#include <net/if.h>
#include <netinet/in.h>
#endif
#include <cstdlib>
#include <functional>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace mine_teleop::bench {
using namespace mine_teleop;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
inline double bench_now_ms() { return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count(); }

// A pad or signal can outlive pipeline teardown. Keep callback state alive
// until GStreamer destroys its registration, including an in-flight callback.
template<typename T> void release_callback_owner(gpointer data) {
  delete static_cast<std::shared_ptr<T>*>(data);
}
template<typename T, GstPadProbeReturn (*Callback)(GstPad*, GstPadProbeInfo*, gpointer)>
GstPadProbeReturn retained_probe(GstPad* pad, GstPadProbeInfo* info, gpointer data) {
  auto owner = *static_cast<std::shared_ptr<T>*>(data);
  return Callback(pad, info, owner.get());
}

// Bench addresses may use different but equivalent IPv6 spellings. Compare
// binary addresses rather than strings, without logging either address.
inline bool same_ip_address(const std::string& left, const std::string& right) {
  std::array<unsigned char, 16> a{}, b{};
  for (const int family : {AF_INET, AF_INET6}) {
    if (inet_pton(family, left.c_str(), a.data()) == 1 &&
        inet_pton(family, right.c_str(), b.data()) == 1) return a == b;
  }
  return false;
}

inline bool allowed_bench_remote_candidate(std::string_view value, const std::vector<std::string>& remotes) {
  if (remotes.empty()) return true;
  if (value.starts_with("a=")) value.remove_prefix(2);
  std::istringstream input{std::string(value)};
  std::string foundation, component, protocol, priority, address, port, marker, type;
  input >> foundation >> component >> protocol >> priority >> address >> port >> marker >> type;
  if (!foundation.starts_with("candidate:") || (protocol != "udp" && protocol != "UDP") ||
      marker != "typ" || (type != "host" && type != "srflx" && type != "prflx")) return false;
  return std::any_of(remotes.begin(), remotes.end(), [&](const auto& expected) {
    return same_ip_address(address, expected);
  });
}

inline std::string filter_bench_remote_sdp(const std::string& sdp, const std::vector<std::string>& remotes) {
  if (remotes.empty()) return sdp;
  std::istringstream input(sdp);
  std::string output, line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.starts_with("a=candidate:") && !allowed_bench_remote_candidate(line, remotes)) continue;
    output += line + "\r\n";
  }
  return output;
}

// Match the sender's ordered camera list to SDP video sections, then to the
// configured window order. Ambiguous or incomplete mappings are unsafe.
inline std::map<std::string, std::size_t> camera_windows_by_mid(
    const GstSDPMessage* sdp, const Json& tracks, const std::vector<std::string>& cameras) {
  if (!sdp || cameras.empty() || !tracks.is_array() || tracks.size() != cameras.size())
    throw std::runtime_error("camera mapping is incomplete");
  std::unordered_set<std::string> expected;
  for (const auto& camera : cameras)
    if (camera.empty() || !expected.insert(camera).second) throw std::runtime_error("duplicate configured camera");
  std::unordered_set<std::string> assigned;
  std::map<std::string, std::size_t> result;
  std::size_t video_index = 0;
  for (guint i = 0; i < gst_sdp_message_medias_len(sdp); ++i) {
    const auto* media = gst_sdp_message_get_media(sdp, i);
    const auto* kind = gst_sdp_media_get_media(media);
    if (!kind || std::string_view(kind) != "video") continue;
    if (video_index >= tracks.size() || !tracks[video_index].is_object() ||
        !tracks[video_index].contains("camera_id") || !tracks[video_index]["camera_id"].is_string())
      throw std::runtime_error("video section has no camera identity");
    const auto camera = tracks[video_index++]["camera_id"].get<std::string>();
    const auto* mid = gst_sdp_media_get_attribute_val(media, "mid");
    const auto position = std::find(cameras.begin(), cameras.end(), camera);
    bool bundled = false;
    for (guint group = 0; mid; ++group) {
      const auto* value = gst_sdp_message_get_attribute_val_n(sdp, "group", group);
      if (!value) break;
      std::istringstream fields(value);
      std::string token; fields >> token;
      if (token != "BUNDLE") continue;
      while (fields >> token) if (token == mid) bundled = true;
    }
    // WebRTC bundle-only m-lines legitimately have port 0 in an offer.
    const bool inactive_port = gst_sdp_media_get_port(media) == 0 &&
        !(gst_sdp_media_get_attribute_val(media, "bundle-only") && bundled);
    if (!mid || !*mid || gst_sdp_media_get_attribute_val_n(media, "mid", 1) ||
        inactive_port || position == cameras.end() ||
        !assigned.insert(camera).second || !result.emplace(mid, static_cast<std::size_t>(position - cameras.begin())).second)
      throw std::runtime_error("ambiguous camera or video MID");
  }
  if (video_index != tracks.size() || assigned.size() != cameras.size())
    throw std::runtime_error("camera mapping does not cover all configured tracks");
  return result;
}

struct Options {
  std::string config, output, signaling_url, driver_id{"native-bench"}, decoder{"avdec_h264"};
  int seconds{30}, jitter_ms{30}, stall_ms{0};
  std::string ice_transport{"auto"};  // Hybrid bench can pin the comparison transport.
  std::vector<std::string> local_addresses, local_public_addresses, remote_addresses;
  std::string local_interface;
  bool allow_relay{false};
  std::string address_family{"dual"}, ice_route_mode{"all"};
  Json ice_servers{Json::array()};
  bool validate_only{false}, display{false}, full_window{false};
  std::vector<std::uintptr_t> window_handles;
  std::vector<std::string> camera_ids;
  // Optional bounded software-render path. The sample is borrowed only for
  // the duration of the callback; its caps are BGRA and its PTS was validated.
  std::function<void(const std::string&, GstSample*)> software_frame;
  std::optional<detail::NativeMediaScope> control_scope;
  bool fixture_loopback{false};  // In-process test only; never a command-line option.
  bool trace_dtls_headers{false}; // Explicit isolated mock diagnostics only.
};

#ifdef __APPLE__
// Opt-in WAN probe only. Bind each libnice ICE socket as soon as its host
// candidate appears, then check the selected socket again before acceptance.
class InterfaceBinding {
 public:
  explicit InterfaceBinding(const std::string& name) : index_(if_nametoindex(name.c_str())) {
    if (!index_) throw std::invalid_argument("unknown local interface for native WAN probe");
  }
  static void on_candidate(NiceAgent* agent, NiceCandidate* candidate, gpointer data) {
    auto& self = *static_cast<InterfaceBinding*>(data);
    auto* sockets = nice_agent_get_sockets(agent, candidate->stream_id, candidate->component_id);
    if (!sockets || sockets->len == 0) { self.failed_ = true; if (sockets) g_ptr_array_unref(sockets); return; }
    for (guint i = 0; i < sockets->len; ++i) {
      auto* socket = G_SOCKET(g_ptr_array_index(sockets, i));
      if (!self.apply(socket) || !self.matches(socket)) self.failed_ = true;
      else ++self.bound_;
    }
    g_ptr_array_unref(sockets);
  }
  bool selected(NiceAgent* agent, guint stream, guint component) {
    auto* socket = nice_agent_get_selected_socket(agent, stream, component);
    const bool ok = socket && !failed_.load() && bound_.load() > 0 && matches(socket);
    if (socket) g_object_unref(socket);
    if (!ok) failed_ = true;
    return ok;
  }
  bool healthy() const { return !failed_.load() && bound_.load() > 0; }
 private:
  bool option(GSocket* socket, int& level, int& name) const {
    if (!socket || g_socket_get_socket_type(socket) != G_SOCKET_TYPE_DATAGRAM) return false;
    if (g_socket_get_family(socket) == G_SOCKET_FAMILY_IPV4) { level=IPPROTO_IP; name=IP_BOUND_IF; return true; }
    if (g_socket_get_family(socket) == G_SOCKET_FAMILY_IPV6) { level=IPPROTO_IPV6; name=IPV6_BOUND_IF; return true; }
    return false;
  }
  bool apply(GSocket* socket) const {
    int level=0,name=0; if (!option(socket,level,name)) return false;
    GError* error=nullptr; const bool ok=g_socket_set_option(socket,level,name,static_cast<int>(index_),&error);
    g_clear_error(&error); return ok;
  }
  bool matches(GSocket* socket) const {
    int level=0,name=0,value=0; if (!option(socket,level,name)) return false;
    GError* error=nullptr; const bool ok=g_socket_get_option(socket,level,name,&value,&error);
    g_clear_error(&error); return ok && value==static_cast<int>(index_);
  }
  unsigned index_;
  std::atomic<bool> failed_{false};
  std::atomic<unsigned> bound_{0};
};
#endif
inline int integer(const std::string& text, int minimum, int maximum) {
  int result{};
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || result < minimum || result > maximum)
    throw std::invalid_argument("numeric argument outside permitted range");
  return result;
}
inline Options options(int argc, char** argv) {
  Options result;
  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    if (flag == "--validate-only") { result.validate_only = true; continue; }
    if (flag == "--display") { result.display = true; continue; }
    if (flag == "--full-window") { result.full_window = true; continue; }
    if (i + 1 >= argc) throw std::invalid_argument("missing argument: " + flag);
    const std::string value = argv[++i];
    if (flag == "--config") result.config = value;
    else if (flag == "--output") result.output = value;
    else if (flag == "--signaling-url") result.signaling_url = value;
    else if (flag == "--driver-id") result.driver_id = value;
    else if (flag == "--seconds") result.seconds = integer(value, 5, 1800);
    else if (flag == "--jitter-ms") result.jitter_ms = integer(value, 0, 200);
    else if (flag == "--consumer-stall-ms") result.stall_ms = integer(value, 0, 500);
    else if (flag == "--decoder" && (value == "avdec_h264" || value == "nvv4l2decoder" || value == "vtdec_hw")) result.decoder = value;
    else if (flag == "--wan-local-address") result.local_addresses.push_back(value);
    else if (flag == "--wan-remote-address") result.remote_addresses.push_back(value);
    else if (flag == "--wan-family" && (value == "ipv4" || value == "ipv6")) result.address_family = value;
    else throw std::invalid_argument("unknown option: " + flag);
  }
  if (result.config.empty()) throw std::invalid_argument("--config is required");
  if (!result.validate_only && result.output.empty()) throw std::invalid_argument("--output is required");
  // Remote mode uses a loopback signaling tunnel; media still uses direct ICE.
  if (!result.signaling_url.empty()) {
    const std::string prefix = "http://127.0.0.1:";
    if (!result.signaling_url.starts_with(prefix))
      throw std::invalid_argument("--signaling-url must use a loopback HTTP tunnel");
    // Accept only an origin with a numeric port: no userinfo, alternate host,
    // path or fragment that could redirect bench credentials elsewhere.
    static_cast<void>(integer(result.signaling_url.substr(prefix.size()), 1, 65535));
  }
#ifndef MINE_TELEOP_PROBE_EMBEDDED_SENDER
  if (!result.validate_only && result.signaling_url.empty())
    throw std::invalid_argument("this build requires --signaling-url (no embedded sender)");
#endif
  if (result.display && result.stall_ms) throw std::invalid_argument("display mode does not inject consumer stalls");
  if (result.full_window && (result.signaling_url.empty() || !result.display))
    throw std::invalid_argument("full-window mode requires remote signaling and display");
  if (!result.local_addresses.empty() || !result.remote_addresses.empty()) {
    if (result.local_addresses.size() != 1 || result.remote_addresses.size() != 1 || result.address_family == "dual")
      throw std::invalid_argument("WAN receiver requires one local and one remote address and an explicit family");
    for (const auto& ip : {result.local_addresses.front(), result.remote_addresses.front()}) {
      const auto info = detail::ice_address_summary(ip);
      if (info.value("address_class", "") != "public" || info.value("address_family", "") != result.address_family)
        throw std::invalid_argument("WAN receiver addresses must be public and match the requested family");
    }
    if (same_ip_address(result.local_addresses.front(), result.remote_addresses.front()))
      throw std::invalid_argument("WAN receiver endpoints must differ");
    result.ice_transport = "udp";
    result.ice_route_mode = "direct";
  } else if (result.address_family != "dual") {
    throw std::invalid_argument("WAN family requires explicit local and remote addresses");
  }
  if (result.full_window && result.local_addresses.empty())
    throw std::invalid_argument("full-window mode requires explicit WAN endpoints");
  return result;
}
inline void validate(const VehicleConfig& config) {
  if (config.runtime.control_enabled || config.vehicle_adapter.type != "mock" ||
      config.field_safety.commissioning_mode != "bench" || config.field_safety.max_speed_kph != 0 ||
      !config.runtime.media_enabled)
    throw std::invalid_argument("requires media enabled, control disabled, mock adapter, bench, and zero speed");
  const auto cameras = config.enabled_cameras();
  if (cameras.empty() || cameras.size() > 8) throw std::invalid_argument("requires 1..8 enabled cameras");
  for (const auto& camera : cameras) {
    if (config.realtime_profile(camera.realtime_profile).codec != "h264")
      throw std::invalid_argument("native receiver probe supports H.264 only");
  }
}

// Isolated zero-speed mock-control experiment only. The local config is necessary
// but is not remote mock/CAN containment evidence.
inline void validate_mock_control(const VehicleConfig& config) {
  if (!config.runtime.control_enabled || !config.vehicle_id.starts_with("test_bench_") ||
      config.field_safety.max_time_sync_uncertainty_ms < 0)
    throw std::invalid_argument("requires isolated mock control");
  const auto cameras = config.enabled_cameras();
  if (cameras.size() != 2 || std::any_of(cameras.begin(), cameras.end(), [](const auto& camera) {
        return !camera.critical_for_control;
      })) throw std::invalid_argument("requires exactly two critical cameras");
  auto receive_only = config;
  receive_only.runtime.control_enabled = false;
  validate(receive_only);
}

// Bounded observations. Quantiles use all stored samples; truncation is explicit.
struct Samples {
  std::vector<double> values;
  std::uint64_t count{}, omitted{};
  double sum{}, maximum{};
  void add(double value) {
    if (!std::isfinite(value) || value < 0) return;
    ++count; sum += value; maximum = std::max(maximum, value);
    if (values.size() < 131072) values.push_back(value); else ++omitted;
  }
  Json json() const {
    auto sorted = values;
    std::sort(sorted.begin(), sorted.end());
    const auto percentile = [&](double fraction) -> Json {
      if (sorted.empty()) return nullptr;
      return sorted[static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(sorted.size()))) - 1];
    };
    return {{"count", count}, {"omitted", omitted}, {"mean_ms", count ? Json(sum / static_cast<double>(count)) : Json(nullptr)},
            {"p50_ms", percentile(.50)}, {"p95_ms", percentile(.95)}, {"p99_ms", percentile(.99)},
            {"max_ms", count ? Json(maximum) : Json(nullptr)}};
  }
};
struct StructureDelete { void operator()(GstStructure* value) const { if (value) gst_structure_free(value); } };
using Structure = std::unique_ptr<GstStructure, StructureDelete>;
struct PromiseState {
  std::mutex mutex;
  std::condition_variable condition;
  bool done{};
  Structure reply;
};
template<typename Emit> Structure request(Emit emit) {
  auto state = std::make_shared<PromiseState>();
  auto* promise = gst_promise_new_with_change_func([](GstPromise* value, gpointer data) {
    auto shared = *static_cast<std::shared_ptr<PromiseState>*>(data);
    std::lock_guard lock(shared->mutex);
    if (gst_promise_wait(value) == GST_PROMISE_RESULT_REPLIED) {
      if (const auto* reply = gst_promise_get_reply(value)) shared->reply.reset(gst_structure_copy(reply));
    }
    shared->done = true;
    shared->condition.notify_one();
  }, new std::shared_ptr<PromiseState>(state), [](gpointer data) {
    delete static_cast<std::shared_ptr<PromiseState>*>(data);
  });
  emit(promise);
  std::unique_lock lock(state->mutex);
  const bool completed = state->condition.wait_for(lock, 5s, [&] { return state->done; });
  lock.unlock();
  if (!completed) gst_promise_interrupt(promise);
  gst_promise_unref(promise);
  if (!completed) throw std::runtime_error("GStreamer promise timed out");
  if (state->reply && gst_structure_has_field(state->reply.get(), "error")) {
    gchar* text = gst_structure_to_string(state->reply.get());
    const std::string message = text ? text : "GStreamer promise failed";
    g_free(text);
    throw std::runtime_error(message);
  }
  return std::move(state->reply);
}
inline Json structure_json(const GstStructure* structure) {
  Json result = Json::object();
  if (!structure) return result;
  for (int i = 0; i < gst_structure_n_fields(structure); ++i) {
    const char* name = gst_structure_nth_field_name(structure, i);
    const GValue* value = gst_structure_get_value(structure, name);
    if (GST_VALUE_HOLDS_STRUCTURE(value)) result[name] = structure_json(gst_value_get_structure(value));
    else if (G_VALUE_HOLDS_STRING(value)) result[name] = g_value_get_string(value) ? g_value_get_string(value) : "";
    else if (G_VALUE_HOLDS_UINT(value)) result[name] = g_value_get_uint(value);
    else if (G_VALUE_HOLDS_UINT64(value)) result[name] = g_value_get_uint64(value);
    else if (G_VALUE_HOLDS_INT(value)) result[name] = g_value_get_int(value);
    else if (G_VALUE_HOLDS_INT64(value)) result[name] = g_value_get_int64(value);
    else if (G_VALUE_HOLDS_DOUBLE(value)) result[name] = g_value_get_double(value);
    else if (G_VALUE_HOLDS_BOOLEAN(value)) result[name] = static_cast<bool>(g_value_get_boolean(value));
    else { gchar* text = gst_value_serialize(value); result[name] = text ? text : ""; g_free(text); }
  }
  return result;
}

// Receiver-local time at the jitterbuffer input (after SRTP decryption).
// This is not a capture timestamp and not the kernel's packet arrival time.
struct ArrivalTimes {
  std::mutex mutex;
  std::map<std::uint64_t, double> latest;
  bool trace_markers{false};  // Set before the receiver pipeline starts.
  std::vector<std::pair<std::uint32_t, double>> marker_events;
  std::uint64_t marker_events_dropped{};
  std::vector<std::pair<std::uint32_t, double>> wire_marker_events;
  std::uint64_t wire_marker_events_dropped{};
  // nicesrc still carries SRTP: inspect only the clear RTP header, never payload.
  static void record_wire_buffer(ArrivalTimes& self, GstBuffer* buffer) {
    std::array<std::uint8_t, 12> header{};
    if (!buffer || gst_buffer_extract(buffer, 0, header.data(), header.size()) != header.size()) return;
    const auto ssrc = detail::rtp_marker_ssrc(header);
    if (!ssrc) return;
    const auto now = bench_now_ms();
    std::lock_guard lock(self.mutex);
    if (self.wire_marker_events.size() < 131072) self.wire_marker_events.emplace_back(*ssrc, now);
    else ++self.wire_marker_events_dropped;
  }
  static GstPadProbeReturn record_wire(GstPad*, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<ArrivalTimes*>(data);
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
      record_wire_buffer(self, GST_PAD_PROBE_INFO_BUFFER(info));
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
      auto* list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
      if (list) for (guint i = 0; i < gst_buffer_list_length(list); ++i)
        record_wire_buffer(self, gst_buffer_list_get(list, i));
    }
    return GST_PAD_PROBE_OK;
  }
  static GstPadProbeReturn record(GstPad*, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<ArrivalTimes*>(data);
    auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
    if (buffer && gst_rtp_buffer_map(buffer, GST_MAP_READ, &packet)) {
      const auto ssrc = gst_rtp_buffer_get_ssrc(&packet);
      const bool marker = gst_rtp_buffer_get_marker(&packet);
      const auto key = (static_cast<std::uint64_t>(ssrc) << 32) |
          gst_rtp_buffer_get_timestamp(&packet);
      gst_rtp_buffer_unmap(&packet);
      const auto now = bench_now_ms();
      std::lock_guard lock(self.mutex);
      self.latest[key] = now;
      if (self.trace_markers && marker) {
        if (self.marker_events.size() < 131072) self.marker_events.emplace_back(ssrc, now);
        else ++self.marker_events_dropped;
      }
      // A handful of frames in flight, bounded even with malformed traffic.
      if (self.latest.size() > 512) {
        auto oldest = std::min_element(self.latest.begin(), self.latest.end(),
            [](const auto& a, const auto& b) { return a.second < b.second; });
        self.latest.erase(oldest);
      }
    }
    return GST_PAD_PROBE_OK;
  }
  double get(std::uint64_t key) {
    std::lock_guard lock(mutex);
    const auto it = latest.find(key);
    return it == latest.end() ? 0 : it->second;
  }
  Json markers() {
    std::lock_guard lock(mutex);
    Json events = Json::array();
    for (const auto& [ssrc, time] : marker_events) events.push_back({ssrc, time});
    return {{"events_ssrc_clock_ms", std::move(events)}, {"dropped", marker_events_dropped}};
  }
  Json wire_markers() {
    std::lock_guard lock(mutex);
    Json events = Json::array();
    for (const auto& [ssrc, time] : wire_marker_events) events.push_back({ssrc, time});
    return {{"events_ssrc_clock_ms", std::move(events)}, {"dropped", wire_marker_events_dropped}};
  }
};
struct Track {
  std::string pad, camera_id;
  std::shared_ptr<ArrivalTimes> arrivals;
  GstElement* sink{};  // owned reference until the consumer stops
  std::jthread consumer;
  std::mutex mutex;
  std::map<GstClockTime, double> compressed_at, decoded_at;
  std::unordered_set<std::uint64_t> rtp_timestamps, decoded_pts;
  std::unordered_set<std::string> decoded_memory_types;
  std::uint64_t rtp_packets{}, decoded_buffers{}, duplicate_decoded_pts{}, regressed_decoded_pts{}, invalid_decoded_pts{}, corrupt_decoded_buffers{}, identity_overflow{};
  std::optional<std::uint32_t> first_rtp_ssrc;
  std::uint64_t other_rtp_ssrc_packets{};
  std::string consumer_error;
  Samples decode_ms, decoded_gap_ms, consumed_gap_ms, consume_wait_ms;
  Json decoded_events = Json::array(), drawn_events = Json::array(), received_events = Json::array();
  GstClockTime last_draw_pts{GST_CLOCK_TIME_NONE};
  GstClockTime last_decoded_pts{GST_CLOCK_TIME_NONE};
  std::uint64_t decoded{}, consumed{}, unmatched_decode{}, unmatched_consume{};
  double first{}, last_decoded{}, last_consumed{};
  int stalls{};
  std::atomic<int> frame_width{0}, frame_height{0};
  std::atomic<std::uint64_t> caps_probe_seq{0};
  ~Track() { stop(); if (sink) gst_object_unref(sink); }
  void stop() { consumer.request_stop(); if (consumer.joinable()) consumer.join(); }
  static void remember(std::map<GstClockTime, double>& times, GstClockTime pts, double time) {
    if (GST_CLOCK_TIME_IS_VALID(pts)) times[pts] = time;
    while (times.size() > 128) times.erase(times.begin());
  }
  static GstPadProbeReturn rtp(GstPad*, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<Track*>(data);
    auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstRTPBuffer packet = GST_RTP_BUFFER_INIT;
    if (buffer && gst_rtp_buffer_map(buffer, GST_MAP_READ, &packet)) {
      const auto ssrc = gst_rtp_buffer_get_ssrc(&packet);
      const auto identity = (static_cast<std::uint64_t>(ssrc) << 32) |
          gst_rtp_buffer_get_timestamp(&packet);
      const bool marker = gst_rtp_buffer_get_marker(&packet);
      gst_rtp_buffer_unmap(&packet);
      const double received = marker && self.arrivals ? self.arrivals->get(identity) : 0;
      std::lock_guard lock(self.mutex);
      if (!self.first_rtp_ssrc) self.first_rtp_ssrc = ssrc;
      else if (*self.first_rtp_ssrc != ssrc) ++self.other_rtp_ssrc_packets;
      if (received > 0 && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(buffer)) && self.received_events.size() < 131072)
        self.received_events.push_back({GST_BUFFER_PTS(buffer), received});
      ++self.rtp_packets;
      if (self.rtp_timestamps.size() < 131072) self.rtp_timestamps.insert(identity); else ++self.identity_overflow;
    }
    return GST_PAD_PROBE_OK;
  }
  static GstPadProbeReturn compressed(GstPad*, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<Track*>(data);
    const auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buffer) { std::lock_guard lock(self.mutex); remember(self.compressed_at, GST_BUFFER_PTS(buffer), bench_now_ms()); }
    return GST_PAD_PROBE_OK;
  }
  static GstPadProbeReturn raw(GstPad* pad, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<Track*>(data);
    auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (buffer) {
      if (pad && (self.frame_width.load(std::memory_order_relaxed) <= 0 ||
                  (self.caps_probe_seq.fetch_add(1, std::memory_order_relaxed) & 7U) == 0U)) {
        if (GstCaps* caps = gst_pad_get_current_caps(pad)) {
          if (gst_caps_get_size(caps) > 0) {
            const GstStructure* st_caps = gst_caps_get_structure(caps, 0);
            int w = 0, h = 0;
            if (st_caps && gst_structure_get_int(st_caps, "width", &w) &&
                gst_structure_get_int(st_caps, "height", &h) && w > 0 && h > 0) {
              self.frame_width.store(w, std::memory_order_relaxed);
              self.frame_height.store(h, std::memory_order_relaxed);
            }
          }
          gst_caps_unref(caps);
        }
      }
      const double now = bench_now_ms();
      std::lock_guard lock(self.mutex);
      ++self.decoded_buffers;
      if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_CORRUPTED)) {
        ++self.corrupt_decoded_buffers; return GST_PAD_PROBE_DROP;
      }
      const auto pts = GST_BUFFER_PTS(buffer);
      for(guint index=0;index<gst_buffer_n_memory(buffer) && index<64;++index) {
        const auto* memory=gst_buffer_peek_memory(buffer,index);
        if(self.decoded_memory_types.size()<8)
          self.decoded_memory_types.insert(memory->allocator && memory->allocator->mem_type?memory->allocator->mem_type:"unknown");
      }
      if (!GST_CLOCK_TIME_IS_VALID(pts)) { ++self.invalid_decoded_pts; return GST_PAD_PROBE_DROP; }
      if (self.decoded_pts.size() >= 131072) { ++self.identity_overflow; return GST_PAD_PROBE_DROP; }
      // Decoder drain may repeat an output PTS. It must not refresh frame age,
      // inflate FPS or replace the newest sample with a repeat of old content.
      if (self.decoded_pts.contains(pts)) { ++self.duplicate_decoded_pts; return GST_PAD_PROBE_DROP; }
      // A distinct but older decoded frame must not renew display freshness.
      // Discontinuous/restarted timestamps require a new track/session instead.
      if (GST_CLOCK_TIME_IS_VALID(self.last_decoded_pts) && pts < self.last_decoded_pts) {
        ++self.regressed_decoded_pts; return GST_PAD_PROBE_DROP;
      }
      self.decoded_pts.insert(pts);
      self.last_decoded_pts = pts;
      const auto found = self.compressed_at.find(GST_BUFFER_PTS(buffer));
      if (found != self.compressed_at.end()) { self.decode_ms.add(now - found->second); self.compressed_at.erase(found); }
      else ++self.unmatched_decode;
      remember(self.decoded_at, GST_BUFFER_PTS(buffer), now);
      if (self.last_decoded > 0) self.decoded_gap_ms.add(now - self.last_decoded); else self.first = now;
      if (self.decoded_events.size() < 131072) self.decoded_events.push_back({pts, now});
      self.last_decoded = now;
      ++self.decoded;
    }
    return GST_PAD_PROBE_OK;
  }
  // client-draw runs when GL is about to draw a sample, not at scan-out.
  // Returning FALSE preserves glimagesink's default renderer.
  static gboolean draw(GstElement*, gpointer, GstSample* sample, gpointer data) {
    auto& self = *static_cast<Track*>(data);
    auto* buffer = sample ? gst_sample_get_buffer(sample) : nullptr;
    if (buffer) {
      std::lock_guard lock(self.mutex);
      const auto pts = GST_BUFFER_PTS(buffer);
      if (GST_CLOCK_TIME_IS_VALID(pts) && self.decoded_pts.contains(pts) &&
          (!GST_CLOCK_TIME_IS_VALID(self.last_draw_pts) || pts > self.last_draw_pts)) {
        self.last_draw_pts = pts;
        if (self.drawn_events.size() < 131072) self.drawn_events.push_back({pts, bench_now_ms()});
      }
    }
    return FALSE;
  }
  static gboolean retained_draw(GstElement* element, gpointer context, GstSample* sample, gpointer data) {
    auto owner = *static_cast<std::shared_ptr<Track>*>(data);
    return draw(element, context, sample, owner.get());
  }
  static void release_draw_owner(gpointer data, GClosure*) { release_callback_owner<Track>(data); }
  static GstPadProbeReturn display_sink(GstPad*, GstPadProbeInfo* info, gpointer data) {
    auto& self = *static_cast<Track*>(data);
    if (auto* buffer = GST_PAD_PROBE_INFO_BUFFER(info)) {
      std::lock_guard lock(self.mutex);
      const auto pts = GST_BUFFER_PTS(buffer);
      if (GST_CLOCK_TIME_IS_VALID(pts) && self.decoded_pts.contains(pts) &&
          (!GST_CLOCK_TIME_IS_VALID(self.last_draw_pts) || pts > self.last_draw_pts)) {
        self.last_draw_pts = pts;
        if (self.drawn_events.size() < 131072) self.drawn_events.push_back({pts, bench_now_ms()});
      }
    }
    return GST_PAD_PROBE_OK;
  }
  Json counters() {
    std::lock_guard lock(mutex);
    return {{"pad", pad}, {"camera_id", camera_id}, {"decoded", decoded}, {"consumed", consumed}, {"drawn", drawn_events.size()},
            {"last_consumed_ms", last_consumed}, {"rtp_packets", rtp_packets},
            {"rtp_unique_frames", rtp_timestamps.size()},
            {"first_rtp_ssrc", first_rtp_ssrc ? Json(*first_rtp_ssrc) : Json(nullptr)},
            {"other_rtp_ssrc_packets", other_rtp_ssrc_packets},
            {"frame_width", frame_width.load(std::memory_order_relaxed)},
            {"frame_height", frame_height.load(std::memory_order_relaxed)},
            {"decode_count", decode_ms.count}, {"decode_sum_ms", decode_ms.sum}};
  }
  void start(int stall_ms, std::function<void(const std::string&, GstSample*)> software_frame) {
    consumer = std::jthread([this, stall_ms, software_frame = std::move(software_frame)](std::stop_token stop) {
      auto next_stall = Clock::now() + 1s;
      while (!stop.stop_requested()) {
        if (stall_ms > 0 && Clock::now() >= next_stall) {
          std::this_thread::sleep_for(std::chrono::milliseconds(stall_ms));
          next_stall = Clock::now() + 1s;
          std::lock_guard lock(mutex); ++stalls;
        }
        GstSample* sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 50 * GST_MSECOND);
        if (!sample) { if (gst_app_sink_is_eos(GST_APP_SINK(sink))) break; continue; }
        const double now = bench_now_ms();
        const auto* buffer = gst_sample_get_buffer(sample);
        {
          std::lock_guard lock(mutex);
          const auto found = decoded_at.find(GST_BUFFER_PTS(buffer));
          if (found != decoded_at.end()) { consume_wait_ms.add(now - found->second); decoded_at.erase(found); }
          else ++unmatched_consume;
          if (last_consumed > 0) consumed_gap_ms.add(now - last_consumed);
          last_consumed = now; ++consumed;
        }
        if (software_frame) {
          try { software_frame(camera_id, sample); }
          catch (...) {
            std::lock_guard lock(mutex);
            consumer_error = "software frame delivery failed";
            gst_sample_unref(sample);
            return;
          }
        }
        gst_sample_unref(sample);
      }
    });
  }
  Json json() {
    std::lock_guard lock(mutex);
    return {{"pad", pad}, {"camera_id", camera_id}, {"decoded_frames", decoded}, {"decoded_buffers", decoded_buffers}, {"consumed_frames", consumed},
            {"rtp_packets", rtp_packets}, {"rtp_unique_frame_timestamps", rtp_timestamps.size()},
            {"decoded_unique_pts", decoded_pts.size()}, {"duplicate_decoded_pts", duplicate_decoded_pts},
            {"regressed_decoded_pts", regressed_decoded_pts},
            {"invalid_decoded_pts", invalid_decoded_pts}, {"identity_observation_overflow", identity_overflow},
            {"corrupt_decoded_buffers", corrupt_decoded_buffers},
            {"decoded_memory_types", decoded_memory_types},
            {"not_consumed_frames", decoded - consumed}, {"injected_consumer_stalls", stalls},
            {"decoded_fps", decoded > 1 && last_decoded > first ? (static_cast<double>(decoded - 1) * 1000 / (last_decoded - first)) : 0},
            {"depay_to_decode", decode_ms.json()}, {"decoded_frame_gap", decoded_gap_ms.json()},
            {"consumed_frame_gap", consumed_gap_ms.json()}, {"decode_to_consume", consume_wait_ms.json()},
            {"received_events_pts_ns_clock_ms", received_events},
            {"decoded_events_pts_ns_clock_ms", decoded_events}, {"draw_events_pts_ns_clock_ms", drawn_events},
            {"unmatched_decode_pts", unmatched_decode}, {"unmatched_consume_pts", unmatched_consume}};
  }
};

class Receiver {
 public:
  explicit Receiver(const Options& options) : options_(options) {
    arrivals_->trace_markers = options.trace_dtls_headers;
    pipeline_ = gst_pipeline_new("native-receiver");
    peer_ = gst_element_factory_make("webrtcbin", "peer");
    if (!peer_) { gst_object_unref(pipeline_); pipeline_ = nullptr; throw std::runtime_error("webrtcbin unavailable"); }
    gst_bin_add(GST_BIN(pipeline_), peer_);
    if (options.control_scope) {
      try { control_channel_ = std::make_unique<detail::NativeControlChannel>(peer_, *options.control_scope); }
      catch (...) { gst_object_unref(pipeline_); pipeline_ = nullptr; peer_ = nullptr; throw; }
    }
    g_object_set(peer_, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE,
                 "latency", static_cast<guint>(options.jitter_ms), nullptr);
    detail::configure_webrtc_ice_servers(peer_, options.ice_servers, options.ice_route_mode != "direct");
    if (options.ice_route_mode == "relay") g_object_set(peer_, "ice-transport-policy", GST_WEBRTC_ICE_TRANSPORT_POLICY_RELAY, nullptr);
    g_signal_connect(pipeline_, "deep-element-added", G_CALLBACK(on_element), this);
    g_signal_connect(peer_, "pad-added", G_CALLBACK(on_pad), this);
    g_signal_connect(peer_, "on-ice-candidate", G_CALLBACK(on_candidate), this);
  }
  ~Receiver() { stop(); if (nice_) g_object_unref(nice_); gst_object_unref(pipeline_); }
  void start() {
    GObject* ice = nullptr;
    g_object_get(peer_, "ice-agent", &ice, nullptr);
    if (ice) {
      if (g_object_class_find_property(G_OBJECT_GET_CLASS(ice), "agent")) g_object_get(ice, "agent", &nice_, nullptr);
      g_object_unref(ice);
    }
    if (!nice_) throw std::runtime_error("libnice selected-pair observation unavailable");
    if (options_.fixture_loopback) {
      NiceAddress address; nice_address_init(&address);
      if (!nice_address_set_from_string(&address, "127.0.0.1") || !nice_agent_add_local_address(nice_, &address))
        throw std::runtime_error("cannot bind synthetic receiver to loopback");
      g_object_set(nice_, "ice-tcp", FALSE, nullptr);
    }
#ifdef __APPLE__
    if (!options_.local_interface.empty()) {
      interface_binding_ = std::make_unique<InterfaceBinding>(options_.local_interface);
      binding_guard_->bind(interface_binding_.get());
      g_signal_connect_data(nice_, "new-candidate-full", G_CALLBACK(on_binding_candidate_guarded),
          new std::shared_ptr<BindingGuard>(binding_guard_), release_guard<BindingGuard>, GConnectFlags(0));
    }
#else
    if (!options_.local_interface.empty()) throw std::runtime_error("native interface pinning is macOS-only");
#endif
    for (const auto& local_address : options_.local_addresses) {
      NiceAddress address;
      nice_address_init(&address);
      if (!nice_address_set_from_string(&address, local_address.c_str()) ||
          !nice_agent_add_local_address(nice_, &address)) throw std::runtime_error("cannot bind bench ICE address");
    }
    if (options_.ice_transport == "tcp") g_object_set(nice_, "ice-udp", FALSE, nullptr);
    else if (options_.ice_transport == "udp") g_object_set(nice_, "ice-tcp", FALSE, nullptr);
    nice_guard_->bind(this);
    g_signal_connect_data(nice_, "new-selected-pair-full", G_CALLBACK(on_pair_guarded),
        new std::shared_ptr<PairGuard>(nice_guard_), release_guard<PairGuard>, GConnectFlags(0));
    if (gst_element_set_state(pipeline_, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
      throw std::runtime_error("receiver failed to start");
  }
  void stop() {
    if (stopped_.exchange(true)) return;
    // libnice calls back from its own thread, which stopping the pipeline does
    // not join. Retiring the guards waits for a callback that is already running
    // and turns every later one into a no-op, so ~Receiver cannot race a callback.
    nice_guard_->retire();
#ifdef __APPLE__
    binding_guard_->retire();
#endif
    if (control_channel_) control_channel_->retire();
    g_signal_handlers_disconnect_by_data(peer_, this);
    g_signal_handlers_disconnect_by_data(pipeline_, this);
    gst_element_set_state(pipeline_, GST_STATE_NULL);
    std::vector<std::shared_ptr<Track>> tracks;
    { std::lock_guard lock(mutex_); tracks = tracks_; }
    for (auto& track : tracks) track->stop();
  }
  std::string answer(const Json& offer) {
    if (!negotiation_.empty()) throw std::runtime_error("probe stops on renegotiation; new measurement required");
    negotiation_ = offer.at("media_negotiation_id").get<std::string>();
    if (options_.control_scope && options_.control_scope->attempt != negotiation_)
      throw std::runtime_error("control channel belongs to another media attempt");
    const auto text = filter_bench_remote_sdp(offer.at("sdp").get<std::string>(), options_.remote_addresses);
    GstSDPMessage* sdp = nullptr;
    if (gst_sdp_message_new(&sdp) != GST_SDP_OK) throw std::runtime_error("SDP allocation failed");
    if (gst_sdp_message_parse_buffer(reinterpret_cast<const guint8*>(text.data()), static_cast<guint>(text.size()), sdp) != GST_SDP_OK) {
      gst_sdp_message_free(sdp); throw std::runtime_error("invalid SDP offer");
    }
    if (!options_.camera_ids.empty()) {
      try {
        auto mapping = camera_windows_by_mid(sdp, offer.value("media_tracks", Json::array()), options_.camera_ids);
        std::lock_guard lock(mutex_); camera_windows_ = std::move(mapping);
      } catch (...) { gst_sdp_message_free(sdp); throw; }
    }
    auto* description = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_OFFER, sdp);
    try { request([&](GstPromise* promise) { g_signal_emit_by_name(peer_, "set-remote-description", description, promise); }); }
    catch (...) { gst_webrtc_session_description_free(description); throw; }
    gst_webrtc_session_description_free(description);
    auto reply = request([&](GstPromise* promise) { g_signal_emit_by_name(peer_, "create-answer", nullptr, promise); });
    GstWebRTCSessionDescription* result = nullptr;
    if (!reply || !gst_structure_get(reply.get(), "answer", GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &result, nullptr) || !result)
      throw std::runtime_error("answer unavailable");
    try { request([&](GstPromise* promise) { g_signal_emit_by_name(peer_, "set-local-description", result, promise); }); }
    catch (...) { gst_webrtc_session_description_free(result); throw; }
    gchar* answer_text = gst_sdp_message_as_text(result->sdp);
    const std::string answer = answer_text ? answer_text : "";
    g_free(answer_text); gst_webrtc_session_description_free(result);
    return answer;
  }
  void candidate(const Json& payload) {
    if (payload.value("media_negotiation_id", "") != negotiation_) return;
    const auto candidate = payload.contains("candidate") && payload["candidate"].is_object() ? payload["candidate"] : payload;
    if (!allowed_bench_remote_candidate(candidate.at("candidate").get<std::string>(), options_.remote_addresses)) return;
    g_signal_emit_by_name(peer_, "add-ice-candidate", candidate.value("sdpMLineIndex", 0U), candidate.at("candidate").get<std::string>().c_str());
  }
  Json selected_pair() { std::lock_guard lock(mutex_); return selected_pair_; }
  std::string peer_connection_state() const {
    if (!peer_ || stopped_.load()) return "closed";
    GstWebRTCPeerConnectionState state = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
    g_object_get(peer_, "connection-state", &state, nullptr);
    switch (state) {
      case GST_WEBRTC_PEER_CONNECTION_STATE_NEW: return "new";
      case GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTING: return "connecting";
      case GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED: return "connected";
      case GST_WEBRTC_PEER_CONNECTION_STATE_DISCONNECTED: return "disconnected";
      case GST_WEBRTC_PEER_CONNECTION_STATE_FAILED: return "failed";
      case GST_WEBRTC_PEER_CONNECTION_STATE_CLOSED: return "closed";
    }
    return "new";
  }
  detail::NativeControlChannel* control_channel() { return control_channel_.get(); }
  detail::DtlsRecordTrace::Batch drain_dtls_trace() { return dtls_trace_->drain(); }
  std::deque<Json> candidates() { std::lock_guard lock(mutex_); std::deque<Json> result; result.swap(candidates_); return result; }
  void check() {
    { std::lock_guard lock(mutex_);
      if (!error_.empty()) throw std::runtime_error(error_);
      for (const auto& track : tracks_) {
        std::lock_guard track_lock(track->mutex);
        if (!track->consumer_error.empty()) throw std::runtime_error(track->consumer_error);
      }
    }
    auto* bus = gst_element_get_bus(pipeline_);
    auto* message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gst_object_unref(bus);
    if (message) {
      GError* error = nullptr; gchar* debug = nullptr;
      gst_message_parse_error(message, &error, &debug);
      const std::string text = error ? error->message : "receiver pipeline error";
      g_clear_error(&error); g_free(debug); gst_message_unref(message);
      throw std::runtime_error(text);
    }
  }
  Json stats() {
    auto result = request([&](GstPromise* promise) { g_signal_emit_by_name(peer_, "get-stats", nullptr, promise); });
    return structure_json(result.get());
  }
  Json counters() {
    Json result = Json::array();
    std::lock_guard lock(mutex_);
    for (auto& track : tracks_) result.push_back(track->counters());
    return result;
  }
  Json report() {
    Json tracks = Json::array();
    std::lock_guard lock(mutex_);
    for (auto& track : tracks_) tracks.push_back(track->json());
    return {{"tracks", tracks}, {"jitter_input_markers", arrivals_->markers()}, {"ice_input_markers", arrivals_->wire_markers()}, {"selected_pair", selected_pair_}, {"selected_pair_changes", pair_changes_},
      {"surface_budget", {{"consumer_queue_slots",options_.display?1:0},{"appsink_slots",1},{"consumer_held_slots",1},
          {"display_queue_slots",options_.display?1:0},{"decoder_reference_surfaces",nullptr},
          {"gpu_inflight_surfaces",nullptr},{"pool_capacity",nullptr},{"verified",false},
          {"note","Known queue references may share a surface; driver pool and GL retention are unknown. No zero-copy claim."}}},
            {"local_candidates", local_candidates_}, {"jitter_target_ms", options_.jitter_ms},
            {"appsink_max_buffers", 1}, {"appsink_drop", true}, {"sink_sync", false}, {"decoder", options_.decoder},
            {"display_presented", false}, {"display_requested", options_.display},
            {"display_measurement", "GL draw callback is not scan-out"}, {"control_tested", false}};
  }
 private:
  static void on_element(GstBin*, GstBin*, GstElement* element, gpointer data) {
    auto& self = *static_cast<Receiver*>(data);
    auto* factory = gst_element_get_factory(element);
    if (!factory) return;
    const std::string_view name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory));
    if (self.options_.trace_dtls_headers && name == "nicesrc") {
      if (auto* src = gst_element_get_static_pad(element, "src")) {
        gst_pad_add_probe(src, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
            retained_probe<ArrivalTimes, ArrivalTimes::record_wire>,
            new std::shared_ptr<ArrivalTimes>(self.arrivals_), release_callback_owner<ArrivalTimes>);
        gst_object_unref(src);
      }
    }
    if (self.options_.trace_dtls_headers && name == "nicesink") {
      if (auto* sink = gst_element_get_static_pad(element, "sink")) {
        gst_pad_add_probe(sink, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
            retained_probe<detail::DtlsRecordTrace, trace_outbound_dtls>,
            new std::shared_ptr<detail::DtlsRecordTrace>(self.dtls_trace_), release_callback_owner<detail::DtlsRecordTrace>);
        gst_object_unref(sink);
      }
    }
    if (name != "rtpjitterbuffer") return;
    auto* sink = gst_element_get_static_pad(element, "sink");
    gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, retained_probe<ArrivalTimes, ArrivalTimes::record>,
        new std::shared_ptr<ArrivalTimes>(self.arrivals_), release_callback_owner<ArrivalTimes>);
    gst_object_unref(sink);
  }
  static GstPadProbeReturn trace_outbound_dtls(GstPad*, GstPadProbeInfo* info, gpointer data) {
    const auto record = [data](GstBuffer* buffer) {
      if (!buffer) return;
      std::array<std::uint8_t, 13> header{};
      const auto count = gst_buffer_extract(buffer, 0, header.data(), header.size());
      const auto now = std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
      static_cast<detail::DtlsRecordTrace*>(data)->record(header.data(), count, gst_buffer_get_size(buffer), now);
    };
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) record(GST_PAD_PROBE_INFO_BUFFER(info));
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
      auto* list = GST_PAD_PROBE_INFO_BUFFER_LIST(info);
      if (list) for (guint i = 0; i < gst_buffer_list_length(list); ++i) record(gst_buffer_list_get(list, i));
    }
    return GST_PAD_PROBE_OK;
  }
  static const char* candidate_type(NiceCandidateType type) {
    switch (type) {
      case NICE_CANDIDATE_TYPE_HOST: return "host";
      case NICE_CANDIDATE_TYPE_SERVER_REFLEXIVE: return "srflx";
      case NICE_CANDIDATE_TYPE_PEER_REFLEXIVE: return "prflx";
      case NICE_CANDIDATE_TYPE_RELAYED: return "relay";
    }
    return "unknown";
  }
  using PairGuard = detail::OwnedCallbackGuard<Receiver>;
  template <typename Guard>
  static void release_guard(gpointer data, GClosure*) { delete static_cast<std::shared_ptr<Guard>*>(data); }
  static void on_pair_guarded(NiceAgent* agent, guint stream, guint component, NiceCandidate* local,
                              NiceCandidate* remote, gpointer data) {
    const auto guard = *static_cast<std::shared_ptr<PairGuard>*>(data);
    guard->call([&](Receiver& self) { on_pair(agent, stream, component, local, remote, &self); });
  }
#ifdef __APPLE__
  using BindingGuard = detail::OwnedCallbackGuard<InterfaceBinding>;
  static void on_binding_candidate_guarded(NiceAgent* agent, NiceCandidate* candidate, gpointer data) {
    const auto guard = *static_cast<std::shared_ptr<BindingGuard>*>(data);
    guard->call([&](InterfaceBinding& binding) { InterfaceBinding::on_candidate(agent, candidate, &binding); });
  }
#endif
  static void on_pair(NiceAgent* agent, guint stream, guint component, NiceCandidate* local, NiceCandidate* remote, gpointer data) {
    auto& self = *static_cast<Receiver*>(data);
    if (!local || !remote) return;
#ifdef __APPLE__
    const bool interface_ok = !self.interface_binding_ || self.interface_binding_->selected(agent,stream,component);
#else
    (void)agent;
    const bool interface_ok = true;
#endif
    std::lock_guard lock(self.mutex_);
    if (!interface_ok) self.error_ = "selected ICE socket is not bound to the requested physical interface";
    ++self.pair_changes_;
    char local_ip[NICE_ADDRESS_STRING_LEN]{}, remote_ip[NICE_ADDRESS_STRING_LEN]{};
    nice_address_to_string(&local->addr, local_ip); nice_address_to_string(&remote->addr, remote_ip);
    self.selected_pair_ = {{"local_address", local_ip}, {"remote_address", remote_ip}, {"source", "libnice-new-selected-pair-full"}, {"stream", stream}, {"component", component},
        {"local_port", nice_address_get_port(&local->addr)}, {"remote_port", nice_address_get_port(&remote->addr)},
        {"local_type", candidate_type(local->type)}, {"remote_type", candidate_type(remote->type)},
        {"local_transport", local->transport == NICE_CANDIDATE_TRANSPORT_UDP ? "udp" : "tcp"},
        {"remote_transport", remote->transport == NICE_CANDIDATE_TRANSPORT_UDP ? "udp" : "tcp"}};
    // NiceCandidate.transport describes the allocation, not the client->TURN
    // leg. The supported libnice API cannot attest both peers' TURN legs/URLs.
    // Preserve that absence explicitly; no configured URL may fill this gap.
    self.selected_pair_["local_relay_protocol"] = "unknown";
    self.selected_pair_["remote_relay_protocol"] = "unknown";
    self.selected_pair_["interface_bound"] = interface_ok && !self.options_.local_interface.empty();
    // Latch even a brief forbidden path change between periodic samples.
    const auto& opts = self.options_;
    if (!opts.local_addresses.empty()) {
      const auto contains = [](const auto& values, const std::string& ip) {
        return std::any_of(values.begin(), values.end(), [&](const auto& expected) { return same_ip_address(expected, ip); });
      };
      const bool relay = local->type == NICE_CANDIDATE_TYPE_RELAYED || remote->type == NICE_CANDIDATE_TYPE_RELAYED;
      const bool local_known = contains(opts.local_addresses, local_ip) || contains(opts.local_public_addresses, local_ip);
      const bool family_ok = (std::string(local_ip).find(':') != std::string::npos) == (std::string(remote_ip).find(':') != std::string::npos) &&
          (opts.address_family == "dual" || ((std::string(local_ip).find(':') != std::string::npos) ? opts.address_family == "ipv6" : opts.address_family == "ipv4"));
      if (!family_ok || local->transport != NICE_CANDIDATE_TRANSPORT_UDP || remote->transport != NICE_CANDIDATE_TRANSPORT_UDP ||
          detail::ice_address_summary(remote_ip)["address_class"] != "public" ||
          relay || !local_known || !contains(opts.remote_addresses, remote_ip))
        self.error_ = "native pair differs from required public IP endpoints or relay policy";
      if (relay) self.error_ = "native WAN relay acceptance unavailable: TURN leg protocol/server evidence missing";
    }
  }
  static void on_candidate(GstElement*, guint index, gchar* text, gpointer data) {
    auto& self = *static_cast<Receiver*>(data);
    if (!text || !*text) return;
    std::lock_guard lock(self.mutex_);
    ++self.local_candidates_;
    if (self.candidates_.size() >= 256) { self.error_ = "candidate queue overflow"; return; }
    self.candidates_.push_back({{"candidate", text}, {"sdpMLineIndex", index}});
  }
  static void on_pad(GstElement*, GstPad* pad, gpointer data) {
    auto& self = *static_cast<Receiver*>(data);
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC) return;
    try { self.add_track(pad); }
    catch (const std::exception& error) { std::lock_guard lock(self.mutex_); self.error_ = error.what(); }
  }
  void add_track(GstPad* pad) {
    std::lock_guard lock(mutex_);
    if (stopped_.load()) return;
    if (tracks_.size() >= 8) throw std::runtime_error("too many receiver tracks");
    int mapped_index = -1;
    if (!options_.camera_ids.empty()) {
      GstWebRTCRTPTransceiver* transceiver = nullptr;
      gchar* mid = nullptr;
      g_object_get(pad, "transceiver", &transceiver, nullptr);
      if (transceiver) { g_object_get(transceiver, "mid", &mid, nullptr); g_object_unref(transceiver); }
      const auto found = mid ? camera_windows_.find(mid) : camera_windows_.end();
      const bool missing_mid = !mid || !*mid;
      const bool unknown_mid = !missing_mid && found == camera_windows_.end();
      const bool duplicate_mid = !missing_mid && !unknown_mid && !used_camera_windows_.insert(found->second).second;
      if (!missing_mid && !unknown_mid && !duplicate_mid) mapped_index = static_cast<int>(found->second);
      g_free(mid);
      if (missing_mid) throw std::runtime_error("native view camera MID unavailable");
      if (unknown_mid) throw std::runtime_error("native view camera MID not in offer");
      if (duplicate_mid) throw std::runtime_error("native view camera MID already assigned");
    }
    GError* error = nullptr;
    const auto decoder = detail::low_latency_decoder_stage(options_.decoder);
    auto description = std::string("rtph264depay name=depay wait-for-keyframe=true request-keyframe=true ! h264parse ! ") +
        decoder + " ! tee name=raw raw. ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! appsink name=out sync=false max-buffers=1 drop=true wait-on-eos=false";
    if (!options_.display) description = std::string("rtph264depay name=depay wait-for-keyframe=true request-keyframe=true ! h264parse ! ") +
        decoder + " ! appsink name=out sync=false max-buffers=1 drop=true wait-on-eos=false";
    if (options_.software_frame) {
      if (options_.display || options_.camera_ids.empty()) throw std::runtime_error("software frame path requires mapped cameras and no GL display");
      description = std::string("rtph264depay name=depay wait-for-keyframe=true request-keyframe=true ! h264parse ! ") +
          decoder + " ! videoconvert ! video/x-raw,format=BGRA ! appsink name=out sync=false max-buffers=1 drop=true wait-on-eos=false";
    }
    bool use_d3d11_display = false;
#if defined(_WIN32)
    if (options_.display && !options_.window_handles.empty()) {
      auto* d3d11_sink = gst_element_factory_find("d3d11videosink");
      auto* d3d11_up = gst_element_factory_find("d3d11upload");
      use_d3d11_display = (d3d11_sink != nullptr && d3d11_up != nullptr);
      if (d3d11_sink) gst_object_unref(d3d11_sink);
      if (d3d11_up) gst_object_unref(d3d11_up);
    }
#endif
    if (options_.display) {
      description += use_d3d11_display
          ? " raw. ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! d3d11upload ! d3d11videosink name=display sync=false"
          : " raw. ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 leaky=downstream ! glimagesink name=display sync=false";
    }
    auto* bin = gst_parse_bin_from_description(description.c_str(), TRUE, &error);
    if (error || !bin) {
      const std::string message = error ? error->message : "decode bin unavailable";
      g_clear_error(&error); if (bin) gst_object_unref(bin); throw std::runtime_error(message);
    }
    gst_bin_add(GST_BIN(pipeline_), bin);
#if defined(__APPLE__) || defined(_WIN32)
    if (!use_d3d11_display && !options_.window_handles.empty()) {
      // GL elements can discover another track's context via the common
      // pipeline. Separate displays keep each native drawable independent;
      // WGL also rejects concurrent cross-track context sharing on Windows.
      auto* display = gst_gl_display_new();
      if (!display) throw std::runtime_error("native GL display unavailable");
      auto* context = gst_context_new(GST_GL_DISPLAY_CONTEXT_TYPE, TRUE);
      if (!context) { gst_object_unref(display); throw std::runtime_error("native GL context unavailable"); }
      gst_context_set_gl_display(context, display);
      gst_element_set_context(bin, context);
      gst_context_unref(context);
      gst_object_unref(display);
    }
#endif
    auto track = std::make_shared<Track>();
    track->pad = GST_PAD_NAME(pad);
    if (mapped_index >= 0) track->camera_id = options_.camera_ids[static_cast<std::size_t>(mapped_index)];
    track->arrivals = arrivals_;
    track->sink = gst_bin_get_by_name(GST_BIN(bin), "out");
    if (options_.display) {
      auto* display = gst_bin_get_by_name(GST_BIN(bin), "display");
      if (!options_.window_handles.empty()) {
        int index = mapped_index;
        if (options_.camera_ids.empty()) {
          const std::string name = GST_PAD_NAME(pad);
          index = name.starts_with("src_") ? integer(name.substr(4), 0, 7) : -1;
        }
        if (index < 0 || static_cast<std::size_t>(index) >= options_.window_handles.size()) {
          gst_object_unref(display);
          throw std::runtime_error("native view has no matching media pad");
        }
        gst_video_overlay_set_window_handle(GST_VIDEO_OVERLAY(display), options_.window_handles[index]);
        gst_video_overlay_handle_events(GST_VIDEO_OVERLAY(display), FALSE);
      }
      if (use_d3d11_display) {
        if (auto* disp_sink = gst_element_get_static_pad(display, "sink")) {
          gst_pad_add_probe(disp_sink, GST_PAD_PROBE_TYPE_BUFFER,
              retained_probe<Track, Track::display_sink>,
              new std::shared_ptr<Track>(track), release_callback_owner<Track>);
          gst_object_unref(disp_sink);
        }
      } else {
        g_signal_connect_data(display, "client-draw", G_CALLBACK(Track::retained_draw),
            new std::shared_ptr<Track>(track), Track::release_draw_owner, static_cast<GConnectFlags>(0));
      }
      gst_object_unref(display);
    }
    for (const auto& [name, callback] : {std::pair{"depay", retained_probe<Track, Track::compressed>},
                                         std::pair{"decoder", retained_probe<Track, Track::raw>}}) {
      auto* element = gst_bin_get_by_name(GST_BIN(bin), name);
      auto* source = gst_element_get_static_pad(element, "src");
      gst_pad_add_probe(source, GST_PAD_PROBE_TYPE_BUFFER, callback,
          new std::shared_ptr<Track>(track), release_callback_owner<Track>);
      gst_object_unref(source); gst_object_unref(element);
    }
    // Keep callback data alive even if linking or state synchronisation fails.
    tracks_.push_back(track);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, retained_probe<Track, Track::rtp>,
        new std::shared_ptr<Track>(track), release_callback_owner<Track>);
    auto* input = gst_element_get_static_pad(bin, "sink");
    const auto linked = gst_pad_link(pad, input);
    gst_object_unref(input);
    if (linked == GST_PAD_LINK_NOFORMAT) throw std::runtime_error("decode track pad link noformat");
    if (linked != GST_PAD_LINK_OK) throw std::runtime_error("decode track pad link failed");
    if (!gst_element_sync_state_with_parent(bin)) throw std::runtime_error("decode track state sync failed");
    track->start(options_.stall_ms, options_.software_frame);
  }
  std::shared_ptr<ArrivalTimes> arrivals_{std::make_shared<ArrivalTimes>()};
  std::shared_ptr<detail::DtlsRecordTrace> dtls_trace_{std::make_shared<detail::DtlsRecordTrace>()};
  std::unique_ptr<detail::NativeControlChannel> control_channel_;
  Options options_;
  GstElement* pipeline_{}, *peer_{};
  NiceAgent* nice_{};
  std::shared_ptr<PairGuard> nice_guard_{std::make_shared<PairGuard>()};
#ifdef __APPLE__
  std::unique_ptr<InterfaceBinding> interface_binding_;
  std::shared_ptr<BindingGuard> binding_guard_{std::make_shared<BindingGuard>()};
#endif
  std::atomic<bool> stopped_{false};
  std::string negotiation_, error_;
  std::mutex mutex_;
  std::deque<Json> candidates_;
  std::vector<std::shared_ptr<Track>> tracks_;
  std::map<std::string, std::size_t> camera_windows_;
  std::unordered_set<std::size_t> used_camera_windows_;
  unsigned local_candidates_{};
  unsigned pair_changes_{};
  Json selected_pair_;
};

}  // namespace mine_teleop::bench

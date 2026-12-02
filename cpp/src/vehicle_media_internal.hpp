#pragma once

#include "mine_teleop/media.hpp"
#include "mine_teleop/detail/control_transport.hpp"
#include "mine_teleop/detail/direct_authority.hpp"
#include "mine_teleop/detail/emergency_stop.hpp"
#include "mine_teleop/detail/feedback_transport.hpp"
#include "mine_teleop/detail/diagnostic_queue.hpp"
#include "mine_teleop/detail/ice_diagnostics.hpp"
#include "mine_teleop/detail/ice_route_policy.hpp"
#include "mine_teleop/detail/isolated_mock_bench.hpp"
#include "mine_teleop/detail/transient_hold.hpp"

// Release bundles define MINE_TELEOP_BENCH_EXPERIMENTS=0 (CMake option MINE_TELEOP_ENABLE_BENCH_EXPERIMENTS=OFF),
// which compiles the isolated-mock bench tracing out. Anything else, including a build that never sets it, keeps it.
#ifndef MINE_TELEOP_BENCH_EXPERIMENTS
#define MINE_TELEOP_BENCH_EXPERIMENTS 1
#endif
#include "mine_teleop/detail/gstreamer_rtp_marker.hpp"
#include "mine_teleop/detail/gstreamer_ice_servers.hpp"
#include <agent.h>

#include "mine_teleop/gstreamer_media.hpp"
#include "mine_teleop/detail/gstreamer_freshness.hpp"
#include "mine_teleop/detail/gstreamer_webrtc_recovery.hpp"
#include "mine_teleop/server.hpp"
#include "mine_teleop/video.hpp"

#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>
#include <gst/gst.h>
#include <gst/sdp/sdp.h>
#define GST_USE_UNSTABLE_API
#include <gst/webrtc/webrtc.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <condition_variable>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <map>
#include <mutex>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <syncstream>
#include <thread>
#include <utility>
#include <vector>
#include <unistd.h>


namespace mine_teleop {
namespace media_internal {

inline constexpr bool kBenchExperimentsCompiled = MINE_TELEOP_BENCH_EXPERIMENTS != 0;

constexpr auto kNativeControlWatchdogInterval = std::chrono::milliseconds(50);
constexpr auto kNativeControlWebSocketConnectTimeout = std::chrono::milliseconds(1000);
constexpr auto kNativeControlWebSocketReceiveTimeout = std::chrono::milliseconds(100);
constexpr auto kNativeControlWebSocketSendTimeout = std::chrono::milliseconds(20);
constexpr auto kNativeControlReconnectInitialDelay = std::chrono::milliseconds(100);
constexpr auto kNativeControlReconnectMaximumDelay = std::chrono::milliseconds(1000);
constexpr auto kNativeControlDiagnosticInterval = std::chrono::milliseconds(5000);

struct NativeControlDeliveryTraceContext {
  std::uint64_t delivery_cursor{0};
  std::int64_t cloud_queued_at_utc_ms{0};
  std::int64_t envelope_received_at_utc_ms{0};
  std::int64_t envelope_received_monotonic_ms{0};
  std::size_t envelope_message_count{0};
  std::size_t valid_message_count{0};
  std::size_t superseded_message_count{0};
};

inline std::int64_t steady_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline std::string trim_origin(std::string value) {
  if (value.starts_with("ws://")) value.replace(0, 5, "http://");
  if (value.starts_with("wss://")) value.replace(0, 6, "https://");
  if (value.ends_with("/signaling")) value.resize(value.size() - std::string_view("/signaling").size());
  while (!value.empty() && value.back() == '/') value.pop_back();
  if (!value.starts_with("http://") && !value.starts_with("https://")) {
    throw std::invalid_argument("media signaling URL must use ws, wss, http, or https");
  }
  return value;
}

inline std::string pipeline_identifier(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (const unsigned char character : value) {
    result.push_back(std::isalnum(character) ? static_cast<char>(character) : '_');
  }
  if (result.empty() || std::isdigit(static_cast<unsigned char>(result.front()))) result.insert(result.begin(), '_');
  return result;
}

inline std::string quote_pipeline(std::string_view value) {
  std::string result{"\""};
  for (const auto character : value) {
    if (character == '\\' || character == '"') result.push_back('\\');
    result.push_back(character);
  }
  result.push_back('"');
  return result;
}

inline std::string iso_time(std::int64_t timestamp_ms) {
  const std::time_t seconds = static_cast<std::time_t>(timestamp_ms / 1000);
  std::tm value{};
  gmtime_r(&seconds, &value);
  std::ostringstream output;
  output << std::put_time(&value, "%Y-%m-%dT%H:%M:%S") << '.' << std::setw(3) << std::setfill('0')
         << (timestamp_ms % 1000) << 'Z';
  return output.str();
}

class MediaSignalingClient {
 public:
  MediaSignalingClient(
      std::string origin,
      std::string vehicle_id,
      std::string device_token,
      std::string connection_id,
      std::shared_ptr<MediaSignalingSequence> sequence,
      std::vector<std::string> resolve_entries,
      std::filesystem::path ca_bundle);

  void register_online();
  [[nodiscard]] const Json& registration_diagnostics() const { return registration_diagnostics_; }
  TimeSyncStatus synchronize_time(int sample_count, int max_uncertainty_ms) {
    return clock_.synchronize(time_sync_http_, origin_, sample_count, max_uncertainty_ms);
  }
  void mark_time_sync_failed() { clock_.mark_refresh_failed(); }
  [[nodiscard]] TimeSyncStatus time_sync_status() const { return clock_.status(); }
  [[nodiscard]] bool time_sync_refresh_due(int interval_ms) const { return clock_.refresh_due(interval_ms); }
  [[nodiscard]] std::int64_t now_ms() const { return clock_.now_ms(); }
  [[nodiscard]] std::int64_t from_local_system_ms(std::int64_t value) const {
    return clock_.from_local_system_ms(value);
  }
  [[nodiscard]] std::int64_t from_steady_time(std::chrono::steady_clock::time_point value) const {
    return clock_.from_steady_time(value);
  }
  bool discover_session();
  Json poll(std::string_view types);
  [[nodiscard]] std::string native_control_websocket_url() const;
  [[nodiscard]] HttpHeaders native_control_websocket_headers() const;
  Json ice_servers();
  [[nodiscard]] std::string url_encode(std::string_view value) const { return http_.url_encode(value); }
  void send(std::string_view type, const Json& payload);
  [[nodiscard]] const std::string& session_id() const { return session_id_; }
  [[nodiscard]] const std::string& driver_id() const { return driver_id_; }
  [[nodiscard]] const std::string& control_token() const { return control_token_; }
  [[nodiscard]] const std::string& transport_mac_key() const { return transport_mac_key_; }
  [[nodiscard]] const Json& direct_authority_configuration() const { return direct_authority_configuration_; }
  void bound_direct_session_requests(int budget_ms);
  Json renew_direct_authority(std::string nonce, int maximum_duration_ms, std::uint64_t retired_epoch);
  [[nodiscard]] std::int64_t control_lease_expiry() const { return control_lease_expires_at_ms_.load(); }
  void observe_lease(std::int64_t expiry);

 private:
  void require_connection() const;
  void require_session() const;

  std::string origin_;
  std::string vehicle_id_;
  std::string device_token_;
  std::string connection_id_;
  std::uint64_t connection_generation_{0};
  Json registration_diagnostics_ = Json::object();
  const std::string runtime_instance_id_{"runtime-" + random_token(12)};
  const std::int64_t runtime_started_ms_{std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count()};
  HttpClient http_;
  HttpClient time_sync_http_;
  SynchronizedClock clock_;
  std::string session_id_;
  std::string driver_id_;
  std::string control_token_;
  std::string transport_mac_key_;
  Json direct_authority_configuration_;
  std::unique_ptr<HttpClient> direct_session_http_;
  std::vector<std::string> direct_resolve_entries_;
  std::filesystem::path direct_ca_bundle_;
  std::atomic<std::int64_t> control_lease_expires_at_ms_{0};
  std::shared_ptr<MediaSignalingSequence> sequence_;
  std::mutex send_mutex_;
};

}  // namespace media_internal

struct VehicleMediaRuntime::Impl {
  using MediaSignalingClient = media_internal::MediaSignalingClient;
  using NativeControlDeliveryTraceContext = media_internal::NativeControlDeliveryTraceContext;
  struct MediaSignalState {
    std::mutex mutex;
    Impl* owner{nullptr};
    GstElement* peer{nullptr};
    std::string negotiation_id;
    std::string compatibility_issue;
    std::string ice_route_mode{"all"};
    Json selected_pair{Json::object()};
    std::uint64_t selected_pair_changes{0};
    bool local_description_ready{false};
    bool offer_queued{false};
    bool answer_apply_pending{false};
    bool answer_applied{false};
    std::vector<std::string> local_ufrags;
    std::vector<std::string> remote_ufrags;
    std::deque<Json> pending_remote_candidates;
    std::deque<Json> pending_local_candidates;
    std::deque<std::pair<std::string, Json>> pending;
    std::size_t attempt_count{0};
    std::size_t offer_count{0};
    std::string session_id;
    void begin_attempt(Impl* next_owner, GstElement* next_peer, const std::string& session) {
      std::lock_guard lock(mutex);
      if (session_id != session) { session_id = session; attempt_count = 0; offer_count = 0; }
      owner = next_owner; peer = next_peer; negotiation_id.clear(); compatibility_issue.clear();
      local_description_ready = false; offer_queued = false;
      answer_apply_pending = false; answer_applied = false;
      local_ufrags.clear(); remote_ufrags.clear();
      pending_local_candidates.clear(); pending_remote_candidates.clear(); pending.clear();
      selected_pair = Json::object(); selected_pair_changes = 0;
      ++attempt_count;
    }
  };
  struct MediaOfferContext {
    std::shared_ptr<MediaSignalState> state;
    GstElement* peer;
    std::string negotiation_id;
    ~MediaOfferContext() { gst_object_unref(peer); }
  };
  struct MediaPeerReference {
    GstElement* value;
    ~MediaPeerReference() { gst_object_unref(value); }
  };
  static std::vector<std::string> ice_ufrags(std::string_view sdp) {
    std::vector<std::string> result;
    for (std::size_t begin = 0; begin < sdp.size();) {
      const auto end = sdp.find('\n', begin);
      auto line = sdp.substr(begin, end == std::string_view::npos ? sdp.size() - begin : end - begin);
      if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
      constexpr std::string_view prefix = "a=ice-ufrag:";
      if (line.starts_with(prefix) && line.size() > prefix.size() && line.size() - prefix.size() <= 256 && result.size() < 128) {
        const std::string value(line.substr(prefix.size()));
        if (std::find(result.begin(), result.end(), value) == result.end()) result.push_back(value);
      }
      if (end == std::string_view::npos) break;
      begin = end + 1;
    }
    return result;
  }
  static std::string candidate_ufrag(const Json& candidate) {
    if (candidate.contains("usernameFragment") && candidate["usernameFragment"].is_string())
      return candidate["usernameFragment"].get<std::string>();
    const auto text = candidate.value("candidate", "");
    const auto position = text.find(" ufrag ");
    if (position == std::string::npos) return {};
    const auto begin = position + 7;
    return text.substr(begin, text.find(' ', begin) - begin);
  }
  static constexpr std::size_t kControlTraceQueueCapacity = 256;
  static constexpr std::size_t kControlTraceBatchMaxRecords = 32;
  static constexpr std::size_t kControlTraceBatchCommandsMaxBytes = 40U * 1024U;
  static constexpr std::size_t kControlTraceBatchLineMaxBytes = 48U * 1024U;
  static constexpr std::size_t kControlTraceTextMaxBytes = 128;
  static constexpr std::size_t kControlTraceMaxWarnings = 8;

  enum class ControlMessageTransport {
    DataChannel,
    NativeSignaling,
  };

  [[nodiscard]] static constexpr std::string_view control_transport_name(
      ControlMessageTransport transport) {
    return transport == ControlMessageTransport::NativeSignaling
        ? "native_signaling_websocket"
        : "webrtc_data_channel";
  }

  struct Lane {
    Impl* owner{nullptr};
    CameraConfig camera;
    MediaProfile profile;
    CameraInputSpec input;
    std::unique_ptr<CameraFrameSource> source;
    GstElement* appsrc{nullptr};
    GstElement* encoder{nullptr};
    GstElement* send_queue{nullptr};
    std::unique_ptr<detail::EncodedSendFreshness> send_freshness;
    std::thread thread;
    std::atomic<std::uint64_t> captured{0};
    std::atomic<std::uint64_t> pushed{0};
    std::atomic<std::uint64_t> raw_to_encoder{0};
    std::atomic<std::uint64_t> encoded{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> encoded_queue_backpressure{0};
    // Enabled only for traced, isolated mock runs; no RTP contents are kept.
    std::atomic<std::uint64_t> mock_rtp_output_events{0};
    std::atomic<std::int64_t> mock_last_rtp_output_steady_ms{0};
    std::atomic<std::int64_t> mock_rtp_output_max_gap_ms{0};
    std::atomic<bool> source_sequence_valid{false};
    std::atomic<std::uint64_t> source_sequence{0};
    std::atomic<std::uint64_t> source_sequence_gap{0};
    std::atomic<std::uint32_t> source_timeperframe_numerator{0};
    std::atomic<std::uint32_t> source_timeperframe_denominator{0};
    std::atomic<std::int64_t> last_capture_ms{0};
    std::atomic<std::int64_t> last_encoded_ms{0};
    std::atomic<std::int64_t> last_encoded_steady_ms{0};
    std::atomic<std::uint64_t> encode_latency_samples{0};
    detail::LatencyHistogram capture_to_encoded_latency;
    std::atomic<std::uint64_t> encode_latency_total_ms{0};
    std::atomic<std::uint64_t> encode_latency_max_ms{0};
    std::atomic<std::uint64_t> encode_latency_invalid_samples{0};
    std::atomic<bool> encode_latency_current_valid{false};
    std::atomic<std::uint64_t> encoder_output_pts_ms{0};
    std::atomic<std::uint64_t> encoder_segment_start_ms{0};
    GstSegment encoder_output_segment{}; // Only the encoder src probe accesses this.
    std::atomic<std::int64_t> last_capture_steady_ms{0};
    std::atomic<std::int64_t> capture_interval_max_ms{0};
    std::atomic<bool> first_frame_reported{false};
    std::atomic<int> failure_count{0};
    std::atomic<int> reopen_count{0};
    std::atomic<bool> disabled{false};
    std::atomic<bool> camera_faulted{false};
    std::atomic<std::uint64_t> video_wait_encoded_baseline{0};
    std::int64_t pipeline_started_ms{0};
    std::int64_t pipeline_started_steady_ms{0};
    std::mutex error_mutex;
    std::string error;
  };

  Impl(
      VehicleConfig next_config,
      std::string signaling_url,
      std::string device_token,
      int next_frame_timeout_ms,
      std::optional<std::string> next_forced_codec,
      int next_simulate_primary_failure_after_frames,
      std::string connection_id,
      std::shared_ptr<MediaSignalingSequence> signaling_sequence,
      std::shared_ptr<SessionControlRecoveryLatch> next_control_recovery_latch)
      : config(std::move(next_config)),
        signaling(
            std::move(signaling_url),
            config.vehicle_id,
            std::move(device_token),
            std::move(connection_id),
            std::move(signaling_sequence),
            config.cloud.resolve_entries,
            config.cloud.ca_bundle),
        control_recovery_latch(
            next_control_recovery_latch
                ? std::move(next_control_recovery_latch)
                : std::make_shared<SessionControlRecoveryLatch>()),
        frame_timeout_ms(next_frame_timeout_ms),
        forced_codec(std::move(next_forced_codec)),
        simulate_primary_failure_after_frames(next_simulate_primary_failure_after_frames);
  ~Impl();
  void invalidate_native_control_trusted_gear_locked() noexcept;
  static std::string bounded_control_trace_text(std::string_view value);
  void write_control_trace_batch_line(const Json& entry) const;
  void note_control_trace_drop() noexcept;
  void enqueue_control_trace(Json record) noexcept;
  void control_trace_worker_loop_impl();
  void control_trace_worker_loop() noexcept;
  void start_control_trace_worker() noexcept;
  void stop_control_trace_worker();
  static GstPadProbeReturn count_encoded(GstPad*, GstPadProbeInfo* info, gpointer user_data);
  static void on_ice_candidate(GstElement* peer, guint mline_index, gchar* candidate, gpointer user_data);
  static void on_control_channel_open(GstWebRTCDataChannel* channel, gpointer user_data);
  static void on_control_channel_close(GstWebRTCDataChannel* channel, gpointer user_data);
  static void on_control_channel_error(GstWebRTCDataChannel* channel, GError* error, gpointer user_data);
  static void on_control_message_string(GstWebRTCDataChannel* channel, gchar* data, gpointer user_data);
  bool isolated_mock_bench_attested() const;
  bool isolated_mock_trace() const;
  static void on_offer_created(GstPromise* promise, gpointer user_data);
  static void on_answer_applied(GstPromise* promise, gpointer user_data);
  static void on_negotiation_needed(GstElement* webrtc, gpointer user_data);
  void queue_signal(std::string type, Json payload);
  void emit_diagnostic(
      std::string_view event,
      std::string_view issue_code,
      std::string_view stage,
      std::string_view error,
      std::string_view operator_action,
      bool retryable,
      Json details = Json::object()) const;
  void stop_control_for_pipeline_fault(std::string_view issue_code);
  void set_pipeline_error(
      std::string value,
      std::string issue_code,
      std::string stage,
      std::string operator_action,
      bool retryable,
      Json details = Json::object());
  void emit_camera_failure(
      const Lane& lane,
      std::string_view error,
      int failure_count,
      const CameraFailureDecision& decision) const;
  void handle_control_message(
      GstWebRTCDataChannel* channel,
      std::string_view data,
      ControlMessageTransport transport,
      const NativeControlDeliveryTraceContext* delivery_trace,
      Json* native_feedback = nullptr);
  void note_native_control_transport_error(
      std::string_view error,
      bool protocol_error) noexcept;
  void handle_native_control_websocket_envelope(
      WebSocketClient& websocket,
      const Json& envelope);
  void send_native_control_json(WebSocketClient& websocket, const Json& message, std::string_view operation);
  bool wait_for_native_control_reconnect(
      std::stop_token stop_token,
      std::chrono::milliseconds delay) const noexcept;
  void wake_native_control_feedback() noexcept;
  void native_control_websocket_loop(std::stop_token stop_token) noexcept;
  void native_control_watchdog_loop(std::stop_token stop_token) noexcept;
  void time_sync_loop(std::stop_token stop_token) noexcept;
  void start_native_control_transport();
  void stop_native_control_transport_threads();
  void brake_direct_authority_locked() noexcept;
  void mark_direct_authority_worker_failed() noexcept;
  void direct_authority_loop(std::stop_token token) noexcept;
  std::uint64_t send_control_command_rejected_locked(
      std::uint64_t command_seq,
      std::uint64_t intent_seq,
      std::string_view issue_code);
  void send_vcu_handshake_status(std::string_view result);
  void send_control_status_locked(Json message);
  void send_latest_vehicle_telemetry_locked();
  void send_session_control_profile_status_locked(
      const SessionControlProfileResult& result);
  [[nodiscard]] Json configured_control_limits() const;
  void send_vcu_handshake_status_locked(std::string_view result);
  [[nodiscard]] std::string_view recovery_inhibition_issue() const;
  void inhibit_control_for_recovery(const Lane* lane, std::string_view failure);
  [[nodiscard]] bool critical_cameras_ready() const;
  [[nodiscard]] std::pair<int, int> recovery_timing_configured();
  void apply_control_recovery_phase(ControlRecoveryPhase phase, const Lane* failed_lane = nullptr, bool new_wait = false);
  void pause_control_for_critical_camera(Lane& lane);
  void enforce_control_recovery();
  bool cloud_control_authority_live_locked() const;
  void start_control_when_cameras_ready();
  [[nodiscard]] bool start_control_service();
  void configure_control_data_channel();
  void observe_control_hard_stop_locked(std::int64_t timestamp_ms) noexcept;
  void tick_control_service();
  [[nodiscard]] std::string current_pipeline_error() const;
  [[nodiscard]] Json current_pipeline_failure() const;
  [[nodiscard]] std::vector<VideoCodec> negotiate_codecs(int timeout_ms);
  [[nodiscard]] std::string build_pipeline(const VideoEncoder* encoder);
  static void on_selected_ice_pair(NiceAgent* agent, guint stream, guint component,
      NiceCandidate* local, NiceCandidate* remote, gpointer data);
  bool observe_ice_agent();
  void configure_ice_servers();
  void prepare_lanes();
  [[nodiscard]] std::unique_ptr<CameraFrameSource> create_camera_source(const Lane& lane) const;
  [[nodiscard]] bool wait_for_camera_reopen(int backoff_ms) const;
  bool start_pipeline(const EncoderCandidate& candidate, int capture_interval_ms);
  void close_control_service_locked();
  void stop_pipeline();
  void process_control_management(const Json& message, const Json& payload);
  void flush_outgoing_signals();
  void apply_remote_ice(const Json& payload);
  Json media_scope_status() const;
  void process_signaling();
  void poll_bus();
  [[nodiscard]] std::uint64_t total_encoded() const;
  [[nodiscard]] bool frame_target_reached(int frame_count) const;
  [[nodiscard]] Json lane_metrics(std::int64_t elapsed_ms) const;
  Json run(int frame_count, int duration_ms, int capture_interval_ms, std::stop_token token);

  VehicleConfig config;
  MediaSignalingClient signaling;
  std::shared_ptr<SessionControlRecoveryLatch> control_recovery_latch;
  int frame_timeout_ms;
  std::optional<std::string> forced_codec;
  int simulate_primary_failure_after_frames;
  std::unique_ptr<detail::IceRoutePolicy> ice_route_policy;
  NiceAgent* ice_agent{nullptr};
  GstElement* pipeline{nullptr};
  GstElement* webrtc{nullptr};
  const std::shared_ptr<detail::RtpMarkerCounters> mock_ice_marker_counters = std::make_shared<detail::RtpMarkerCounters>();
  detail::ControlTransportFence control_transport_fence;
  detail::DirectAuthorityLease direct_authority;
  bool direct_authority_stop_failed{false}; // control_mutex; terminal until new runtime/session setup
  Json native_control_websocket_authority_scope;
  detail::EmergencyStopReceiver emergency_stop_receiver;
  detail::FeedbackTransportFence feedback_transport_fence;
  std::map<std::string, Json> latest_feedback_status;
  Json latest_control_result;
  std::map<std::string, Json> pending_control_status;
  // Stable for the runtime's lifetime, including media retries and teardown.
  // Media-only processes do not allocate a control notification endpoint.
  const std::unique_ptr<detail::SocketWakeup> native_control_feedback_wakeup =
      config.runtime.control_enabled ? std::make_unique<detail::SocketWakeup>() : nullptr;
  std::atomic<std::uint64_t> native_control_feedback_wakeups_total{0};
  std::atomic<std::uint64_t> native_control_feedback_wakeup_failures_total{0};
  std::uint64_t last_control_management_seq{0};
  std::uint64_t control_result_seq{0};
  std::atomic<bool> native_control_transport_cloud_capable{false};
  GstWebRTCDataChannel* control_channel{nullptr};
  std::vector<std::unique_ptr<Lane>> lanes;
  std::atomic<bool> stop_requested{false};
  std::stop_token service_stop_token;
  std::shared_ptr<MediaSignalState> media_signal_state{std::make_shared<MediaSignalState>()};
  mutable std::mutex error_mutex;
  std::string pipeline_error;
  std::string pipeline_issue_code;
  std::string pipeline_error_stage;
  std::string pipeline_operator_action;
  bool pipeline_error_retryable{false};
  mutable std::mutex diagnostic_mutex;
  EncoderCandidate active_candidate{EncoderBackend::Nvenc, VideoCodec::H265};
  std::int64_t started_ms{0};
  std::uint64_t gstreamer_warning_count{0};
  std::int64_t next_gstreamer_warning_log_ms{0};
  bool answer_received{false};
  std::optional<std::int64_t> answer_received_at_ms;
  bool control_not_open_warning_fired{false};
  bool simulated_failure_fired{false};
  bool codec_fallback_requested{false};
  std::uint64_t failover_count{0};
  std::string last_negotiation_warning;
  Json ice_configuration{Json::object()};
  std::mutex control_trace_mutex;
  std::condition_variable control_trace_cv;
  detail::DiagnosticQueue<Json, kControlTraceQueueCapacity> control_trace_queue;
  std::thread control_trace_worker;
  bool control_trace_stop_requested{false};
  std::atomic<bool> control_trace_accepting{false};
  std::atomic<std::uint64_t> control_trace_dropped_total{0};
  std::mutex control_mutex;
  // Acquired before control_mutex; no control handler takes this mutex.
  std::mutex control_recovery_phase_mutex;
  bool vehicle_video_hold_active{false};  // Only accessed under control_recovery_phase_mutex.
  std::unique_ptr<VehicleControlService> control_service;
  // Guarded by control_mutex. Stale-safe heartbeats may only preserve this
  // accepted fresh gear; ESTOP freezes its gear for the pipeline lifetime.
  std::optional<std::string> native_control_last_accepted_fresh_gear;
  std::optional<std::string> native_control_estop_frozen_gear;
  std::jthread native_control_watchdog_thread;
  std::jthread native_control_websocket_thread;
  std::jthread time_sync_worker;
  std::jthread direct_authority_worker;
  bool control_service_started{false};
  std::string control_service_issue_code;
  std::atomic<bool> control_link_open{false};
  std::atomic<bool> control_inhibited{false};
  std::atomic<bool> control_link_ever_opened{false};
  std::atomic<bool> control_link_opened_this_attempt{false};
  std::atomic<std::uint64_t> accepted_control_commands{0};
  std::atomic<std::uint64_t> rejected_control_commands{0};
  std::atomic<std::uint64_t> control_link_loss_count{0};
  std::atomic<std::int64_t> last_control_received_at_ms{0};
  std::atomic<std::int64_t> native_control_last_accepted_monotonic_ms{0};
  std::atomic<bool> native_control_websocket_connected{false};
  std::atomic<std::uint64_t> native_control_websocket_connection_attempts_total{0};
  std::atomic<std::uint64_t> native_control_websocket_connections_total{0};
  std::atomic<std::uint64_t> native_control_websocket_reconnects_total{0};
  std::atomic<std::uint64_t> native_control_transport_errors_total{0};
  std::atomic<std::uint64_t> native_control_protocol_errors_total{0};
  std::atomic<std::uint64_t> native_control_transport_consecutive_errors{0};
  std::atomic<std::uint64_t> native_control_websocket_envelopes_total{0};
  std::atomic<std::uint64_t> native_control_websocket_messages_total{0};
  std::atomic<std::uint64_t> native_control_websocket_superseded_messages_total{0};
  std::atomic<std::uint64_t> native_control_websocket_post_error_discards_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_nonzero_intents_discarded_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_safe_heartbeats_forwarded_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_safe_heartbeats_accepted_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_safe_inactive_state_discards_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_safe_native_gap_discards_total{0};
  std::atomic<std::uint64_t>
      native_control_stale_safe_untrusted_gear_discards_total{0};
  std::atomic<std::uint64_t> native_control_fresh_gear_updates_total{0};
  std::atomic<std::uint64_t>
      native_control_trusted_gear_invalidations_total{0};
  std::atomic<std::uint64_t> native_control_estop_gear_freezes_total{0};
  std::atomic<std::uint64_t>
      native_control_estop_gear_freezes_after_apply_error_total{0};
  std::atomic<std::uint64_t> native_control_estop_gear_overrides_total{0};
  std::atomic<std::uint64_t> native_control_profile_not_ready_discards_total{0};
  std::atomic<std::uint64_t> native_control_handshake_not_ready_discards_total{0};
  std::atomic<std::uint64_t> native_control_delivery_acks_sent_total{0};
  std::atomic<std::uint64_t> native_control_delivery_acknowledgements_total{0};
  std::atomic<std::uint64_t> native_control_watchdog_ticks_total{0};
  std::atomic<std::uint64_t> native_control_watchdog_skipped_intervals_total{0};
  std::atomic<std::int64_t> native_control_websocket_last_connected_at_ms{0};
  std::atomic<std::int64_t> native_control_websocket_last_message_at_ms{0};
  std::atomic<std::int64_t> native_control_transport_last_error_at_ms{0};
  std::atomic<std::int64_t> native_control_command_freshness_cutoff_at_ms{0};
  std::atomic<std::int64_t> native_control_transport_last_error_log_monotonic_ms{0};
  std::optional<std::int64_t> last_vcu_status_ms;
  std::uint64_t last_vehicle_telemetry_seq{0};
  std::int64_t last_mock_telemetry_trace_ms{0};
  std::string control_status_session_id;
  std::uint64_t control_status_seq{0};
  std::uint64_t last_control_rejection_status_seq{0};
  std::string last_vcu_handshake_state;
  std::string last_control_rejection_reason;
  std::optional<SafetyState> last_observed_hard_stop_state;
  std::optional<std::int64_t> last_parsed_control_arrival_ms;
  std::uint64_t last_parsed_control_arrival_seq{0};
  std::uint64_t last_evaluated_control_seq{0};
  std::string last_evaluated_control_reason;
  std::uint64_t last_accepted_control_seq{0};
  std::optional<std::int64_t> last_control_rejection_log_ms;
  std::string last_control_rejection_status_issue_code;
  std::optional<std::int64_t> last_control_rejection_status_ms;
  std::atomic<std::uint64_t> local_ice_candidate_count{0};
  std::atomic<std::uint64_t> remote_ice_candidate_count{0};
};

}  // namespace mine_teleop

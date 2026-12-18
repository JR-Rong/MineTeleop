#include "vehicle_media_internal.hpp"

namespace mine_teleop {

std::optional<std::uint64_t> encoded_frame_latency_ms(
    const GstSegment& segment, GstClockTime pts, std::int64_t elapsed_ms) {
  return detail::encoded_running_time_age_ms(segment, pts, elapsed_ms);
}

void isolate_bundled_rtp_lane_eos(GstPad* rtp_src_pad, std::atomic<bool>& pipeline_stopping) {
  if (rtp_src_pad == nullptr) throw std::invalid_argument("camera RTP source pad is missing");
  gst_pad_add_probe(
      rtp_src_pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
      +[](GstPad*, GstPadProbeInfo* info, gpointer data) {
        const auto* stopping = static_cast<const std::atomic<bool>*>(data);
        // A failed camera may finalize its encoder/recording, but its EOS must
        // not end the shared RTP session used by the other bundled cameras.
        if (GST_EVENT_TYPE(GST_PAD_PROBE_INFO_EVENT(info)) == GST_EVENT_EOS && !stopping->load()) {
          return GST_PAD_PROBE_DROP;
        }
        return GST_PAD_PROBE_OK;
      },
      &pipeline_stopping, nullptr);
}

CameraFailureDecision camera_failure_decision(
    const CameraConfig& camera,
    int failures_in_media_attempt,
    bool retryable) {
  if (failures_in_media_attempt <= 0) {
    throw std::invalid_argument("camera failure count must be positive");
  }
  return {
      camera.critical_for_control,
      retryable && failures_in_media_attempt <= camera.reopen_attempts
          ? CameraFailureAction::ReopenLane
          : CameraFailureAction::DisableLane,
  };
}

MediaSignalingErrorKind classify_media_signaling_error(const HttpStatusError& error) {
  if (error.status() == 404) return MediaSignalingErrorKind::SessionEnded;
  if (error.status() >= 500 && error.status() < 600) {
    return MediaSignalingErrorKind::ServiceUnavailable;
  }
  if (error.status() != 409) return MediaSignalingErrorKind::Fatal;

  const auto& issue_code = error.issue_code();
  const std::string_view message(error.what());
  const auto contains = [&](std::string_view value) { return message.find(value) != std::string_view::npos; };
  if (issue_code == "session_not_active" || contains("session is not active")) {
    return MediaSignalingErrorKind::SessionEnded;
  }
  if (issue_code == "vehicle_offline" || contains("vehicle is offline")) {
    return MediaSignalingErrorKind::ConnectionRefresh;
  }
  if (issue_code == "vehicle_connection_generation_stale" ||
      contains("vehicle connection generation is stale")) {
    return MediaSignalingErrorKind::ConnectionStale;
  }
  if (issue_code == "signaling_sequence_older" ||
      issue_code == "signaling_sequence_reused" ||
      contains("sequence is older than the previous message") ||
      contains("sequence was reused with different content")) {
    return MediaSignalingErrorKind::SequenceConflict;
  }
  return MediaSignalingErrorKind::Fatal;
}

std::uint64_t MediaSignalingSequence::next(
    std::uint64_t connection_generation,
    std::string_view session_id) {
  if (connection_generation == 0 || session_id.empty()) {
    throw std::invalid_argument("media signaling sequence scope is incomplete");
  }
  std::lock_guard lock(mutex_);
  if (connection_generation_ != connection_generation || session_id_ != session_id) {
    connection_generation_ = connection_generation;
    session_id_ = session_id;
    value_ = 0;
  }
  if (value_ == std::numeric_limits<std::uint64_t>::max()) {
    throw std::overflow_error("media signaling sequence is exhausted");
  }
  return ++value_;
}

std::uint64_t MediaSignalingSequence::current() const {
  std::lock_guard lock(mutex_);
  return value_;
}

bool camera_encoded_frame_fresh(std::int64_t last_encoded_ms, std::int64_t now_ms, int timeout_ms) {
  return last_encoded_ms > 0 && now_ms >= last_encoded_ms &&
      now_ms - last_encoded_ms <= timeout_ms;
}

NeutralHeartbeatGate neutral_heartbeat_gate(
    SafetyState state, bool braking_wait, std::int64_t native_gap_ms, int degraded_timeout_ms) {
  if (state != SafetyState::ControlActive && !(braking_wait && state == SafetyState::Hold))
    return NeutralHeartbeatGate::InactiveState;
  if (native_gap_ms < 0 || (!braking_wait && native_gap_ms >= degraded_timeout_ms))
    return NeutralHeartbeatGate::NativeGap;
  // Only authenticated, age-checked zero packets in the retained fresh gear
  // reach this gate. During braking wait, real heartbeats can maintain braking
  // even after degradation; receive_command still enforces the hard watchdog.
  return NeutralHeartbeatGate::Accepted;
}

namespace {
CameraIssue classify_camera_issue_impl(std::string_view error) {
  const auto contains = [&](std::string_view value) {
    return error.find(value) != std::string_view::npos;
  };
  if (contains("camera media source configuration is invalid") ||
      contains("native camera acquisition requires an mjpeg") ||
      contains("CCG2 camera acquisition requires a uyvy") ||
      contains("CCG2 capture requires") ||
      contains("unsupported camera backend") ||
      contains("camera input pipeline configuration is invalid") ||
      contains("camera input pipeline codec is unsupported")) {
    return {"camera_config_invalid", "camera_config", "Check the camera ID, backend, realtime/capture profiles, resolution, FPS, and input codec.", false};
  }
  if (contains("camera is not a vendor SDK source")) {
    return {"camera_source_type_invalid", "camera_config", "Use testsrc, a V4L2 path, or a supported mvs/aravis camera selector.", false};
  }
  if (contains("cannot create media pipe")) {
    return {"camera_bridge_pipe_failed", "vendor_bridge_start", "Check process file-descriptor limits and host resources.", true};
  }
  if (contains("cannot fork media process")) {
    return {"camera_bridge_fork_failed", "vendor_bridge_start", "Check process limits and available memory.", true};
  }
  if (contains("camera process exited")) {
    return {"camera_bridge_exited", "vendor_bridge_capture", "Run the configured vendor camera bridge directly and inspect its stderr.", true};
  }
  if (contains("MJPEG frame exceeded")) {
    return {"camera_frame_too_large", "camera_capture", "Check camera output format and bridge framing; the MJPEG frame limit is 16 MiB.", false};
  }
  if (contains("timed out waiting for camera frame") ||
      contains("timed out waiting for V4L2 frame")) {
    return {"camera_frame_timeout", "camera_capture", "Check camera power, USB link, selected node, FPS, and whether another process owns the device.", true};
  }
  if (contains("media poll failed") || contains("V4L2 poll failed")) {
    return {"camera_poll_failed", "camera_capture", "Check device health and kernel logs, then reconnect or restart the camera.", true};
  }
  if (contains("media read failed")) {
    return {"camera_bridge_read_failed", "vendor_bridge_capture", "Inspect the vendor bridge process and camera SDK logs.", true};
  }
  if (contains("cannot open V4L2 camera")) {
    return {"camera_open_failed", "v4l2_open", "Check the configured device path, camera connection, permissions, and whether another process owns the node; runtime reopen attempts are bounded.", true};
  }
  if (contains("VIDIOC_QUERYCAP failed")) {
    return {"camera_querycap_failed", "v4l2_capabilities", "Verify that the configured path is a V4L2 device node.", false};
  }
  if (contains("must support V4L2 capture and streaming")) {
    return {"camera_node_not_capture_capable", "v4l2_capabilities", "Select the capture-capable video-index node reported by v4l2-ctl, not its metadata node.", false};
  }
  if (contains("VIDIOC_S_FMT MJPEG failed")) {
    return {"camera_mjpeg_format_rejected", "v4l2_format", "Use a width, height, and MJPEG format advertised by v4l2-ctl.", false};
  }
  if (contains("VIDIOC_S_FMT UYVY failed") || contains("V4L2 UYVY driver")) {
    return {"camera_uyvy_format_invalid", "v4l2_format", "Check the native UYVY dimensions and stride; initialize the ISX031 SerDes pads before starting capture.", false};
  }
  if (contains("V4L2 UYVY V4L2 buffer flagged error") || error.starts_with("UYVY frame is shorter")) {
    return {"camera_uyvy_buffer_error", "v4l2_capture", "Inspect the V4L2 buffer and CSI/VI kernel log; verify sensor mode and SerDes format initialization.", true};
  }
  if (error.starts_with("UYVY")) {
    return {"camera_uyvy_layout_invalid", "v4l2_format", "Inspect the negotiated dimensions, bytesperline and sizeimage before capturing again.", false};
  }
  if (contains("VIDIOC_S_FMT CCG2 YUYV failed") ||
      contains("CCG2 driver did not negotiate reported YUYV")) {
    return {"camera_ccg2_yuyv_format_rejected", "v4l2_format", "Confirm the CCG2 node advertises YUYV at the configured width, height, and FPS.", false};
  }
  if (contains("CCG2 driver negotiated unexpected dimensions") ||
      contains("CCG2 driver returned invalid UYVY dimensions")) {
    return {"camera_ccg2_dimensions_mismatch", "v4l2_format", "Use the exact CCG2 V4L2 capture dimensions; board input status is diagnostic and is not the application frame height.", false};
  }
  if (contains("CCG2 driver returned bytesperline") ||
      contains("CCG2 driver returned sizeimage") ||
      contains("CCG2 driver returned an overflowing UYVY layout") ||
      contains("CCG2 UYVY bytesperline") ||
      contains("CCG2 UYVY frame layout overflows") ||
      contains("CCG2 UYVY packed frame size overflows")) {
    return {"camera_ccg2_layout_invalid", "v4l2_format", "Inspect the negotiated bytesperline/sizeimage and CCG2 driver version before capturing again.", false};
  }
  if (contains("CCG2 UYVY frame is shorter")) {
    return {"camera_ccg2_frame_short", "v4l2_capture", "Inspect bytesused, bytesperline, sizeimage, PCIe link health, and the CCG2 driver log.", true};
  }
  if (contains("CCG2 driver returned invalid timeperframe") ||
      contains("CCG2 driver returned unexpected timeperframe")) {
    return {"camera_ccg2_fps_mismatch", "v4l2_frame_rate", "Use a CCG2 capture FPS accepted exactly by the driver for the configured capture resolution.", false};
  }
  if (contains("CCG2 V4L2 buffer flagged error")) {
    return {"camera_ccg2_buffer_error", "v4l2_capture", "Inspect the reported V4L2 sequence/gap, PCIe link health, camera link status, and the CCG2 driver log.", true};
  }
  if (contains("does not provide native MJPEG")) {
    return {"camera_native_mjpeg_unavailable", "v4l2_format", "Choose a native MJPEG camera mode or add a supported raw-frame conversion path.", false};
  }
  if (contains("VIDIOC_S_PARM failed")) {
    return {"camera_fps_rejected", "v4l2_frame_rate", "Use an FPS advertised for the selected camera backend and capture resolution.", false};
  }
  if (contains("mmap buffers are unavailable")) {
    return {"camera_mmap_buffers_unavailable", "v4l2_buffers", "Check driver streaming support and available memory.", true};
  }
  if (contains("VIDIOC_QUERYBUF failed")) {
    return {"camera_query_buffer_failed", "v4l2_buffers", "Inspect the V4L2 driver and reconnect the camera.", true};
  }
  if (contains("mmap failed")) {
    return {"camera_mmap_failed", "v4l2_buffers", "Check memory pressure and the V4L2 driver.", true};
  }
  if (contains("VIDIOC_QBUF failed")) {
    return {"camera_queue_buffer_failed", "v4l2_stream", "Inspect the V4L2 driver and USB link, then restart capture.", true};
  }
  if (contains("VIDIOC_STREAMON failed")) {
    return {"camera_stream_on_failed", "v4l2_stream", "Check for device contention, USB bandwidth limits, and a supported capture mode.", true};
  }
  if (contains("VIDIOC_DQBUF failed")) {
    return {"camera_dequeue_buffer_failed", "v4l2_capture", "Inspect the V4L2 driver and USB link, then restart capture.", true};
  }
  if (contains("invalid capture buffer")) {
    return {"camera_invalid_capture_buffer", "v4l2_capture", "Treat this as a V4L2 driver fault and inspect kernel logs.", true};
  }
  if (contains("invalid MJPEG frame")) {
    return {"camera_invalid_mjpeg_frame", "camera_decode_boundary", "Verify camera/bridge MJPEG framing and USB data integrity.", true};
  }
  if (contains("camera frame does not match configured input caps")) {
    return {"camera_input_caps_mismatch", "camera_decode_boundary", "Check the selected backend and capture dimensions before restarting the media lane.", false};
  }
  if (contains("native JPEG encoder failed")) {
    return {"camera_test_jpeg_encode_failed", "test_source_encode", "Check the native JPEG runtime and requested test-source dimensions.", false};
  }
  if (contains("cannot allocate GStreamer camera buffer")) {
    return {"camera_gstreamer_buffer_allocation_failed", "gstreamer_push", "Check memory pressure and GStreamer allocation errors.", true};
  }
  if (contains("GStreamer appsrc rejected camera frame")) {
    return {"camera_appsrc_push_failed", "gstreamer_push", "Inspect the GStreamer bus error and downstream encoder state.", true};
  }
  return {"camera_capture_failed", "camera_capture", "Inspect the error text, camera device, and matching camera bridge or V4L2 diagnostics.", true};
}
}  // namespace

CameraIssue classify_camera_issue(std::string_view error) {
  return classify_camera_issue_impl(error);
}

namespace media_internal {

MediaSignalingClient::MediaSignalingClient(
      std::string origin,
      std::string vehicle_id,
      std::string device_token,
      std::string connection_id,
      std::shared_ptr<MediaSignalingSequence> sequence,
      std::vector<std::string> resolve_entries,
      std::filesystem::path ca_bundle)
      : origin_(trim_origin(std::move(origin))),
        vehicle_id_(std::move(vehicle_id)),
        device_token_(std::move(device_token)),
        connection_id_(std::move(connection_id)),
        http_(std::chrono::seconds(5), resolve_entries, ca_bundle),
        time_sync_http_(std::chrono::milliseconds(500), resolve_entries, ca_bundle),
        direct_resolve_entries_(resolve_entries), direct_ca_bundle_(ca_bundle),
        sequence_(sequence ? std::move(sequence) : std::make_shared<MediaSignalingSequence>()) {
    if (vehicle_id_.empty() || device_token_.empty()) throw std::invalid_argument("vehicle id and device token are required");
    if (connection_id_.empty()) {
      connection_id_ = "vehicle-media-" + vehicle_id_ + "-" +
          std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    }
  }

void MediaSignalingClient::register_online() {
    const auto started_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const auto response = http_.post_json_response(
        origin_ + "/vehicles/online",
        {{"vehicle_id", vehicle_id_},
         {"device_token", device_token_},
         {"connection_id", connection_id_},
         {"native_control_capabilities", kNativeControlCapabilities}});
    connection_generation_ = response.at("connection_generation").get<std::uint64_t>();
    // No I/O here; the owner emits this through its bounded trace worker.
    const auto receipt_field = [&](std::string_view field) -> std::string {
      const auto found = response.find(std::string(field));
      if (found == response.end() || !found->is_string()) return {};
      const auto value = found->get<std::string>();
      const auto hex = [](std::string_view text) {
        return std::all_of(text.begin(), text.end(), [](char character) {
          return (character >= '0' && character <= '9') || (character >= 'a' && character <= 'f');
        });
      };
      if (field == "connection_fingerprint") return value.size() == 32 && hex(value) ? value : std::string{};
      if (field == "registration_request_id") return value.starts_with("request-") && value.size() == 32 &&
          hex(std::string_view(value).substr(8)) ? value : std::string{};
      return value == "same_connection_refresh" || value == "capabilities_changed_new_generation" ||
          value == "replace_previous_connection" || value == "new_connection" ? value : std::string{};
    };
    try { registration_diagnostics_ = Json({{"stage", "vehicle_registration_completed"},
        {"vehicle_id", vehicle_id_}, {"process_id", ::getpid()},
        {"media_client_instance_id", runtime_instance_id_}, {"media_client_created_monotonic_ms", runtime_started_ms_},
        {"registration_started_monotonic_ms", started_ms},
        {"registration_completed_monotonic_ms", std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count()},
        {"registration_request_id", receipt_field("registration_request_id")},
        {"connection_fingerprint", receipt_field("connection_fingerprint")},
        {"connection_generation", connection_generation_},
        {"duplicate_policy", receipt_field("duplicate_policy")}});
    } catch (...) { registration_diagnostics_ = Json::object(); }
  }

bool MediaSignalingClient::discover_session() {
    require_connection();
    const auto response = http_.get_json(
        origin_ + "/vehicles/" + http_.url_encode(vehicle_id_) + "/session?connection_generation=" +
            std::to_string(connection_generation_),
        {{"X-Mine-Teleop-Device-Token", device_token_}});
    const auto next_session_id = response.value("session_id", "");
    session_id_ = next_session_id;
    driver_id_ = response.value("driver_id", "");
    control_token_ = response.value("control_token", "");
    transport_mac_key_ = response.value("transport_mac_key", "");
    direct_authority_configuration_ = response.value("direct_authority_configuration", Json(nullptr));
    control_lease_expires_at_ms_.store(response.value("control_token_expires_at_utc_ms", std::int64_t{0}));
    return !session_id_.empty() && !driver_id_.empty() && !control_token_.empty();
  }

Json MediaSignalingClient::poll(std::string_view types) {
    require_session();
    return (direct_session_http_ ? *direct_session_http_ : http_).get_json(
        origin_ + "/signaling/" + http_.url_encode(session_id_) + "/messages?recipient=" +
            http_.url_encode(vehicle_id_) + "&connection_generation=" + std::to_string(connection_generation_) +
            "&types=" + http_.url_encode(types),
        {{"X-Mine-Teleop-Device-Token", device_token_}});
  }

[[nodiscard]] std::string MediaSignalingClient::native_control_websocket_url() const {
    require_session();
    return signaling_websocket_url(
               origin_,
               session_id_,
               vehicle_id_,
               std::to_string(connection_generation_)) +
        "&types=control_command" + (transport_mac_key_.size() >= 32
                   ? "&transport_protocol=" + std::string(detail::kControlTransportCapability) : "");
  }

[[nodiscard]] HttpHeaders MediaSignalingClient::native_control_websocket_headers() const {
    require_session();
    return {{"X-Mine-Teleop-Device-Token", device_token_}};
  }

Json MediaSignalingClient::ice_servers() {
    require_session();
    return http_.get_json(
        origin_ + "/sessions/" + http_.url_encode(session_id_) + "/ice_servers?actor=" +
            http_.url_encode(vehicle_id_) + "&connection_generation=" + std::to_string(connection_generation_),
        {{"X-Mine-Teleop-Device-Token", device_token_}});
  }

void MediaSignalingClient::send(std::string_view type, const Json& payload) {
    require_session();
    // Sequence allocation and HTTP delivery must share one critical section.
    // Otherwise concurrent ICE/camera callbacks can allocate N and N+1 but
    // reach the server in the opposite order, which the replay guard correctly
    // rejects as an older sequence.
    std::lock_guard lock(send_mutex_);
    const ProtocolMetadata metadata{
        kProtocolVersion,
        vehicle_id_,
        driver_id_,
        session_id_,
        sequence_->next(connection_generation_, session_id_),
        clock_.now_ms()};
    auto request = metadata.to_json();
    request["sender"] = vehicle_id_;
    request["recipient"] = driver_id_;
    request["device_token"] = device_token_;
    request["connection_generation"] = connection_generation_;
    request["type"] = type;
    request["payload"] = payload;
    static_cast<void>((direct_session_http_ ? *direct_session_http_ : http_).post_json_response(
        origin_ + "/signaling/" + http_.url_encode(session_id_) + "/messages",
        request));
  }

void MediaSignalingClient::bound_direct_session_requests(int budget_ms) {
    direct_session_http_ = std::make_unique<HttpClient>(std::chrono::milliseconds(std::max(1, budget_ms / 3)), direct_resolve_entries_, direct_ca_bundle_);
  }

Json MediaSignalingClient::renew_direct_authority(std::string nonce, int maximum_duration_ms, std::uint64_t retired_epoch) {
    require_session();
    const auto duration = direct_authority_configuration_.at("maximum_duration_ms").get<int>();
    HttpClient bounded(std::chrono::milliseconds(std::max(1, duration / 3)), direct_resolve_entries_, direct_ca_bundle_);
    return bounded.post_json_response(origin_ + "/vehicles/" + bounded.url_encode(vehicle_id_) + "/direct-authority",
        {{"device_token", device_token_}, {"connection_generation", connection_generation_}, {"session_id", session_id_},
         {"nonce", std::move(nonce)}, {"maximum_duration_ms", maximum_duration_ms}, {"retired_authority_epoch", retired_epoch}});
  }

void MediaSignalingClient::observe_lease(std::int64_t expiry) {
    if (expiry <= 0) return;
    // Current-session renewal only extends this deadline. A delayed WSS lease
    // cannot regress a newer authenticated RPC value; discover_session resets
    // the cache for a new session, and explicit denial revokes independently.
    auto current = control_lease_expires_at_ms_.load();
    while (expiry > current && !control_lease_expires_at_ms_.compare_exchange_weak(current, expiry)) {}
  }

void MediaSignalingClient::require_connection() const {
    if (connection_generation_ == 0) throw std::runtime_error("media signaling connection is not registered");
  }

void MediaSignalingClient::require_session() const {
    require_connection();
    if (session_id_.empty() || driver_id_.empty()) throw std::runtime_error("media signaling session is unavailable");
  }

}  // namespace media_internal
}  // namespace mine_teleop

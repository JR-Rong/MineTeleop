#include "server_internal.hpp"

namespace mine_teleop {
using namespace server_internal;

DriverConfig load_driver_config(const std::string& path) {
  const auto root = YAML::LoadFile(path);
  DriverConfig config;
  const auto base = std::filesystem::absolute(path).parent_path();
  const auto ui = root["ui"];
  config.visual_assets_root = base / "../assets";
  if (!std::filesystem::is_directory(config.visual_assets_root) &&
      std::filesystem::is_directory(base / "../cpp/web/assets")) {
    config.visual_assets_root = base / "../cpp/web/assets";
  }
  if (ui && ui["assets_root"]) {
    config.visual_assets_root = ui["assets_root"].as<std::string>();
    if (config.visual_assets_root.is_relative()) config.visual_assets_root = base / config.visual_assets_root;
  }
  config.visual_assets_root = config.visual_assets_root.lexically_normal();
  if (ui && ui["scene_enabled"]) config.scene_enabled = ui["scene_enabled"].as<bool>();
  if (ui && ui["scene_manifest"]) config.scene_manifest = ui["scene_manifest"].as<std::string>();
  const std::filesystem::path manifest(config.scene_manifest);
  if (manifest.empty() || manifest.is_absolute() || manifest.extension() != ".json" ||
      config.scene_manifest.find_first_of("\\:\r\n?#") != std::string::npos) {
    throw std::invalid_argument("ui.scene_manifest must be an asset-relative JSON path");
  }
  for (const auto& part : manifest) {
    if (part == ".." || part == ".") throw std::invalid_argument("ui.scene_manifest must stay inside assets");
  }
  if (!root["cloud"] || !root["cloud"]["signaling_url"]) throw std::invalid_argument("cloud.signaling_url is required");
  if (root["driver"] && root["driver"]["id"]) config.driver_id = root["driver"]["id"].as<std::string>();
  config.signaling_url = root["cloud"]["signaling_url"].as<std::string>();
  const auto cloud = root["cloud"];
  if (cloud["resolve"]) config.resolve_entries = cloud["resolve"].as<std::vector<std::string>>();
  if (cloud["ca_bundle"]) {
    config.ca_bundle = cloud["ca_bundle"].as<std::string>();
    if (config.ca_bundle.is_relative()) {
      config.ca_bundle = (std::filesystem::absolute(path).parent_path() / config.ca_bundle).lexically_normal();
    }
  }
  if (cloud["ice_transport_policy"]) {
    config.ice_transport_policy = cloud["ice_transport_policy"].as<std::string>();
  }
  for (const auto& entry : config.resolve_entries) {
    if (entry.empty() || entry.find_first_of("\r\n") != std::string::npos) {
      throw std::invalid_argument("cloud.resolve contains an invalid entry");
    }
  }
  if (!ice_transport_policy_is_valid(config.ice_transport_policy)) {
    throw std::invalid_argument("cloud.ice_transport_policy must be all or relay");
  }
  const auto logging = root["logging"];
  config.browser_event_log_path = std::filesystem::absolute(
      std::filesystem::path(path).parent_path() / "../log/control-browser-events.jsonl").lexically_normal();
  if (logging && logging["browser_event_log"]) {
    auto event_log_path = std::filesystem::path(logging["browser_event_log"].as<std::string>());
    if (event_log_path.is_relative()) {
      event_log_path = std::filesystem::absolute(path).parent_path() / event_log_path;
    }
    config.browser_event_log_path = event_log_path.lexically_normal();
  }
  if (logging && logging["browser_event_log_max_bytes"]) {
    config.browser_event_log_max_bytes = logging["browser_event_log_max_bytes"].as<std::uint64_t>();
  }
  if (logging && logging["browser_event_log_files"]) {
    config.browser_event_log_files = logging["browser_event_log_files"].as<int>();
  }
  if (logging && logging["control_trace_commands"]) {
    config.control_trace_commands = logging["control_trace_commands"].as<bool>();
  }
  if (root["control"] && root["control"].IsMap() && root["control"]["keyboard"].IsDefined()) {
    throw std::invalid_argument(
        "control.keyboard is no longer supported; keyboard bindings are fixed: "
        "Arrow/WASD directions, Space service brake, B hard brake, E ESTOP");
  }
  if (root["control"] && root["control"]["mock_control_diagnostic"])
    config.mock_control_diagnostic = root["control"]["mock_control_diagnostic"].as<bool>();
  if (root["control"] && root["control"]["transport_mode"])
    config.control_transport_mode = root["control"]["transport_mode"].as<std::string>();
  if (!control_transport_mode_is_valid(config.control_transport_mode))
    throw std::invalid_argument("control.transport_mode must be p2p_preferred or cloud_only");
  config.enable_experimental_direct_authority = (config.control_transport_mode == "p2p_preferred");
  if (root["control"] && root["control"]["direct_authority_enabled"])
    config.enable_experimental_direct_authority = root["control"]["direct_authority_enabled"].as<bool>();
  if (root["control"] && root["control"]["rate_hz"]) config.rate_hz = root["control"]["rate_hz"].as<int>();
  if (root["control"] && root["control"]["intent_lease_ms"]) {
    config.intent_lease_ms = root["control"]["intent_lease_ms"].as<int>();
  }
  if (root["control"] && root["control"]["estop_hold_ms"]) config.estop_hold_ms = root["control"]["estop_hold_ms"].as<int>();
  const auto limits = root["control"] ? root["control"]["limits"] : YAML::Node{};
  if (limits) {
    if (limits["initial_max_throttle"]) {
      throw std::invalid_argument(
          "control.limits.initial_max_throttle is no longer accepted because a ratio cannot be "
          "safely converted without the selected vehicle hard limit; migrate to "
          "initial_target_speed_kph");
    }
    if (limits["initial_target_speed_kph"]) {
      config.control_limits.initial_target_speed_kph =
          limits["initial_target_speed_kph"].as<double>();
    }
    if (limits["initial_max_motor_torque_nm"]) {
      config.control_limits.initial_max_motor_torque_nm =
          limits["initial_max_motor_torque_nm"].as<double>();
    }
    if (limits["initial_max_brake_request"] || limits["initial_service_brake"] ||
        limits["initial_hard_brake"] || limits["initial_max_brake"]) {
      throw std::invalid_argument(
          "normalized control brake configuration is no longer accepted; migrate to "
          "initial_max_brake_pressure_bar, initial_service_brake_pressure_bar, and "
          "initial_hard_brake_pressure_bar");
    }
    if (limits["initial_max_brake_pressure_bar"]) {
      config.control_limits.initial_max_brake_pressure_bar =
          limits["initial_max_brake_pressure_bar"].as<double>();
    }
    if (limits["initial_service_brake_pressure_bar"]) {
      config.control_limits.initial_service_brake_pressure_bar =
          limits["initial_service_brake_pressure_bar"].as<double>();
    }
    if (limits["initial_hard_brake_pressure_bar"]) {
      config.control_limits.initial_hard_brake_pressure_bar =
          limits["initial_hard_brake_pressure_bar"].as<double>();
    }
    if (limits["initial_max_steering_angle_deg"]) {
      config.control_limits.initial_max_steering_angle_deg =
          limits["initial_max_steering_angle_deg"].as<double>();
    }
  }
  const auto gamepad = root["control"] ? root["control"]["gamepad"] : YAML::Node{};
  if (gamepad) {
    if (gamepad["enabled"]) config.gamepad.enabled = gamepad["enabled"].as<bool>();
    if (gamepad["steering_axis"]) config.gamepad.steering_axis = gamepad["steering_axis"].as<int>();
    if (gamepad["throttle_axis"]) config.gamepad.throttle_axis = gamepad["throttle_axis"].as<int>();
    if (gamepad["brake_axis"]) config.gamepad.brake_axis = gamepad["brake_axis"].as<int>();
    if (gamepad["axis_deadzone"]) config.gamepad.axis_deadzone = gamepad["axis_deadzone"].as<double>();
    if (gamepad["steering_inverted"]) config.gamepad.steering_inverted = gamepad["steering_inverted"].as<bool>();
    if (gamepad["throttle_inverted"]) config.gamepad.throttle_inverted = gamepad["throttle_inverted"].as<bool>();
    if (gamepad["brake_inverted"]) config.gamepad.brake_inverted = gamepad["brake_inverted"].as<bool>();
    if (gamepad["steering_center"]) config.gamepad.steering_center = gamepad["steering_center"].as<double>();
    if (gamepad["steering_range"]) config.gamepad.steering_range = gamepad["steering_range"].as<double>();
    if (gamepad["throttle_rest"]) config.gamepad.throttle_rest = gamepad["throttle_rest"].as<double>();
    if (gamepad["throttle_range"]) config.gamepad.throttle_range = gamepad["throttle_range"].as<double>();
    if (gamepad["brake_rest"]) config.gamepad.brake_rest = gamepad["brake_rest"].as<double>();
    if (gamepad["brake_range"]) config.gamepad.brake_range = gamepad["brake_range"].as<double>();
    if (gamepad["estop_button"]) config.gamepad.estop_button = gamepad["estop_button"].as<int>();
  }
  const auto time_sync = root["time_sync"];
  if (time_sync && time_sync["max_uncertainty_ms"]) {
    config.max_time_sync_uncertainty_ms = time_sync["max_uncertainty_ms"].as<int>();
  }
  if (time_sync && time_sync["interval_ms"]) config.time_sync_interval_ms = time_sync["interval_ms"].as<int>();
  if (time_sync && time_sync["samples"]) config.time_sync_samples = time_sync["samples"].as<int>();
  if (config.signaling_url.empty() || config.rate_hz <= 0 ||
      config.intent_lease_ms < 100 || config.intent_lease_ms > 1000 || config.estop_hold_ms < 0 ||
      config.browser_event_log_max_bytes < 1024 || config.browser_event_log_files < 1 ||
      config.browser_event_log_files > 20 ||
      config.max_time_sync_uncertainty_ms < 0 || config.max_time_sync_uncertainty_ms > 100 ||
      config.time_sync_interval_ms <= 0 ||
      config.time_sync_samples < 3 || config.time_sync_samples > 15 || config.gamepad.steering_axis < 0 ||
      config.gamepad.throttle_axis < 0 || config.gamepad.brake_axis < 0 || config.gamepad.estop_button < 0 ||
      config.gamepad.axis_deadzone < 0.0 || config.gamepad.axis_deadzone >= 0.5 ||
      config.gamepad.steering_center < -1.0 || config.gamepad.steering_center > 1.0 ||
      config.gamepad.throttle_rest < -1.0 || config.gamepad.throttle_rest > 1.0 ||
      config.gamepad.brake_rest < -1.0 || config.gamepad.brake_rest > 1.0 ||
      !std::isfinite(config.control_limits.initial_target_speed_kph) ||
      config.control_limits.initial_target_speed_kph < 0.0 ||
      config.control_limits.initial_target_speed_kph > 72.0 ||
      !std::isfinite(config.control_limits.initial_max_motor_torque_nm) ||
      config.control_limits.initial_max_motor_torque_nm < 0.0 ||
      config.control_limits.initial_max_motor_torque_nm > 640.0 ||
      !std::isfinite(config.control_limits.initial_max_brake_pressure_bar) ||
      config.control_limits.initial_max_brake_pressure_bar < 0.0 ||
      config.control_limits.initial_max_brake_pressure_bar > 327.6 ||
      !std::isfinite(config.control_limits.initial_service_brake_pressure_bar) ||
      config.control_limits.initial_service_brake_pressure_bar < 0.0 ||
      !std::isfinite(config.control_limits.initial_hard_brake_pressure_bar) ||
      config.control_limits.initial_hard_brake_pressure_bar <
          config.control_limits.initial_service_brake_pressure_bar ||
      config.control_limits.initial_hard_brake_pressure_bar >
          config.control_limits.initial_max_brake_pressure_bar ||
      !std::isfinite(config.control_limits.initial_max_steering_angle_deg) ||
      config.control_limits.initial_max_steering_angle_deg < 0.0 ||
      config.control_limits.initial_max_steering_angle_deg > 30.0 ||
      config.gamepad.steering_range <= 0.0 || config.gamepad.steering_range > 2.0 ||
      config.gamepad.throttle_range <= 0.0 || config.gamepad.throttle_range > 2.0 ||
      config.gamepad.brake_range <= 0.0 || config.gamepad.brake_range > 2.0) {
    throw std::invalid_argument("driver configuration is invalid");
  }
  return config;
}

Json DriverConsoleRuntime::native_control_observation() {
  auto observation = native_control_observation_state_->sample(false);
  {
    std::unique_lock lock(mutex_, std::try_to_lock);
    observation["scope_snapshot_available"] = lock.owns_lock();
    if (lock.owns_lock()) {
      observation["trace_session_id"] = session_id_;
      observation["session_generation"] = control_session_generation_;
    }
  }
  observation["commands_sent_total"] = native_control_commands_sent_.load();
  observation["last_sent_monotonic_ms"] = native_control_last_sent_monotonic_ms_.load();
  {
    std::unique_lock lock(control_signaling_websocket_mutex_, std::try_to_lock);
    observation["control_socket_lock_busy"] = !lock.owns_lock();
    if (lock.owns_lock()) {
      observation["last_ack_seq"] = control_signaling_last_ack_seq_;
      observation["ack_stall_age_ms"] = control_signaling_ack_window_.stall_age_ms(monotonic_now_ms());
      observation["unacknowledged_count"] = control_signaling_ack_window_.pending_count();
      observation["ack_braking_wait"] = control_signaling_ack_recovery_.waiting();
      observation["cloud_capabilities_verified"] = control_signaling_capabilities_verified_;
      if (control_signaling_websocket_) observation["transport"] = control_signaling_websocket_->transport_diagnostics();
    }
  }
  return observation;
}

DriverConsoleRuntime::DriverConsoleRuntime(DriverConfig config, std::string vehicle_id, std::string password)
    : config_(std::move(config)),
      driver_id_(config_.driver_id),
      vehicle_id_(std::move(vehicle_id)),
      password_(std::move(password)),
      signaling_http_url_(normalize_signaling_http_url(config_.signaling_url)),
      http_(std::chrono::seconds(5), config_.resolve_entries, config_.ca_bundle),
      time_sync_http_(std::chrono::milliseconds(500), config_.resolve_entries, config_.ca_bundle),
      native_control_intent_(config_.intent_lease_ms) {
  if (!control_transport_mode_is_valid(config_.control_transport_mode))
    throw std::invalid_argument("control.transport_mode must be p2p_preferred or cloud_only");
  if (vehicle_id_.empty()) throw std::invalid_argument("vehicle id is required");
  if (config_.mock_idle_direct_reprobe &&
      (!config_.defer_control_bootstrap || config_.receive_only ||
       vehicle_id_.rfind("test_bench_", 0) != 0 ||
       config_.signaling_url.rfind("ws://127.0.0.1:", 0) != 0))
    throw std::invalid_argument("mock idle direct reprobe requires isolated mock control");
  reset_control_profile_locked();
  if (!signaling_url_is_secure_or_loopback(config_.signaling_url)) {
    throw std::invalid_argument("public signaling URL must use HTTPS or WSS; HTTP/WS is allowed only on loopback");
  }
  if (config_.control_trace_commands && !config_.browser_event_log_path.empty()) {
    native_control_observation_state_ = std::make_shared<ControlConnectionObservation>();
    native_control_trace_ = std::make_unique<AsyncControlTrace>(
        [this](Json details) {
          std::string trace_session_id;
          const auto& commands = details["commands"];
          if (commands.is_array() && !commands.empty()) {
            trace_session_id = commands.front().value("trace_session_id", "");
          } else if (details.contains("observations") && !details.at("observations").empty()) {
            trace_session_id = details.at("observations").front().value("trace_session_id", "");
          }
          const auto timestamp_ms = now_ms();
          append_driver_log_record({
              {"event", "driver_native_control_trace_batch"},
              {"sent_at_utc_ms", timestamp_ms},
              {"browser_sent_at_utc_ms", timestamp_ms},
              {"driver_id", driver_id()},
              {"vehicle_id", vehicle_id_},
              {"session_id", trace_session_id},
              {"details", std::move(details)},
          });
        }, [this] { return Json::array({native_control_observation()}); });
  }
  if (!config_.receive_only) {
    native_control_sender_ = std::jthread(
        [this](std::stop_token stop_token) { native_control_sender_loop(stop_token); });
  }
  // Media still shares the session lease and needs renewal for long viewing.
  native_control_lease_ = std::jthread(
      [this](std::stop_token stop_token) { native_control_lease_loop(stop_token); });
  time_sync_worker_ = std::jthread(
      [this](std::stop_token stop_token) { time_sync_loop(stop_token); });
}

DriverConsoleRuntime::~DriverConsoleRuntime() {
  if (log_export_) log_export_->cancel();
  native_control_sender_.request_stop();
  native_control_lease_.request_stop();
  time_sync_worker_.request_stop();
  wake_native_control_sender();
  if (native_control_sender_.joinable()) native_control_sender_.join();
  if (native_control_lease_.joinable()) native_control_lease_.join();
  if (time_sync_worker_.joinable()) time_sync_worker_.join();
  close_control_signaling_websocket();
  close_signaling_websocket();
  if (native_control_trace_) native_control_trace_->stop();
}

void DriverConsoleRuntime::connect_signaling_websocket(std::string_view session_id, std::string_view token) {
  const auto url = signaling_websocket_url(
      config_.signaling_url,
      session_id,
      driver_id());
  std::lock_guard lock(signaling_websocket_mutex_);
  const bool same_session = signaling_websocket_session_id_ == session_id;
  if (signaling_websocket_ && signaling_websocket_->connected() && signaling_websocket_->url() == url) {
    const auto probe = signaling_websocket_->receive_json(std::chrono::milliseconds(0));
    if (probe.status == WebSocketReceiveStatus::Timeout) return;
    if (probe.status == WebSocketReceiveStatus::Message) {
      if (probe.message.contains("error")) {
        signaling_websocket_->close();
        throw std::runtime_error(probe.message.value("error", "websocket signaling rejected"));
      }
      if (probe.message.value("event", "") == "signaling_messages") {
        append_websocket_messages(probe.message);
      }
      return;
    }
  }
  const bool reconnecting = same_session && !signaling_websocket_session_id_.empty();
  auto next = std::make_unique<WebSocketClient>(
      std::chrono::seconds(5), config_.resolve_entries, config_.ca_bundle);
  next->connect(url, {{"X-Mine-Teleop-Driver-Token", std::string(token)}});
  if (signaling_websocket_) signaling_websocket_->close();
  signaling_websocket_ = std::move(next);
  signaling_websocket_session_id_ = std::string(session_id);
  if (!same_session) {
    pending_websocket_messages_ = Json::array();
    signaling_delivery_cursor_ = 0;
  }
  if (reconnecting) ++signaling_websocket_reconnects_;
}

void DriverConsoleRuntime::close_signaling_websocket() {
  std::lock_guard lock(signaling_websocket_mutex_);
  if (signaling_websocket_) signaling_websocket_->close();
  signaling_websocket_.reset();
  signaling_websocket_session_id_.clear();
  pending_websocket_messages_ = Json::array();
  signaling_delivery_cursor_ = 0;
}

bool DriverConsoleRuntime::connect_control_signaling_websocket(
    std::string_view session_id,
    std::string_view token,
    std::uint64_t expected_generation, bool estop_only) {
  const auto url = signaling_websocket_url(
                       config_.signaling_url,
                       session_id,
                       driver_id()) +
      "&send_only=1";
  std::lock_guard lock(control_signaling_websocket_mutex_);
  if (expected_generation != 0) {
    {
      std::lock_guard state_lock(mutex_);
      if (session_id_ != session_id || driver_token_ != token ||
          control_session_generation_ != expected_generation) {
        return false;
      }
    }
    if (control_signaling_next_connect_monotonic_ms_ > monotonic_now_ms()) {
      return false;
    }
  }
  if (control_signaling_websocket_ && control_signaling_websocket_->connected() &&
      control_signaling_websocket_->url() == url + ("&transport_protocol=" + std::string(detail::kControlTransportCapability)) &&
      control_signaling_websocket_session_id_ == session_id) {
    if (!estop_only && !control_signaling_capabilities_verified_)
      throw std::runtime_error("云端原生控制能力不匹配：缺少恢复反馈或 ACK 制动等待支持，请更新云端包");
    return true;
  }
  auto next = std::make_unique<WebSocketClient>(
      std::chrono::seconds(1), config_.resolve_entries, config_.ca_bundle);
  Json authority_scope;
  { std::lock_guard authority_lock(direct_authority_mutex_); authority_scope = direct_authority_.scope(); }
  try {
    next->connect(url + ("&transport_protocol=" + std::string(detail::kControlTransportCapability)),
        {{"X-Mine-Teleop-Driver-Token", std::string(token)}});
  } catch (const HttpStatusError& error) {
    if (!detail::transient_cloud_failure(error)) {
      std::lock_guard authority_lock(direct_authority_mutex_);
      if (direct_authority_.observe_authenticated_cloud_denial({{"event", "signaling_authority_lost"}}, authority_scope))
        native_control_intent_.invalidate(true);
    }
    throw;
  }
  const bool capabilities_verified = next->response_header("x-mine-teleop-control-capabilities") == kNativeControlCapabilities;
  if (!estop_only && !capabilities_verified)
    throw std::runtime_error("云端原生控制能力不匹配：缺少恢复反馈或 ACK 制动等待支持，请更新云端包");
  if (control_signaling_websocket_) control_signaling_websocket_->close();
  control_signaling_websocket_ = std::move(next);
  control_signaling_websocket_session_id_ = std::string(session_id);
  control_signaling_websocket_authority_scope_ = std::move(authority_scope);
  control_signaling_capabilities_verified_ = capabilities_verified;
  control_transport_cloud_capable_ = control_signaling_websocket_->response_header("x-mine-teleop-transport-capabilities") == detail::kControlTransportCapability;
  control_signaling_last_ack_seq_ = 0;
  control_signaling_ack_window_.reset();
  control_signaling_ack_recovery_.connection_reopened(monotonic_now_ms());
  control_signaling_next_connect_monotonic_ms_ = 0;
  return true;
}

void DriverConsoleRuntime::close_control_signaling_websocket() {
  std::lock_guard lock(control_signaling_websocket_mutex_);
  if (control_signaling_websocket_) control_signaling_websocket_->close();
  control_signaling_websocket_.reset();
  control_signaling_websocket_session_id_.clear();
  control_signaling_websocket_authority_scope_ = Json(nullptr);
  control_signaling_capabilities_verified_ = false;
  control_signaling_last_ack_seq_ = 0;
  control_signaling_ack_window_.reset();
  control_signaling_ack_recovery_.reset();
  ack_rtt_anomaly_traced_ = false;
  control_vehicle_result_latency_.reset();
  control_transport_sender_.reset(); control_transport_cloud_capable_ = false;
  feedback_transport_sender_.reset(); feedback_transport_enabled_ = feedback_transport_dc_is_p2p_ = false;
  { std::lock_guard authority_lock(direct_authority_mutex_); direct_authority_ = {}; }
  control_transport_dc_ready_ = false; control_transport_dc_network_path_ = "unknown"; control_transport_bridge_attempt_.clear();
  control_transport_bridge_owner_.clear(); control_transport_bridge_seen_ms_ = 0;
  control_transport_latest_dc_ = Json(); control_transport_pending_status_ = Json::object(); control_dc_ack_window_.reset(); control_dc_ack_recovery_.reset();
  control_dc_last_ack_seq_ = 0;
  control_source_revision_fence_.reset();
  recovery_bad_sample_revision_ = recovery_brake_revision_ = 0;
  control_signaling_next_connect_monotonic_ms_ = 0;
  control_signaling_reconnect_delay_ms_ = 100;
}

void DriverConsoleRuntime::reset_native_control_state() {
  std::lock_guard update_lock(native_control_update_mutex_);
  close_control_signaling_websocket();
  native_control_intent_.reset();
  native_control_last_feedback_command_seq_ = 0;
  native_control_rearm_status_seq_.store(0);
  native_control_vehicle_accepted_command_seq_.store(0);
  native_control_last_sent_monotonic_ms_.store(0, std::memory_order_relaxed);
  native_control_last_ack_received_at_utc_ms_.store(0, std::memory_order_relaxed);
  native_control_last_ack_received_monotonic_ms_.store(0, std::memory_order_relaxed);
  native_control_last_ack_cloud_received_at_utc_ms_.store(0, std::memory_order_relaxed);
  {
    std::lock_guard lock(mutex_);
    control_sequence_ = 0;
    control_transport_vehicle_capable_ = false;
    emergency_stop_vehicle_capable_ = false; feedback_transport_vehicle_capable_ = false; driver_ack_tolerance_ms_ = 0;
    control_transport_mac_key_.clear();
    ++control_session_generation_;
  }
  { std::lock_guard lock(emergency_stop_mutex_);
    emergency_stop_latest_frame_ = emergency_stop_last_result_ = Json(nullptr);
    emergency_stop_owner_.clear(); emergency_stop_attempt_.clear(); emergency_stop_ui_epoch_ = emergency_stop_session_generation_ = emergency_stop_reset_epoch_ = 0;
    emergency_stop_published_ms_ = 0; emergency_stop_latency_.reset(); }
  native_control_estop_wakeup_.store(false);
  wake_native_control_sender();
}

void DriverConsoleRuntime::note_native_control_failure(
    std::string error,
    std::string_view session_id,
    std::uint64_t generation) {
  std::unique_lock update_lock(native_control_update_mutex_);
  int recovery_timeout_ms = 5000;
  {
    std::lock_guard lock(mutex_);
    if (session_id_ != session_id || control_session_generation_ != generation) {
      return;
    }
    recovery_timeout_ms = control_recovery_timeout_ms_;
  }
  ++native_control_send_failures_;
  {
    std::lock_guard lock(native_control_status_mutex_);
    native_control_last_error_ = std::move(error);
  }
  const auto frozen_gear = native_control_intent_.sample(monotonic_now_ms()).intent.gear;
  native_control_intent_.invalidate(true);
  update_lock.unlock(); // Never hold input acceptance behind an unrelated WSS operation.
  std::lock_guard websocket_lock(control_signaling_websocket_mutex_);
  { std::lock_guard lock(mutex_);
    if (session_id_ != session_id || control_session_generation_ != generation) return; }
  if (!control_signaling_ack_recovery_.waiting()) control_signaling_recovery_gear_ = frozen_gear;
  control_signaling_ack_recovery_.enter(monotonic_now_ms(), recovery_timeout_ms, control_signaling_last_ack_seq_);
  // Ordinary DC still depends on cloud authority. Its receipts cannot clear
  // the independent WSS ACK fault: select a new, neutral WSS epoch so that a
  // real cloud ACK can recover it. Never resurrect the retired DC publication.
  if (control_transport_sender_.path() == detail::ControlPath::DataChannel)
    select_control_wss_locked(monotonic_now_ms(), recovery_timeout_ms);
  if (control_signaling_websocket_) control_signaling_websocket_->close();
  control_signaling_websocket_.reset();
  control_signaling_websocket_session_id_.clear();
  control_signaling_websocket_authority_scope_ = Json(nullptr);
  control_signaling_capabilities_verified_ = false;
  control_signaling_last_ack_seq_ = 0;
  control_signaling_ack_window_.reset();
  const auto now_monotonic_ms = monotonic_now_ms();
  control_signaling_next_connect_monotonic_ms_ =
      now_monotonic_ms + control_signaling_reconnect_delay_ms_;
  control_signaling_reconnect_delay_ms_ =
      std::min(control_signaling_reconnect_delay_ms_ * 2, 1000);
}

// Caller owns control_signaling_websocket_mutex_: publication and ACK state
// retire atomically with the route, before the browser can fetch another frame.
void DriverConsoleRuntime::retire_control_dc_locked() {
  control_transport_latest_dc_ = Json();
  control_transport_latest_dc_sample_ = {};
  control_transport_latest_dc_at_ms_ = 0;
  control_dc_ack_window_.reset();
  control_dc_ack_recovery_.reset();
  control_dc_last_ack_seq_ = 0;
}

void DriverConsoleRuntime::select_control_wss_locked(std::int64_t now, int timeout_ms) {
  control_transport_sender_.begin(detail::ControlPath::Wss, {}, now, timeout_ms);
  retire_control_dc_locked();
}

bool DriverConsoleRuntime::consume_vehicle_control_result_locked(const Json& input, std::string_view session,
    std::string_view vehicle, std::string_view driver, std::int64_t now, bool direct_return) {
  std::string signing_key;
  { std::lock_guard lock(mutex_); signing_key = control_transport_mac_key_; }
  if (!detail::verify_transport_message(input, signing_key, true))
    throw std::invalid_argument("vehicle result authentication failed");
  const auto result = detail::bounded_vehicle_control_result(input, session, vehicle, driver);
  if (feedback_transport_enabled_ && feedback_transport_sender_.active() && !result.contains("emergency_stop") &&
      !feedback_transport_sender_.matches_event(result)) return false;
  if (result.contains("emergency_stop")) observe_emergency_stop_result_verified(result, direct_return);
  if (result.contains("emergency_reset_epoch")) {
    std::lock_guard lock(emergency_stop_mutex_);
    emergency_stop_reset_epoch_ = std::max(emergency_stop_reset_epoch_, result.at("emergency_reset_epoch").get<std::uint64_t>());
  }
  if (config_.enable_experimental_direct_authority && result.contains("direct_authority")) {
    std::lock_guard authority_lock(direct_authority_mutex_);
    const auto& authority = result.at("direct_authority");
    const auto before = direct_authority_.rearm_revision();
    if (authority.value("revoked", false)) direct_authority_.revoke();
    if (authority.contains("grant") && authority.at("grant").is_object()) {
      static_cast<void>(direct_authority_.observe_vehicle_accepted(authority.at("grant"), now));
    }
    if (before != direct_authority_.rearm_revision()) native_control_intent_.invalidate(true);
  }
  if (feedback_transport_enabled_ && feedback_transport_sender_.active() && !result.contains("emergency_stop")) {
    const auto receipt = feedback_transport_sender_.result(result,
        direct_return ? detail::ControlPath::DataChannel : detail::ControlPath::Wss, now);
    if (receipt.boundary) {
      for (const auto& status : feedback_transport_sender_.take_pending_statuses())
        consume_feedback_status_locked(status, session, vehicle, driver,
            detail::FeedbackTransportStamp::parse(status.at("feedback_transport")).path);
      control_transport_sender_.reset_feedback_comparison();
      if (native_control_trace_) native_control_trace_->enqueue({{"stage", "feedback_transport_selected"},
          {"trace_session_id", session}, {"seq", result.at("command_seq")}, {"feedback_transport", result.at("feedback_transport")},
          {"command_received_path", result.value("command_received_path", "unknown")}, {"return_path", direct_return ? "dc" : "wss"},
          {"dc_path_is_p2p", feedback_transport_dc_is_p2p_}});
    }
    if (!receipt.progress && !receipt.command_reconciliation) return false;
  }
  int timeout_ms = 5000;
  int ack_tolerance_ms = 0;
  {
    std::lock_guard lock(mutex_);
    timeout_ms = control_recovery_timeout_ms_;
    ack_tolerance_ms = driver_ack_tolerance_ms_;
  }
  control_transport_sender_.set_tolerance_ms(ack_tolerance_ms);
  control_dc_ack_recovery_.set_tolerance_ms(ack_tolerance_ms);
  const auto previous_path = control_transport_sender_.path();
  const auto receipt = control_transport_sender_.note_result(result, now, timeout_ms);
  // Selection conflicts and slower relay qualification can fall back inside
  // the sender, including while this result is being uploaded by the bridge.
  if (previous_path == detail::ControlPath::DataChannel &&
      control_transport_sender_.path() == detail::ControlPath::Wss) retire_control_dc_locked();
  if (!receipt.matched) {
    // A newer result may have retired the retained send. Preserve the verified
    // observation without treating it as current feedback or refreshing a lease.
    if (native_control_trace_)
      native_control_trace_->enqueue({{"stage", "vehicle_transport_result_unmatched"},
          {"trace_session_id", session}, {"seq", result.at("command_seq")},
          {"intent_seq", result.at("intent_seq")}, {"accepted", result.at("accepted")},
          {"reason", result.at("reason")}, {"transport_admitted", result.at("transport_admitted")},
          {"return_path", direct_return ? "dc" : "wss"}});
    return false;
  }
  const auto seq = result.at("command_seq").get<std::uint64_t>();
  const auto intent = result.at("intent_seq").get<std::uint64_t>();
  const bool accepted = result.at("accepted").get<bool>();
  static_cast<void>(control_vehicle_result_latency_.note_result(seq, intent, now, accepted, false, direct_return));
  bool rearm = receipt.boundary;
  if (seq > native_control_last_feedback_command_seq_) {
    native_control_last_feedback_command_seq_ = seq;
    if (accepted) native_control_vehicle_accepted_command_seq_.store(seq);
    if (result.at("rearm_required").get<bool>() && !accepted) {
      native_control_rearm_status_seq_.store(std::max(native_control_rearm_status_seq_.load(),
          result.at("control_status_seq").get<std::uint64_t>()));
      rearm = true;
    }
  }
  if (receipt.dc_ack_progress && seq > control_dc_last_ack_seq_) {
    if (control_dc_ack_window_.acknowledge_through(seq, now)) {
      control_dc_last_ack_seq_ = seq;
      const auto transition = control_dc_ack_recovery_.note_ack_progress(now, seq, receipt.round_trip_ms, timeout_ms);
      rearm = rearm || transition.entered || transition.recovered;
      // A direct result can be consumed on the courier thread. Retire the
      // existing DC publication in this same critical section when its ACK
      // health enters recovery; waiting for the next sender tick would allow
      // that courier call to fetch an older still-live motion publication.
      if (transition.entered && control_transport_sender_.path() == detail::ControlPath::DataChannel)
        select_control_wss_locked(now, timeout_ms);
    }
  }
  if (rearm) native_control_intent_.invalidate(true);
  if (native_control_trace_) native_control_trace_->enqueue({{"stage", "vehicle_transport_result_received"},
      {"trace_session_id", session}, {"seq", seq}, {"intent_seq", intent}, {"accepted", accepted},
      {"reason", result.at("reason")}, {"transport_admitted", result.at("transport_admitted")},
      {"transport_selected", result.at("transport_selected")},
      {"round_trip_ms", receipt.round_trip_ms}, {"return_path", direct_return ? "dc" : "wss"}, {"transport", result.value("control_transport", Json(nullptr))},
      {"command_received_path", result.value("command_received_path", "unknown")},
      {"authority_epoch", result.at("authority_epoch")}, {"feedback_transport", result.value("feedback_transport", Json(nullptr))}, {"requires_fresh_input", rearm}});
  return rearm;
}

Json DriverConsoleRuntime::send_control_management(const Json& input) {
  if (config_.receive_only) throw std::runtime_error("control is disabled in receive-only mode");
  Json payload;
  {
    std::lock_guard update_lock(native_control_update_mutex_);
    std::lock_guard lock(mutex_);
    validate_media_source_scope_locked(input); validate_media_negotiation_locked(input);
    const auto ownership = native_control_intent_.ownership_scope();
    if (required_string(input, "source_session_id") != session_id_ ||
        required_uint64(input, "source_control_session_generation") != control_session_generation_ ||
        required_string(input, "ui_instance_id") != ownership.first ||
        required_uint64(input, "ui_control_epoch") != ownership.second || ownership.first.empty())
      throw Conflict("management request belongs to a retired page", "control_transport_scope_mismatch");
    auto message = input.at("message");
    if (!message.is_object()) throw std::invalid_argument("control management message must be an object");
    if (message.value("type", "") == "session_control_profile") {
      const auto profile = SessionControlProfileRequest::from_json(message);
      if (profile.session_id != session_id_ || profile.driver_id != driver_id() || profile.vehicle_id != vehicle_id_ ||
          profile.control_token != control_token_ || profile.seq != last_control_profile_prepared_seq_)
        throw std::invalid_argument("profile request was not prepared by this native session");
    } else if (message.value("event", "") == "vcu_handshake_command") {
      const auto action = required_string(message, "action");
      if (action != "connect" && action != "disconnect") throw std::invalid_argument("invalid VCU action");
      message = {{"event", "vcu_handshake_command"}, {"action", action}, {"sent_at_utc_ms", clock_.now_ms()}};
    } else throw std::invalid_argument("unsupported control management message");
    payload = {{"protocol", detail::kControlTransportCapability}, {"session_id", session_id_},
        {"vehicle_id", vehicle_id_}, {"driver_id", driver_id()}, {"control_token", control_token_},
        {"sent_at_utc_ms", clock_.now_ms()}, {"message", std::move(message)}};
  }
  { std::lock_guard lock(control_signaling_websocket_mutex_);
    std::lock_guard authority_lock(direct_authority_mutex_);
    if (!control_transport_cloud_capable_ || (!control_transport_sender_.negotiated() && !direct_authority_.valid(monotonic_now_ms())))
      throw std::invalid_argument("control management fallback was not negotiated"); }
  return send_signaling_message("control_management", payload, &input);
}

Json DriverConsoleRuntime::publish_native_emergency_locked(const NativeControlIntentSample& sample,
    Json payload, std::uint64_t generation) {
  if (!config_.enable_experimental_direct_authority || !sample.intent.estop) return Json(nullptr);
  std::lock_guard state_lock(mutex_);
  if (session_id_.empty() || control_session_generation_ != generation || !emergency_stop_vehicle_capable_ ||
      control_transport_mac_key_.size() < 32 || media_scope_id_.empty()) return Json(nullptr);
  const auto current = native_control_intent_.sample(monotonic_now_ms());
  if (!current.active || !current.intent.estop || current.owner_ui_instance_id != sample.owner_ui_instance_id ||
      current.ui_control_epoch != sample.ui_control_epoch) return Json(nullptr);
  Json authority;
  { std::lock_guard lock(direct_authority_mutex_); authority = direct_authority_.reference(); }
  if (!authority.is_object()) return Json(nullptr);
  if (!payload.is_object()) {
    // Serialize the accepted STOP event through the SAME native sequence
    // allocator as periodic commands. No browser wire command or new worker.
    ControlCommand command;
    command.vehicle_id = vehicle_id_; command.driver_id = driver_id(); command.session_id = session_id_;
    command.control_token = control_token_; command.seq = ++control_sequence_; command.sent_at_utc_ms = clock_.now_ms();
    command.gear = current.intent.gear; command.estop = true; command.brake = 1.0;
    payload = command.to_json(); payload["intent_seq"] = current.intent.intent_seq;
    payload["intent_fresh"] = current.fresh; payload["intent_requires_fresh_input"] = true;
  }
  if (payload.at("session_id") != session_id_ || payload.at("vehicle_id") != vehicle_id_) return Json(nullptr);
  payload["estop"] = true; payload["throttle"] = payload["steering"] = 0.0;
  payload["brake"] = 1.0; payload["operator_active"] = false;
  const auto published = monotonic_now_ms();
  std::lock_guard stop_lock(emergency_stop_mutex_);
  if (emergency_stop_owner_ != sample.owner_ui_instance_id || emergency_stop_ui_epoch_ != sample.ui_control_epoch ||
      emergency_stop_session_generation_ != generation || emergency_stop_attempt_ != media_scope_id_) {
    emergency_stop_latency_.reset(); emergency_stop_last_result_ = Json(nullptr);
  } else if (emergency_stop_latest_frame_.is_object() &&
      payload.at("seq").get<std::uint64_t>() <= emergency_stop_latest_frame_.at("seq").get<std::uint64_t>()) {
    return Json(nullptr); // An earlier periodic sample cannot replace an urgent event.
  }
  payload["emergency_stop"] = {{"protocol", detail::kEmergencyStopCapability}, {"authority", authority},
      {"reset_epoch", emergency_stop_reset_epoch_}, {"media_attempt", media_scope_id_}};
  payload["native_mac"] = detail::transport_message_mac(payload, control_transport_mac_key_, false);
  emergency_stop_latest_frame_ = payload; emergency_stop_published_ms_ = published;
  emergency_stop_owner_ = sample.owner_ui_instance_id; emergency_stop_ui_epoch_ = sample.ui_control_epoch;
  emergency_stop_session_generation_ = generation; emergency_stop_attempt_ = media_scope_id_;
  emergency_stop_latency_.note_sent(payload.at("seq").get<std::uint64_t>(), payload.at("intent_seq").get<std::uint64_t>(), published, true);
  courier_wakeup_->notify();
  if (native_control_trace_) native_control_trace_->enqueue({{"stage", "emergency_native_published"},
      {"trace_session_id", session_id_}, {"seq", payload.at("seq")}, {"intent_seq", payload.at("intent_seq")},
      {"published_monotonic_ms", published}, {"scope_ui_epoch", sample.ui_control_epoch}});
  return payload;
}

void DriverConsoleRuntime::observe_emergency_stop_result_verified(const Json& result, bool data_channel_return) {
  std::optional<detail::VehicleResultLatencyWindow::Sample> sample;
  {
    std::lock_guard lock(emergency_stop_mutex_);
    if (result.contains("emergency_reset_epoch"))
      emergency_stop_reset_epoch_ = std::max(emergency_stop_reset_epoch_, result.at("emergency_reset_epoch").get<std::uint64_t>());
    sample = emergency_stop_latency_.note_result(result.at("command_seq").get<std::uint64_t>(),
        result.at("intent_seq").get<std::uint64_t>(), monotonic_now_ms(), result.at("accepted").get<bool>(), false, data_channel_return);
    if (sample) emergency_stop_last_result_ = result;
  }
  if (sample && native_control_trace_) native_control_trace_->enqueue({{"stage", "emergency_software_result_received"},
      {"trace_session_id", result.at("session_id")}, {"seq", sample->command_seq}, {"intent_seq", sample->intent_seq},
      {"accepted", sample->accepted}, {"software_estop_latched", result.value("software_estop_latched", false)},
      {"command_received_path", result.value("command_received_path", "unknown")}, {"return_path", data_channel_return ? "dc" : "wss"},
      {"round_trip_ms", sample->round_trip_ms}, {"physical_execution_confirmed", false}});
}

Json DriverConsoleRuntime::emergency_stop_bridge(const Json& input) {
  if (config_.receive_only) throw std::runtime_error("control is disabled in receive-only mode");
  // No ordinary transport/update mutex: a stuck WSS connect/write must not
  // block fetching an already-published native emergency. No network I/O.
  std::string session, vehicle, driver, key, attempt, owner;
  std::uint64_t generation, ui_epoch;
  bool enabled;
  {
    std::lock_guard lock(mutex_);
    validate_media_source_scope_locked(input); validate_media_negotiation_locked(input);
    const auto ownership = native_control_intent_.ownership_scope();
    session = required_string(input, "source_session_id"); generation = required_uint64(input, "source_control_session_generation");
    owner = required_string(input, "ui_instance_id"); ui_epoch = required_uint64(input, "ui_control_epoch");
    if (session != session_id_ || generation != control_session_generation_ || ownership.first.empty() ||
        owner != ownership.first || ui_epoch != ownership.second)
      throw Conflict("emergency bridge belongs to a retired session/page", "emergency_scope_mismatch");
    attempt = media_scope_id_; vehicle = vehicle_id_; driver = driver_id(); key = control_transport_mac_key_;
    enabled = config_.enable_experimental_direct_authority && emergency_stop_vehicle_capable_ && key.size() >= 32;
  }
  std::optional<Json> result;
  if (input.contains("vehicle_result")) {
    if (!enabled || !detail::verify_transport_message(input.at("vehicle_result"), key, true))
      throw std::invalid_argument("emergency result authentication failed");
    result = detail::bounded_vehicle_control_result(input.at("vehicle_result"), session, vehicle, driver);
    if (!result->contains("emergency_stop") || result->at("emergency_stop").value("protocol", "") != detail::kEmergencyStopCapability)
      throw std::invalid_argument("emergency result identity is missing");
  }
  if (result) observe_emergency_stop_result_verified(*result, true);
  Json current_authority;
  { std::lock_guard lock(direct_authority_mutex_); current_authority = direct_authority_.reference(); }
  const auto now = monotonic_now_ms();
  const auto last_seen = detail::ControlTransportStamp::uint(input, "last_seen_seq");
  std::lock_guard lock(emergency_stop_mutex_);
  const bool scoped = enabled && emergency_stop_latest_frame_.is_object() && emergency_stop_owner_ == owner &&
      emergency_stop_ui_epoch_ == ui_epoch && emergency_stop_session_generation_ == generation && emergency_stop_attempt_ == attempt &&
      current_authority.is_object() && emergency_stop_latest_frame_.at("emergency_stop").at("authority").at("issuer") == current_authority.at("issuer") &&
      emergency_stop_latest_frame_.at("emergency_stop").at("authority").at("authority_epoch") == current_authority.at("authority_epoch");
  const auto age = now - emergency_stop_published_ms_;
  const bool available = scoped && input.value("dc_ready", false) && age >= 0 && age < detail::kNativeBridgePublicationMaxAgeMs &&
      emergency_stop_latest_frame_.at("seq").get<std::uint64_t>() > last_seen;
  const auto timing = emergency_stop_latency_.snapshot();
  // Freshness starts at original native publication, not at a delayed reply's
  // arrival. Keep late successful results as history without a current latch claim.
  const bool result_fresh = timing.last && now >= timing.last->received_monotonic_ms &&
      timing.last->round_trip_ms >= 0 && timing.last->round_trip_ms <= detail::NativeControlAckRecovery::kFreshAckMs &&
      now - timing.last->received_monotonic_ms <= detail::NativeControlAckRecovery::kFreshAckMs - timing.last->round_trip_ms;
  const bool confirmed = scoped && emergency_stop_last_result_.is_object() && result_fresh &&
      emergency_stop_latest_frame_.at("emergency_stop").at("reset_epoch").get<std::uint64_t>() == emergency_stop_reset_epoch_ &&
      emergency_stop_last_result_.at("emergency_stop").at("reset_epoch") == emergency_stop_latest_frame_.at("emergency_stop").at("reset_epoch") &&
      emergency_stop_last_result_.at("emergency_stop").at("authority").at("authority_epoch") == emergency_stop_latest_frame_.at("emergency_stop").at("authority").at("authority_epoch") &&
      emergency_stop_last_result_.at("accepted").get<bool>() && emergency_stop_last_result_.value("software_estop_latched", false);
  return {{"protocol", detail::kEmergencyStopCapability}, {"enabled", enabled},
      {"frame", available ? emergency_stop_latest_frame_ : Json(nullptr)},
      {"frame_json", available ? Json(emergency_stop_latest_frame_.dump()) : Json(nullptr)},
      {"valid_for_ms", available ? detail::kNativeBridgePublicationMaxAgeMs - age : 0},
      {"software_latched_confirmed", confirmed}, {"physical_execution_confirmed", false}, {"covers_all_commands", false},
      {"historical_software_latch_result", !confirmed && emergency_stop_last_result_.is_object() &&
          emergency_stop_last_result_.value("accepted", false) && emergency_stop_last_result_.value("software_estop_latched", false)},
      {"round_trip_ms", timing.last ? Json(timing.last->round_trip_ms) : Json(nullptr)},
      {"dispatch", "native_emergency_publication_and_wss_attempt"},
      {"command_received_path", emergency_stop_last_result_.is_object() ? emergency_stop_last_result_.value("command_received_path", "unknown") : "unknown"},
      {"feedback_path", timing.last ? Json(timing.last->feedback_data_channel ? "dc" : "wss") : Json(nullptr)},
      {"confirmed_command_seq", confirmed ? emergency_stop_last_result_.at("command_seq") : Json(nullptr)}};
}

void DriverConsoleRuntime::consume_feedback_status_locked(const Json& value, std::string_view session,
    std::string_view vehicle, std::string_view driver, detail::ControlPath returned) {
  auto wrapper = detail::bounded_vehicle_control_status(value, session, vehicle, driver);
  auto status = wrapper.at("status");
  if (feedback_transport_enabled_) {
    std::string key; { std::lock_guard lock(mutex_); key = control_transport_mac_key_; }
    if (!detail::verify_transport_message(value, key, true) || !feedback_transport_sender_.status(wrapper, returned)) return;
    status["feedback_transport"] = wrapper.at("feedback_transport");
  } else if (returned != detail::ControlPath::Wss) return;
  const auto event = status.at("event").get<std::string>();
  if (!control_transport_pending_status_.contains(event) || status.at("control_status_seq").get<std::uint64_t>() >
      control_transport_pending_status_.at(event).at("control_status_seq").get<std::uint64_t>())
    control_transport_pending_status_[event] = std::move(status);
}

static int native_control_period_ms(const DriverConfig& config) {
  return std::max(1, static_cast<int>(std::llround(1000.0 / config.rate_hz)));
}

Json DriverConsoleRuntime::control_transport_bridge(const Json& input, const HttpRequest* request) {
  if (config_.receive_only) throw std::runtime_error("control is disabled in receive-only mode");
  const auto handler_entered = monotonic_now_ms();
  std::string session, vehicle, driver, attempt, owner;
  std::uint64_t ui_epoch = 0;
  bool capable = false, feedback_capable = false;
  {
    std::lock_guard update_lock(native_control_update_mutex_);
    std::lock_guard lock(mutex_);
    validate_media_source_scope_locked(input); validate_media_negotiation_locked(input);
    if (required_string(input, "source_session_id") != session_id_ ||
        required_uint64(input, "source_control_session_generation") != control_session_generation_)
      throw Conflict("transport bridge belongs to an old session", "control_transport_scope_mismatch");
    const auto ownership = native_control_intent_.ownership_scope();
    owner = required_string(input, "ui_instance_id"); ui_epoch = required_uint64(input, "ui_control_epoch");
    if (ownership.first.empty() || ownership.first != owner || ownership.second != ui_epoch)
      throw Conflict("transport bridge belongs to a retired page", "control_transport_owner_mismatch");
    session = session_id_; vehicle = vehicle_id_; driver = driver_id(); attempt = media_scope_id_;
    capable = control_transport_vehicle_capable_ && control_transport_mac_key_.size() >= 32;
    feedback_capable = config_.enable_experimental_direct_authority && feedback_transport_vehicle_capable_;
  }
  if (!input.at("dc_ready").is_boolean()) throw std::invalid_argument("dc_ready must be boolean");
  if (input.contains("dc_send_ready") && !input.at("dc_send_ready").is_boolean())
    throw std::invalid_argument("dc_send_ready must be boolean");
  const bool dc_send_ready = !input.contains("dc_send_ready") || input.at("dc_send_ready").get<bool>();
  const auto transport_lock_started = monotonic_now_ms();
  std::lock_guard transport_lock(control_signaling_websocket_mutex_);
  const auto transport_lock_acquired = monotonic_now_ms();
  { std::lock_guard lock(mutex_);
    const auto ownership = native_control_intent_.ownership_scope();
    if (session_id_ != session || control_session_generation_ != required_uint64(input, "source_control_session_generation") ||
        media_scope_id_ != attempt || ownership.first != owner || ownership.second != ui_epoch)
      throw Conflict("transport bridge scope changed while waiting", "control_transport_scope_mismatch"); }
  const auto now = monotonic_now_ms();
  const auto network_path = input.value("dc_network_path", "unknown");
  if (network_path != "p2p" && network_path != "turn_udp" && network_path != "turn_tcp" && network_path != "turn_tls" && network_path != "turn_unknown" && network_path != "unknown")
    throw std::invalid_argument("invalid DC path classification");
  control_transport_dc_network_path_ = network_path;
  control_transport_dc_ready_ = capable && control_transport_cloud_capable_ && input.at("dc_ready").get<bool>() &&
      config_.control_transport_mode != "cloud_only" &&
      (network_path == "p2p" || config_.enable_experimental_control_transport);
  control_transport_sender_.set_data_channel_is_p2p(network_path == "p2p");
  feedback_transport_dc_is_p2p_ = network_path == "p2p";
  feedback_transport_enabled_ = capable && feedback_capable;
  control_transport_bridge_attempt_ = attempt; control_transport_bridge_owner_ = owner;
  control_transport_bridge_ui_epoch_ = ui_epoch; control_transport_bridge_seen_ms_ = now;
  if (input.contains("vehicle_result")) {
    static_cast<void>(consume_vehicle_control_result_locked(input.at("vehicle_result"), session, vehicle, driver, now, true));
    if (native_control_trace_) native_control_trace_->enqueue({
        {"stage", "dc_result_bridge_received"}, {"trace_session_id", session},
        {"seq", input.at("vehicle_result").at("command_seq")},
        {"result_seq", input.at("vehicle_result").at("result_seq")},
        {"received_at_utc_ms", clock_.now_ms()}, {"consumed_monotonic_ms", now},
        {"http_received_monotonic_ms", request && request->received_at_monotonic_ms ? Json(*request->received_at_monotonic_ms) : Json(nullptr)},
        {"before_handler_ms", request && request->received_at_monotonic_ms ? Json(std::max<std::int64_t>(0, handler_entered - *request->received_at_monotonic_ms)) : Json(nullptr)},
        {"scope_validation_ms", transport_lock_started - handler_entered},
        {"transport_mutex_wait_ms", transport_lock_acquired - transport_lock_started},
        {"scope_recheck_ms", now - transport_lock_acquired},
        {"result_processing_ms", monotonic_now_ms() - now}});
  }
  if (input.contains("vehicle_statuses")) {
    const auto& statuses = input.at("vehicle_statuses");
    if (!statuses.is_array() || statuses.size() > 4) throw std::invalid_argument("feedback status batch exceeds four kinds");
    const Json* raw_statuses = nullptr;
    if (input.contains("vehicle_statuses_raw")) {
      raw_statuses = &input.at("vehicle_statuses_raw");
      if (!raw_statuses->is_array() || raw_statuses->size() != statuses.size())
        throw std::invalid_argument("feedback raw status batch size mismatch");
    }
    std::vector<Json> ordered;
    ordered.reserve(statuses.size());
    for (std::size_t index = 0; index < statuses.size(); ++index) {
      if (raw_statuses && (*raw_statuses)[index].is_string()) {
        const auto& raw = (*raw_statuses)[index].get_ref<const std::string&>();
        if (raw.size() > 64 * 1024) throw std::invalid_argument("feedback status wire payload too large");
        Json parsed = Json::parse(raw, nullptr, false);
        // JavaScript JSON.parse/stringify coerces whole-number floats (0.0 -> 0),
        // breaking C++ dump() MAC verification unless exact wire tokens survive.
        if (!parsed.is_discarded() && parsed == statuses[index]) {
          ordered.push_back(std::move(parsed));
          continue;
        }
      }
      ordered.push_back(statuses[index]);
    }
    std::sort(ordered.begin(), ordered.end(), [](const Json& left, const Json& right) {
      return detail::ControlTransportStamp::uint(left.at("status"), "control_status_seq") <
          detail::ControlTransportStamp::uint(right.at("status"), "control_status_seq"); });
    for (const auto& status : ordered) consume_feedback_status_locked(status, session, vehicle, driver, detail::ControlPath::DataChannel);
  }
  const auto last_seen = required_uint64(input, "last_seen_seq");
  Json frame;
  // Native and vehicle enforce command expiry. The experimental courier also
  // has a conservative local publication allowance, independent of cloud
  // failure detection; it never extends the vehicle's timestamp limit.
  const auto age = now - control_transport_latest_dc_at_ms_;
  const auto allowance = detail::kNativeBridgePublicationMaxAgeMs;
  const auto current_input = native_control_intent_.sample(now);
  const auto valid_for_ms = detail::native_control_publication_valid_for_ms(
      control_transport_latest_dc_sample_, current_input, age, allowance, native_control_intent_.lease_ms());
  if (control_transport_dc_ready_ && dc_send_ready &&
      control_transport_sender_.owns_dc_publication(control_transport_latest_dc_) &&
      control_transport_latest_dc_.value("seq", std::uint64_t{0}) > last_seen &&
      control_transport_latest_dc_.value("bridge_owner", "") == owner &&
      control_transport_latest_dc_.value("bridge_ui_epoch", std::uint64_t{0}) == ui_epoch) {
    const auto& published = control_transport_latest_dc_sample_;
    if (valid_for_ms > 0) {
      frame = control_transport_latest_dc_;
      frame.erase("bridge_owner"); frame.erase("bridge_ui_epoch");
      unfetched_dc_trace_generation_ = 0;
    } else if (native_control_trace_ && unfetched_dc_trace_generation_ != 0 &&
        unfetched_dc_trace_generation_ == required_uint64(input, "source_control_session_generation") &&
        control_transport_sender_.attempt() == attempt && current_input.fresh && !current_input.requires_fresh_input &&
        !current_input.intent.estop && current_input.intent.intent_seq > published.intent.intent_seq) {
      // Replay only the old operator input on a copy. Every other gate, including
      // video revisions and both leases, must still pass at the time of this fetch.
      auto prior = current_input;
      prior.intent.intent_seq = published.intent.intent_seq;
      prior.intent.gear = published.intent.gear;
      prior.intent.steering = published.intent.steering;
      prior.intent.throttle = published.intent.throttle;
      prior.intent.brake = published.intent.brake;
      prior.intent.operator_input_held = published.intent.operator_input_held;
      if (detail::native_control_publication_valid_for_ms(
              published, prior, age, allowance, native_control_intent_.lease_ms()) > 0) {
        native_control_trace_->enqueue({{"stage", "dc_publication_retired_no_io"}, {"trace_session_id", session},
            {"session_generation", unfetched_dc_trace_generation_}, {"media_attempt", attempt}, {"ui_control_epoch", ui_epoch},
            {"seq", control_transport_latest_dc_.at("seq")}, {"intent_seq", published.intent.intent_seq},
            {"superseding_intent_seq", current_input.intent.intent_seq}, {"last_seen_seq", last_seen},
            {"publication_age_ms", age}, {"event_monotonic_ms", now}});
        unfetched_dc_trace_generation_ = 0;
      }
    }
  }
  Json statuses = Json::array();
  for (const auto& status : control_transport_pending_status_)
    if (!feedback_transport_enabled_ || feedback_transport_sender_.eligible_status(status)) statuses.push_back(status);
  control_transport_pending_status_ = Json::object();
  std::sort(statuses.begin(), statuses.end(), [](const Json& left, const Json& right) {
    return left.at("control_status_seq").get<std::uint64_t>() < right.at("control_status_seq").get<std::uint64_t>(); });
  // An estimate for the courier's next fetch only. The next command has
  // not been sampled yet and all validity checks still run on that fetch.
  const auto next_publication = frame.is_object()
      ? std::max<std::int64_t>(0, native_control_period_ms(config_) - age) : 0;
  return {{"protocol", detail::kControlTransportCapability}, {"enabled", capable && control_transport_cloud_capable_},
      {"transport", control_transport_sender_.status()}, {"feedback_transport", feedback_transport_sender_.status()}, {"statuses", std::move(statuses)}, {"frame_json", frame.is_object() ? Json(frame.dump()) : Json(nullptr)}, {"frame", std::move(frame)},
      {"valid_for_ms", valid_for_ms}, {"next_publication_in_ms", next_publication}};
}

bool DriverConsoleRuntime::drain_native_control_acknowledgements_locked(
    std::string_view session, std::string_view identity, std::string_view vehicle,
    Json& drained_acknowledgements) {
  // The caller owns control_signaling_websocket_mutex_ and verifies generation.
  bool requires_rearm = false;
  for (int drained = 0; drained < 16; ++drained) {
    const auto received =
        control_signaling_websocket_->receive_json(std::chrono::milliseconds(0));
    if (received.status == WebSocketReceiveStatus::Timeout) break;
    if (received.status == WebSocketReceiveStatus::Closed) {
      throw std::runtime_error("native control signaling websocket closed");
    }
    if (received.message.value("event", "") == "signaling_authority_lost") {
      std::lock_guard authority_lock(direct_authority_mutex_);
      if (direct_authority_.configured()) {
        if (direct_authority_.observe_authenticated_cloud_denial(received.message, control_signaling_websocket_authority_scope_))
          native_control_intent_.invalidate(true);
        continue;
      }
    }
    if (received.message.contains("error")) {
      { std::lock_guard authority_lock(direct_authority_mutex_);
        auto denial = received.message; denial["event"] = "signaling_authority_lost";
        if (direct_authority_.observe_authenticated_cloud_denial(denial, control_signaling_websocket_authority_scope_))
          native_control_intent_.invalidate(true);
      }
      throw std::invalid_argument(received.message.value(
          "error", "native control signaling message was rejected"));
    }
    if (received.message.value("event", "") == "vehicle_control_status") {
      consume_feedback_status_locked(received.message, session, vehicle, identity, detail::ControlPath::Wss);
      continue;
    }
    if (received.message.value("event", "") == "vehicle_control_result") {
      requires_rearm = consume_vehicle_control_result_locked(received.message, session, vehicle, identity, monotonic_now_ms()) || requires_rearm;
      continue;
    }
    if (received.message.value("event", "") != "signaling_ack" ||
        received.message.value("type", "") != "control_command") {
      throw std::runtime_error(
          "native control signaling acknowledgement is invalid");
    }
    const auto acknowledged_seq =
        received.message.value("seq", std::uint64_t{0});
    const auto acknowledgement_received_at_utc_ms = clock_.now_ms();
    const auto acknowledgement_received_monotonic_ms = monotonic_now_ms();
    const bool ack_advanced = control_signaling_ack_window_.acknowledge_through(
        acknowledged_seq, acknowledgement_received_monotonic_ms);
    std::optional<detail::VehicleResultLatencyWindow::Sample> vehicle_result_sample;
    if (received.message.contains("vehicle_control_feedback") && !feedback_transport_enabled_) {
      const auto& feedback = received.message.at("vehicle_control_feedback");
      const auto feedback_seq = required_uint64(feedback, "command_seq");
      const auto status_seq = required_uint64(feedback, "control_status_seq");
      if (feedback.value("session_id", "") != session ||
          feedback.value("vehicle_id", "") != vehicle || feedback.value("driver_id", "") != identity ||
          feedback_seq == 0 || feedback_seq > acknowledged_seq ||
          // UI intent sequences restart on page replacement. The session
          // command sequence above binds feedback to actual sent traffic.
          required_uint64(feedback, "intent_seq") == 0 ||
          !feedback.at("rearm_required").is_boolean() || !feedback.at("accepted").is_boolean())
        throw std::runtime_error("native vehicle control feedback scope is invalid");
      if (feedback_seq > native_control_last_feedback_command_seq_) {
        vehicle_result_sample = control_vehicle_result_latency_.note_result(
            feedback_seq, required_uint64(feedback, "intent_seq"),
            acknowledgement_received_monotonic_ms, feedback.at("accepted").get<bool>());
        native_control_last_feedback_command_seq_ = feedback_seq;
        if (feedback.at("accepted").get<bool>())
          native_control_vehicle_accepted_command_seq_.store(feedback_seq);
        if (feedback.at("rearm_required").get<bool>() && !feedback.at("accepted").get<bool>() && status_seq > 0) {
          native_control_intent_.invalidate(true);
          native_control_rearm_status_seq_.store(std::max(native_control_rearm_status_seq_.load(), status_seq));
          requires_rearm = true;
          if (native_control_trace_) native_control_trace_->enqueue(
              {{"stage", "vehicle_input_rearm_received"}, {"session_id", session}, {"vehicle_id", vehicle},
               {"command_seq", feedback_seq}, {"control_status_seq", status_seq}, {"intent_seq", feedback.at("intent_seq")}});
        }
      }
    }
    if (ack_advanced) {
      control_signaling_last_ack_seq_ = acknowledged_seq;
      int recovery_timeout_ms = 5000;
      {
        std::lock_guard lock(mutex_);
        recovery_timeout_ms = control_recovery_timeout_ms_;
      }
      const auto transition = control_signaling_ack_recovery_.note_ack_progress(
          acknowledgement_received_monotonic_ms, acknowledged_seq,
          control_signaling_ack_window_.last_ack_packet_age_ms(), recovery_timeout_ms);
      if (transition.entered) {
        control_signaling_recovery_gear_ = native_control_intent_.sample(
            acknowledgement_received_monotonic_ms).intent.gear;
      }
      if (transition.entered || transition.recovered) {
        native_control_intent_.invalidate(true);
        requires_rearm = true;
        if (native_control_trace_) native_control_trace_->enqueue({
            {"stage", transition.entered ? "ack_braking_wait_entered" : "ack_braking_wait_recovered"},
            {"trace_session_id", session}, {"last_ack_seq", acknowledged_seq},
            {"last_ack_packet_age_ms", control_signaling_ack_window_.last_ack_packet_age_ms()},
            {"ack_consecutive_anomalies", control_signaling_ack_recovery_.consecutive_anomalies()},
            {"event_monotonic_ms", acknowledgement_received_monotonic_ms},
            {"action", transition.entered ? "withdraw_motion_keep_socket_request_vehicle_braking"
                : "require_fresh_neutral_keep_session"}});
      }
    }
    native_control_last_ack_received_at_utc_ms_.store(
        acknowledgement_received_at_utc_ms,
        std::memory_order_relaxed);
    native_control_last_ack_received_monotonic_ms_.store(acknowledgement_received_monotonic_ms, std::memory_order_relaxed);
    const auto cloud_received_at_utc_ms = received.message.value(
        "cloud_received_at_utc_ms",
        std::int64_t{0});
    if (cloud_received_at_utc_ms > 0) {
      native_control_last_ack_cloud_received_at_utc_ms_.store(
          cloud_received_at_utc_ms,
          std::memory_order_relaxed);
    }
    if (native_control_trace_) {
      drained_acknowledgements.push_back({
          {"vehicle_feedback_present", received.message.contains("vehicle_control_feedback")},
          {"vehicle_feedback_command_seq", received.message.value("vehicle_control_feedback", Json::object()).value("command_seq", std::uint64_t{0})},
          {"vehicle_feedback_rearm_required", received.message.value("vehicle_control_feedback", Json::object()).value("rearm_required", false)},
          {"vehicle_result_round_trip_ms", vehicle_result_sample ? Json(vehicle_result_sample->round_trip_ms) : Json(nullptr)},
          {"vehicle_result_latency_correlated", vehicle_result_sample.has_value()},
          {"seq", acknowledged_seq},
          {"ack_advanced", ack_advanced},
          {"ack_consecutive_anomalies", control_signaling_ack_recovery_.consecutive_anomalies()},
          {"ack_packet_age_ms", ack_advanced ? Json(control_signaling_ack_window_.last_ack_packet_age_ms()) : Json(nullptr)},
          {"ack_received_at_utc_ms", acknowledgement_received_at_utc_ms},
          {"ack_received_monotonic_ms", acknowledgement_received_monotonic_ms},
          {"cloud_received_at_utc_ms", cloud_received_at_utc_ms},
          {"cloud_queued_at_utc_ms", received.message.value(
                                            "cloud_queued_at_utc_ms",
                                            std::int64_t{0})},
          {"cloud_ingress_processing_ms", received.message.value(
                                               "cloud_ingress_processing_ms",
                                               std::int64_t{0})},
          {"delivery_cursor", received.message.value(
                                  "delivery_cursor",
                                  std::uint64_t{0})},
      });
    }
    if (ack_advanced) {
      control_signaling_next_connect_monotonic_ms_ = 0;
      control_signaling_reconnect_delay_ms_ = 100;
    }
  }
  return requires_rearm;
}

bool DriverConsoleRuntime::direct_control_continuation_available_locked() {
  if (!config_.enable_experimental_direct_authority || control_transport_sender_.path() != detail::ControlPath::DataChannel ||
      control_transport_sender_.holding_motion() || !control_transport_dc_ready_ || control_dc_ack_recovery_.waiting() ||
      !control_dc_ack_recovery_.latest_sample_healthy()) return false;
  const auto now = monotonic_now_ms();
  const auto sample = native_control_intent_.sample(now);
  if (!sample.active || !sample.fresh || sample.requires_fresh_input || !sample.intent.critical_video_ready ||
      !sample.intent.critical_video_sample_healthy ||
      control_transport_bridge_owner_ != sample.owner_ui_instance_id || control_transport_bridge_ui_epoch_ != sample.ui_control_epoch ||
      control_transport_bridge_seen_ms_ > now || now - control_transport_bridge_seen_ms_ >= native_control_intent_.lease_ms() ||
      control_dc_last_ack_seq_ == 0 || control_dc_ack_window_.stall_age_ms(now) >= detail::NativeControlAckRecovery::kStallMs) return false;
  std::lock_guard authority_lock(direct_authority_mutex_);
  return direct_authority_.valid(now);
}

bool DriverConsoleRuntime::poll_native_control_acknowledgements() {
  std::string session, identity, vehicle;
  std::uint64_t generation = 0, sequence = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_id_.empty()) return false;
    session = session_id_; identity = driver_id(); vehicle = vehicle_id_;
    generation = control_session_generation_; sequence = control_sequence_;
  }
  const auto started = monotonic_now_ms();
  try {
    Json acknowledgements = Json::array();
    {
      std::unique_lock websocket_lock(control_signaling_websocket_mutex_, std::try_to_lock);
      if (!websocket_lock.owns_lock() || !control_signaling_websocket_ ||
          !control_signaling_websocket_->connected() || control_signaling_websocket_session_id_ != session) return false;
      {
        std::lock_guard lock(mutex_);
        if (session_id_ != session || control_session_generation_ != generation) return false;
      }
      if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::AckDrain);
      static_cast<void>(drain_native_control_acknowledgements_locked(session, identity, vehicle, acknowledgements));
      if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Idle);
    }
    if (native_control_trace_ && !acknowledgements.empty()) native_control_trace_->enqueue({
        {"stage", "acknowledgements_polled"}, {"trace_session_id", session}, {"seq", sequence},
        {"session_generation", generation}, {"poll_started_monotonic_ms", started},
        {"timestamp_scope", "native_websocket_ack_drain"},
        {"poll_processing_ms", monotonic_now_ms() - started}, {"acknowledgements", std::move(acknowledgements)}});
    return true;
  } catch (const std::exception& error) {
    {
      std::lock_guard lock(control_signaling_websocket_mutex_);
      if (dynamic_cast<const std::invalid_argument*>(&error) == nullptr && direct_control_continuation_available_locked()) {
        if (control_signaling_websocket_) control_signaling_websocket_->close();
        control_signaling_websocket_.reset(); control_signaling_websocket_session_id_.clear(); return false;
      }
    }
    if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Failure);
    if (native_control_trace_) {
      Json failure = {{"stage", "ack_poll_failed"}, {"trace_session_id", session},
          {"session_generation", generation}, {"seq", sequence}, {"error", error.what()},
          {"poll_processing_ms", monotonic_now_ms() - started}};
      try {
        std::unique_lock websocket_lock(control_signaling_websocket_mutex_, std::try_to_lock);
        if (websocket_lock.owns_lock() && control_signaling_websocket_)
          failure["failure_transport"] = control_signaling_websocket_->transport_diagnostics();
      } catch (const std::exception&) { failure["transport_sample_failed"] = true; }
      native_control_trace_->enqueue(std::move(failure));
    }
    note_native_control_failure(error.what(), session, generation);
  }
  return false;
}

bool DriverConsoleRuntime::send_native_control_sample(std::stop_token stop) {
  native_control_retired_no_io_.store(false, std::memory_order_relaxed);
  if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Sample);
  struct FinishPhase {
    std::shared_ptr<ControlConnectionObservation> state;
    ~FinishPhase() { if (state) state->begin(ControlObservationPhase::Idle); }
  } finish_phase{native_control_observation_state_};
  const auto sample_started_monotonic_ms = monotonic_now_ms();
  const auto sample_started_at_utc_ms = clock_.now_ms();
  const auto scheduled_at_monotonic_ms =
      native_control_scheduled_at_monotonic_ms_.load(std::memory_order_relaxed);
  NativeControlIntentSample sample;
  bool wire_intent_fresh = false;
  std::string session;
  std::string identity;
  std::string control_token;
  std::string driver_token;
  std::string vehicle;
  std::int64_t control_token_expires_at_ms = 0;
  std::uint64_t sequence = 0;
  std::uint64_t generation = 0;
  int recovery_timeout_ms = 5000;
  Json trace_record;
  std::int64_t socket_lock_acquired_ms = 0, socket_lock_released_ms = 0;
  bool vehicle_transport_capable = false, vehicle_stop_capable = false;
  int ack_tolerance_ms = 0;
  std::string current_media_attempt, transport_signing_key;
  {
    std::lock_guard update_lock(native_control_update_mutex_);
    sample = native_control_intent_.sample(monotonic_now_ms());
    if (!sample.active) return false;
    // A vehicle-requested motion interlock can retain live braking. It never
    // marks expired input or a nonzero motion request as fresh.
    wire_intent_fresh = sample.fresh && (!sample.requires_fresh_input ||
        (sample.intent.throttle <= 1e-9 && std::abs(sample.intent.steering) <= 1e-9 &&
         sample.intent.brake > 0.0));
    {
      std::lock_guard lock(mutex_);
      if (session_id_.empty() || driver_token_.empty() || control_token_.empty()) {
        return false;
      }
      session = session_id_;
      identity = driver_id();
      control_token = control_token_;
      driver_token = driver_token_;
      vehicle = vehicle_id_;
      control_token_expires_at_ms = control_token_expires_at_ms_;
      generation = control_session_generation_;
      recovery_timeout_ms = control_recovery_timeout_ms_;
      sequence = ++control_sequence_;
      vehicle_transport_capable = control_transport_vehicle_capable_ && control_transport_mac_key_.size() >= 32;
      transport_signing_key = control_transport_mac_key_;
      vehicle_stop_capable = emergency_stop_vehicle_capable_;
      ack_tolerance_ms = driver_ack_tolerance_ms_;
      current_media_attempt = media_scope_id_;
    }
  }

  try {
    if (native_control_trace_) {
      trace_record = {
          {"stage", "send_started"},
          {"trace_session_id", session},
          {"vehicle_id", vehicle},
          {"driver_id", identity},
          {"session_generation", generation},
          {"seq", sequence},
          {"intent_seq", sample.intent.intent_seq},
          {"intent_fresh", wire_intent_fresh},
          {"intent_requires_fresh_input", sample.requires_fresh_input},
          {"operator_input_held", sample.intent.operator_input_held},
          {"intent_age_ms", sample.age_ms},
          {"intent_lease_ms", native_control_intent_.lease_ms()},
          {"effective_gear", sample.intent.gear},
          {"scheduled_at_monotonic_ms", scheduled_at_monotonic_ms},
          {"sample_started_at_utc_ms", sample_started_at_utc_ms},
          {"sample_started_monotonic_ms", sample_started_monotonic_ms},
          {"sender_wakeup_lag_ms",
           scheduled_at_monotonic_ms > 0
               ? std::max<std::int64_t>(
                     0,
                     sample_started_monotonic_ms - scheduled_at_monotonic_ms)
               : 0},
      };
    }
    if (clock_.now_ms() >= control_token_expires_at_ms) {
      throw std::runtime_error("control authority lease expired");
    }

    ControlCommand command;
    command.vehicle_id = vehicle;
    command.driver_id = identity;
    command.session_id = session;
    command.seq = sequence;
    command.sent_at_utc_ms = clock_.now_ms();
    command.gear = sample.intent.gear;
    command.steering = sample.intent.steering;
    command.throttle = sample.intent.throttle;
    command.brake = sample.intent.brake;
    command.estop = sample.intent.estop;
    command.mock_control_diagnostic = config_.mock_control_diagnostic;
    command.critical_video_ready = sample.intent.critical_video_ready;
    command.critical_video_transient = !command.critical_video_ready && sample.intent.critical_video_transient;
    command.control_time_sync_ready = true;
    command.recovery_sample_healthy =
        sample.refresh_sample_healthy && (config_.mock_control_diagnostic || sample.intent.critical_video_sample_healthy);
    command.operator_input_ready = sample.fresh;
    command.operator_active = wire_intent_fresh &&
        !sample.intent.estop && !sample.intent.is_neutral();
    command.control_token = control_token;
    if (native_control_trace_) {
      trace_record["control_time_sync_ready"] = command.control_time_sync_ready;
      trace_record["operator_input_ready"] = command.operator_input_ready;
      trace_record["mock_control_diagnostic"] = config_.mock_control_diagnostic;
      trace_record["critical_video_ready"] = command.critical_video_ready;
      trace_record["critical_video_transient"] = command.critical_video_transient;
      trace_record["effective_throttle"] = command.throttle;
      trace_record["effective_steering"] = command.steering;
    }
    if (command.estop && config_.enable_experimental_direct_authority && vehicle_stop_capable) {
      command.throttle = command.steering = 0.0; command.brake = 1.0; command.operator_active = false;
    }
    command.validate();
    auto payload = command.to_json();
    payload["intent_seq"] = sample.intent.intent_seq;
    payload["intent_fresh"] = wire_intent_fresh;
    payload["intent_requires_fresh_input"] = sample.requires_fresh_input;
    auto envelope = ProtocolMetadata{
                        command.protocol_version,
                        command.vehicle_id,
                        command.driver_id,
                        command.session_id,
                        command.seq,
                        command.sent_at_utc_ms}
                        .to_json();
    envelope["sender"] = identity;
    envelope["recipient"] = vehicle;
    envelope["type"] = "control_command";
    envelope["payload"] = payload;
    Json emergency_payload;
    if (command.estop && config_.enable_experimental_direct_authority && vehicle_stop_capable) {
      std::lock_guard update_lock(native_control_update_mutex_);
      emergency_payload = publish_native_emergency_locked(sample, payload, generation);
      if (emergency_payload.is_object()) envelope["payload"] = emergency_payload;
    }

    const auto connect_started_at_utc_ms = clock_.now_ms();
    const auto connect_started_monotonic_ms = monotonic_now_ms();
    if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Connect, sequence);
    bool direct_continuation = false;
    { std::lock_guard lock(control_signaling_websocket_mutex_);
      direct_continuation = !command.estop && direct_control_continuation_available_locked() && command.recovery_sample_healthy; }
    if (!direct_continuation && !connect_control_signaling_websocket(
            session,
            driver_token,
            generation, command.estop)) {
      if (native_control_trace_) {
        trace_record["stage"] = "send_skipped";
        trace_record["reason"] = "session_changed_or_reconnect_backoff";
        trace_record["command_sent_at_utc_ms"] = command.sent_at_utc_ms;
        trace_record["connect_started_at_utc_ms"] = connect_started_at_utc_ms;
        trace_record["connect_started_monotonic_ms"] = connect_started_monotonic_ms;
        trace_record["trace_completed_at_utc_ms"] = clock_.now_ms();
        trace_record["trace_completed_monotonic_ms"] = monotonic_now_ms();
        native_control_trace_->enqueue(std::move(trace_record));
      }
      return false;
    }
    const auto connect_completed_at_utc_ms = clock_.now_ms();
    const auto connect_completed_monotonic_ms = monotonic_now_ms();
    if (native_control_trace_) {
      trace_record["command_sent_at_utc_ms"] = command.sent_at_utc_ms;
      trace_record["connect_started_at_utc_ms"] = connect_started_at_utc_ms;
      trace_record["connect_started_monotonic_ms"] = connect_started_monotonic_ms;
      trace_record["connect_completed_at_utc_ms"] = connect_completed_at_utc_ms;
      trace_record["connect_completed_monotonic_ms"] = connect_completed_monotonic_ms;
      trace_record["connect_processing_ms"] = std::max<std::int64_t>(
          0,
          connect_completed_monotonic_ms - connect_started_monotonic_ms);
    }
    Json drained_acknowledgements = Json::array();
    std::int64_t acknowledgement_drain_started_monotonic_ms = 0;
    std::int64_t acknowledgement_drain_completed_monotonic_ms = 0;
    std::int64_t send_started_at_utc_ms = 0;
    std::int64_t send_started_monotonic_ms = 0;
    std::int64_t send_completed_at_utc_ms = 0;
    std::int64_t send_completed_monotonic_ms = 0;
    std::int64_t unacknowledged_age_ms = 0;
    std::int64_t ack_stall_age_ms = 0;
    std::uint64_t last_ack_seq = 0;
    {
      std::lock_guard websocket_lock(control_signaling_websocket_mutex_);
      socket_lock_acquired_ms = monotonic_now_ms();
      struct RecordUnlock {
        std::int64_t& value;
        ~RecordUnlock() { value = monotonic_now_ms(); }
      } record_unlock{socket_lock_released_ms};
      if (native_control_trace_) trace_record["socket_lock_acquired_monotonic_ms"] = socket_lock_acquired_ms;
      // The vehicle's declared control tolerance applies to both carriers: RTT-only anomalies
      // and ACK stalls escalate only after it, and 0 keeps the existing rules. Set it before
      // any ACK of this cycle is consumed, including the drain below and the DC observation.
      control_signaling_ack_recovery_.set_tolerance_ms(ack_tolerance_ms);
      control_dc_ack_recovery_.set_tolerance_ms(ack_tolerance_ms);
      control_transport_sender_.set_tolerance_ms(ack_tolerance_ms);
      {
        std::lock_guard lock(mutex_);
        if (session_id_ != session || control_token_ != control_token ||
            control_session_generation_ != generation) {
          return false;
        }
      }
      if (!direct_continuation && (!control_signaling_websocket_ ||
          !control_signaling_websocket_->connected() ||
          control_signaling_websocket_session_id_ != session)) {
        throw std::runtime_error(
            "native control signaling websocket is not connected");
      }
      // Drain acknowledgements from earlier packets without making the 20 Hz
      // schedule depend on a cloud round trip. A delayed ACK pipeline is live
      // while its cumulative sequence advances; packet age remains diagnostic.
      acknowledgement_drain_started_monotonic_ms = monotonic_now_ms();
      if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::AckDrain);
      bool requires_rearm = false;
      if (control_signaling_websocket_ && control_signaling_websocket_->connected()) {
        try { requires_rearm = drain_native_control_acknowledgements_locked(session, identity, vehicle, drained_acknowledgements); }
        catch (const std::runtime_error&) {
          if (!direct_continuation) throw;
          control_signaling_websocket_->close(); control_signaling_websocket_.reset(); control_signaling_websocket_session_id_.clear();
        }
      }
      if (requires_rearm) {
        // This cycle's payload was built before draining ACKs. Neutralize
        // it too; retain gear and an already latched ESTOP. A zero
        // response may be fresh only while the original UI lease is live.
        if (!command.estop) {
          command.steering = command.throttle = 0.0;
          command.operator_active = sample.fresh && command.brake > 0.0;
          payload["steering"] = 0.0;
          payload["throttle"] = 0.0;
          payload["operator_active"] = command.operator_active;
          payload["intent_fresh"] = sample.fresh;
          payload["intent_requires_fresh_input"] = true;
          envelope["payload"] = payload;
          if (native_control_trace_) {
            trace_record["steering"] = 0.0;
            trace_record["throttle"] = 0.0;
            trace_record["operator_active"] = command.operator_active;
            trace_record["intent_fresh"] = sample.fresh;
            trace_record["intent_requires_fresh_input"] = true;
            trace_record["native_rearm_neutralized"] = true;
          }
        }
      }
      acknowledgement_drain_completed_monotonic_ms = monotonic_now_ms();
      if (native_control_trace_) {
        trace_record["acknowledgement_drain_started_monotonic_ms"] =
            acknowledgement_drain_started_monotonic_ms;
        trace_record["acknowledgement_drain_completed_monotonic_ms"] =
            acknowledgement_drain_completed_monotonic_ms;
        trace_record["acknowledgement_drain_ms"] = std::max<std::int64_t>(
            0,
            acknowledgement_drain_completed_monotonic_ms -
                acknowledgement_drain_started_monotonic_ms);
        trace_record["acknowledgements"] = drained_acknowledgements;
      }
      const auto monotonic_ms = monotonic_now_ms();
      const auto previous_transport_revision = control_transport_sender_.revision();
      const bool dc_ready = vehicle_transport_capable && control_transport_cloud_capable_ &&
          control_transport_dc_ready_ && control_transport_bridge_attempt_ == current_media_attempt &&
          control_transport_bridge_owner_ == sample.owner_ui_instance_id &&
          control_transport_bridge_ui_epoch_ == sample.ui_control_epoch &&
          monotonic_ms >= control_transport_bridge_seen_ms_ &&
          monotonic_ms - control_transport_bridge_seen_ms_ < native_control_intent_.lease_ms();
      // Bootstrap a fenced cloud route even if ICE/DC never opens. Neutral
      // selection is admitted before common profile/VCU readiness checks.
      if (vehicle_transport_capable && control_transport_cloud_capable_ && !control_transport_sender_.negotiated())
        select_control_wss_locked(monotonic_ms, recovery_timeout_ms);
      if (!direct_continuation && control_signaling_ack_recovery_.waiting() &&
          control_transport_sender_.path() == detail::ControlPath::DataChannel)
        select_control_wss_locked(monotonic_ms, recovery_timeout_ms);
      std::string dc_not_ready_detail;
      if (!dc_ready) {
        if (!vehicle_transport_capable) dc_not_ready_detail = "veh_incapable";
        else if (!control_transport_cloud_capable_) dc_not_ready_detail = "cloud_incapable";
        else if (!control_transport_dc_ready_) dc_not_ready_detail = "bridge_dc_false";
        else if (control_transport_bridge_attempt_ != current_media_attempt) dc_not_ready_detail = "attempt_mismatch";
        else if (control_transport_bridge_owner_ != sample.owner_ui_instance_id) dc_not_ready_detail = "owner_mismatch";
        else if (control_transport_bridge_ui_epoch_ != sample.ui_control_epoch) dc_not_ready_detail = "ui_epoch_mismatch";
        else dc_not_ready_detail = "bridge_lease_expired";
      }
      if (control_transport_sender_.observe(dc_ready, current_media_attempt, monotonic_ms, recovery_timeout_ms, dc_not_ready_detail))
        retire_control_dc_locked();
      control_transport_sender_.observe_wss_upgrade_idle(sample,
          dc_ready && !control_signaling_ack_recovery_.waiting() &&
              command.recovery_sample_healthy,
          monotonic_ms);
      control_transport_sender_.observe_mock_idle_reprobe(
          detail::mock_idle_reprobe_eligible(config_.mock_idle_direct_reprobe, dc_ready,
              control_signaling_ack_recovery_.waiting(), sample, true),
          sample.ui_control_epoch, monotonic_ms);
      if (dc_ready && !control_signaling_ack_recovery_.waiting() &&
          control_transport_sender_.consider_dc(current_media_attempt, monotonic_ms, recovery_timeout_ms)) {
        control_dc_ack_window_.reset();
        control_dc_ack_recovery_.reset();
        control_dc_ack_recovery_.set_tolerance_ms(ack_tolerance_ms);
        control_dc_last_ack_seq_ = 0;
      }
      if (control_transport_sender_.path() == detail::ControlPath::DataChannel) {
        const auto dc_transition = control_dc_ack_recovery_.observe(monotonic_ms, control_dc_ack_window_.pending_count(),
            control_dc_ack_window_.stall_age_ms(monotonic_ms), control_dc_last_ack_seq_,
            control_dc_ack_window_.last_ack_packet_age_ms(), recovery_timeout_ms);
        if (dc_transition.entered || control_dc_ack_recovery_.waiting())
          select_control_wss_locked(monotonic_ms, recovery_timeout_ms);
      }
      if (control_transport_sender_.revision() != previous_transport_revision) native_control_intent_.invalidate(true);
      ack_stall_age_ms = control_signaling_ack_window_.stall_age_ms(monotonic_ms);
      unacknowledged_age_ms =
          control_signaling_ack_window_.oldest_age_ms(monotonic_ms);
      const auto recovery_transition = direct_continuation ? detail::NativeControlAckRecovery::Transition{} : control_signaling_ack_recovery_.observe(
          monotonic_ms, control_signaling_ack_window_.pending_count(), ack_stall_age_ms,
          control_signaling_last_ack_seq_, control_signaling_ack_window_.last_ack_packet_age_ms(), recovery_timeout_ms);
      const bool rtt_anomaly = control_signaling_ack_recovery_.rtt_anomaly_since().has_value();
      if (rtt_anomaly != ack_rtt_anomaly_traced_) {
        ack_rtt_anomaly_traced_ = rtt_anomaly;
        if (native_control_trace_) native_control_trace_->enqueue({
            {"stage", rtt_anomaly ? "ack_rtt_anomaly_started" : "ack_rtt_anomaly_ended"},
            {"trace_session_id", session}, {"seq", sequence}, {"event_monotonic_ms", monotonic_ms},
            {"tolerance_ms", ack_tolerance_ms}});
      }
      if (recovery_transition.entered) {
        control_signaling_recovery_gear_ = command.gear;
        if (control_transport_sender_.path() == detail::ControlPath::DataChannel)
          select_control_wss_locked(monotonic_ms, recovery_timeout_ms);
      }
      if (recovery_transition.entered || recovery_transition.recovered) {
        // Invalidate at both boundaries: neutral refreshes during the wait
        // cannot arm motion before ACK recovery has actually been confirmed.
        native_control_intent_.invalidate(true);
        if (native_control_trace_) native_control_trace_->enqueue({
            {"stage", recovery_transition.entered ? "ack_braking_wait_entered" : "ack_braking_wait_recovered"},
            {"trace_session_id", session}, {"seq", sequence}, {"intent_seq", sample.intent.intent_seq},
            {"event_monotonic_ms", monotonic_ms}, {"ack_stall_age_ms", ack_stall_age_ms},
            {"last_ack_seq", control_signaling_last_ack_seq_},
            {"last_ack_packet_age_ms", control_signaling_ack_window_.last_ack_packet_age_ms()},
            {"recovery_deadline_monotonic_ms", control_signaling_ack_recovery_.deadline()},
            {"action", recovery_transition.entered ? "withdraw_motion_keep_socket_request_vehicle_braking"
                : "require_fresh_neutral_keep_session"}});
      }
      command.control_link_ready = (direct_continuation || !control_signaling_ack_recovery_.waiting()) && !control_transport_sender_.selecting();
      if (!command.estop && control_transport_sender_.selecting()) command.operator_input_ready = false;
      if (!command.estop && !direct_continuation && (control_signaling_ack_recovery_.waiting() || recovery_transition.recovered)) {
        command.throttle = command.steering = 0.0;
        command.gear = control_signaling_recovery_gear_;
        command.operator_active = sample.fresh && command.brake > 0.0;
        // V7 compatibility: old relays may strip the new cause field, but
        // input-not-ready still requests the same independent safety brake.
        if (control_signaling_ack_recovery_.waiting()) command.operator_input_ready = false;
        payload["intent_fresh"] = sample.fresh;
        payload["intent_requires_fresh_input"] = true;
      }
      const auto recovery_gear = control_transport_sender_.recovery_gear();
      if (!command.estop && (control_transport_sender_.holding_motion() ||
          control_transport_sender_.revision() != previous_transport_revision || recovery_gear)) {
        // A transport boundary withdraws movement and preserves the last
        // vehicle-confirmed gear until a fresh neutral command is accepted.
        command.throttle = command.steering = 0.0;
        if (recovery_gear) command.gear = *recovery_gear;
        command.operator_active = sample.fresh && command.brake > 0.0;
        payload["intent_fresh"] = sample.fresh;
        payload["intent_requires_fresh_input"] = true;
      }
      payload.update(command.to_json());
      envelope["payload"] = payload;
      if (native_control_trace_) {
        trace_record["ack_braking_wait"] = control_signaling_ack_recovery_.waiting();
        trace_record["ack_recovery_deadline_monotonic_ms"] = control_signaling_ack_recovery_.deadline();
        trace_record["last_ack_packet_age_ms"] = control_signaling_ack_window_.last_ack_packet_age_ms();
        trace_record["control_link_ready"] = command.control_link_ready;
        trace_record["operator_input_ready"] = command.operator_input_ready;
        trace_record["effective_gear"] = command.gear;
        trace_record["effective_throttle"] = command.throttle;
        trace_record["effective_steering"] = command.steering;
        trace_record["intent_fresh"] = payload.at("intent_fresh");
        trace_record["intent_requires_fresh_input"] = payload.at("intent_requires_fresh_input");
        trace_record["last_ack_seq"] = control_signaling_last_ack_seq_;
        trace_record["oldest_unacknowledged_seq"] =
            control_signaling_ack_window_.oldest_sequence();
        trace_record["unacknowledged_count"] =
            control_signaling_ack_window_.pending_count();
        trace_record["unacknowledged_age_ms"] = unacknowledged_age_ms;
        trace_record["ack_stall_age_ms"] = ack_stall_age_ms;
        trace_record["unacknowledged_limit"] =
            detail::NativeControlAcknowledgementWindow::kMaxPendingPackets;
        try {
          auto transport = control_signaling_websocket_ ? control_signaling_websocket_->transport_diagnostics(
              std::chrono::milliseconds(recovery_transition.entered ? 0 : 1000)) : Json(nullptr);
          if (!transport.is_null()) trace_record["transport"] = std::move(transport);
        } catch (const std::exception&) {
          trace_record["transport_sample_failed"] = true;
        }
      }
      if (!command.estop && recovery_transition.reconnect_due)
        throw std::runtime_error("native control ACK recovery deadline exceeded");
      if (control_signaling_ack_window_.pending_count() > 0) {
        if (!command.estop && control_signaling_ack_window_.pending_count() >=
            detail::NativeControlAcknowledgementWindow::kMaxPendingPackets) {
          throw std::runtime_error(
              "native control acknowledgement backlog exceeded 128 packets");
        }
      }
      command.recovery_sample_healthy = command.recovery_sample_healthy &&
          (direct_continuation || control_signaling_ack_recovery_.latest_sample_healthy()) &&
          (control_transport_sender_.path() != detail::ControlPath::DataChannel || control_dc_ack_recovery_.latest_sample_healthy());
      const auto revisions = control_source_revision_fence_.observe({
          {"input", sample.refresh_bad_sample_revision, sample.refresh_brake_revision},
          {"video:" + sample.owner_ui_instance_id, config_.mock_control_diagnostic ? 0 : sample.intent.critical_video_bad_sample_revision,
              config_.mock_control_diagnostic ? 0 : sample.intent.critical_video_brake_revision},
          {"ack", control_signaling_ack_recovery_.bad_sample_revision(),
              control_signaling_ack_recovery_.brake_sample_revision()},
          {"dc_ack", control_dc_ack_recovery_.bad_sample_revision(), control_dc_ack_recovery_.brake_sample_revision()}});
      if (revisions.bad) ++recovery_bad_sample_revision_;
      if (revisions.brake) ++recovery_brake_revision_;
      command.recovery_bad_sample_revision = recovery_bad_sample_revision_;
      command.recovery_brake_revision = recovery_brake_revision_;
      envelope["payload"]["recovery_sample_healthy"] = command.recovery_sample_healthy;
      envelope["payload"]["recovery_bad_sample_revision"] = command.recovery_bad_sample_revision;
      envelope["payload"]["recovery_brake_revision"] = command.recovery_brake_revision;
      last_ack_seq = control_signaling_last_ack_seq_;
      send_started_at_utc_ms = clock_.now_ms();
      send_started_monotonic_ms = monotonic_now_ms();
      if (native_control_trace_) {
        trace_record["send_started_at_utc_ms"] = send_started_at_utc_ms;
        trace_record["send_started_monotonic_ms"] = send_started_monotonic_ms;
        trace_record["send_timeout_ms"] = 20;
      }
      if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Send);
      if (config_.enable_experimental_direct_authority) {
        std::lock_guard authority_lock(direct_authority_mutex_);
        if (direct_authority_.observe_expiry(send_started_monotonic_ms)) native_control_intent_.invalidate(true);
        envelope["payload"]["direct_authority"] = direct_authority_.reference();
        if (!command.estop && !direct_authority_.valid(send_started_monotonic_ms)) {
          envelope["payload"]["throttle"] = envelope["payload"]["steering"] = 0.0;
          envelope["payload"]["operator_input_ready"] = false; envelope["payload"]["control_link_ready"] = false;
        }
      }
      if (!command.estop) control_transport_sender_.decorate(envelope["payload"]);
      if (!command.estop && feedback_transport_enabled_) {
        Json authority;
        { std::lock_guard lock(direct_authority_mutex_); authority = direct_authority_.reference(); }
        feedback_transport_sender_.observe(dc_ready, feedback_transport_dc_is_p2p_, current_media_attempt, authority,
            control_transport_sender_.path(), control_transport_sender_.status().at("epoch").get<std::uint64_t>(),
            send_started_monotonic_ms, recovery_timeout_ms);
        feedback_transport_sender_.decorate(envelope["payload"]);
      }
      if (envelope.at("payload").contains("control_transport") || envelope.at("payload").contains("feedback_request"))
        envelope["payload"]["native_mac"] = detail::transport_message_mac(envelope.at("payload"), transport_signing_key, false);
      if (emergency_payload.is_object()) envelope["payload"] = emergency_payload; // Exact same signed bytes on both carriers.
      // ACK processing and transport preparation can outlive an input lease.
      // A release, re-arm or newer input must retire this unsent snapshot too.
      const auto dispatch_checked_ms = monotonic_now_ms();
      const auto dispatch_sample = native_control_intent_.sample(dispatch_checked_ms);
      const auto dispatch_rejection = detail::native_control_dispatch_rejection(
          sample, dispatch_sample, dispatch_checked_ms - sample_started_monotonic_ms,
          native_control_intent_.lease_ms());
      if (!dispatch_rejection.empty()) {
        if (dispatch_rejection == "prepared_input_retired_no_io") {
          native_control_retired_no_io_.store(true, std::memory_order_relaxed);
        }
        if (native_control_trace_) {
          trace_record["stage"] = "send_skipped";
          trace_record["reason"] = dispatch_rejection;
          trace_record["dispatch_check_monotonic_ms"] = dispatch_checked_ms;
          trace_record["dispatch_intent_seq"] = dispatch_sample.intent.intent_seq;
          trace_record["dispatch_intent_age_ms"] = dispatch_sample.age_ms;
          trace_record["dispatch_intent_fresh"] = dispatch_sample.fresh;
          trace_record["dispatch_requires_fresh_input"] = dispatch_sample.requires_fresh_input;
          trace_record["trace_completed_at_utc_ms"] = clock_.now_ms();
          trace_record["trace_completed_monotonic_ms"] = dispatch_checked_ms;
          native_control_trace_->enqueue(std::move(trace_record));
        }
        return false;
      }
      const auto actual_path = command.estop ? detail::ControlPath::Wss : control_transport_sender_.path();
      if (actual_path == detail::ControlPath::DataChannel) {
        // One latest slot: a blocked page cannot accumulate or retimestamp
        // commands. The scoped local endpoint and vehicle both expire them.
        control_transport_latest_dc_ = envelope.at("payload");
        control_transport_latest_dc_sample_ = dispatch_sample;
        control_transport_latest_dc_["bridge_owner"] = sample.owner_ui_instance_id;
        control_transport_latest_dc_["bridge_ui_epoch"] = sample.ui_control_epoch;
        control_transport_latest_dc_at_ms_ = send_started_monotonic_ms;
        if (native_control_trace_) unfetched_dc_trace_generation_ = generation;
        control_dc_ack_window_.note_sent(sequence, send_started_monotonic_ms);
        courier_wakeup_->notify();
      } else {
        if (!control_signaling_websocket_ || !control_signaling_websocket_->connected())
          throw std::runtime_error("WSS fallback unavailable after direct path boundary");
        try {
          control_signaling_websocket_->send_json(envelope, std::chrono::milliseconds(20), stop);
        } catch (const WebSocketSendNotStarted& error) {
          // Nothing entered the stream: do not manufacture a link failure or
          // ACK progress. The next cycle samples current intent; the existing
          // input, ACK and vehicle command-gap watchdogs keep their deadlines.
          ++native_control_send_failures_;
          { std::lock_guard lock(native_control_status_mutex_); native_control_last_error_ = error.what(); }
          if (native_control_trace_) {
            trace_record["stage"] = "send_skipped";
            trace_record["reason"] = "preparation_deadline_expired_no_io";
            trace_record["send_io"] = control_signaling_websocket_->last_send_diagnostics();
            trace_record["trace_completed_at_utc_ms"] = clock_.now_ms();
            trace_record["trace_completed_monotonic_ms"] = monotonic_now_ms();
            native_control_trace_->enqueue(std::move(trace_record));
          }
          return false;
        }
        if (native_control_trace_) trace_record["send_io"] = control_signaling_websocket_->last_send_diagnostics();
      }
      send_completed_at_utc_ms = clock_.now_ms();
      send_completed_monotonic_ms = monotonic_now_ms();
      if (!emergency_payload.is_object()) {
        control_transport_sender_.note_sent(envelope.at("payload"), actual_path, send_started_monotonic_ms);
        if (feedback_transport_enabled_) feedback_transport_sender_.sent(envelope.at("payload"), actual_path, send_started_monotonic_ms);
        control_vehicle_result_latency_.note_sent(sequence, sample.intent.intent_seq, send_started_monotonic_ms, actual_path == detail::ControlPath::DataChannel);
      } // Dual stop timing uses its earliest publication and actual car-reported receive carrier, never a fabricated WSS RTT.
      if (actual_path == detail::ControlPath::Wss)
        control_signaling_ack_window_.note_sent(sequence, send_completed_monotonic_ms, command.estop);
      if (native_control_trace_) {
        trace_record["dispatch_path"] = detail::control_path_name(actual_path);
        trace_record["dispatch_kind"] = actual_path == detail::ControlPath::Wss ? "socket_write" : "latest_bridge_publication";
        trace_record["control_transport"] = envelope.at("payload").value("control_transport", Json(nullptr));
      }
    }

    const auto sent_at_ms = clock_.now_ms();
    const auto previous = native_control_last_sent_at_utc_ms_.exchange(sent_at_ms);
    const auto gap_ms =
        previous > 0 ? std::max<std::int64_t>(0, sent_at_ms - previous) : 0;
    const auto previous_monotonic_ms =
        native_control_last_sent_monotonic_ms_.exchange(send_completed_monotonic_ms);
    const auto monotonic_gap_ms = previous_monotonic_ms > 0
        ? std::max<std::int64_t>(
              0,
              send_completed_monotonic_ms - previous_monotonic_ms)
        : 0;
    native_control_last_gap_ms_.store(gap_ms);
    auto maximum = native_control_max_gap_ms_.load();
    while (gap_ms > maximum &&
           !native_control_max_gap_ms_.compare_exchange_weak(maximum, gap_ms)) {
    }
    ++native_control_commands_sent_;
    native_control_last_seq_.store(sequence);
    {
      std::lock_guard lock(native_control_status_mutex_);
      native_control_last_error_.clear();
    }
    if (native_control_trace_) {
      trace_record["stage"] = "send_completed";
      trace_record["acknowledgement_drain_started_monotonic_ms"] =
          acknowledgement_drain_started_monotonic_ms;
      trace_record["acknowledgement_drain_completed_monotonic_ms"] =
          acknowledgement_drain_completed_monotonic_ms;
      trace_record["acknowledgement_drain_ms"] = std::max<std::int64_t>(
          0,
          acknowledgement_drain_completed_monotonic_ms -
              acknowledgement_drain_started_monotonic_ms);
      trace_record["acknowledgements"] = std::move(drained_acknowledgements);
      trace_record["last_ack_seq"] = last_ack_seq;
      trace_record["unacknowledged_age_ms"] = unacknowledged_age_ms;
      trace_record["ack_stall_age_ms"] = ack_stall_age_ms;
      trace_record["send_started_at_utc_ms"] = send_started_at_utc_ms;
      trace_record["send_started_monotonic_ms"] = send_started_monotonic_ms;
      trace_record["send_completed_at_utc_ms"] = send_completed_at_utc_ms;
      trace_record["send_completed_monotonic_ms"] = send_completed_monotonic_ms;
      trace_record["send_call_ms"] = std::max<std::int64_t>(
          0,
          send_completed_monotonic_ms - send_started_monotonic_ms);
      trace_record["successful_send_gap_ms"] = gap_ms;
      trace_record["successful_send_monotonic_gap_ms"] = monotonic_gap_ms;
      trace_record["sample_processing_ms"] = std::max<std::int64_t>(
          0,
          send_completed_monotonic_ms - sample_started_monotonic_ms);
      trace_record["socket_lock_held_ms"] = socket_lock_released_ms - socket_lock_acquired_ms;
      native_control_trace_->enqueue(std::move(trace_record));
    }
    return true;
  } catch (const std::exception& error) {
    if (native_control_observation_state_) native_control_observation_state_->begin(ControlObservationPhase::Failure);
    if (native_control_trace_) {
      trace_record["stage"] = "send_failed";
      // Observe the socket before failure handling closes it, without waiting
      // for another operation or changing the existing reconnect decision.
      try {
        std::unique_lock websocket_lock(control_signaling_websocket_mutex_, std::try_to_lock);
        if (websocket_lock.owns_lock() && control_signaling_websocket_) {
          trace_record["failure_transport"] = control_signaling_websocket_->transport_diagnostics();
          trace_record["send_io"] = control_signaling_websocket_->last_send_diagnostics();
        }
      } catch (const std::exception&) {
        trace_record["transport_sample_failed"] = true;
      }
      trace_record["error"] = error.what();
      trace_record["failure_at_utc_ms"] = clock_.now_ms();
      trace_record["failure_monotonic_ms"] = monotonic_now_ms();
      if (trace_record.contains("send_started_monotonic_ms"))
        trace_record["send_call_ms"] = monotonic_now_ms() - trace_record.at("send_started_monotonic_ms").get<std::int64_t>();
      if (socket_lock_released_ms > 0)
        trace_record["socket_lock_held_ms"] = socket_lock_released_ms - socket_lock_acquired_ms;
      trace_record["sample_processing_ms"] = std::max<std::int64_t>(
          0,
          monotonic_now_ms() - sample_started_monotonic_ms);
      native_control_trace_->enqueue(std::move(trace_record));
    }
    note_native_control_failure(error.what(), session, generation);
    return false;
  }
}

void DriverConsoleRuntime::wake_native_control_sender() noexcept {
  if (!native_control_sender_wakeup_.notify())
    native_control_sender_wakeup_failures_.fetch_add(1, std::memory_order_relaxed);
  native_control_cv_.notify_all();
}

void DriverConsoleRuntime::native_control_sender_loop(std::stop_token stop_token) {
  std::stop_callback cancellation(stop_token, [this] { wake_native_control_sender(); });
#if defined(_WIN32)
  // Scope the Windows timer-resolution request to the lifetime of the control
  // sender. This does not change the command period or any safety deadline.
  struct TimerResolution {
    MMRESULT result{timeBeginPeriod(1)};
    ~TimerResolution() { if (result == TIMERR_NOERROR) static_cast<void>(timeEndPeriod(1)); }
  } timer_resolution;
  if (native_control_trace_) native_control_trace_->enqueue({
      {"stage", "sender_thread_scheduling"}, {"platform", "windows"},
      {"timer_period_requested_ms", 1}, {"timer_period_result", static_cast<unsigned int>(timer_resolution.result)}});
#endif
#if defined(__APPLE__)
  // Each short input/ACK exchange is latency-sensitive interactive work. The
  // default pthread QoS can defer it while unrelated desktop work runs; keep
  // the existing wall-clock deadlines even if this scheduling hint fails.
  const auto scheduling_result = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  qos_class_t effective_qos = QOS_CLASS_UNSPECIFIED;
  int relative_priority = 0;
  const auto scheduling_query_result = pthread_get_qos_class_np(
      pthread_self(), &effective_qos, &relative_priority);
  if (native_control_trace_) native_control_trace_->enqueue({
      {"stage", "sender_thread_scheduling"}, {"platform", "macos"},
      {"requested_qos", static_cast<int>(QOS_CLASS_USER_INTERACTIVE)},
      {"set_result", scheduling_result}, {"query_result", scheduling_query_result},
      {"effective_qos", static_cast<int>(effective_qos)},
      {"relative_priority", relative_priority}});
#endif
  const auto period = std::chrono::milliseconds(native_control_period_ms(config_));
  auto next_send = std::chrono::steady_clock::now();
  bool socket_wait_allowed = true;
  while (!stop_token.stop_requested()) {
    bool urgent = native_control_estop_wakeup_.exchange(false);
    const auto next_poll = std::min(next_send,
        std::chrono::steady_clock::now() + std::chrono::milliseconds(20));
    bool socket_waited = false;
    if (!urgent && socket_wait_allowed && std::chrono::steady_clock::now() < next_poll) {
      try {
        std::shared_ptr<const detail::SocketReadiness> waiter;
        {
          std::unique_lock lock(control_signaling_websocket_mutex_, std::try_to_lock);
          if (lock.owns_lock() && control_signaling_websocket_)
            waiter = control_signaling_websocket_->read_waiter();
        }
        // Only poll the retained endpoint here: never hold the ownership lock
        // while waiting, and never access CURL from a second thread.
        if (waiter) {
          const auto remaining = std::max(std::chrono::milliseconds::zero(),
              std::chrono::ceil<std::chrono::milliseconds>(next_poll - std::chrono::steady_clock::now()));
          if (waiter->wait(remaining, &native_control_sender_wakeup_))
            native_control_socket_read_wakeups_.fetch_add(1, std::memory_order_relaxed);
          socket_waited = true;
          urgent = native_control_estop_wakeup_.exchange(false);
        }
      } catch (const std::exception&) {
        // This observer is an optimization, not evidence of network progress
        // or failure. Keep the existing bounded receive check on any failure.
        native_control_socket_wait_failures_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    if (!urgent && !socket_waited) {
      std::unique_lock lock(native_control_wait_mutex_);
      urgent = native_control_cv_.wait_until(lock, next_poll, [&] {
        return stop_token.stop_requested() ||
            native_control_estop_wakeup_.exchange(false);
      });
    }
    if (stop_token.stop_requested()) break;
    if (!urgent && std::chrono::steady_clock::now() < next_send) {
      // Record ACK arrival between sends, without increasing command rate or
      // including the sender's idle period in recovery ACK age.
      // If another owner prevented draining a readable socket, back off once
      // on the original timer instead of spinning on its unread bytes.
      socket_wait_allowed = poll_native_control_acknowledgements();
      continue;
    }
    native_control_scheduled_at_monotonic_ms_.store(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            next_send.time_since_epoch())
            .count(),
        std::memory_order_relaxed);
    if (!send_native_control_sample(stop_token) &&
        native_control_retired_no_io_.load(std::memory_order_relaxed) &&
        !stop_token.stop_requested()) {
      static_cast<void>(send_native_control_sample(stop_token));
    }
    socket_wait_allowed = true;
    // Never replay missed periods or emit a catch-up burst after a scheduler or
    // network stall. The next vehicle packet is always one fresh sample.
    next_send = std::chrono::steady_clock::now() + period;
  }
}

void DriverConsoleRuntime::native_control_lease_loop(std::stop_token stop_token) {
  while (!stop_token.stop_requested()) {
    {
      std::unique_lock lock(native_control_wait_mutex_);
      native_control_cv_.wait_for(lock, std::chrono::milliseconds(250));
    }
    if (stop_token.stop_requested()) break;
    bool renewal_due = false;
    std::string renewal_session;
    std::uint64_t renewal_generation = 0;
    {
      std::lock_guard lock(mutex_);
      renewal_due = !session_id_.empty() && !control_token_.empty() &&
          control_token_renew_at_ms_ <= clock_.now_ms();
      renewal_session = session_id_;
      renewal_generation = control_session_generation_;
    }
    if (!renewal_due) continue;
    try {
      static_cast<void>(renew_control_authority());
    } catch (const std::exception& error) {
      if (detail::transient_cloud_failure(error)) {
        std::lock_guard lock(control_signaling_websocket_mutex_);
        if (direct_control_continuation_available_locked()) continue;
      }
      note_native_control_failure(
          std::string("control authority renewal failed: ") + error.what(),
          renewal_session,
          renewal_generation);
    }
  }
}

void DriverConsoleRuntime::time_sync_loop(std::stop_token stop_token) {
  while (!stop_token.stop_requested()) {
    {
      std::unique_lock lock(native_control_wait_mutex_);
      const auto poll_ms = clock_.status().acceptable(config_.max_time_sync_uncertainty_ms) ? 500 : 100;
      native_control_cv_.wait_for(lock, std::chrono::milliseconds(poll_ms),
                                 [&] { return stop_token.stop_requested(); });
    }
    if (stop_token.stop_requested()) break;
    std::string session;
    {
      std::lock_guard lock(mutex_);
      if (driver_token_.empty()) continue;
      session = session_id_;
    }
    if (!clock_.refresh_due(config_.time_sync_interval_ms)) continue;
    const auto started = monotonic_now_ms();
    std::string error;
    Json http_failure;
    Json sample_failure;
    try {
      static_cast<void>(refresh_time_sync());
    } catch (const std::exception& failure) {
      error = std::string(failure.what()).substr(0, 512);
      if (const auto* transport = dynamic_cast<const HttpTransportError*>(&failure)) http_failure = transport->timing();
      if (const auto* sample = dynamic_cast<const TimeSyncSampleError*>(&failure)) { sample_failure = sample->diagnostics(); http_failure = sample_failure.value("http_failure", Json(nullptr)); }
      if (clock_.status().acceptable(config_.max_time_sync_uncertainty_ms)) clock_.mark_refresh_failed();
      // Keep the transport/session alive, but no previously held motion may
      // become executable merely because a later time sample is good.
      native_control_intent_.invalidate(true);
    }
    if (native_control_trace_) native_control_trace_->enqueue({
        {"stage", "time_sync_refresh"}, {"trace_session_id", session},
        {"duration_ms", monotonic_now_ms() - started},
        {"time_sync", clock_.status().to_json(true)}, {"error", error}, {"http_failure", std::move(http_failure)}, {"sample_failure", std::move(sample_failure)},
        {"safety_action", error.empty() ? "fresh_input_after_recovery" : "brake_with_session_retained"}});
  }
}

void DriverConsoleRuntime::append_websocket_messages(const Json& envelope) {
  const auto messages = envelope.value("messages", Json::array());
  if (!messages.is_array()) throw std::runtime_error("websocket signaling envelope is invalid");
  const bool cursor_delivery = envelope.contains("delivery_cursor");
  const auto envelope_cursor = cursor_delivery ? required_uint64(envelope, "delivery_cursor") : 0;
  for (const auto& message : messages) {
    if (!message.is_object()) throw std::runtime_error("websocket signaling message is invalid");
    if (!cursor_delivery) {
      pending_websocket_messages_.push_back(message);
      continue;
    }
    const auto message_cursor = required_uint64(message, "delivery_cursor");
    if (message_cursor > envelope_cursor) {
      throw std::runtime_error("websocket signaling message exceeds its delivery cursor");
    }
    if (message_cursor <= signaling_delivery_cursor_) continue;
    pending_websocket_messages_.push_back(message);
    signaling_delivery_cursor_ = message_cursor;
  }
  if (cursor_delivery) {
    if (signaling_delivery_cursor_ < envelope_cursor) {
      throw std::runtime_error("websocket signaling envelope has a missing delivery cursor");
    }
    if (!signaling_websocket_ || !signaling_websocket_->connected()) {
      throw std::runtime_error("websocket signaling closed before delivery acknowledgement");
    }
    signaling_websocket_->send_json(
        {{"event", "signaling_delivery_ack"}, {"delivery_cursor", envelope_cursor}});
  }
}

bool DriverConsoleRuntime::remote_session_is_active(
    std::string_view session_id,
    std::string_view token) const {
  const auto response = http_.get(
      signaling_http_url_ + "/sessions/" + http_.url_encode(session_id) + "?actor=" +
          http_.url_encode(driver_id()),
      {{"X-Mine-Teleop-Driver-Token", std::string(token)}});
  if (response.status == 401 || response.status == 403 || response.status == 404 || response.status == 409) {
    return false;
  }
  if (response.status < 200 || response.status >= 300) {
    throw std::runtime_error(
        "session authority check failed with HTTP status " + std::to_string(response.status));
  }
  const auto value = Json::parse(response.body);
  return value.is_object() && value.value("session_id", "") == session_id && value.value("state", "") == "active";
}

TimeSyncStatus DriverConsoleRuntime::refresh_time_sync() {
  std::lock_guard refresh_lock(time_sync_mutex_);
  if (!clock_.refresh_due(config_.time_sync_interval_ms)) return clock_.status();
  const auto status = clock_.synchronize(time_sync_http_, signaling_http_url_, config_.time_sync_samples,
                                       config_.max_time_sync_uncertainty_ms);
  if (!status.acceptable(config_.max_time_sync_uncertainty_ms)) {
    throw std::runtime_error(
        "driver time synchronization uncertainty " + std::to_string(status.uncertainty_ms) +
        "ms exceeds limit " + std::to_string(config_.max_time_sync_uncertainty_ms) + "ms");
  }
  return status;
}

Json DriverConsoleRuntime::renew_control_authority() {
  std::lock_guard renewal_lock(control_lease_mutex_);
  std::string token;
  std::string session;
  std::string identity;
  std::string control_token;
  std::int64_t renew_at_ms = 0;
  {
    std::lock_guard lock(mutex_);
    token = driver_token_;
    session = session_id_;
    identity = driver_id();
    control_token = control_token_;
    renew_at_ms = control_token_renew_at_ms_;
  }
  if (token.empty() || session.empty() || control_token.empty()) {
    return {{"renewed", false}, {"reason", "not_connected"}};
  }
  const auto now = clock_.now_ms();
  if (renew_at_ms > now) {
    return {{"renewed", false}, {"reason", "not_due"}};
  }
  Json response;
  try {
    response = http_.post_json_response(
        signaling_http_url_ + "/sessions/" + http_.url_encode(session) + "/renew",
        {{"actor", identity}, {"token", token}});
  } catch (const HttpStatusError& error) {
    if (error.status() == 401 || error.status() == 403 || error.status() == 404 || error.status() == 409) {
      close_signaling_websocket();
      reset_native_control_state();
      std::lock_guard lock(mutex_);
      if (session_id_ == session) {
        clear_control_session_locked();
      }
    }
    throw;
  }
  if (response.value("session_id", "") != session || response.value("control_token", "") != control_token) {
    throw std::runtime_error("control authority renewal changed the active session or token");
  }
  const auto expires_at_ms = required_int64(response, "control_token_expires_at_utc_ms");
  if (expires_at_ms <= now) throw std::runtime_error("control authority renewal returned an expired lease");
  {
    std::lock_guard lock(mutex_);
    if (session_id_ != session || control_token_ != control_token) {
      return {{"renewed", false}, {"reason", "session_changed"}};
    }
    control_token_expires_at_ms_ = expires_at_ms;
    control_token_renew_at_ms_ = control_lease_renew_at(now, expires_at_ms);
  }
  return {
      {"renewed", true},
      {"session_id", session},
      {"control_token_expires_at_utc_ms", expires_at_ms},
  };
}

Json DriverConsoleRuntime::login_locked(std::string_view password) {
  if (clock_.refresh_due(config_.time_sync_interval_ms)) static_cast<void>(refresh_time_sync());
  std::string current_token;
  std::int64_t current_expiry = 0;
  {
    std::lock_guard lock(mutex_);
    current_token = driver_token_;
    current_expiry = driver_token_expires_at_ms_;
  }
  if (!current_token.empty() && clock_.now_ms() < current_expiry) {
    try {
      auto result = fetch_authorized_vehicles(current_token, current_expiry);
      result["authenticated"] = true;
      return result;
    } catch (const std::exception&) {
      reset_native_control_state();
      std::lock_guard lock(mutex_);
      driver_token_.clear();
      driver_token_expires_at_ms_ = 0;
      clear_control_session_locked();
    }
  }
  const auto credential = password.empty() ? password_ : std::string(password);
  if (credential.empty()) throw std::invalid_argument("driver password is required");
  const auto response = http_.post_json_response(
      signaling_http_url_ + "/auth/driver_login",
      {{"driver_id", driver_id()}, {"password", credential}});
  {
    std::lock_guard lock(mutex_);
    password_ = credential;
    driver_token_ = required_string(response, "token");
    driver_token_expires_at_ms_ = response.value("expires_at_ms", std::int64_t{0});
    signaling_service_instance_id_ = required_string(response, "service_instance_id");
    signaling_available_ = true;
  }
  auto result = fetch_authorized_vehicles(
      required_string(response, "token"),
      response.value("expires_at_ms", std::int64_t{0}));
  result["authenticated"] = true;
  return result;
}

std::string DriverConsoleRuntime::driver_id() const {
  std::lock_guard lock(identity_mutex_);
  return driver_id_;
}

Json DriverConsoleRuntime::login(std::string_view password, std::string_view requested_driver_id) {
  std::lock_guard authentication_lock(authentication_mutex_);
  const auto identity = requested_driver_id.empty() ? driver_id() : std::string(requested_driver_id);
  if (identity.empty() || identity.size() > 128 ||
      std::any_of(identity.begin(), identity.end(), [](unsigned char ch) { return std::isspace(ch) || std::iscntrl(ch); })) {
    throw std::invalid_argument("driver ID is required and must not contain whitespace");
  }
  if (identity != driver_id()) {
    // Login, logout and session changes share the authentication lock. A failed
    // logout retains its token for retry and must not allow an identity switch.
    std::lock_guard lock(mutex_);
    if (!driver_token_.empty() || !session_id_.empty()) {
      throw HttpStatusError(409, "log out before switching driver ID");
    }
    if (password.empty()) throw std::invalid_argument("driver password is required");
    std::lock_guard identity_lock(identity_mutex_);
    driver_id_ = identity;
    password_.clear();
  }
  return login_locked(password);
}

Json DriverConsoleRuntime::fetch_authorized_vehicles(
    std::string_view token,
    std::int64_t expires_at_ms) {
  const auto response = http_.get_json(
      signaling_http_url_ + "/drivers/" + http_.url_encode(driver_id()) + "/vehicles",
      {{"X-Mine-Teleop-Driver-Token", std::string(token)}});
  auto listed = response.value("vehicles", Json::array());
  if (!listed.is_array()) throw std::runtime_error("authorized vehicle response is invalid");
  for (auto& vehicle : listed) {
    if (!vehicle.is_object()) continue;
    const bool compatible = vehicle.value("native_control_capabilities", "") == kNativeControlCapabilities;
    vehicle["native_control_compatible"] = compatible;
    if (vehicle.value("online", false) && !compatible) {
      vehicle["controllable"] = false;
      vehicle["control_issue_code"] = "vehicle_control_capability_mismatch";
      vehicle["control_issue_message"] = "车辆原生控制能力不匹配或未知，请更新车端包";
    }
  }
  std::string service_instance_id;
  {
    std::lock_guard lock(mutex_);
    authorized_vehicles_ = listed;
    service_instance_id = signaling_service_instance_id_;
    signaling_available_ = true;
  }
  return {
      {"authenticated", true},
      {"driver_id", driver_id()},
      {"token_expires_at_utc_ms", expires_at_ms},
      {"service_instance_id", service_instance_id},
      {"vehicles", listed},
      {"native_control_capabilities", response.value("native_control_capabilities", "")},
  };
}

Json DriverConsoleRuntime::vehicles() {
  std::lock_guard authentication_lock(authentication_mutex_);
  std::string token;
  std::int64_t expires_at_ms = 0;
  std::string service_instance_id;
  {
    std::lock_guard lock(mutex_);
    token = driver_token_;
    expires_at_ms = driver_token_expires_at_ms_;
    service_instance_id = signaling_service_instance_id_;
  }
  if (token.empty()) throw HttpStatusError(401, "driver login is required");
  try {
    return fetch_authorized_vehicles(token, expires_at_ms);
  } catch (const HttpStatusError& error) {
    {
      std::lock_guard lock(mutex_);
      signaling_available_ = true;
    }
    if (error.status() != 401 && error.status() != 403) throw;
    const auto health = http_.get_json(signaling_http_url_ + "/health");
    const auto observed_instance_id = health.value("service_instance_id", "");
    if (service_instance_id.empty() || observed_instance_id.empty() || observed_instance_id == service_instance_id) {
      throw;
    }

    close_signaling_websocket();
    reset_native_control_state();
    {
      std::lock_guard lock(mutex_);
      driver_token_.clear();
      driver_token_expires_at_ms_ = 0;
      clear_control_session_locked();
      authorized_vehicles_ = Json::array();
    }
    auto recovered = login_locked({});
    {
      std::lock_guard lock(mutex_);
      ++signaling_restart_recoveries_;
    }
    recovered["signaling_restart_recovered"] = true;
    recovered["previous_service_instance_id"] = service_instance_id;
    recovered["control_authority_recovered"] = false;
    return recovered;
  } catch (const HttpTransportError&) {
    Json stale_vehicles;
    {
      std::lock_guard lock(mutex_);
      signaling_available_ = false;
      stale_vehicles = authorized_vehicles_;
    }
    for (auto& vehicle : stale_vehicles) {
      if (!vehicle.is_object()) continue;
      vehicle["online"] = false;
      vehicle["controllable"] = false;
      vehicle["controlled_by"] = "";
      vehicle["session_id"] = "";
      vehicle["state"] = "signaling_unavailable";
    }
    bool direct_continuation;
    { std::lock_guard lock(control_signaling_websocket_mutex_); direct_continuation = direct_control_continuation_available_locked(); }
    return {
        {"direct_authority_continuation", direct_continuation},
        {"authenticated", true},
        {"driver_id", driver_id()},
        {"token_expires_at_utc_ms", expires_at_ms},
        {"service_instance_id", service_instance_id},
        {"signaling_available", false},
        {"stale", true},
        {"vehicles", std::move(stale_vehicles)},
    };
  } catch (const std::exception&) {
    std::lock_guard lock(mutex_);
    signaling_available_ = false;
    throw;
  }
}

void DriverConsoleRuntime::cancel_pending_connect() {
  ++connect_cancellation_generation_;
  approval_wait_cv_.notify_all();
}

Json DriverConsoleRuntime::await_control_session(
    const std::string& vehicle_id, const std::string& token, std::uint64_t generation) {
  const auto current_driver = driver_id();
  std::string approval_id;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(10);
  try {
    while (true) {
      if (connect_cancellation_generation_.load() != generation) throw std::runtime_error("连接申请已取消");
      if (std::chrono::steady_clock::now() >= deadline) throw std::runtime_error("手机审批已超时");
      Json request = {{"driver_id", current_driver}, {"vehicle_id", vehicle_id}, {"token", token},
          {"required_native_control_capabilities", kNativeControlCapabilities}};
      request["required_control_transport_capability"] = detail::kControlTransportCapability;
      if (config_.enable_experimental_direct_authority)
        request["required_direct_authority_capability"] = detail::kDirectAuthorityCapability;
      if (!approval_id.empty()) request["approval_request_id"] = approval_id;
      try {
        return http_.post_json_response(signaling_http_url_ + "/sessions", request);
      } catch (const HttpStatusError& error) {
        if (error.status() != 409 || error.issue_code() != "mobile_approval_pending") throw;
        const auto pending = Json::parse(error.response_body());
        const auto request_id = required_string(pending, "request_id");
        if (!approval_id.empty() && approval_id != request_id) throw std::runtime_error("连接申请已被替换");
        approval_id = request_id;
        const auto remaining_ms = std::clamp<std::int64_t>(required_int64(pending, "remaining_ms"), 0, 600000);
        deadline = std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(remaining_ms));
        {
          std::lock_guard lock(mutex_);
          pending_mobile_approval_ = {{"request_id", approval_id}, {"vehicle_id", vehicle_id},
                                     {"expires_at_utc_ms", pending.at("expires_at_utc_ms")}};
        }
      }
      std::unique_lock wait_lock(approval_wait_mutex_);
      approval_wait_cv_.wait_until(wait_lock,
          std::min(deadline, std::chrono::steady_clock::now() + std::chrono::milliseconds(500)),
          [&] { return connect_cancellation_generation_.load() != generation; });
    }
  } catch (...) {
    if (!approval_id.empty()) {
      try {
        static_cast<void>(http_.post_json_response(signaling_http_url_ + "/sessions/approval/cancel",
            {{"driver_id", current_driver}, {"vehicle_id", vehicle_id}, {"token", token},
             {"approval_request_id", approval_id}}));
      } catch (const std::exception&) {
        // Never retry an uncertain grant automatically; normal presence/lease expiry remains in force.
      }
    }
    throw;
  }
}

Json DriverConsoleRuntime::connect(std::string_view requested_vehicle_id, std::string_view ui_instance_id) {
  if (!ui_instance_id.empty() && (ui_instance_id.size() > 128 ||
      !std::all_of(ui_instance_id.begin(), ui_instance_id.end(), [](unsigned char value) {
        return std::isalnum(value) || value == '-' || value == '_';
      }))) throw std::invalid_argument("connect ui_instance_id is invalid");
  std::unique_lock operation(authentication_mutex_, std::try_to_lock);
  if (!operation.owns_lock()) throw std::runtime_error("已有连接或退出操作正在进行");
  // Capture cancellation before checking shutdown so a concurrent shutdown cannot
  // leave this request waiting on a newer, uncancelled generation.
  const auto generation = connect_cancellation_generation_.fetch_add(1) + 1;
  if (shutting_down_.load()) throw std::runtime_error("控制端正在退出");
  {
    std::lock_guard lock(mutex_);
    pending_connect_generation_ = generation;
    pending_connect_ui_instance_id_ = ui_instance_id;
  }
  try {
    auto result = connect_locked(requested_vehicle_id, generation, ui_instance_id);
    std::lock_guard lock(mutex_);
    pending_mobile_approval_ = Json::object();
    pending_connect_generation_.reset();
    pending_connect_ui_instance_id_.clear();
    result["connect_cancellation_generation"] = generation;
    result["connect_operation_generation"] = generation;
    return result;
  } catch (...) {
    std::lock_guard lock(mutex_);
    pending_mobile_approval_ = Json::object();
    pending_connect_generation_.reset();
    pending_connect_ui_instance_id_.clear();
    throw;
  }
}

Json DriverConsoleRuntime::connect_locked(std::string_view requested_vehicle_id, std::uint64_t generation,
                                         std::string_view ui_instance_id) {
  if (clock_.refresh_due(config_.time_sync_interval_ms)) static_cast<void>(refresh_time_sync());
  std::string current_token;
  std::string current_session;
  std::string current_vehicle;
  {
    std::lock_guard lock(mutex_);
    current_token = driver_token_;
    current_session = session_id_;
    current_vehicle = vehicle_id_;
  }
  if (current_token.empty()) {
    static_cast<void>(login());
    std::lock_guard lock(mutex_);
    current_token = driver_token_;
  }
  const std::string target = requested_vehicle_id.empty() ? current_vehicle : std::string(requested_vehicle_id);
  if (target.empty()) throw std::invalid_argument("vehicle_id is required");
  if (config_.mock_control_diagnostic && !target.starts_with("test_bench_"))
    throw std::invalid_argument("mock control diagnostic requires test_bench_ identity");

  auto validate_target = [&](bool require_available = true) {
    const auto catalog = vehicles();
    if (catalog.value("native_control_capabilities", "") != kNativeControlCapabilities)
      throw std::runtime_error("云端原生控制能力不匹配：缺少恢复反馈或 ACK 制动等待支持，请更新云端包");
    const auto available = catalog.at("vehicles");
    const auto selected = std::find_if(available.begin(), available.end(), [&](const auto& value) {
      return value.value("vehicle_id", "") == target;
    });
    if (selected == available.end()) throw std::invalid_argument("vehicle is not authorized for this driver");
    if (selected->value("native_control_capabilities", "") != kNativeControlCapabilities)
      throw std::runtime_error("车辆原生控制能力不匹配或未知，请更新并重新注册车端包");
    if (require_available && !selected->value("controllable", false)) {
      throw std::runtime_error("vehicle is not controllable: " + selected->value("state", "unknown"));
    }
  };
  bool target_validated = false;

  if (!current_session.empty()) {
    if (current_vehicle == target) {
      bool session_is_active = false;
      try {
        session_is_active = remote_session_is_active(current_session, current_token);
      } catch (const std::exception& error) {
        throw std::runtime_error(
            std::string("cannot verify the existing driver session; local authority was retained: ") + error.what());
      }
      if (session_is_active) {
        // Active catalogue entries are intentionally unavailable to a new
        // owner, but their declared vehicle capability still needs checking.
        validate_target(false);
        connect_signaling_websocket(current_session, current_token);
        if (!config_.receive_only && !config_.defer_control_bootstrap)
          static_cast<void>(connect_control_signaling_websocket(current_session, current_token));
        std::lock_guard lock(mutex_);
        return {
            {"runtime", "cpp"},
            {"driver_id", driver_id()},
            {"vehicle_id", vehicle_id_},
            {"connected", true},
            {"session_id", session_id_},
            {"control_session_generation", control_session_generation_},
            {"ui_control_epoch", native_control_intent_.sample(monotonic_now_ms()).ui_control_epoch},
            {"connected_at_ms", connected_at_ms_},
            {"time_sync", clock_.status().to_json()},
        };
      }
    } else {
      validate_target();
      target_validated = true;
      static_cast<void>(end_session_locked("driver_vehicle_switch"));
    }
    if (current_vehicle == target) {
      reset_native_control_state();
      std::lock_guard lock(mutex_);
      clear_control_session_locked();
    }
  }

  if (!target_validated) validate_target();
  reset_native_control_state();
  const auto session = await_control_session(target, current_token, generation);
  const auto session_id = required_string(session, "session_id");
  const auto control_token = required_string(session, "control_token");
  const auto connected_at_ms = clock_.now_ms();
  const auto control_token_expires_at_ms = required_int64(session, "control_token_expires_at_utc_ms");
  if (control_token_expires_at_ms <= connected_at_ms) {
    throw std::runtime_error("new control authority lease is already expired");
  }
  std::uint64_t control_session_generation = 0;
  {
    std::lock_guard update_lock(native_control_update_mutex_);
    {
      std::lock_guard lock(mutex_);
      vehicle_id_ = target;
      session_id_ = session_id;
      session_creator_ui_instance_id_ = ui_instance_id;
      control_token_ = control_token;
      control_transport_mac_key_ = session.value("transport_mac_key", "");
      if (config_.enable_experimental_direct_authority && session.contains("direct_authority_configuration") &&
          session.at("direct_authority_configuration").is_object()) {
        std::lock_guard authority_lock(direct_authority_mutex_);
        const auto& authority = session.at("direct_authority_configuration");
        direct_authority_.configure(authority.at("issuer").get<std::string>(), vehicle_id_, driver_id(), session_id_,
            authority.at("connection_generation").get<std::uint64_t>(), authority.at("maximum_duration_ms").get<std::int64_t>());
      }
      control_token_expires_at_ms_ = control_token_expires_at_ms;
      control_token_renew_at_ms_ = control_lease_renew_at(connected_at_ms, control_token_expires_at_ms);
      sequence_ = 0;
      control_sequence_ = 0;
      control_session_generation = ++control_session_generation_;
      reset_control_profile_locked();
      connected_at_ms_ = connected_at_ms;
    }
    if (!config_.receive_only) {
      if (config_.defer_control_bootstrap) native_control_intent_.reset();
      else native_control_intent_.begin_session(monotonic_now_ms());
    }
  }
  wake_native_control_sender();
  try {
    if (connect_cancellation_generation_.load() != generation) throw std::runtime_error("连接申请已取消");
    connect_signaling_websocket(session_id, current_token);
    if (!config_.receive_only && !config_.defer_control_bootstrap)
      static_cast<void>(connect_control_signaling_websocket(session_id, current_token));
    if (connect_cancellation_generation_.load() != generation) throw std::runtime_error("连接申请已取消");
  } catch (...) {
    const auto failure = std::current_exception();
    try {
      static_cast<void>(end_session_locked("signaling_websocket_connect_failed"));
    } catch (const std::exception&) {
      reset_native_control_state();
      std::lock_guard lock(mutex_);
      if (session_id_ == session_id) {
        clear_control_session_locked();
      }
    }
    std::rethrow_exception(failure);
  }
  try {
    static_cast<void>(vehicles());
  } catch (const std::exception&) {
    // Session creation is authoritative; a later status refresh will retry the vehicle-list update.
  }
  return {
      {"runtime", "cpp"},
      {"driver_id", driver_id()},
      {"vehicle_id", target},
      {"connected", true},
      {"session_id", session_id},
      {"control_session_generation", control_session_generation},
      {"ui_control_epoch", std::uint64_t{0}},
      {"connected_at_ms", connected_at_ms},
      {"time_sync", clock_.status().to_json()},
  };
}

Json DriverConsoleRuntime::end_session(std::string_view reason) {
  cancel_pending_connect();
  std::lock_guard operation(authentication_mutex_);
  return end_session_locked(reason);
}

Json DriverConsoleRuntime::end_session_locked(std::string_view reason) {
  std::string token;
  std::string session;
  {
    std::lock_guard lock(mutex_);
    token = driver_token_;
    session = session_id_;
  }
  if (session.empty()) {
    reset_native_control_state();
    std::lock_guard lock(mutex_);
    reset_control_profile_locked();
    return {{"driver_id", driver_id()}, {"connected", false}, {"session_id", ""}};
  }
  if (token.empty()) throw std::runtime_error("driver login is required to end the session");
  auto response = http_.post_json_response(
      signaling_http_url_ + "/sessions/" + http_.url_encode(session) + "/end",
      {{"actor", driver_id()}, {"token", token}, {"reason", std::string(reason)}});
  close_signaling_websocket();
  reset_native_control_state();
  {
    std::lock_guard lock(mutex_);
    if (session_id_ == session) {
      clear_control_session_locked();
    }
  }
  response["driver_id"] = driver_id();
  response["connected"] = false;
  response["session_id"] = session;
  return response;
}

void DriverConsoleRuntime::prepare_shutdown() {
  shutting_down_.store(true);
  {
    std::lock_guard lock(log_export_mutex_);
    if (log_export_) log_export_->cancel();
  }
  // The HTTP server joins active connect handlers before disconnect() runs.
  cancel_pending_connect();
  // Drop the local control generation before any potentially slow logout I/O.
  reset_native_control_state();
}

Json DriverConsoleRuntime::disconnect(std::string_view reason) {
  cancel_pending_connect();
  std::lock_guard operation(authentication_mutex_);
  return disconnect_locked(reason);
}

Json DriverConsoleRuntime::disconnect_scoped(const Json& input) {
  return release_scoped(input, false);
}

Json DriverConsoleRuntime::end_session_scoped(const Json& input) {
  return release_scoped(input, true);
}

Json DriverConsoleRuntime::release_scoped(const Json& input, bool end_session_only) {
  const auto invalid_scope = [] {
    throw Conflict("退出请求范围缺失或格式无效，请刷新当前会话", "driver_disconnect_scope_invalid");
  };
  if (!input.is_object()) invalid_scope();
  const auto scope_string = [&](const char* key, bool allow_empty = false) {
    if (!input.contains(key) || !input.at(key).is_string()) invalid_scope();
    const auto value = input.at(key).get<std::string>();
    if (!allow_empty && value.empty()) invalid_scope();
    return value;
  };
  const auto scope_uint = [&](const char* key) {
    if (!input.contains(key)) invalid_scope();
    const auto& value = input.at(key);
    if (!value.is_number_unsigned() &&
        !(value.is_number_integer() && value.get<std::int64_t>() >= 0)) invalid_scope();
    return value.get<std::uint64_t>();
  };
  const auto expected_session = scope_string("expected_session_id", true);
  const auto expected_driver = scope_string("expected_driver_id");
  const auto ui = scope_string("ui_instance_id");
  const auto expected_generation = scope_uint("expected_control_session_generation");
  const auto expected_epoch = scope_uint("expected_ui_control_epoch");
  std::optional<std::uint64_t> expected_connect_generation;
  if (input.contains("expected_connect_cancellation_generation"))
    expected_connect_generation = scope_uint("expected_connect_cancellation_generation");
  const auto reason = input.value("reason", std::string(end_session_only ? "driver_session_end" : "driver_console_disconnect"));
  // All callers hold native_control_update_mutex_ and mutex_ here. The store
  // read is deliberately const: stale requests cannot expire a live input.
  const auto verify_scope = [&] {
    const auto [owner, epoch] = native_control_intent_.ownership_scope();
    if (driver_id() != expected_driver || session_id_ != expected_session ||
        control_session_generation_ != expected_generation || epoch != expected_epoch ||
        (!owner.empty() && owner != ui) ||
        (!session_id_.empty() && owner.empty() &&
            (session_creator_ui_instance_id_.empty() || session_creator_ui_instance_id_ != ui)) ||
        (expected_connect_generation && *expected_connect_generation != connect_cancellation_generation_.load())) {
      throw Conflict("退出请求属于旧身份、会话或页面；当前会话已保留", "driver_disconnect_scope_mismatch");
    }
  };
  std::unique_lock operation(authentication_mutex_, std::try_to_lock);
  if (!operation.owns_lock()) {
    // Approval waits intentionally own authentication_mutex_. Only the page
    // and exact operation which initiated that wait may wake it for release.
    {
      std::lock_guard update_lock(native_control_update_mutex_);
      std::lock_guard lock(mutex_);
      verify_scope();
      if (!expected_connect_generation || !pending_connect_generation_ ||
          *pending_connect_generation_ != *expected_connect_generation ||
          pending_connect_ui_instance_id_.empty() || pending_connect_ui_instance_id_ != ui ||
          logout_scope_reserved_) {
        throw Conflict("另一页面或操作正在连接／退出，当前请求未取消它", "driver_disconnect_operation_mismatch");
      }
      cancel_pending_connect();
    }
    operation.lock();
    // Cancellation is this request's authorized mutation. Compare its next
    // generation below; a replacement operation must still fail the guard.
    expected_connect_generation = *expected_connect_generation + 1;
  }
  {
    std::lock_guard update_lock(native_control_update_mutex_);
    std::lock_guard lock(mutex_);
    verify_scope();
    if (logout_scope_reserved_)
      throw Conflict("安全退出已在进行中，请等待操作完成", "driver_disconnect_in_progress");
    // The authentication lock prevents a new session; this reservation also
    // prevents a new page taking ownership between validation and cloud I/O.
    logout_scope_reserved_ = true;
  }
  const auto release_reservation = [&] {
    std::lock_guard update_lock(native_control_update_mutex_);
    std::lock_guard lock(mutex_);
    logout_scope_reserved_ = false;
  };
  try {
    auto response = end_session_only ? end_session_locked(reason) : disconnect_locked(reason);
    release_reservation();
    response["release_scope_validated"] = true;
    if (!end_session_only) response["disconnect_scope_validated"] = true;
    return response;
  } catch (...) {
    release_reservation();
    throw;
  }
}

Json DriverConsoleRuntime::disconnect_locked(std::string_view reason) {
  std::string token;
  std::string session;
  {
    std::lock_guard lock(mutex_);
    token = driver_token_;
    session = session_id_;
  }
  if (token.empty()) {
    close_signaling_websocket();
    reset_native_control_state();
    std::lock_guard lock(mutex_);
    clear_control_session_locked();
    authorized_vehicles_ = Json::array();
    password_.clear();
    return {{"driver_id", driver_id()}, {"state", "offline"}, {"session_id", session}};
  }
  auto response = http_.post_json_response(
      signaling_http_url_ + "/auth/driver_logout",
      {{"driver_id", driver_id()}, {"token", token}, {"reason", std::string(reason)}});
  close_signaling_websocket();
  reset_native_control_state();
  {
    std::lock_guard lock(mutex_);
    if (driver_token_ == token) {
      driver_token_.clear();
      driver_token_expires_at_ms_ = 0;
      clear_control_session_locked();
      authorized_vehicles_ = Json::array();
      password_.clear();
    }
  }
  response["session_id"] = session;
  return response;
}

Json DriverConsoleRuntime::poll_signaling() {
  std::string token;
  std::string session;
  {
    std::lock_guard lock(mutex_);
    token = driver_token_;
    session = session_id_;
  }
  if (token.empty() || session.empty()) throw std::runtime_error("driver console is not connected");
  auto drain = [&](std::chrono::milliseconds first_wait) {
    std::lock_guard websocket_lock(signaling_websocket_mutex_);
    if (!signaling_websocket_ || !signaling_websocket_->connected()) {
      throw std::runtime_error("websocket signaling is not connected");
    }
    auto wait = pending_websocket_messages_.empty() ? first_wait : std::chrono::milliseconds(0);
    while (true) {
      const auto received = signaling_websocket_->receive_json(wait);
      if (received.status == WebSocketReceiveStatus::Timeout) break;
      if (received.status == WebSocketReceiveStatus::Closed) {
        throw std::runtime_error("websocket signaling connection closed");
      }
      if (received.message.contains("error")) {
        throw std::runtime_error(received.message.value("error", "websocket signaling rejected"));
      }
      if (received.message.value("event", "") == "signaling_messages") {
        append_websocket_messages(received.message);
      }
      wait = std::chrono::milliseconds(0);
    }
    Json messages = std::move(pending_websocket_messages_);
    pending_websocket_messages_ = Json::array();
    return messages;
  };

  Json messages;
  try {
    messages = drain(std::chrono::milliseconds(150));
  } catch (const std::exception&) {
    {
      std::lock_guard websocket_lock(signaling_websocket_mutex_);
      if (signaling_websocket_) signaling_websocket_->close();
      signaling_websocket_.reset();
    }
    bool session_is_active = false;
    try {
      session_is_active = remote_session_is_active(session, token);
    } catch (const std::exception& error) {
      {
        std::lock_guard lock(mutex_);
        signaling_available_ = false;
      }
      if (detail::transient_cloud_failure(error)) {
        std::lock_guard lock(control_signaling_websocket_mutex_);
        if (direct_control_continuation_available_locked()) return {{"messages", Json::array()}, {"direct_authority_continuation", true}};
      }
      throw std::runtime_error(
          std::string("signaling reconnect is unavailable; local session is retained pending verification: ") +
          error.what());
    }
    if (!session_is_active) {
      reset_native_control_state();
      {
        std::lock_guard lock(mutex_);
        signaling_available_ = true;
        if (session_id_ == session) {
          clear_control_session_locked();
        }
      }
      close_signaling_websocket();
      throw std::runtime_error("signaling authority is no longer valid");
    }
    connect_signaling_websocket(session, token);
    messages = drain(std::chrono::milliseconds(150));
  }
  {
    std::lock_guard lock(mutex_);
    if (session_id_ != session) throw std::runtime_error("driver session changed during signaling poll");
    signaling_messages_ = messages;
    signaling_available_ = true;
    if (media_scope_session_ != session) {
      media_scope_session_ = session; media_scope_id_.clear(); media_offer_count_ = 0; media_scope_legacy_allowed_ = true;
    }
    for (const auto& message : messages) {
      if (message.value("type", "") != "webrtc_offer") continue;
      const auto payload = message.value("payload", Json::object());
      const auto id = payload.value("media_negotiation_id", "");
      if (id.empty() || id != media_scope_id_) { ++media_offer_count_; media_scope_id_ = id; }
      media_scope_legacy_allowed_ = payload.value("legacy_bootstrap_allowed", media_offer_count_ == 1);
      control_transport_vehicle_capable_ = payload.value("control_transport_capability", "") == detail::kControlTransportCapability;
      emergency_stop_vehicle_capable_ = payload.value("emergency_stop_capability", "") == detail::kEmergencyStopCapability;
      feedback_transport_vehicle_capable_ = payload.value("feedback_transport_capability", "") == detail::kFeedbackTransportCapability;
      driver_ack_tolerance_ms_ = payload.contains("control_tolerance_ms") && payload.at("control_tolerance_ms").is_number_integer()
          ? std::clamp(payload.at("control_tolerance_ms").get<int>(), 0, 2000) : 0;
    }
  }
  return {{"session_id", session}, {"messages", messages}};
}

void DriverConsoleRuntime::validate_media_source_scope_locked(const Json& input) const {
  if (!input.contains("source_session_id") && !input.contains("source_control_session_generation")) return;
  if (!input.contains("source_session_id") || !input.at("source_session_id").is_string() ||
      !input.contains("source_control_session_generation") ||
      !input.at("source_control_session_generation").is_number_unsigned())
    throw std::invalid_argument("WebRTC source session scope is incomplete");
  if (input.at("source_session_id") != session_id_ ||
      input.at("source_control_session_generation").get<std::uint64_t>() != control_session_generation_)
    throw std::runtime_error("WebRTC source session changed");
}

void DriverConsoleRuntime::validate_media_negotiation_locked(const Json& input) const {
  if (media_scope_session_ != session_id_ || media_offer_count_ == 0) return;
  const auto id = input.value("media_negotiation_id", "");
  if (!id.empty() && !media_scope_id_.empty() && id != media_scope_id_)
    throw std::runtime_error("WebRTC negotiation changed; discard this old media request");
  // A retry requires both peers to identify the offer. Source session alone
  // cannot distinguish delayed responses to two offers in the same session.
  if ((!media_scope_legacy_allowed_ && id.empty()) ||
      (media_offer_count_ > 1 && (id.empty() || media_scope_id_.empty())))
    throw std::runtime_error("媒体信令版本不兼容：重试缺少协商标识。请保持车辆停止，统一更新控制端和车端包，重新打开控制页面并建立新会话。");
}

Json DriverConsoleRuntime::send_signaling_message(
    std::string_view type, const Json& payload, const Json* source_scope) {
  std::lock_guard send_lock(signaling_send_mutex_);
  std::string token;
  std::string session;
  std::string identity;
  std::string vehicle;
  std::uint64_t sequence = 0;
  {
    std::lock_guard lock(mutex_);
    if (session_id_.empty() || driver_token_.empty()) throw std::runtime_error("driver console is not connected");
    if (source_scope) validate_media_source_scope_locked(*source_scope);
    if (source_scope) validate_media_negotiation_locked(payload);
    token = driver_token_;
    session = session_id_;
    identity = driver_id();
    vehicle = vehicle_id_;
    sequence = ++sequence_;
  }
  const ProtocolMetadata metadata{
      kProtocolVersion, vehicle, identity, session, sequence, clock_.now_ms()};
  auto request = metadata.to_json();
  request["sender"] = identity;
  request["recipient"] = vehicle;
  request["token"] = token;
  request["type"] = type;
  request["payload"] = payload;
  auto exchange = [&]() -> Json {
    std::lock_guard websocket_lock(signaling_websocket_mutex_);
    if (!signaling_websocket_ || !signaling_websocket_->connected()) {
      throw std::runtime_error("websocket signaling is not connected");
    }
    signaling_websocket_->send_json(request);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
          deadline - std::chrono::steady_clock::now());
      const auto received = signaling_websocket_->receive_json(remaining);
      if (received.status == WebSocketReceiveStatus::Timeout) break;
      if (received.status == WebSocketReceiveStatus::Closed) {
        throw std::runtime_error("websocket signaling connection closed before acknowledgement");
      }
      if (received.message.contains("error")) {
        throw SignalingRejected(received.message.value("error", "websocket signaling rejected"));
      }
      if (received.message.value("event", "") == "signaling_messages") {
        append_websocket_messages(received.message);
        continue;
      }
      if (received.message.value("event", "") == "signaling_ack" &&
          received.message.value("type", "") == type &&
          (!received.message.contains("seq") || received.message.value("seq", std::uint64_t{0}) == sequence)) {
        return {
            {"queued", received.message.value("queued", 0)},
            {"transport", "websocket"},
            {"type", type},
            {"seq", sequence},
            {"message_id", received.message.value("message_id", "")},
            {"delivery_cursor", received.message.value("delivery_cursor", std::uint64_t{0})},
            {"duplicate", received.message.value("duplicate", false)},
            {"session_id", session}};
      }
    }
    throw std::runtime_error("websocket signaling acknowledgement timed out");
  };

  std::string first_failure;
  for (int attempt = 0; attempt < 2; ++attempt) {
    try {
      return exchange();
    } catch (const SignalingRejected& error) {
      throw std::runtime_error(error.what());
    } catch (const std::exception& error) {
      if (attempt != 0) {
        throw std::runtime_error(
            "websocket signaling retry failed after " + first_failure + ": " + error.what());
      }
      first_failure = error.what();
      {
        std::lock_guard websocket_lock(signaling_websocket_mutex_);
        if (signaling_websocket_) signaling_websocket_->close();
        signaling_websocket_.reset();
      }
      bool session_is_active = false;
      try {
        session_is_active = remote_session_is_active(session, token);
      } catch (const std::exception& authority_error) {
        throw std::runtime_error(
            std::string("signaling retry is unavailable; local session is retained pending verification: ") +
            authority_error.what());
      }
      if (!session_is_active) {
        reset_native_control_state();
        {
          std::lock_guard lock(mutex_);
          if (session_id_ == session) {
            clear_control_session_locked();
          }
        }
        close_signaling_websocket();
        throw std::runtime_error("signaling authority is no longer valid");
      }
      connect_signaling_websocket(session, token);
    }
  }
  throw std::logic_error("unreachable websocket signaling retry state");
}

Json DriverConsoleRuntime::send_media_capabilities(const Json& input) {
  if (!input.is_object() || !input.contains("codecs") || !input.at("codecs").is_array()) {
    throw std::invalid_argument("media capabilities must contain a codecs array");
  }
  Json codecs = Json::array();
  for (const auto& value : input.at("codecs")) {
    if (!value.is_string()) throw std::invalid_argument("media codec capability must be a string");
    auto codec = lower(value.get<std::string>());
    if (codec == "h265" || codec == "hevc" || codec == "h264" || codec == "avc") codecs.push_back(codec);
  }
  if (codecs.empty()) codecs.push_back("h264");
  return send_signaling_message("media_capabilities", {{"codecs", std::move(codecs)}});
}

Json DriverConsoleRuntime::ice_servers() {
  std::string token;
  std::string session;
  std::string identity;
  {
    std::lock_guard lock(mutex_);
    if (session_id_.empty() || driver_token_.empty()) throw std::runtime_error("driver console is not connected");
    token = driver_token_;
    session = session_id_;
    identity = driver_id();
  }
  return http_.get_json(
      signaling_http_url_ + "/sessions/" + http_.url_encode(session) + "/ice_servers?actor=" +
          http_.url_encode(identity),
      {{"X-Mine-Teleop-Driver-Token", token}});
}

Json DriverConsoleRuntime::send_media_fallback(const Json& input) {
  if (!input.is_object() || lower(input.value("codec", "")) != "h264") {
    throw std::invalid_argument("media fallback must request H.264");
  }
  Json payload{{"codec", "h264"}, {"reason", input.value("reason", "browser_decode_failure")}};
  if (input.contains("media_negotiation_id")) {
    if (!input["media_negotiation_id"].is_string() || input["media_negotiation_id"].get_ref<const std::string&>().size() > 128)
      throw std::invalid_argument("WebRTC negotiation identity is invalid");
    if (input["media_negotiation_id"] != "") payload["media_negotiation_id"] = input["media_negotiation_id"];
  }
  return send_signaling_message("media_fallback", payload, &input);
}

Json DriverConsoleRuntime::send_webrtc_answer(const Json& input) {
  if (!input.is_object() || input.value("type", "") != "answer" || input.value("sdp", "").empty()) {
    throw std::invalid_argument("WebRTC answer must contain type=answer and SDP");
  }
  Json payload{{"type", "answer"}, {"sdp", input.at("sdp")}};
  if (input.contains("media_negotiation_id")) {
    if (!input["media_negotiation_id"].is_string() || input["media_negotiation_id"].get_ref<const std::string&>().size() > 128)
      throw std::invalid_argument("WebRTC negotiation identity is invalid");
    if (input["media_negotiation_id"] != "") payload["media_negotiation_id"] = input["media_negotiation_id"];
  }
  return send_signaling_message("webrtc_answer", payload, &input);
}

Json DriverConsoleRuntime::send_webrtc_ice_candidate(const Json& input) {
  auto candidate = input.contains("candidate") && input.at("candidate").is_object() ? input.at("candidate") : input;
  if (!candidate.is_object() || candidate.value("candidate", "").empty()) {
    throw std::invalid_argument("WebRTC ICE candidate is required");
  }
  if (input.contains("media_negotiation_id")) {
    if (!input["media_negotiation_id"].is_string() || input["media_negotiation_id"].get_ref<const std::string&>().size() > 128)
      throw std::invalid_argument("WebRTC negotiation identity is invalid");
    if (input["media_negotiation_id"] != "") candidate["media_negotiation_id"] = input["media_negotiation_id"];
  }
  return send_signaling_message("ice_candidate", candidate, &input);
}

Json DriverConsoleRuntime::ingest_webrtc_metrics(const Json& input) {
  if (!input.is_object()) throw std::invalid_argument("WebRTC metrics must be an object");
  const auto connection_state = required_string(input, "connection_state");
  const auto connection_method = required_string(input, "connection_method");
  static const std::unordered_set<std::string> allowed_states{
      "new", "connecting", "connected", "disconnected", "failed", "closed"};
  static const std::unordered_set<std::string> allowed_methods{"unknown", "direct", "STUN", "TURN"};
  if (!allowed_states.contains(connection_state)) throw std::invalid_argument("invalid WebRTC connection state");
  if (!allowed_methods.contains(connection_method)) throw std::invalid_argument("invalid WebRTC connection method");
  if (!input.contains("turn_in_use") || !input.at("turn_in_use").is_boolean()) {
    throw std::invalid_argument("turn_in_use must be a boolean");
  }
  const auto turn_in_use = input.at("turn_in_use").get<bool>();
  if (turn_in_use != (connection_method == "TURN")) {
    throw std::invalid_argument("TURN usage does not match the WebRTC connection method");
  }
  const auto time_sync = input.value("time_sync", Json::object());
  if (!time_sync.is_object()) throw std::invalid_argument("time_sync must be an object");
  const auto time_sync_synchronized = time_sync.value("synchronized", false);
  const auto uncertainty_ms = time_sync.value("uncertainty_ms", std::int64_t{0});
  if (uncertainty_ms < 0) throw std::invalid_argument("time_sync uncertainty must be non-negative");
  const auto time_sync_acceptable = time_sync_synchronized && uncertainty_ms <= config_.max_time_sync_uncertainty_ms;
  const auto report_key = connection_state + "\n" + connection_method + "\n" +
      (turn_in_use ? "turn" : "not-turn") + "\n" + (time_sync_acceptable ? "time-ok" : "time-anomaly");
  const auto received_at_ms = now_ms();
  std::string session;
  std::string token;
  std::string audit_key;
  bool should_report = false;
  {
    std::lock_guard lock(mutex_);
    validate_media_source_scope_locked(input);
    validate_media_negotiation_locked(input);
    webrtc_metrics_ = input;
    webrtc_metrics_["received_at_ms"] = received_at_ms;
    audit_key = session_id_ + "\n" + report_key;
    if (!session_id_.empty() && !driver_token_.empty() && audit_key != last_webrtc_audit_key_) {
      session = session_id_;
      token = driver_token_;
      last_webrtc_audit_key_ = audit_key;
      should_report = true;
    }
  }
  Json response = {{"accepted", true}, {"received_at_ms", received_at_ms}, {"reported", false}};
  if (!should_report) return response;
  try {
    const auto reported = http_.post_json_response(
        signaling_http_url_ + "/sessions/" + http_.url_encode(session) + "/webrtc_connection",
        {{"actor", driver_id()},
         {"token", token},
         {"connection_state", connection_state},
         {"connection_method", connection_method},
         {"turn_in_use", turn_in_use},
         {"time_sync_synchronized", time_sync_synchronized},
         {"time_sync_acceptable", time_sync_acceptable},
         {"time_sync_uncertainty_ms", uncertainty_ms},
         {"sampled_at_utc_ms", received_at_ms}});
    response["reported"] = true;
    response["audit_event"] = reported.value("event", "");
  } catch (const std::exception& error) {
    {
      std::lock_guard lock(mutex_);
      if (last_webrtc_audit_key_ == audit_key) last_webrtc_audit_key_.clear();
    }
    response["report_error"] = error.what();
  }
  return response;
}

Json DriverConsoleRuntime::control_limits() const {
  std::lock_guard lock(mutex_);
  const auto service_brake = service_brake_limit_.load();
  const auto hard_brake = hard_brake_limit_.load();
  return {
      {"service_brake", service_brake},
      {"hard_brake", hard_brake},
      {"max_brake", hard_brake},
  };
}

Json DriverConsoleRuntime::control_profile_locked() const {
  return {
      {"profile_version", kSessionControlProfileVersion},
      {"target_speed_kph", target_speed_kph_},
      {"max_motor_torque_nm", max_motor_torque_nm_},
      {"max_brake_pressure_bar", max_brake_pressure_bar_},
      {"service_brake_pressure_bar", service_brake_pressure_bar_},
      {"hard_brake_pressure_bar", hard_brake_pressure_bar_},
      {"max_steering_angle_deg", max_steering_angle_deg_},
      {"speed_pid_kp", speed_pid_kp_},
      {"speed_pid_ki", speed_pid_ki_},
      {"speed_pid_kd", speed_pid_kd_},
      {"speed_pid_derivative_filter_tau_ms", speed_pid_derivative_filter_tau_ms_},
      {"speed_pid_max_dt_ms", speed_pid_max_dt_ms_},
      {"motor_torque_rise_rate_nm_per_s", motor_torque_rise_rate_nm_per_s_},
      {"parking_idle_timeout_ms", parking_idle_timeout_ms_},
      {"consecutive_late_frame_limit", consecutive_late_frame_limit_},
      {"critical_camera_stale_brake_ms", critical_camera_stale_brake_ms_},
      {"control_recovery_timeout_ms", control_recovery_timeout_ms_},
      {"initialized", control_profile_initialized_},
      {"last_prepared_seq", last_control_profile_prepared_seq_},
  };
}

void DriverConsoleRuntime::clear_control_session_locked() {
  session_id_.clear();
  control_token_.clear();
  control_token_expires_at_ms_ = 0;
  control_token_renew_at_ms_ = 0;
  sequence_ = 0;
  reset_control_profile_locked();
  connected_at_ms_ = 0;
}

void DriverConsoleRuntime::reset_control_profile_locked() {
  target_speed_kph_ = config_.control_limits.initial_target_speed_kph;
  max_motor_torque_nm_ = config_.control_limits.initial_max_motor_torque_nm;
  max_brake_pressure_bar_ = config_.control_limits.initial_max_brake_pressure_bar;
  service_brake_pressure_bar_ = config_.control_limits.initial_service_brake_pressure_bar;
  hard_brake_pressure_bar_ = config_.control_limits.initial_hard_brake_pressure_bar;
  max_steering_angle_deg_ = config_.control_limits.initial_max_steering_angle_deg;
  speed_pid_kp_ = 0.0;
  speed_pid_ki_ = 0.0;
  speed_pid_kd_ = 0.0;
  speed_pid_derivative_filter_tau_ms_ = 0.0;
  speed_pid_max_dt_ms_ = 0;
  motor_torque_rise_rate_nm_per_s_ = 0.0;
  parking_idle_timeout_ms_ = 500;
  consecutive_late_frame_limit_ = 3;
  critical_camera_stale_brake_ms_ = 500;
  control_recovery_timeout_ms_ = 5000;
  control_profile_initialized_ = false;
  service_brake_limit_.store(
      max_brake_pressure_bar_ > 0.0 ? service_brake_pressure_bar_ / max_brake_pressure_bar_ : 0.0);
  hard_brake_limit_.store(
      max_brake_pressure_bar_ > 0.0 ? hard_brake_pressure_bar_ / max_brake_pressure_bar_ : 0.0);
  last_control_profile_prepared_seq_ = 0;
}

Json DriverConsoleRuntime::control_profile() const {
  std::lock_guard lock(mutex_);
  return control_profile_locked();
}

Json DriverConsoleRuntime::prepare_control_profile(const Json& input) {
  if (config_.receive_only) throw std::runtime_error("control is disabled in receive-only mode");
  if (!input.is_object()) {
    throw std::invalid_argument("control profile requires an object");
  }
  for (const auto* field : {
           "target_speed_kph",
           "max_motor_torque_nm",
           "max_brake_pressure_bar",
           "service_brake_pressure_bar",
           "hard_brake_pressure_bar",
           "max_steering_angle_deg",
           "speed_pid_kp",
           "speed_pid_ki",
           "speed_pid_kd",
           "speed_pid_derivative_filter_tau_ms",
           "speed_pid_max_dt_ms",
           "motor_torque_rise_rate_nm_per_s",
           "parking_idle_timeout_ms",
           "consecutive_late_frame_limit", "critical_camera_stale_brake_ms", "control_recovery_timeout_ms"}) {
    if (!input.contains(field) || !input.at(field).is_number()) {
      throw std::invalid_argument(std::string("control profile requires numeric ") + field);
    }
  }
  if (!input.contains("profile_version") || !input.at("profile_version").is_number_integer() ||
      input.at("profile_version").get<int>() != kSessionControlProfileVersion) {
    throw std::invalid_argument("control profile requires profile_version 7");
  }
  if (input.size() != 17) {
    throw std::invalid_argument("control profile must contain exactly the V7 fields");
  }
  if (!input.at("parking_idle_timeout_ms").is_number_integer() ||
      input.at("parking_idle_timeout_ms") < 0 || input.at("parking_idle_timeout_ms") > 1000)
    throw std::invalid_argument("parking_idle_timeout_ms must be an integer");
  if (!input.at("consecutive_late_frame_limit").is_number_integer() ||
      input.at("consecutive_late_frame_limit") < 1 || input.at("consecutive_late_frame_limit") > 5)
    throw std::invalid_argument("consecutive_late_frame_limit must be an integer in [1, 5]");
  for (const auto field : {"critical_camera_stale_brake_ms", "control_recovery_timeout_ms"})
    if (!input.at(field).is_number_integer()) throw std::invalid_argument(std::string(field) + " must use integer milliseconds");
  if (input.at("critical_camera_stale_brake_ms") < 100 || input.at("critical_camera_stale_brake_ms") > 3000 ||
      input.at("control_recovery_timeout_ms") < 1000 || input.at("control_recovery_timeout_ms") > 30000)
    throw std::invalid_argument("critical camera timing is outside its allowed range");
  const auto stale_brake_ms = input.at("critical_camera_stale_brake_ms").get<int>();
  const auto recovery_timeout_ms = input.at("control_recovery_timeout_ms").get<int>();
  if (stale_brake_ms < 100 || stale_brake_ms > 3000 || recovery_timeout_ms < 1000 || recovery_timeout_ms > 30000)
    throw std::invalid_argument("critical camera timing is outside its allowed range");
  const auto consecutive_late_frame_limit = input.at("consecutive_late_frame_limit").get<int>();
  const auto parking_idle_timeout_ms = input.at("parking_idle_timeout_ms").get<int>();
  if (parking_idle_timeout_ms < 0 || parking_idle_timeout_ms > 1000)
    throw std::invalid_argument("parking_idle_timeout_ms must be in [0, 1000]");
  const auto target_speed_kph = input.at("target_speed_kph").get<double>();
  const auto max_motor_torque_nm = input.at("max_motor_torque_nm").get<double>();
  const auto max_brake_pressure_bar = input.at("max_brake_pressure_bar").get<double>();
  const auto service_brake_pressure_bar = input.at("service_brake_pressure_bar").get<double>();
  const auto hard_brake_pressure_bar = input.at("hard_brake_pressure_bar").get<double>();
  const auto max_steering_angle_deg = input.at("max_steering_angle_deg").get<double>();
  const auto speed_pid_kp = input.at("speed_pid_kp").get<double>();
  const auto speed_pid_ki = input.at("speed_pid_ki").get<double>();
  const auto speed_pid_kd = input.at("speed_pid_kd").get<double>();
  const auto speed_pid_derivative_filter_tau_ms =
      input.at("speed_pid_derivative_filter_tau_ms").get<double>();
  if (!input.at("speed_pid_max_dt_ms").is_number_integer()) {
    throw std::invalid_argument("speed_pid_max_dt_ms must be an integer");
  }
  const auto speed_pid_max_dt_ms = input.at("speed_pid_max_dt_ms").get<int>();
  const auto motor_torque_rise_rate_nm_per_s =
      input.at("motor_torque_rise_rate_nm_per_s").get<double>();
  if (!std::isfinite(target_speed_kph) || target_speed_kph < 0.0 ||
      target_speed_kph > 72.0 || !std::isfinite(max_motor_torque_nm) ||
      max_motor_torque_nm < 0.0 || max_motor_torque_nm > 640.0 ||
      !std::isfinite(max_brake_pressure_bar) || max_brake_pressure_bar < 0.0 ||
      max_brake_pressure_bar > 327.6 || !std::isfinite(service_brake_pressure_bar) ||
      !std::isfinite(hard_brake_pressure_bar) || service_brake_pressure_bar < 0.0 ||
      service_brake_pressure_bar > hard_brake_pressure_bar ||
      hard_brake_pressure_bar > max_brake_pressure_bar ||
      !std::isfinite(max_steering_angle_deg) || max_steering_angle_deg < 0.0 ||
      max_steering_angle_deg > 30.0 || !std::isfinite(speed_pid_kp) ||
      speed_pid_kp <= 0.0 || speed_pid_kp > 100.0 ||
      !std::isfinite(speed_pid_ki) || speed_pid_ki < 0.0 || speed_pid_ki > 100.0 ||
      !std::isfinite(speed_pid_kd) || speed_pid_kd < 0.0 || speed_pid_kd > 100.0 ||
      !std::isfinite(speed_pid_derivative_filter_tau_ms) ||
      speed_pid_derivative_filter_tau_ms < 0.0 ||
      speed_pid_derivative_filter_tau_ms > 2000.0 ||
      speed_pid_max_dt_ms < 20 || speed_pid_max_dt_ms > 200 ||
      !std::isfinite(motor_torque_rise_rate_nm_per_s) ||
      motor_torque_rise_rate_nm_per_s < 0.0 ||
      motor_torque_rise_rate_nm_per_s > 32000.0) {
    throw std::invalid_argument(
        "control profile V4 values are outside the controller schema bounds");
  }

  std::lock_guard lock(mutex_);
  if (driver_token_.empty() || session_id_.empty() || control_token_.empty()) {
    throw std::runtime_error("driver console is not connected");
  }
  target_speed_kph_ = target_speed_kph;
  max_motor_torque_nm_ = max_motor_torque_nm;
  max_brake_pressure_bar_ = max_brake_pressure_bar;
  service_brake_pressure_bar_ = service_brake_pressure_bar;
  hard_brake_pressure_bar_ = hard_brake_pressure_bar;
  max_steering_angle_deg_ = max_steering_angle_deg;
  speed_pid_kp_ = speed_pid_kp;
  speed_pid_ki_ = speed_pid_ki;
  speed_pid_kd_ = speed_pid_kd;
  speed_pid_derivative_filter_tau_ms_ = speed_pid_derivative_filter_tau_ms;
  speed_pid_max_dt_ms_ = speed_pid_max_dt_ms;
  motor_torque_rise_rate_nm_per_s_ = motor_torque_rise_rate_nm_per_s;
  parking_idle_timeout_ms_ = parking_idle_timeout_ms;
  consecutive_late_frame_limit_ = consecutive_late_frame_limit;
  critical_camera_stale_brake_ms_ = stale_brake_ms;
  control_recovery_timeout_ms_ = recovery_timeout_ms;
  control_profile_initialized_ = true;
  service_brake_limit_.store(
      max_brake_pressure_bar > 0.0 ? service_brake_pressure_bar / max_brake_pressure_bar : 0.0);
  hard_brake_limit_.store(
      max_brake_pressure_bar > 0.0 ? hard_brake_pressure_bar / max_brake_pressure_bar : 0.0);
  const auto sequence = ++sequence_;
  last_control_profile_prepared_seq_ = sequence;
  auto request = ProtocolMetadata{
      kProtocolVersion,
      vehicle_id_,
      driver_id(),
      session_id_,
      sequence,
      clock_.now_ms()}.to_json();
  request["type"] = "session_control_profile";
  request["control_token"] = control_token_;
  request["profile_version"] = kSessionControlProfileVersion;
  request["parking_idle_timeout_ms"] = parking_idle_timeout_ms;
  request["consecutive_late_frame_limit"] = consecutive_late_frame_limit;
  request["critical_camera_stale_brake_ms"] = stale_brake_ms;
  request["control_recovery_timeout_ms"] = recovery_timeout_ms;
  request["target_speed_kph"] = target_speed_kph;
  request["max_motor_torque_nm"] = max_motor_torque_nm;
  request["max_brake_pressure_bar"] = max_brake_pressure_bar;
  request["service_brake_pressure_bar"] = service_brake_pressure_bar;
  request["hard_brake_pressure_bar"] = hard_brake_pressure_bar;
  request["max_steering_angle_deg"] = max_steering_angle_deg;
  request["speed_pid_kp"] = speed_pid_kp;
  request["speed_pid_ki"] = speed_pid_ki;
  request["speed_pid_kd"] = speed_pid_kd;
  request["speed_pid_derivative_filter_tau_ms"] =
      speed_pid_derivative_filter_tau_ms;
  request["speed_pid_max_dt_ms"] = speed_pid_max_dt_ms;
  request["motor_torque_rise_rate_nm_per_s"] = motor_torque_rise_rate_nm_per_s;
  return {
      {"prepared", true},
      {"transport", "webrtc_data_channel"},
      {"delivery_state", "browser_data_channel_pending"},
      {"request", std::move(request)},
      {"control_profile", control_profile_locked()},
  };
}

Json DriverConsoleRuntime::set_control_limits(const Json&) {
  throw std::runtime_error(
      "legacy POST /api/control-limits is retired; use authenticated /api/control-profile");
}

Json DriverConsoleRuntime::send_control(const Json& input) {
  static_cast<void>(input);
  throw std::runtime_error(
      "legacy browser control packet preparation is retired; use /api/control-intent");
}

Json DriverConsoleRuntime::update_control_intent(const Json& input, const HttpRequest* request) {
  if (config_.receive_only) throw std::runtime_error("control is disabled in receive-only mode");
  const auto entered_at = monotonic_now_ms();
  const auto received_at = request ? request->received_at_monotonic_ms.value_or(entered_at) : entered_at;
  std::int64_t update_lock_wait_ms = 0, runtime_lock_wait_ms = 0, applied_at = entered_at;
  if (!input.is_object()) throw std::invalid_argument("control intent must be an object");
  const auto expected_session_id = required_string(input, "session_id");
  const auto expected_session_generation = required_uint64(input, "session_generation");
  std::optional<std::uint64_t> expected_ui_control_epoch;
  if (input.contains("ui_control_epoch")) {
    const auto& epoch = input.at("ui_control_epoch");
    if (!epoch.is_number_unsigned() &&
        !(epoch.is_number_integer() && epoch.get<std::int64_t>() >= 0)) {
      throw std::invalid_argument("ui_control_epoch must be a non-negative integer");
    }
    expected_ui_control_epoch = epoch.get<std::uint64_t>();
  }
  if (input.contains("takeover") && !input.at("takeover").is_boolean()) {
    throw std::invalid_argument("takeover must be a boolean");
  }
  const bool takeover = input.value("takeover", false);
  NativeControlIntent intent;
  intent.ui_instance_id = required_string(input, "ui_instance_id");
  intent.intent_seq = required_uint64(input, "intent_seq");
  intent.gear = required_string(input, "gear");
  try {
    intent.steering = input.at("steering").get<double>();
    intent.throttle = input.at("throttle").get<double>();
    intent.brake = input.at("brake").get<double>();
    intent.estop = input.value("estop", false);
    intent.operator_input_held = input.value("operator_input_held", false);
    intent.critical_video_ready = input.value("critical_video_ready", true);
    if (!intent.estop && !input.contains("critical_video_sample_healthy")) {
      throw std::invalid_argument("critical_video_sample_healthy is required; refresh the control page");
    }
    intent.critical_video_sample_healthy = !intent.estop && input.value("critical_video_sample_healthy", false);
    if (input.contains("critical_video_transient")) {
      if (!input.at("critical_video_transient").is_boolean())
        throw std::invalid_argument("critical_video_transient must be a boolean");
      intent.critical_video_transient = !intent.estop && input.at("critical_video_transient").get<bool>();
    }
    if (!intent.estop) {
      for (const auto* field : {"critical_video_bad_sample_revision", "critical_video_brake_revision"}) {
        const auto& revision = input.at(field);
        if (!revision.is_number_unsigned() &&
            !(revision.is_number_integer() && revision.get<std::int64_t>() >= 0))
          throw std::invalid_argument(std::string(field) + " must be a non-negative integer");
      }
      intent.critical_video_bad_sample_revision = input.at("critical_video_bad_sample_revision").get<std::uint64_t>();
      intent.critical_video_brake_revision = input.at("critical_video_brake_revision").get<std::uint64_t>();
    }
  } catch (const Json::exception& error) {
    throw std::invalid_argument(std::string("invalid control intent: ") + error.what());
  }
  intent.validate();
  NativeControlIntentUpdate result;
  {
    const auto lock_started = monotonic_now_ms();
    std::lock_guard update_lock(native_control_update_mutex_);
    update_lock_wait_ms = monotonic_now_ms() - lock_started;
    {
      const auto runtime_lock_started = monotonic_now_ms();
      std::lock_guard lock(mutex_);
      runtime_lock_wait_ms = monotonic_now_ms() - runtime_lock_started;
      if (logout_scope_reserved_ && !intent.estop) {
        throw Conflict("安全退出正在释放当前会话，禁止更新或接管输入", "driver_disconnect_in_progress");
      }
      if (session_id_.empty() || driver_token_.empty() || control_token_.empty()) {
        throw std::runtime_error("driver console is not connected");
      }
      if (session_id_ != expected_session_id ||
          control_session_generation_ != expected_session_generation) {
        throw std::runtime_error(
            "control intent belongs to a stale or different native control session");
      }
    }
    const auto apply_started_at = monotonic_now_ms();
    result = native_control_intent_.update(
        intent, received_at, expected_ui_control_epoch, takeover, apply_started_at);
    if (result.accepted && !result.duplicate && intent.estop) {
      // The accepted native latch and its DC publication must not wait for a
      // prior ordinary WSS operation on the periodic sender thread.
      static_cast<void>(publish_native_emergency_locked(native_control_intent_.sample(monotonic_now_ms()),
          Json(nullptr), expected_session_generation));
    }
    applied_at = monotonic_now_ms();
  }
  const Json timing = {{"timestamp_scope", "local_http_received_to_intent_applied"},
      {"before_handler_ms", std::max<std::int64_t>(0, entered_at - received_at)},
      {"update_mutex_wait_ms", update_lock_wait_ms}, {"runtime_mutex_wait_ms", runtime_lock_wait_ms},
      {"handler_ms", monotonic_now_ms() - entered_at},
      {"receive_to_apply_ms", std::max<std::int64_t>(0, applied_at - received_at)}};
  if (native_control_trace_) {
    const auto sample = native_control_intent_.sample(monotonic_now_ms());
    native_control_trace_->enqueue({{"stage", "intent_received"}, {"trace_session_id", expected_session_id},
        {"intent_seq", intent.intent_seq}, {"stored_intent_seq", sample.intent.intent_seq}, {"accepted", result.accepted}, {"reason", result.reason},
        {"intent_age_ms", sample.age_ms}, {"intent_lease_ms", native_control_intent_.lease_ms()},
        {"requires_fresh_input", result.requires_fresh_input},
        {"ui_control_epoch", result.ui_control_epoch},
        {"accepted_sample_id", result.accepted_sample_id},
        {"accepted_refresh_sample_id", result.accepted_refresh_sample_id},
        {"refresh_sample_id", result.refresh_sample_id},
        {"consecutive_refresh_anomalies", result.consecutive_refresh_anomalies},
        {"refresh_sample_healthy", result.refresh_sample_healthy},
        {"takeover", takeover}, {"ui_instance_id", intent.ui_instance_id},
        {"critical_video_ready", intent.critical_video_ready},
        {"critical_video_sample_healthy", intent.critical_video_sample_healthy},
        {"critical_video_transient", intent.critical_video_transient},
        {"received_at_monotonic_ms", received_at}, {"applied_at_monotonic_ms", applied_at},
        {"local_http_timing", timing}});
  }
  if (result.accepted && intent.estop) {
    native_control_estop_wakeup_.store(true);
    wake_native_control_sender();
  }
  return {
      {"accepted", result.accepted},
      {"duplicate", result.duplicate},
      {"requires_fresh_input", result.requires_fresh_input},
      {"preserve_brake_during_rearm", result.preserve_brake_during_rearm},
      {"rearm_control_status_seq", native_control_rearm_status_seq_.load()},
      {"vehicle_accepted_command_seq", native_control_vehicle_accepted_command_seq_.load()},
      {"reason", result.reason},
      {"intent_seq", intent.intent_seq},
      {"session_id", expected_session_id},
      {"session_generation", expected_session_generation},
      {"ui_control_epoch", result.ui_control_epoch},
      {"accepted_sample_id", result.accepted_sample_id},
      {"accepted_refresh_sample_id", result.accepted_refresh_sample_id},
      {"refresh_sample_id", result.refresh_sample_id},
      {"consecutive_refresh_anomalies", result.consecutive_refresh_anomalies},
      {"refresh_sample_healthy", result.refresh_sample_healthy},
      {"lease_ms", native_control_intent_.lease_ms()},
      {"transport", "native_signaling_websocket"},
      {"delivery_state", "native_periodic_sender_owned"},
      {"local_http_timing", timing},
  };
}

DriverTimeSyncSnapshot DriverConsoleRuntime::time_sync_snapshot() {
  return {clock_.status()};
}

Json DriverConsoleRuntime::status(bool omit_signaling_socket) {
  // Monitoring is a local snapshot. Network time samples and authority
  // renewal belong to their workers and must not delay input-lease refresh.
  bool websocket_connected = false;
  std::uint64_t websocket_reconnects = 0;
  std::uint64_t delivery_cursor = 0;
  std::size_t pending_deliveries = 0;
  if (!omit_signaling_socket) {
    std::lock_guard websocket_lock(signaling_websocket_mutex_);
    websocket_connected = signaling_websocket_ && signaling_websocket_->connected();
    websocket_reconnects = signaling_websocket_reconnects_;
    delivery_cursor = signaling_delivery_cursor_;
    pending_deliveries = pending_websocket_messages_.size();
  }
  bool native_control_websocket_connected = false;
  std::uint64_t native_control_last_ack_seq = 0;
  std::int64_t native_control_next_connect_monotonic_ms = 0;
  std::int64_t native_control_unacknowledged_age_ms = 0;
  std::int64_t native_control_ack_stall_age_ms = 0;
  std::optional<std::int64_t> native_control_ack_rtt_anomaly_since;
  std::size_t native_control_unacknowledged_count = 0;
  int native_control_reconnect_delay_ms = 0;
  bool native_control_ack_braking_wait = false;
  bool native_control_capabilities_verified = false;
  std::int64_t native_control_ack_recovery_deadline_ms = 0;
  std::int64_t native_control_last_ack_packet_age_ms = 0;
  Json vehicle_result_latency;
  Json control_transport_status;
  std::string observed_session;
  std::uint64_t observed_generation = 0;
  std::int64_t native_ack_receive_age_ms = -1;
  {
    std::lock_guard websocket_lock(control_signaling_websocket_mutex_);
    { std::lock_guard state_lock(mutex_);
      observed_session = session_id_; observed_generation = control_session_generation_; }
    const auto last_ack_received = native_control_last_ack_received_monotonic_ms_.load();
    if (last_ack_received > 0) native_ack_receive_age_ms = std::max<std::int64_t>(0, monotonic_now_ms() - last_ack_received);
    native_control_websocket_connected =
        control_signaling_websocket_ && control_signaling_websocket_->connected();
    native_control_last_ack_seq = control_signaling_last_ack_seq_;
    native_control_next_connect_monotonic_ms =
        control_signaling_next_connect_monotonic_ms_;
    native_control_unacknowledged_age_ms =
        control_signaling_ack_window_.oldest_age_ms(monotonic_now_ms());
    native_control_ack_stall_age_ms =
        control_signaling_ack_window_.stall_age_ms(monotonic_now_ms());
    native_control_unacknowledged_count = control_signaling_ack_window_.pending_count();
    native_control_reconnect_delay_ms = control_signaling_reconnect_delay_ms_;
    native_control_ack_braking_wait = control_signaling_ack_recovery_.waiting();
    native_control_ack_rtt_anomaly_since = control_signaling_ack_recovery_.rtt_anomaly_since();
    native_control_capabilities_verified = control_signaling_capabilities_verified_;
    native_control_ack_recovery_deadline_ms = control_signaling_ack_recovery_.deadline();
    native_control_last_ack_packet_age_ms = control_signaling_ack_window_.last_ack_packet_age_ms();
    control_transport_status = control_transport_sender_.status();
    control_transport_status["enabled"] = true;
    control_transport_status["mode"] = config_.control_transport_mode;
    control_transport_status["experimental_enabled"] = config_.enable_experimental_control_transport;
    control_transport_status["cloud_capable"] = control_transport_cloud_capable_;
    control_transport_status["dc_network_path"] = control_transport_dc_network_path_;
    control_transport_status["dc_ready"] = control_transport_dc_ready_;
    { std::lock_guard state_lock(mutex_);
      control_transport_status["vehicle_capable"] = control_transport_vehicle_capable_;
      control_transport_status["session_key_present"] = control_transport_mac_key_.size() >= 32; }
    control_transport_status["cloud_authority_required"] = !config_.enable_experimental_direct_authority;
    control_transport_status["feedback_transport"] = feedback_transport_sender_.status();
    { std::lock_guard authority_lock(direct_authority_mutex_);
      control_transport_status["direct_authority"] = direct_authority_.status(monotonic_now_ms()); }
    control_transport_status["direct_authority"]["continuation_available"] = direct_control_continuation_available_locked();
    const auto result = control_vehicle_result_latency_.snapshot();
    const auto now = monotonic_now_ms();
    vehicle_result_latency = {
        {"method", "native_dispatch_to_vehicle_result_received"},
        {"command_path", result.last ? Json(result.last->data_channel ? "dc" : "wss") : Json(nullptr)},
        {"feedback_path", result.last ? Json(result.last->feedback_data_channel ? "dc" : "wss") : Json(nullptr)},
        {"includes_cloud_piggyback_wait", result.last ? Json(result.last->piggyback_return) : Json(nullptr)},
        {"physical_execution_confirmed", false},
        {"last_accepted_command_seq", result.last_accepted ? Json(result.last_accepted->command_seq) : Json(nullptr)},
        {"last_accepted_result_age_ms", result.last_accepted && now >= result.last_accepted->received_monotonic_ms
            ? Json(now - result.last_accepted->received_monotonic_ms) : Json(nullptr)},
        {"command_seq", result.last ? Json(result.last->command_seq) : Json(nullptr)},
        {"intent_seq", result.last ? Json(result.last->intent_seq) : Json(nullptr)},
        {"round_trip_ms", result.last ? Json(result.last->round_trip_ms) : Json(nullptr)},
        {"accepted", result.last ? Json(result.last->accepted) : Json(nullptr)},
        {"result_age_ms", result.last && now >= result.last->received_monotonic_ms
            ? Json(now - result.last->received_monotonic_ms) : Json(nullptr)},
        {"samples_total", result.samples},
        {"retained_sends", result.retained_sends},
        {"retention_limit", detail::VehicleResultLatencyWindow::kCapacity},
        {"evicted_sends_total", result.evicted_sends},
        {"uncorrelated_results_total", result.uncorrelated_results},
        {"invalid_timing_total", result.invalid_timing}};
  }
  const auto native_sample = native_control_intent_.sample(monotonic_now_ms());
  std::string native_control_last_error;
  {
    std::lock_guard status_lock(native_control_status_mutex_);
    native_control_last_error = native_control_last_error_;
  }
  std::lock_guard lock(mutex_);
  if (observed_session != session_id_ || observed_generation != control_session_generation_) {
    // A status request can straddle a session replacement after releasing the
    // socket lock. Do not attach the old measurement to the new generation.
    native_control_last_ack_seq = 0; native_ack_receive_age_ms = -1;
    vehicle_result_latency = nullptr;
  }
  return {
      {"runtime", "cpp"},
      {"driver_id", driver_id()},
      {"vehicle_id", vehicle_id_},
      {"authenticated", !driver_token_.empty()},
      {"driver_token_expires_at_utc_ms", driver_token_expires_at_ms_},
      {"signaling_service_instance_id", signaling_service_instance_id_},
      {"signaling_restart_recoveries", signaling_restart_recoveries_},
      {"signaling_available", signaling_available_},
      {"connected", !session_id_.empty()},
      {"pending_mobile_approval", pending_mobile_approval_},
      {"connect_cancellation_generation", connect_cancellation_generation_.load()},
      {"connect_operation_generation", connect_cancellation_generation_.load()},
      {"pending_connect_ui_instance_id", pending_connect_ui_instance_id_},
      {"disconnect_in_progress", logout_scope_reserved_},
      {"session_id", session_id_},
      {"session_creator_ui_instance_id", session_id_.empty() ? "" : session_creator_ui_instance_id_},
      {"control_session_generation", control_session_generation_},
      {"control_token_expires_at_utc_ms", control_token_expires_at_ms_},
      {"sequence", sequence_},
      {"connected_at_ms", connected_at_ms_},
      {"last_control_prepared_at_utc_ms", last_control_prepared_at_utc_ms_},
      {"control_commands_prepared_total", control_commands_prepared_total_},
      {"signaling_transport", "websocket"},
      {"signaling_socket_snapshot_available", !omit_signaling_socket},
      {"signaling_websocket_connected", omit_signaling_socket ? Json(nullptr) : Json(websocket_connected)},
      {"signaling_websocket_reconnects", omit_signaling_socket ? Json(nullptr) : Json(websocket_reconnects)},
      {"signaling_delivery_cursor", omit_signaling_socket ? Json(nullptr) : Json(delivery_cursor)},
      {"pending_signaling_deliveries", omit_signaling_socket ? Json(nullptr) : Json(pending_deliveries)},
      {"native_control",
       {{"transport", control_transport_status.value("path", "wss") == "dc" ? "native_webrtc_data_channel_bridge" : "native_signaling_websocket"},
        {"cloud_capabilities_verified", native_control_capabilities_verified},
        {"session_generation", control_session_generation_},
        {"rate_hz", config_.rate_hz},
        {"intent_lease_ms", native_control_intent_.lease_ms()},
        {"intent_active", native_sample.active},
        {"intent_fresh", native_sample.fresh},
        {"intent_age_ms", native_sample.age_ms},
        {"ui_control_epoch", native_sample.ui_control_epoch},
        {"owner_ui_instance_id", native_sample.owner_ui_instance_id},
        {"accepted_sample_id", native_sample.accepted_sample_id},
        {"accepted_refresh_sample_id", native_sample.accepted_refresh_sample_id},
        {"refresh_sample_id", native_sample.refresh_sample_id},
        {"consecutive_refresh_anomalies", native_sample.consecutive_refresh_anomalies},
        {"refresh_sample_healthy", native_sample.refresh_sample_healthy},
        {"requires_fresh_input", native_sample.requires_fresh_input},
        {"effective_intent_seq", native_sample.intent.intent_seq},
        {"effective_gear", native_sample.intent.gear},
        {"effective_steering", native_sample.intent.steering},
        {"effective_throttle", native_sample.intent.throttle},
        {"effective_brake", native_sample.intent.brake},
        {"effective_estop", native_sample.intent.estop},
        {"mock_control_diagnostic", config_.mock_control_diagnostic},
        {"critical_video_required", !config_.mock_control_diagnostic},
        {"effective_critical_video_ready", native_sample.intent.critical_video_ready},
        {"effective_critical_video_sample_healthy", native_sample.intent.critical_video_sample_healthy},
        {"effective_critical_video_transient", native_sample.intent.critical_video_transient},
        {"transient_hold",
         {{"negotiated", true},
          {"ack_rtt_anomaly_active", native_control_ack_rtt_anomaly_since.has_value()},
          {"ack_rtt_anomaly_ms", native_control_ack_rtt_anomaly_since
              ? Json(std::max<std::int64_t>(0, monotonic_now_ms() - *native_control_ack_rtt_anomaly_since)) : Json(nullptr)},
          {"ack_stall_ms", native_control_ack_stall_age_ms}}},
        {"websocket_connected", native_control_websocket_connected},
        {"next_connect_in_ms",
         std::max<std::int64_t>(
             0,
             native_control_next_connect_monotonic_ms - monotonic_now_ms())},
        {"reconnect_delay_ms", native_control_reconnect_delay_ms},
        {"commands_sent_total", native_control_commands_sent_.load()},
        {"send_failures_total", native_control_send_failures_.load()},
        {"socket_read_wakeups_total", native_control_socket_read_wakeups_.load()},
        {"socket_wait_failures_total", native_control_socket_wait_failures_.load()},
        {"sender_wakeup_failures_total", native_control_sender_wakeup_failures_.load()},
        {"last_sent_at_utc_ms", native_control_last_sent_at_utc_ms_.load()},
        {"last_sent_monotonic_ms", native_control_last_sent_monotonic_ms_.load()},
        {"last_gap_ms", native_control_last_gap_ms_.load()},
        {"max_gap_ms", native_control_max_gap_ms_.load()},
        {"last_seq", native_control_last_seq_.load()},
        {"last_ack_seq", native_control_last_ack_seq},
        {"unacknowledged_age_ms", native_control_unacknowledged_age_ms},
        {"ack_stall_age_ms", native_control_ack_stall_age_ms},
        {"ack_braking_wait", native_control_ack_braking_wait},
        {"ack_recovery_deadline_monotonic_ms", native_control_ack_recovery_deadline_ms},
        {"last_ack_packet_age_ms", native_control_last_ack_packet_age_ms},
        {"last_ack_receive_age_ms", native_ack_receive_age_ms >= 0 ? Json(native_ack_receive_age_ms) : Json(nullptr)},
        {"vehicle_result_latency", std::move(vehicle_result_latency)},
        {"control_transport", std::move(control_transport_status)},
        {"emergency_stop_capability", emergency_stop_vehicle_capable_ ? Json(detail::kEmergencyStopCapability) : Json(nullptr)},
        {"unacknowledged_count", native_control_unacknowledged_count},
        {"unacknowledged_limit", detail::NativeControlAcknowledgementWindow::kMaxPendingPackets},
        {"last_ack_received_at_utc_ms",
         native_control_last_ack_received_at_utc_ms_.load()},
        {"last_ack_received_monotonic_ms", native_control_last_ack_received_monotonic_ms_.load()},
        {"last_ack_cloud_received_at_utc_ms",
         native_control_last_ack_cloud_received_at_utc_ms_.load()},
        {"last_error", native_control_last_error}}},
      {"time_sync", clock_.status().to_json()},
      {"webrtc_metrics", webrtc_metrics_},
      {"last_signaling_messages", signaling_messages_},
      {"authorized_vehicles", authorized_vehicles_},
  };
}

Json DriverConsoleRuntime::log_sessions() {
  std::string token;
  { std::lock_guard lock(mutex_); token = driver_token_; }
  if (token.empty()) throw std::invalid_argument("请先登录后查看会话日志");
  HttpClient http(std::chrono::seconds(2), config_.resolve_entries, config_.ca_bundle);
  return http.post_json_response(signaling_http_url_ + "/sessions/logs/driver",
      {{"operation", "list"}, {"driver_id", driver_id()}, {"token", token}});
}

Json DriverConsoleRuntime::start_log_export(std::string_view key) {
  std::lock_guard operation(authentication_mutex_);
  if (shutting_down_.load()) throw std::invalid_argument("控制端正在退出");
  std::string token;
  {
    std::lock_guard lock(mutex_);
    if (!session_id_.empty()) throw std::invalid_argument("请先结束控制会话再导出日志");
    token = driver_token_;
  }
  if (token.empty()) throw std::invalid_argument("请先登录后导出日志");
  std::lock_guard lock(log_export_mutex_);
  if (log_export_ && log_export_->status().at("state") == "collecting")
    throw std::invalid_argument("已有日志导出任务正在进行");
  log_export_ = std::make_unique<ControllerLogExport>(signaling_http_url_, config_.resolve_entries,
      config_.ca_bundle, driver_id(), token, std::string(key), config_.browser_event_log_path);
  log_export_owner_token_ = token;
  return log_export_->status();
}

Json DriverConsoleRuntime::log_export_status() const {
  std::string token;
  { std::lock_guard lock(mutex_); token = driver_token_; }
  std::lock_guard lock(log_export_mutex_);
  if (!log_export_ || token.empty() || token != log_export_owner_token_) return {{"state", "idle"}};
  return log_export_->status();
}

std::string DriverConsoleRuntime::log_export_zip() const {
  std::string token;
  { std::lock_guard lock(mutex_); token = driver_token_; }
  std::lock_guard lock(log_export_mutex_);
  if (!log_export_ || token.empty() || token != log_export_owner_token_)
    throw std::invalid_argument("当前登录无可下载的会话日志");
  return log_export_->zip();
}

void DriverConsoleRuntime::append_driver_log_record(const Json& record) const {
  if (config_.browser_event_log_path.empty()) return;
  const auto line = record.dump() + "\n";
  if (line.size() > config_.browser_event_log_max_bytes) {
    throw std::invalid_argument("driver event exceeds configured log size");
  }
  std::lock_guard log_lock(browser_event_log_mutex_);
  const auto parent = config_.browser_event_log_path.parent_path();
  std::error_code error;
  if (!parent.empty()) {
    std::filesystem::create_directories(parent, error);
    if (error) throw std::runtime_error("cannot create browser event log directory: " + error.message());
  }
  rotate_jsonl_log(
      config_.browser_event_log_path,
      config_.browser_event_log_max_bytes,
      config_.browser_event_log_files,
      line.size());
  std::ofstream output(config_.browser_event_log_path, std::ios::app);
  if (!output) throw std::runtime_error("cannot append browser event log");
  output << line;
  if (!output) throw std::runtime_error("cannot flush browser event log");
}

Json DriverConsoleRuntime::record_browser_event(const Json& input) {
  if (!input.is_object()) throw std::invalid_argument("browser event must be an object");
  const auto event = input.value("event", "");
  if (event.empty() || event.size() > 128 || !std::all_of(event.begin(), event.end(), [](unsigned char value) {
        return std::isalnum(value) || value == '_' || value == '-' || value == '.';
      })) {
    throw std::invalid_argument("browser event name is invalid");
  }
  const auto details = input.contains("details") ? sanitize_log_value(input.at("details")) : Json::object();
  if (!details.is_object()) throw std::invalid_argument("browser event details must be an object");
  const auto received_at = now_ms();
  auto browser_sent_at = received_at;
  if (input.contains("sent_at_utc_ms")) {
    const auto& timestamp = input.at("sent_at_utc_ms");
    if (timestamp.is_number_unsigned()) {
      const auto value = timestamp.get<std::uint64_t>();
      if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
        throw std::invalid_argument("browser event timestamp is invalid");
      }
      browser_sent_at = static_cast<std::int64_t>(value);
    } else if (timestamp.is_number_integer()) {
      browser_sent_at = timestamp.get<std::int64_t>();
    } else {
      throw std::invalid_argument("browser event timestamp is invalid");
    }
    if (browser_sent_at < 0) throw std::invalid_argument("browser event timestamp is invalid");
  }
  std::string session;
  std::string vehicle;
  {
    std::lock_guard lock(mutex_);
    session = session_id_;
    vehicle = vehicle_id_;
  }
  Json record = {
      {"event", event},
      {"sent_at_utc_ms", received_at},
      {"browser_sent_at_utc_ms", browser_sent_at},
      {"runtime_console_source_sha256", web::kConsoleSourceSha256},
      {"runtime_diagnostics_revision", "traction-diagnostics-v1"},
      {"driver_id", driver_id()},
      {"vehicle_id", vehicle},
      {"session_id", session},
      {"details", details},
  };
  if (config_.browser_event_log_path.empty()) return {{"recorded", false}, {"event", event}};
  append_driver_log_record(record);
  return {{"recorded", true}, {"event", event}};
}

DriverConsoleHttpApp::DriverConsoleHttpApp(std::shared_ptr<DriverConsoleRuntime> runtime) : runtime_(std::move(runtime)) {
  if (!runtime_) throw std::invalid_argument("driver console runtime is required");
}

static bool local_control_request_allowed(const HttpRequest& request) {
  const auto header = [&](const char* name) {
    const auto found = request.headers.find(name);
    return found == request.headers.end() ? std::string{} : lower(trim(found->second));
  };
  const auto host = header("host");
  const auto colon = host.starts_with("[") ? host.find(']', 1) : host.find(':');
  const auto address = host.starts_with("[")
      ? (colon == std::string::npos ? std::string{} : host.substr(1, colon - 1))
      : host.substr(0, colon);
  if (!is_loopback_bind_address(address)) return false;
  const auto suffix = colon == std::string::npos ? std::string{}
      : host.substr(colon + (host.starts_with("[") ? 1 : 0));
  if (!suffix.empty()) {
    if (suffix.front() != ':' || suffix.size() < 2 || suffix.size() > 6) return false;
    unsigned port = 0;
    for (const auto digit : std::string_view(suffix).substr(1)) {
      if (digit < '0' || digit > '9') return false;
      port = port * 10 + static_cast<unsigned>(digit - '0');
    }
    if (port == 0 || port > 65535) return false;
  }
  // CLI clients may omit Origin. Browsers must be same-origin; DNS rebinding
  // cannot supply a foreign Host, and simple cross-site forms cannot supply
  // the required JSON media type. This is not authentication of local OS users.
  const auto origin = header("origin");
  if (!origin.empty() && origin != "http://" + host) return false;
  const auto site = header("sec-fetch-site");
  if (!site.empty() && site != "same-origin" && site != "none") return false;
  if (request.method == "POST") {
    const auto type = header("content-type");
    if (trim(type.substr(0, type.find(';'))) != "application/json") return false;
  }
  return true;
}

ServerResponse DriverConsoleHttpApp::handle(const HttpRequest& request) const {
  try {
    if (!local_control_request_allowed(request))
      return ServerResponse::json(403, {{"error", "local control request origin or content type rejected"}});
    if (request.method == "GET" && request.path.starts_with("/assets/")) {
      return serve_console_asset(runtime_->config(), request.path);
    }
    if (request.method == "GET" && request.path == "/api/scene-config") {
      return ServerResponse::json(200, {{"enabled", runtime_->config().scene_enabled},
          {"manifest", "/assets/" + runtime_->config().scene_manifest}});
    }
    if (request.method == "GET" && request.path == "/health") return ServerResponse::json(200, {{"status", "ok"}, {"runtime", "cpp"}});
    if (request.method == "GET" && request.path == "/api/time") return ServerResponse::json(200, {{"now_ms", now_ms()}});
    if (request.method == "GET" && request.path == "/api/status") return ServerResponse::json(200, runtime_->status());
    if (request.method == "GET" && request.path == "/api/vehicles") return ServerResponse::json(200, runtime_->vehicles());
    if (request.method == "GET" && request.path == "/api/log-sessions") return ServerResponse::json(200, runtime_->log_sessions());
    if (request.method == "POST" && request.path == "/api/log-export")
      return ServerResponse::json(202, runtime_->start_log_export(required_string(request.json_body(), "key")));
    if (request.method == "GET" && request.path == "/api/log-export")
      return ServerResponse::json(200, runtime_->log_export_status());
    if (request.method == "GET" && request.path == "/api/log-export/download") {
      auto response = ServerResponse::text(200, runtime_->log_export_zip(), "application/zip");
      response.headers.emplace_back("Content-Disposition", "attachment; filename=mine-teleop-session.zip");
      response.headers.emplace_back("Cache-Control", "no-store");
      return response;
    }
    if (request.method == "GET" && request.path == "/api/control-limits") return ServerResponse::json(200, runtime_->control_limits());
    if (request.method == "GET" && request.path == "/api/control-profile") return ServerResponse::json(200, runtime_->control_profile());
    if (request.method == "GET" && request.path == "/") {
      return ServerResponse::text(200, console_html(runtime_->config()), "text/html; charset=utf-8");
    }
    if (request.method == "POST" && request.path == "/api/login") {
      const auto body = request.json_body();
      return ServerResponse::json(200, runtime_->login(required_string(body, "password"), required_string(body, "driver_id")));
    }
    if (request.method == "POST" && request.path == "/api/connect") {
      const auto input = request.json_body();
      return ServerResponse::json(200, runtime_->connect(input.value("vehicle_id", ""), input.value("ui_instance_id", "")));
    }
    if (request.method == "POST" && request.path == "/api/end-session") {
      return ServerResponse::json(
          200,
          runtime_->end_session_scoped(request.json_body()));
    }
    if (request.method == "POST" && request.path == "/api/disconnect") {
      return ServerResponse::json(
          200,
          runtime_->disconnect_scoped(request.json_body()));
    }
    if (request.method == "POST" && request.path == "/api/poll-signaling") return ServerResponse::json(200, runtime_->poll_signaling());
    if (request.method == "POST" && request.path == "/api/webrtc/ice-servers") return ServerResponse::json(200, runtime_->ice_servers());
    if (request.method == "POST" && request.path == "/api/webrtc/capabilities") return ServerResponse::json(200, runtime_->send_media_capabilities(request.json_body()));
    if (request.method == "POST" && request.path == "/api/webrtc/fallback") return ServerResponse::json(200, runtime_->send_media_fallback(request.json_body()));
    if (request.method == "POST" && request.path == "/api/webrtc/answer") return ServerResponse::json(200, runtime_->send_webrtc_answer(request.json_body()));
    if (request.method == "POST" && request.path == "/api/webrtc/ice-candidate") return ServerResponse::json(200, runtime_->send_webrtc_ice_candidate(request.json_body()));
    if (request.method == "POST" && request.path == "/api/webrtc/metrics") return ServerResponse::json(200, runtime_->ingest_webrtc_metrics(request.json_body()));
    if (request.method == "POST" && request.path == "/api/browser-event") return ServerResponse::json(200, runtime_->record_browser_event(request.json_body()));
    if (request.method == "POST" && request.path == "/api/control-limits") {
      return ServerResponse::json(
          410,
          {{"error", "legacy control-limit mutation is retired; use /api/control-profile"}});
    }
    if (request.method == "POST" && request.path == "/api/control-transport/management") return ServerResponse::json(200, runtime_->send_control_management(request.json_body()));
    if (request.method == "POST" && request.path == "/api/control-transport/emergency") return ServerResponse::json(200, runtime_->emergency_stop_bridge(request.json_body()));
    if (request.method == "POST" && request.path == "/api/control-transport/bridge") return ServerResponse::json(200, runtime_->control_transport_bridge(request.json_body(), &request));
    if (request.method == "POST" && request.path == "/api/control-profile") return ServerResponse::json(200, runtime_->prepare_control_profile(request.json_body()));
    if (request.method == "POST" && request.path == "/api/control-intent") {
      const auto input = request.json_body();
      const bool estop = input.is_object() && input.contains("estop") &&
          input.at("estop").is_boolean() && input.at("estop").get<bool>();
      if (input.is_object() && !estop && (!input.contains("critical_video_sample_healthy") ||
          !input.contains("critical_video_bad_sample_revision") || !input.contains("critical_video_brake_revision"))) {
        return ServerResponse::json(400, {{"error", "控车页面数据不完整，请刷新页面再确认接管"},
            {"issue_code", "control_page_metadata_missing"}});
      }
      return ServerResponse::json(200, runtime_->update_control_intent(input, &request));
    }
    if (request.method == "POST" && request.path == "/api/control") {
      return ServerResponse::json(
          410,
          {{"error", "legacy browser control packet endpoint is retired; use /api/control-intent"}});
    }
    if (request.method == "POST" &&
        (request.path == "/api/control/keyboard" ||
         request.path == "/api/control/gamepad")) {
      return ServerResponse::json(
          410,
          {{"error",
            "legacy specialized control endpoint is retired; use /api/control-intent"}});
    }
    return ServerResponse::json(404, {{"error", "not found"}});
  } catch (const Conflict& error) {
    auto response = error.details();
    response["error"] = error.what();
    response["issue_code"] = error.issue_code();
    return ServerResponse::json(409, response);
  } catch (const HttpStatusError& error) {
    const auto status = error.status() >= 400 && error.status() <= 599
        ? static_cast<int>(error.status())
        : 502;
    return ServerResponse::json(status, {{"error", error.what()}});
  } catch (const std::invalid_argument& error) {
    return ServerResponse::json(400, {{"error", error.what()}});
  } catch (const std::exception& error) {
    return ServerResponse::json(409, {{"error", error.what()}});
  }
}

}  // namespace mine_teleop

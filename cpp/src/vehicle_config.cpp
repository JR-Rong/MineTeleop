#include "core_internal.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <stdexcept>
#include <unordered_set>
#include <yaml-cpp/yaml.h>

namespace mine_teleop {
using namespace internal;
namespace {
template <typename T>
T required(const YAML::Node& node, const char* key, std::string_view context) {
  const auto value = node[key];
  if (!value) {
    throw std::runtime_error(std::string(context) + "." + key + " is required");
  }
  try {
    return value.as<T>();
  } catch (const YAML::Exception& error) {
    throw std::runtime_error(std::string(context) + "." + key + ": " + error.what());
  }
}

template <typename T>
T optional(const YAML::Node& node, const char* key, T fallback) {
  const auto value = node[key];
  if (!value) {
    return fallback;
  }
  try {
    return value.as<T>();
  } catch (const YAML::Exception& error) {
    throw std::runtime_error(std::string(key) + ": " + error.what());
  }
}

}  // namespace

const MediaProfile& VehicleConfig::realtime_profile(std::string_view name) const {
  const auto found = std::find_if(realtime_profiles.begin(), realtime_profiles.end(), [&](const auto& profile) {
    return profile.name == name;
  });
  if (found == realtime_profiles.end()) throw std::out_of_range("unknown realtime profile: " + std::string(name));
  return *found;
}

std::vector<CameraConfig> VehicleConfig::enabled_cameras() const {
  std::vector<CameraConfig> result;
  std::copy_if(cameras.begin(), cameras.end(), std::back_inserter(result), [](const auto& camera) {
    return camera.enabled;
  });
  return result;
}

bool ice_transport_policy_is_valid(std::string_view value) {
  return value == "all" || value == "relay";
}

Json VehicleConfig::redacted_summary() const {
  const auto enabled = enabled_cameras();
  const auto critical_camera_count = std::count_if(enabled.begin(), enabled.end(), [](const auto& camera) {
    return camera.critical_for_control;
  });
  return {
      {"event", "effective_vehicle_config"},
      {"runtime", "cpp"},
      {"vehicle_id", vehicle_id},
      {"signaling_url", cloud.signaling_url},
      {"ice_transport_policy", cloud.ice_transport_policy},
      {"ice_servers_source", "authenticated_signaling"},
      {"ice_direct_timeout_ms", cloud.ice_direct_timeout_ms},
      {"device_token_file_configured", !cloud.device_token_file.empty()},
      {"control_enabled", runtime.control_enabled},
      {"control_timeout_ms", control.control_timeout_ms},
      {"bridge_apply_timeout_ms", control.bridge_apply_timeout_ms},
      {"transient_hold",
       {{"enabled", control.transient_hold.enabled},
        {"max_hold_ms", control.transient_hold.max_hold_ms},
        {"hold_brake", control.transient_hold.hold_brake}}},
      {"media_enabled", runtime.media_enabled},
      {"teleop_poll_interval_ms", runtime.teleop_poll_interval_ms},
      {"camera_count", enabled.size()},
      {"critical_camera_count", critical_camera_count},
      {"vehicle_adapter_type", vehicle_adapter.type},
      {"can_interface", hardware.can_interface},
      {"can_bitrate", hardware.can_bitrate},
      {"can_tx_queue_length", hardware.can_tx_queue_length},
      {"max_speed_kph", field_safety.max_speed_kph},
      {"max_throttle", field_safety.max_throttle},
      {"full_scale_motor_torque_nm", field_safety.full_scale_motor_torque_nm},
      {"motor_torque_rise_rate_nm_per_s",
       field_safety.motor_torque_rise_rate_nm_per_s},
      {"speed_feedback_timeout_ms", field_safety.speed_feedback_timeout_ms},
      {"speed_pid_kp", field_safety.speed_pid_kp},
      {"speed_pid_ki", field_safety.speed_pid_ki},
      {"speed_pid_kd", field_safety.speed_pid_kd},
      {"speed_pid_derivative_filter_tau_ms", field_safety.speed_pid_derivative_filter_tau_ms},
      {"speed_pid_max_dt_ms", field_safety.speed_pid_max_dt_ms},
      {"hard_overspeed_margin_kph", field_safety.hard_overspeed_margin_kph},
      {"max_brake_pressure_bar", field_safety.max_brake_pressure_bar},
      {"max_steering_angle_deg", field_safety.max_steering_angle_deg},
      {"require_time_sync", field_safety.require_time_sync},
      {"max_time_sync_uncertainty_ms", field_safety.max_time_sync_uncertainty_ms},
      {"mock_control_diagnostic", runtime.mock_control_diagnostic},
  };
}

void validate_mock_control_diagnostic(const VehicleConfig& config) {
  if (!config.runtime.mock_control_diagnostic) return;
  if (!config.vehicle_id.starts_with("test_bench_") || config.vehicle_adapter.type != "mock" ||
      !config.cameras.empty() ||
      !config.runtime.control_enabled || !config.runtime.media_enabled) {
    throw std::invalid_argument("mock control diagnostic requires test_bench_ identity, mock adapter, empty cameras, and control/signaling enabled");
  }
}

VehicleConfig load_vehicle_config(const std::filesystem::path& path) {
  YAML::Node root;
  try {
    root = YAML::LoadFile(path.string());
  } catch (const YAML::Exception& error) {
    throw std::runtime_error("failed to load vehicle config " + path.string() + ": " + error.what());
  }

  VehicleConfig config;
  const auto vehicle = root["vehicle"];
  config.vehicle_id = required<std::string>(vehicle, "id", "vehicle");
  config.vehicle_name = optional<std::string>(vehicle, "name", config.vehicle_id);

  const auto cloud = root["cloud"];
  config.cloud.signaling_url = required<std::string>(cloud, "signaling_url", "cloud");
  config.cloud.auth_url = optional<std::string>(cloud, "auth_url", "");
  config.cloud.device_token_file = optional<std::string>(cloud, "device_token_file", "");
  config.cloud.resolve_entries = optional<std::vector<std::string>>(cloud, "resolve", {});
  config.cloud.ca_bundle = optional<std::string>(cloud, "ca_bundle", "");
  config.cloud.ice_transport_policy = optional<std::string>(cloud, "ice_transport_policy", "all");
  config.cloud.ice_direct_timeout_ms = optional<int>(cloud, "ice_direct_timeout_ms", 0);
  if (config.cloud.ice_direct_timeout_ms < 0 || config.cloud.ice_direct_timeout_ms > 30000)
    throw std::runtime_error("cloud.ice_direct_timeout_ms must be 0..30000");
  if (const auto ice = root["ice"]; ice && (ice["stun_servers"] || ice["turn_servers"]))
    throw std::runtime_error("vehicle ice.stun_servers/turn_servers are unsupported; configure signaling-server stun_urls/turn_urls instead");
  if (!config.cloud.device_token_file.empty() && config.cloud.device_token_file.is_relative()) {
    config.cloud.device_token_file = (path.parent_path() / config.cloud.device_token_file).lexically_normal();
  }
  if (!config.cloud.ca_bundle.empty() && config.cloud.ca_bundle.is_relative()) {
    config.cloud.ca_bundle = (path.parent_path() / config.cloud.ca_bundle).lexically_normal();
  }
  for (const auto& entry : config.cloud.resolve_entries) {
    if (entry.empty() || entry.find_first_of("\r\n") != std::string::npos) {
      throw std::runtime_error("cloud.resolve contains an invalid entry");
    }
  }
  if (!ice_transport_policy_is_valid(config.cloud.ice_transport_policy)) {
    throw std::runtime_error("cloud.ice_transport_policy must be all or relay");
  }

  const auto runtime = root["runtime"];
  config.runtime.control_enabled = optional<bool>(runtime, "control_enabled", true);
  config.runtime.media_enabled = optional<bool>(runtime, "media_enabled", true);
  config.runtime.mock_control_diagnostic = optional<bool>(runtime, "mock_control_diagnostic", false);
  config.runtime.control_log_commands = optional<bool>(runtime, "control_log_commands", false);
  config.runtime.teleop_poll_interval_ms = optional<int>(runtime, "teleop_poll_interval_ms", 50);
  config.runtime.media_frame_timeout_ms = optional<int>(runtime, "media_frame_timeout_ms", 3000);
  config.runtime.media_capture_interval_ms = optional<int>(runtime, "media_capture_interval_ms", 0);
  config.runtime.critical_camera_stale_brake_ms = optional<int>(runtime, "critical_camera_stale_brake_ms", 500);
  const auto legacy_recovery_ms = optional<int>(runtime, "critical_camera_recovery_timeout_ms", 5000);
  config.runtime.control_recovery_timeout_ms = optional<int>(runtime, "control_recovery_timeout_ms", legacy_recovery_ms);
  if (runtime["critical_camera_recovery_timeout_ms"] && runtime["control_recovery_timeout_ms"] &&
      config.runtime.control_recovery_timeout_ms != legacy_recovery_ms)
    throw std::runtime_error("conflicting legacy/new control recovery timeout settings");
  if (config.runtime.critical_camera_stale_brake_ms < 100 || config.runtime.critical_camera_stale_brake_ms > 3000 ||
      config.runtime.control_recovery_timeout_ms < 1000 || config.runtime.control_recovery_timeout_ms > 30000) {
    throw std::runtime_error("critical camera timing requires stale_brake_ms in [100, 3000] and recovery_timeout_ms in [1000, 30000]");
  }
  if (!config.runtime.control_enabled && !config.runtime.media_enabled) {
    throw std::runtime_error("runtime must enable control or media");
  }
  if (config.runtime.teleop_poll_interval_ms <= 0 || config.runtime.media_frame_timeout_ms <= 0 ||
      config.runtime.media_capture_interval_ms < 0) {
    throw std::runtime_error("runtime timing settings are invalid");
  }

  const auto control = root["control"];
  config.control.rate_hz = optional<int>(control, "rate_hz", 20);
  config.control.max_command_gap_ms = optional<int>(control, "max_command_gap_ms", 200);
  config.control.degraded_timeout_ms = optional<int>(control, "degraded_timeout_ms", 300);
  config.control.control_timeout_ms = optional<int>(control, "control_timeout_ms", 800);
  if (config.control.rate_hz != 20) {
    throw std::runtime_error(
        "control.rate_hz must be 20; the upstream command rate is fixed at 20 Hz");
  }
  if (config.control.max_command_gap_ms <= 0 ||
      config.control.max_command_gap_ms > 60000 ||
      config.control.degraded_timeout_ms <= 0 ||
      config.control.degraded_timeout_ms > 60000 ||
      config.control.control_timeout_ms <= config.control.degraded_timeout_ms ||
      config.control.control_timeout_ms > 60000) {
    throw std::runtime_error(
        "control timing requires positive values no greater than 60000 ms and degraded_timeout_ms < control_timeout_ms");
  }
  config.control.bridge_apply_timeout_ms =
      optional<int>(control, "bridge_apply_timeout_ms", config.control.control_timeout_ms);
  if (config.control.bridge_apply_timeout_ms < 20 || config.control.bridge_apply_timeout_ms > 60000 ||
      config.control.bridge_apply_timeout_ms > config.control.control_timeout_ms) {
    throw std::runtime_error(
        "control.bridge_apply_timeout_ms must be 20..60000 and no greater than control_timeout_ms");
  }
  if (const auto hold = control["transient_hold"]) {
    auto& value = config.control.transient_hold;
    if (hold.IsNull()) {
      value.enabled = false;
    } else {
      if (!hold.IsMap()) throw std::runtime_error("control.transient_hold must be a mapping");
      static constexpr std::array<std::string_view, 4> known_keys{
          "enabled", "max_hold_ms", "hold_brake", "resume_fresh_commands"};
      for (const auto& entry : hold) {
        const auto key = entry.first.as<std::string>();
        if (std::find(known_keys.begin(), known_keys.end(), key) == known_keys.end())
          throw std::runtime_error("control.transient_hold." + key + " is not a known setting");
      }
      value.enabled = optional<bool>(hold, "enabled", true);
      value.max_hold_ms = optional<int>(hold, "max_hold_ms", 700);
      value.hold_brake = optional<double>(hold, "hold_brake", 0.15);
      value.resume_fresh_commands = optional<int>(hold, "resume_fresh_commands", 2);
      if (value.enabled) {
        try {
          value.validate();
        } catch (const std::invalid_argument& error) {
          throw std::runtime_error(error.what());
        }
        if (config.control.degraded_timeout_ms + value.max_hold_ms + 100 > config.control.control_timeout_ms) {
          throw std::runtime_error(
              "control.transient_hold requires degraded_timeout_ms + max_hold_ms + 100 <= control_timeout_ms");
        }
      }
    }
  } else {
    auto& value = config.control.transient_hold;
    const int available_hold = config.control.control_timeout_ms - config.control.degraded_timeout_ms - 100;
    if (available_hold >= 100) {
      value.enabled = true;
      value.max_hold_ms = std::min(700, available_hold);
    } else {
      value.enabled = false;
    }
  }
  const auto profile = control["timeout_action"]["deceleration_profile"];
  if (!profile || !profile.IsSequence()) throw std::runtime_error("control.timeout_action.deceleration_profile is required");
  for (const auto& item : profile) {
    DecelerationStage stage;
    stage.after_ms = required<int>(item, "after_ms", "deceleration_profile");
    const auto brake = item["brake"];
    if (!brake) throw std::runtime_error("deceleration_profile.brake is required");
    if (brake.IsScalar() && brake.Scalar() == "vehicle_defined_max_safe") {
      stage.brake = 1.0;
    } else {
      stage.brake = brake.as<double>();
    }
    config.control.deceleration_profile.push_back(stage);
  }
  normalize_and_validate_deceleration_profile(
      config.control.deceleration_profile);

  const auto realtime = root["media"]["realtime_profiles"];
  if (!realtime || !realtime.IsMap()) throw std::runtime_error("media.realtime_profiles is required");
  for (const auto& entry : realtime) {
    MediaProfile value;
    value.name = entry.first.as<std::string>();
    const auto node = entry.second;
    value.codec = optional<std::string>(node, "codec", "h264");
    value.encoder = optional<std::string>(node, "encoder", "x264");
    value.width = required<int>(node, "width", value.name);
    value.height = required<int>(node, "height", value.name);
    value.fps = required<int>(node, "fps", value.name);
    value.bitrate_kbps = required<int>(node, "bitrate_kbps", value.name);
    config.realtime_profiles.push_back(std::move(value));
  }

  const auto cameras = root["cameras"];
  if (!cameras || !cameras.IsSequence()) throw std::runtime_error("cameras must be a list");
  std::unordered_set<std::string> camera_ids;
  for (const auto& node : cameras) {
    CameraConfig camera;
    camera.id = required<std::string>(node, "id", "camera");
    if (camera.id.empty() || !camera_ids.insert(camera.id).second) {
      throw std::runtime_error("camera id must be non-empty and unique: " + camera.id);
    }
    camera.enabled = optional<bool>(node, "enabled", true);
    camera.critical_for_control = optional<bool>(node, "critical_for_control", true);
    camera.reopen_attempts = optional<int>(node, "reopen_attempts", 3);
    camera.reopen_backoff_ms = optional<int>(node, "reopen_backoff_ms", 500);
    camera.backend = optional<std::string>(node, "backend", "auto");
    camera.device = required<std::string>(node, "device", camera.id);
    camera.capture_width = optional<int>(node, "capture_width", 1280);
    camera.capture_height = optional<int>(node, "capture_height", 720);
    camera.capture_fps = optional<int>(node, "capture_fps", 30);
    camera.realtime_profile = required<std::string>(node, "realtime_profile", camera.id);
    if (camera.reopen_attempts < 0 || camera.reopen_attempts > 10) {
      throw std::runtime_error(camera.id + ".reopen_attempts must be in [0, 10]");
    }
    if (camera.reopen_backoff_ms < 0 || camera.reopen_backoff_ms > 60000) {
      throw std::runtime_error(camera.id + ".reopen_backoff_ms must be in [0, 60000]");
    }
    if (camera.backend != "auto" && camera.backend != "ccg2" && camera.backend != "v4l2_uyvy") {
      throw std::runtime_error(camera.id + ".backend must be auto, ccg2 or v4l2_uyvy");
    }
    if ((camera.backend == "ccg2" || camera.backend == "v4l2_uyvy") &&
        (camera.capture_width <= 0 || camera.capture_height <= 0 || camera.capture_fps <= 0 ||
         camera.capture_width % 2 != 0)) {
      throw std::runtime_error(
          camera.id + ".capture_width must be positive and even; capture_height and capture_fps must be positive");
    }
    static_cast<void>(config.realtime_profile(camera.realtime_profile));
    config.cameras.push_back(std::move(camera));
  }
  const auto enabled_cameras = config.enabled_cameras();
  if (enabled_cameras.empty() && !config.runtime.mock_control_diagnostic)
    throw std::runtime_error("at least one camera must be enabled");
  if (config.runtime.control_enabled && !config.runtime.mock_control_diagnostic &&
      std::none_of(enabled_cameras.begin(), enabled_cameras.end(), [](const auto& camera) {
        return camera.critical_for_control;
      }))
    throw std::runtime_error("control-enabled vehicle requires at least one enabled critical camera");

  const auto hardware = root["hardware"];
  const auto can = hardware["can"];
  config.hardware.can_interface = optional<std::string>(can, "interface", "can0");
  config.hardware.can_bitrate = optional<int>(can, "bitrate", 500000);
  config.hardware.can_tx_queue_length = optional<int>(can, "tx_queue_length", 100);
  if (config.hardware.can_interface.empty() || config.hardware.can_interface.size() >= 16 ||
      config.hardware.can_interface.find_first_of("\r\n/") != std::string::npos) {
    throw std::runtime_error("hardware.can.interface is invalid");
  }
  if (config.hardware.can_bitrate <= 0 || config.hardware.can_bitrate > 1000000) {
    throw std::runtime_error("hardware.can.bitrate must be in [1, 1000000]");
  }
  if (config.hardware.can_tx_queue_length <= 0 ||
      config.hardware.can_tx_queue_length > 65535) {
    throw std::runtime_error("hardware.can.tx_queue_length must be in [1, 65535]");
  }
  const auto encoding = hardware["encoding"];
  config.hardware.vaapi_render_device = optional<std::string>(encoding, "vaapi_render_device", "/dev/dri/renderD128");
  config.hardware.dri_card_device = optional<std::string>(encoding, "dri_card_device", "/dev/dri/card1");
  config.hardware.preferred_encoder = optional<std::string>(encoding, "preferred_encoder", "nvenc");
  config.hardware.fallback_encoder = optional<std::string>(encoding, "fallback_encoder", "vaapi");
  config.hardware.preferred_codec = optional<std::string>(encoding, "preferred_codec", "h265");
  config.hardware.fallback_codec = optional<std::string>(encoding, "fallback_codec", "h264");
  config.hardware.require_hardware_encoder = optional<bool>(encoding, "require_hardware_encoder", true);
  config.hardware.max_end_to_end_latency_ms = optional<int>(encoding, "max_end_to_end_latency_ms", 200);
  config.hardware.min_realtime_fps = optional<int>(encoding, "min_realtime_fps", 20);
  if (config.hardware.preferred_encoder != "nvenc" && config.hardware.preferred_encoder != "vaapi" &&
      config.hardware.preferred_encoder != "cpu") {
    throw std::runtime_error("hardware.encoding.preferred_encoder must be nvenc, vaapi or cpu");
  }
  if (config.hardware.fallback_encoder != "nvenc" && config.hardware.fallback_encoder != "vaapi" &&
      config.hardware.fallback_encoder != "cpu") {
    throw std::runtime_error("hardware.encoding.fallback_encoder must be nvenc, vaapi or cpu");
  }
  if (config.hardware.require_hardware_encoder &&
      (config.hardware.preferred_encoder == "cpu" || config.hardware.fallback_encoder == "cpu")) {
    throw std::runtime_error("CPU encoding requires hardware.encoding.require_hardware_encoder=false");
  }
  if (config.hardware.preferred_codec != "h264" && config.hardware.preferred_codec != "h265") {
    throw std::runtime_error("hardware.encoding.preferred_codec must be h264 or h265");
  }
  if (config.hardware.fallback_codec != "h264" && config.hardware.fallback_codec != "h265") {
    throw std::runtime_error("hardware.encoding.fallback_codec must be h264 or h265");
  }
  if (config.hardware.max_end_to_end_latency_ms <= 0 || config.hardware.min_realtime_fps <= 0) {
    throw std::runtime_error("hardware.encoding acceptance thresholds must be positive");
  }
  config.hardware.network_interface = optional<std::string>(hardware["network"], "interface", "wwan0");

  const auto safety = root["field_safety"];
  config.field_safety.commissioning_mode = optional<std::string>(safety, "commissioning_mode", "bench");
  config.field_safety.max_speed_kph = optional<double>(safety, "max_speed_kph", 10.0);
  config.field_safety.max_throttle = optional<double>(safety, "max_throttle", 1.0);
  config.field_safety.full_scale_motor_torque_nm =
      optional<double>(
          safety,
          "full_scale_motor_torque_nm",
          kDefaultFullScaleMotorTorqueNm);
  config.field_safety.motor_torque_rise_rate_nm_per_s = optional<double>(
      safety,
      "motor_torque_rise_rate_nm_per_s",
      kDefaultMotorTorqueRiseRateNmPerSecond);
  config.field_safety.speed_feedback_timeout_ms =
      optional<int>(safety, "speed_feedback_timeout_ms", 200);
  config.field_safety.speed_pid_kp = optional<double>(safety, "speed_pid_kp", 1.0);
  config.field_safety.speed_pid_ki = optional<double>(safety, "speed_pid_ki", 0.2);
  config.field_safety.speed_pid_kd = optional<double>(safety, "speed_pid_kd", 0.0);
  config.field_safety.speed_pid_derivative_filter_tau_ms =
      optional<double>(safety, "speed_pid_derivative_filter_tau_ms", 100.0);
  config.field_safety.speed_pid_max_dt_ms =
      optional<int>(safety, "speed_pid_max_dt_ms", 100);
  config.field_safety.hard_overspeed_margin_kph =
      optional<double>(safety, "hard_overspeed_margin_kph", 3.6);
  if (safety && safety["max_brake"]) {
    throw std::runtime_error(
        "field_safety.max_brake used legacy normalized units; migrate explicitly to max_brake_pressure_bar");
  }
  config.field_safety.max_brake_pressure_bar = optional<double>(
      safety,
      "max_brake_pressure_bar",
      kDefaultMaxBrakePressureBar);
  config.field_safety.max_steering_angle_deg =
      optional<double>(safety, "max_steering_angle_deg", 30.0);
  config.field_safety.require_can_feedback_before_control =
      optional<bool>(safety, "require_can_feedback_before_control", true);
  config.field_safety.require_local_estop_reset = optional<bool>(safety, "require_local_estop_reset", true);
  config.field_safety.require_time_sync = optional<bool>(safety, "require_time_sync", false);
  config.field_safety.max_time_sync_uncertainty_ms =
      optional<int>(safety, "max_time_sync_uncertainty_ms", 100);
  config.field_safety.time_sync_interval_ms = optional<int>(safety, "time_sync_interval_ms", 30000);
  config.field_safety.time_sync_samples = optional<int>(safety, "time_sync_samples", 7);
  if (!config.field_safety.require_local_estop_reset) {
    throw std::runtime_error(
        "field_safety.require_local_estop_reset must be true; remote-only ESTOP reset is unsupported");
  }
  if (!std::isfinite(config.field_safety.full_scale_motor_torque_nm) ||
      config.field_safety.full_scale_motor_torque_nm < 0.0 ||
      config.field_safety.full_scale_motor_torque_nm >
          kMaxFullScaleMotorTorqueNm) {
    throw std::runtime_error(
        "field_safety.full_scale_motor_torque_nm must be finite and in [0, 640.0] Nm");
  }
  if (!std::isfinite(config.field_safety.motor_torque_rise_rate_nm_per_s) ||
      config.field_safety.motor_torque_rise_rate_nm_per_s < 0.0 ||
      config.field_safety.motor_torque_rise_rate_nm_per_s >
          kMaxMotorTorqueRiseRateNmPerSecond) {
    throw std::runtime_error(
        "field_safety.motor_torque_rise_rate_nm_per_s must be finite and in [0, 32000.0] Nm/s; zero disables additional rise limiting");
  }
  if (!std::isfinite(config.field_safety.max_speed_kph) ||
      config.field_safety.max_speed_kph < 0.0 ||
      config.field_safety.max_speed_kph > kChassisControlMaxTargetSpeedKph) {
    throw std::runtime_error(
        "field_safety.max_speed_kph must be finite and in [0, 72] km/h; "
        "the current ChassisControl target-speed input is limited to 20 m/s");
  }
  if (!std::isfinite(config.field_safety.max_throttle) ||
      config.field_safety.max_throttle < 0.0 ||
      config.field_safety.max_throttle > 1.0 ||
      !std::isfinite(config.field_safety.max_brake_pressure_bar) ||
      config.field_safety.max_brake_pressure_bar < 0.0 ||
      config.field_safety.max_brake_pressure_bar >
          kMaxOrdinaryBrakePressureBar ||
      !std::isfinite(config.field_safety.max_steering_angle_deg) ||
      config.field_safety.max_steering_angle_deg < 0.0 ||
      config.field_safety.max_steering_angle_deg > 30.0 ||
      config.field_safety.max_time_sync_uncertainty_ms < 0 ||
      config.field_safety.max_time_sync_uncertainty_ms > 100 ||
      config.field_safety.time_sync_interval_ms <= 0 ||
      config.field_safety.time_sync_samples < 3 || config.field_safety.time_sync_samples > 15) {
    throw std::runtime_error("field_safety limits or time sync settings are invalid");
  }
  if (config.field_safety.speed_feedback_timeout_ms < kMinSpeedFeedbackTimeoutMs ||
      config.field_safety.speed_feedback_timeout_ms > kMaxSpeedFeedbackTimeoutMs ||
      config.field_safety.speed_feedback_timeout_ms > config.control.bridge_apply_timeout_ms ||
      !std::isfinite(config.field_safety.speed_pid_kp) ||
      config.field_safety.speed_pid_kp <= 0.0 ||
      config.field_safety.speed_pid_kp > kMaxSpeedPidGain ||
      !std::isfinite(config.field_safety.speed_pid_ki) ||
      config.field_safety.speed_pid_ki < 0.0 ||
      config.field_safety.speed_pid_ki > kMaxSpeedPidGain ||
      !std::isfinite(config.field_safety.speed_pid_kd) ||
      config.field_safety.speed_pid_kd < 0.0 ||
      config.field_safety.speed_pid_kd > kMaxSpeedPidGain ||
      !std::isfinite(config.field_safety.speed_pid_derivative_filter_tau_ms) ||
      config.field_safety.speed_pid_derivative_filter_tau_ms < 0.0 ||
      config.field_safety.speed_pid_derivative_filter_tau_ms >
          kMaxSpeedPidDerivativeFilterTauMs ||
      config.field_safety.speed_pid_max_dt_ms < kMinSpeedPidMaxDtMs ||
      config.field_safety.speed_pid_max_dt_ms > kMaxSpeedPidMaxDtMs ||
      !std::isfinite(config.field_safety.hard_overspeed_margin_kph) ||
      config.field_safety.hard_overspeed_margin_kph <= 0.0 ||
      config.field_safety.hard_overspeed_margin_kph >
          kMaxHardOverspeedMarginKph) {
    throw std::runtime_error(
        "field_safety local speed PID, feedback timeout (no greater than control.bridge_apply_timeout_ms), max dt, or hard overspeed margin is invalid");
  }

  const auto adapter = root["vehicle_adapter"];
  config.vehicle_adapter.type = optional<std::string>(adapter, "type", "can");
  config.vehicle_adapter.can_interface = config.hardware.can_interface;
  YAML::Node chassis;
  const auto integration = adapter["integration"];
  if (integration && integration.IsMap()) chassis = integration["chassis_control"];
  if (chassis) {
    config.vehicle_adapter.can_interface = optional<std::string>(chassis, "can_interface", config.hardware.can_interface);
    config.vehicle_adapter.bridge_library_path = optional<std::string>(chassis, "bridge_library_path", "");
  }
  if (!config.vehicle_adapter.bridge_library_path.empty() &&
      config.vehicle_adapter.bridge_library_path.is_relative()) {
    // The vehicle launcher sets cwd to the installation root before loading
    // any configuration, including overrides outside the package directory.
    config.vehicle_adapter.bridge_library_path = std::filesystem::absolute(
        config.vehicle_adapter.bridge_library_path).lexically_normal();
  }
  if (config.vehicle_adapter.can_interface != config.hardware.can_interface) {
    throw std::runtime_error("hardware.can.interface and vehicle adapter can_interface must match");
  }
  if (config.vehicle_adapter.type != "mock" && config.vehicle_adapter.bridge_library_path.empty()) {
    throw std::runtime_error("non-mock vehicle adapter requires bridge_library_path");
  }
  if (config.vehicle_adapter.type != "mock" &&
      (!safety || !safety["max_speed_kph"] || !safety["max_throttle"] ||
       !safety["full_scale_motor_torque_nm"] ||
       !safety["motor_torque_rise_rate_nm_per_s"] ||
       !safety["max_brake_pressure_bar"] ||
       !safety["max_steering_angle_deg"] ||
       !safety["speed_feedback_timeout_ms"] || !safety["speed_pid_kp"] ||
       !safety["speed_pid_ki"] || !safety["speed_pid_kd"] ||
       !safety["speed_pid_derivative_filter_tau_ms"] ||
       !safety["speed_pid_max_dt_ms"] ||
       !safety["hard_overspeed_margin_kph"])) {
    throw std::runtime_error(
        "non-mock vehicle adapter requires explicit field_safety max_speed_kph, "
        "max_throttle, full_scale_motor_torque_nm, motor_torque_rise_rate_nm_per_s, "
        "max_brake_pressure_bar, steering limits, speed PID gains/timing, feedback "
        "timeout, and hard overspeed margin");
  }
  if (config.vehicle_adapter.type != "mock" &&
      config.hardware.can_tx_queue_length < 16) {
    throw std::runtime_error(
        "non-mock vehicle adapter requires hardware.can.tx_queue_length >= 16");
  }

  validate_mock_control_diagnostic(config);
  return config;
}


}  // namespace mine_teleop

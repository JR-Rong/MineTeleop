#include "chassis_bridge_internal.hpp"

namespace mine_teleop_chassis_internal {

bool valid_stop_source(std::uint32_t value) {
  switch (value) {
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_NONE:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_DRIVER_PAGE:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_SESSION:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_WATCHDOG:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_SOFTWARE_FAULT:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_PHYSICAL_EMERGENCY:
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_UNKNOWN:
      return true;
    default:
      return false;
  }
}

bool valid_stop_reason(std::uint32_t value) {
  switch (value) {
    case MINE_TELEOP_CHASSIS_STOP_REASON_NONE:
    case MINE_TELEOP_CHASSIS_STOP_REASON_OPERATOR_ESTOP:
    case MINE_TELEOP_CHASSIS_STOP_REASON_VCU_HANDSHAKE_DISCONNECT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_DRIVER_DISCONNECT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_SESSION_LOST:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_APPLY_TIMEOUT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_OUTER_CONTROL_TIMEOUT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_FEEDBACK_TIMEOUT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_APPLY_FAILED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CHASSIS_CONTROL_FAULT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_RECEIVE_FAILED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_SEND_FAILED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_IO_THREAD_EXCEPTION:
    case MINE_TELEOP_CHASSIS_STOP_REASON_HARD_OVERSPEED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_OPPOSITE_DIRECTION_MOTION:
    case MINE_TELEOP_CHASSIS_STOP_REASON_ARMING_MOTION:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_COMMAND_INVALID:
    case MINE_TELEOP_CHASSIS_STOP_REASON_PHYSICAL_EMERGENCY_SWITCH:
    case MINE_TELEOP_CHASSIS_STOP_REASON_HANDSHAKE_REVOKED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CRITICAL_CAMERA_FAILED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_MEDIA_PIPELINE_FAILED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_VCU_STATE_FAULT:
    case MINE_TELEOP_CHASSIS_STOP_REASON_SESSION_PROFILE_REQUIRED:
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_FEEDBACK_MISSING:
    case MINE_TELEOP_CHASSIS_STOP_REASON_ADAPTER_SAFETY_STATUS_UNAVAILABLE:
    case MINE_TELEOP_CHASSIS_STOP_REASON_LEGACY_UNSPECIFIED:
      return true;
    default:
      return false;
  }
}

std::string_view stop_source_name(std::uint32_t value) {
  switch (value) {
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_NONE:
      return "none";
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_DRIVER_PAGE:
      return "driver_page";
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_SESSION:
      return "session";
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_WATCHDOG:
      return "watchdog";
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_SOFTWARE_FAULT:
      return "software_fault";
    case MINE_TELEOP_CHASSIS_STOP_SOURCE_PHYSICAL_EMERGENCY:
      return "physical_emergency";
    default:
      return "unknown";
  }
}

std::string_view stop_reason_name(std::uint32_t value) {
  switch (value) {
    case MINE_TELEOP_CHASSIS_STOP_REASON_NONE:
      return "none";
    case MINE_TELEOP_CHASSIS_STOP_REASON_OPERATOR_ESTOP:
      return "operator_estop";
    case MINE_TELEOP_CHASSIS_STOP_REASON_VCU_HANDSHAKE_DISCONNECT:
      return "vcu_handshake_disconnect";
    case MINE_TELEOP_CHASSIS_STOP_REASON_DRIVER_DISCONNECT:
      return "driver_disconnect";
    case MINE_TELEOP_CHASSIS_STOP_REASON_SESSION_LOST:
      return "session_lost";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_APPLY_TIMEOUT:
      return "control_apply_timeout";
    case MINE_TELEOP_CHASSIS_STOP_REASON_OUTER_CONTROL_TIMEOUT:
      return "outer_control_timeout";
    case MINE_TELEOP_CHASSIS_STOP_REASON_FEEDBACK_TIMEOUT:
      return "feedback_timeout";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_APPLY_FAILED:
      return "control_apply_failed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CHASSIS_CONTROL_FAULT:
      return "chassis_control_fault";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_RECEIVE_FAILED:
      return "can_receive_failed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_SEND_FAILED:
      return "can_send_failed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_IO_THREAD_EXCEPTION:
      return "io_thread_exception";
    case MINE_TELEOP_CHASSIS_STOP_REASON_HARD_OVERSPEED:
      return "hard_overspeed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_OPPOSITE_DIRECTION_MOTION:
      return "opposite_direction_motion";
    case MINE_TELEOP_CHASSIS_STOP_REASON_ARMING_MOTION:
      return "arming_motion";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CONTROL_COMMAND_INVALID:
      return "control_command_invalid";
    case MINE_TELEOP_CHASSIS_STOP_REASON_PHYSICAL_EMERGENCY_SWITCH:
      return "physical_emergency_switch";
    case MINE_TELEOP_CHASSIS_STOP_REASON_HANDSHAKE_REVOKED:
      return "handshake_revoked";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CRITICAL_CAMERA_FAILED:
      return "critical_camera_failed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_MEDIA_PIPELINE_FAILED:
      return "media_pipeline_failed";
    case MINE_TELEOP_CHASSIS_STOP_REASON_VCU_STATE_FAULT:
      return "vcu_state_fault";
    case MINE_TELEOP_CHASSIS_STOP_REASON_SESSION_PROFILE_REQUIRED:
      return "session_profile_required";
    case MINE_TELEOP_CHASSIS_STOP_REASON_CAN_FEEDBACK_MISSING:
      return "can_feedback_missing";
    case MINE_TELEOP_CHASSIS_STOP_REASON_ADAPTER_SAFETY_STATUS_UNAVAILABLE:
      return "adapter_safety_status_unavailable";
    default:
      return "legacy_unspecified";
  }
}

int handshake_state_code(mine_teleop::vcu::State state) {
  using State = mine_teleop::vcu::State;
  switch (state) {
    case State::Standby:
      return MINE_TELEOP_VCU_STANDBY;
    case State::Initial:
      return MINE_TELEOP_VCU_INITIAL;
    case State::WaitParallelHandshake:
      return MINE_TELEOP_VCU_WAIT_PARALLEL_HANDSHAKE;
    case State::WaitParkingBrakeReleased:
      return MINE_TELEOP_VCU_WAIT_PARKING_BRAKE_RELEASED;
    case State::WaitGear:
      return MINE_TELEOP_VCU_WAIT_GEAR;
    case State::WaitActuatorModes:
      return MINE_TELEOP_VCU_WAIT_ACTUATOR_MODES;
    case State::Ready:
      return MINE_TELEOP_VCU_READY;
    case State::DisarmTorque:
      return MINE_TELEOP_VCU_DISARM_TORQUE;
    case State::DisarmStop:
      return MINE_TELEOP_VCU_DISARM_STOP;
    case State::DisarmNeutral:
      return MINE_TELEOP_VCU_DISARM_NEUTRAL;
    case State::DisarmParkingBrake:
      return MINE_TELEOP_VCU_DISARM_PARKING_BRAKE;
    case State::DisarmManual:
      return MINE_TELEOP_VCU_DISARM_MANUAL;
    case State::Disarmed:
      return MINE_TELEOP_VCU_DISARMED;
    case State::Fault:
      return MINE_TELEOP_VCU_FAULT;
  }
  return MINE_TELEOP_VCU_FAULT;
}

bool is_disarming(mine_teleop::vcu::State state) {
  using State = mine_teleop::vcu::State;
  return state == State::DisarmTorque ||
         state == State::DisarmStop ||
         state == State::DisarmNeutral ||
         state == State::DisarmParkingBrake ||
         state == State::DisarmManual;
}

bool speed_safety_active_state(mine_teleop::vcu::State state) {
  using State = mine_teleop::vcu::State;
  return state == State::WaitGear ||
         state == State::WaitActuatorModes ||
         state == State::Ready;
}

bool stationary_arming_state(mine_teleop::vcu::State state) {
  using State = mine_teleop::vcu::State;
  return state == State::WaitParkingBrakeReleased ||
         state == State::WaitGear ||
         state == State::WaitActuatorModes;
}

double clamp_value(double value, double minimum, double maximum) {
  return std::max(minimum, std::min(maximum, value));
}

float clamp_float(double value, double minimum, double maximum) {
  return static_cast<float>(clamp_value(value, minimum, maximum));
}

WheelParam make_wheel_param(int index) {
  WheelParam wheel{};
  wheel.feture_name = "mine-teleop";
  wheel.mu = 0.7F;
  wheel.slip_threshold = 0.2F;
  wheel.wheel_width = 0.4F;
  wheel.wheel_radius = static_cast<float>(kWheelRadiusM);
  wheel.wheel_pressure = 0.0F;
  wheel.max_electric_torque = 2500.0F;
  wheel.max_genera_torque = 1500.0F;

  const int axle = index / 2;
  const bool left = (index % 2) == 0;
  const float x = static_cast<float>((1.5 - axle) * (kWheelBaseM / 3.0));
  const float y = static_cast<float>(left ? kTrackM / 2.0 : -kTrackM / 2.0);
  wheel.wheel_position = {x, y, 0.0F};
  return wheel;
}

VehicleParam make_vehicle_param() {
  VehicleParam vehicle{};
  vehicle.vechicle_static_param.wheel_count = kWheelCount;
  vehicle.vechicle_dynamic_param.mass = 18000.0F;
  vehicle.vechicle_dynamic_param.cog_position = {0.0F, 0.0F, 1.2F};
  vehicle.vechicle_dynamic_param.wheel_params.clear();
  for (int index = 0; index < kWheelCount; ++index) {
    vehicle.vechicle_dynamic_param.wheel_params.push_back(make_wheel_param(index));
  }
  return vehicle;
}

VehicleState make_vehicle_state(
    double current_speed_mps,
    int target_gear,
    double target_vx,
    double target_ax,
    const double* steering_values,
    int steering_count) {
  VehicleState state{};
  // The field WVCU speed signal is a magnitude in both D and R. Keep that
  // contract at the ChassisControl boundary as well as in the local PID.
  state.cur_velocity = clamp_float(
      mine_teleop_chassis_speed_magnitude_mps(current_speed_mps), 0.0, 20.0);
  state.target_velocity = {clamp_float(target_vx, 0.0, 20.0), 0.0F};
  // Positive traction is generated directly from the local speed PID below.
  // ChassisControl only receives the independent non-positive brake input.
  state.target_acceleration = {clamp_float(std::min(0.0, target_ax), -8.0, 0.0), 0.0F};
  state.target_gear = target_gear;
  state.target_position = {0.0F, 0.0F, 0.0F};
  state.vehicle_posture = {0.0F, 0.0F, 0.0F};
  state.vehicle_position = {0.0F, 0.0F, 0.0F};
  state.target_steering_angle.assign(kWheelCount, 0.0F);

  const int axis_count = std::max(
      0,
      std::min(steering_count, static_cast<int>(mine_teleop::vcu::kSteeringAxisCount)));
  for (int axis = 0; axis < axis_count; ++axis) {
    const auto angle_rad = clamp_value(steering_values[axis], -1.0, 1.0) * kMaxSteeringAngleRad;
    state.target_steering_angle[axis * 2] = static_cast<float>(angle_rad);
    state.target_steering_angle[axis * 2 + 1] = static_cast<float>(angle_rad);
  }
  state.tier_state.assign(kWheelCount, WheelState{});
  return state;
}

Command command_from_chassis_control(
    int gear,
    double target_vx_mps) {
  const auto& controls = GetControlInfo();
  if (controls.size() < mine_teleop::vcu::kMotorCount) {
    throw std::runtime_error("ChassisControl did not produce eight wheel controls");
  }
  for (std::size_t index = 0; index < mine_teleop::vcu::kMotorCount; ++index) {
    const auto& control = controls[index];
    if (!mine_teleop_chassis_control_output_is_finite(
            control.wheel_torque,
            control.wheel_speed,
            control.eps_ang_req,
            control.eps_ang_spd_req,
            control.ehb_brk_pres_req)) {
      throw std::runtime_error(
          "ChassisControl produced a non-finite output at wheel " +
          std::to_string(index));
    }
  }

  Command command;
  command.gear = gear;
  // ADU_Tx_VehSpdReq arbitration has not been validated on the target VCU.
  // Local speed regulation therefore keeps this field permanently disabled.
  static_cast<void>(target_vx_mps);
  command.vehicle_speed_request_kph = 0.0;
  command.vehicle_speed_request_valid = false;
  for (std::size_t index = 0; index < mine_teleop::vcu::kMotorCount; ++index) {
    // Vendor longitudinal torque is intentionally ignored. The bridge applies
    // its normalized speed-PID output directly as per-motor torque later.
    command.motor_torque_nm[index] = 0.0;
    // This integration uses torque mode. ChassisControl's wheel_speed is wheel
    // rad/s, while the DBC field is motor rpm, so no dimensionally invalid value
    // is placed in the ignored speed request.
    command.motor_speed_rpm[index] = 0.0;
    command.brake_pressure_bar[index] =
        mine_teleop_chassis_quantize_brake_pressure_bar(
            controls[index].ehb_brk_pres_req);
  }
  for (std::size_t axis = 0; axis < mine_teleop::vcu::kSteeringAxisCount; ++axis) {
    const auto& control = controls[axis * 2U];
    command.steering_angle_deg[axis] =
        clamp_value(control.eps_ang_req, -30.0, 30.0);
    command.steering_speed_degps[axis] =
        clamp_value(control.eps_ang_spd_req * kRadiansToDegrees, 0.0, 255.0);
  }
  return command;
}

std::string utc_timestamp() {
  const auto now = std::chrono::system_clock::now();
  const auto seconds = std::chrono::system_clock::to_time_t(now);
  const auto milliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                                now.time_since_epoch()) %
                            1000;
  std::tm utc{};
  gmtime_r(&seconds, &utc);
  std::ostringstream output;
  output << std::put_time(&utc, "%Y-%m-%dT%H:%M:%S") << '.'
         << std::setfill('0') << std::setw(3) << milliseconds.count() << 'Z';
  return output.str();
}

std::string json_escape(std::string_view value) {
  std::ostringstream output;
  for (const unsigned char character : value) {
    switch (character) {
      case '"':
        output << "\\\"";
        break;
      case '\\':
        output << "\\\\";
        break;
      case '\b':
        output << "\\b";
        break;
      case '\f':
        output << "\\f";
        break;
      case '\n':
        output << "\\n";
        break;
      case '\r':
        output << "\\r";
        break;
      case '\t':
        output << "\\t";
        break;
      default:
        if (character < 0x20U) {
          output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                 << static_cast<int>(character) << std::dec;
        } else {
          output << static_cast<char>(character);
        }
    }
  }
  return output.str();
}

void emit_bridge_diagnostic(
    std::string_view event,
    std::string_view issue_code,
    std::string_view stage,
    std::string_view error,
    std::string_view operator_action,
    std::string_view extra) {
  std::cerr << "{\"ts\":\"" << utc_timestamp()
            << "\",\"event\":\"" << json_escape(event)
            << "\",\"subsystem\":\"vcu_can\",\"severity\":\"error\""
            << ",\"issue_code\":\"" << json_escape(issue_code)
            << "\",\"stage\":\"" << json_escape(stage)
            << "\",\"retryable\":true"
            << ",\"error\":\"" << json_escape(error)
            << "\",\"operator_action\":\"" << json_escape(operator_action)
            << "\",\"safety_action\":\"local_full_stop\"";
  if (!extra.empty()) std::cerr << ',' << extra;
  std::cerr << '}' << std::endl;
}

std::string frame_json(const CanFrame& frame) {
  std::ostringstream output;
  output << "{\"id\":\"0x" << std::uppercase << std::hex << std::setw(8)
         << std::setfill('0') << frame.id << "\",\"extended\":"
         << (frame.extended ? "true" : "false") << ",\"dlc\":" << std::dec
         << static_cast<int>(frame.dlc) << ",\"data\":\"";
  for (std::size_t index = 0; index < frame.dlc && index < frame.data.size(); ++index) {
    if (index != 0) output << ' ';
    output << std::uppercase << std::hex << std::setw(2) << std::setfill('0')
           << static_cast<int>(frame.data[index]);
  }
  output << "\"}";
  return output.str();
}

std::uintmax_t positive_environment_integer(
    const char* name,
    std::uintmax_t fallback) {
  const char* value = std::getenv(name);
  if (value == nullptr || value[0] == '\0') return fallback;
  char* end = nullptr;
  errno = 0;
  const auto parsed = std::strtoull(value, &end, 10);
  if (errno != 0 || end == value || *end != '\0' || parsed == 0) return fallback;
  return static_cast<std::uintmax_t>(parsed);
}

bool ProtocolLogger::open(const std::string& can_interface) {
    const char* configured_path = std::getenv("MINE_TELEOP_VCU_LOG_PATH");
    path_ = configured_path != nullptr && configured_path[0] != '\0'
        ? std::filesystem::path(configured_path)
        : std::filesystem::path("/var/log/mine-teleop/vcu-can.jsonl");
    max_bytes_ = positive_environment_integer(
        "MINE_TELEOP_VCU_LOG_MAX_BYTES",
        kDefaultLogMaxBytes);
    rotations_ = static_cast<int>(std::min<std::uintmax_t>(
        positive_environment_integer(
            "MINE_TELEOP_VCU_LOG_ROTATIONS",
            kDefaultLogRotations),
        100));

    std::error_code error;
    if (!path_.parent_path().empty()) {
      std::filesystem::create_directories(path_.parent_path(), error);
      if (error) {
        emit_bridge_diagnostic(
            "vehicle_vcu_log_open_failed",
            "vcu_log_directory_create_failed",
            "vcu_log_open",
            error.message(),
            "Create the VCU log directory and grant the vehicle runtime write permission.",
            "\"log_path\":\"" + json_escape(path_.string()) + "\"");
        return false;
      }
    }
    stream_.open(path_, std::ios::out | std::ios::app);
    if (!stream_.is_open()) {
      emit_bridge_diagnostic(
          "vehicle_vcu_log_open_failed",
          "vcu_log_file_open_failed",
          "vcu_log_open",
          std::strerror(errno),
          "Check the VCU log path, parent permissions, free space, and read-only filesystem state.",
          "\"log_path\":\"" + json_escape(path_.string()) + "\"");
      return false;
    }
    bytes_ = std::filesystem::exists(path_, error)
        ? std::filesystem::file_size(path_, error)
        : 0;
    if (error) bytes_ = 0;
    last_flush_ = Clock::now();

    std::ostringstream details;
    details << "\"can_interface\":\"" << can_interface
            << "\",\"protocol\":\"JYR010_VCU_20260916\""
            << ",\"tx_period_ms\":" << mine_teleop::vcu::kTransmitPeriodMs
            << ",\"feedback_timeout_ms\":"
            << static_cast<int>(kFeedbackTimeoutSeconds * 1000.0)
            << ",\"log_max_bytes\":" << max_bytes_
            << ",\"log_rotations\":" << rotations_;
    details << ",\"diagnostics_revision\":\"traction-diagnostics-v1\""
            << ",\"chassis_source_sha256\":\"" << MINE_TELEOP_CHASSIS_SOURCE_SHA256 << "\""
            << ",\"traction_observation_delay_ms\":"
            << mine_teleop::diagnostics::kTractionObservationDelayMs
            << ",\"diagnostic_minimum_interval_ms\":"
            << mine_teleop::diagnostics::kDiagnosticMinimumIntervalMs
            << ",\"diagnostic_repeat_interval_ms\":"
            << mine_teleop::diagnostics::kDiagnosticRepeatIntervalMs;
    details << ",\"minimum_observed_tx_torque_nm\":"
            << mine_teleop::diagnostics::kMinimumObservedTorqueNm
            << ",\"near_zero_feedback_torque_nm\":"
            << mine_teleop::diagnostics::kNearZeroFeedbackTorqueNm;
    event("session_start", details.str(), true);
    std::cerr << "{\"ts\":\"" << utc_timestamp()
              << "\",\"event\":\"vehicle_vcu_log_ready\""
              << ",\"subsystem\":\"vcu_can\",\"severity\":\"info\""
              << ",\"issue_code\":\"vcu_log_ready\",\"stage\":\"vcu_log_open\""
              << ",\"log_path\":\"" << json_escape(path_.string())
              << "\",\"can_interface\":\"" << json_escape(can_interface)
              << "\",\"operator_action\":\"No action is required.\"}"
              << std::endl;
    return true;
  }

void ProtocolLogger::close() {
    if (!stream_.is_open()) return;
    event("session_end", "", true);
    stream_.close();
  }

void ProtocolLogger::event(
    const std::string& name,
    const std::string& details,
    bool force_flush) {
    std::ostringstream line;
    line << "{\"ts\":\"" << utc_timestamp() << "\",\"kind\":\"event\",\"name\":\""
         << name << "\"";
    if (!details.empty()) line << ',' << details;
    line << '}';
    write(line.str(), force_flush);
  }

void ProtocolLogger::issue(
    const std::string& name,
    std::string_view issue_code,
    std::string_view stage,
    std::string_view error,
    std::string_view operator_action,
    std::string_view safety_action,
    const std::string& details,
    bool force_flush) {
    std::ostringstream fields;
    fields << "\"issue_code\":\"" << json_escape(issue_code)
           << "\",\"stage\":\"" << json_escape(stage)
           << "\",\"retryable\":true"
           << ",\"error\":\"" << json_escape(error)
           << "\",\"operator_action\":\"" << json_escape(operator_action)
           << "\",\"safety_action\":\"" << json_escape(safety_action) << "\"";
    if (!details.empty()) fields << ',' << details;
    event(name, fields.str(), force_flush);
  }

void ProtocolLogger::command(const std::string& name, const Command& command) {
    std::ostringstream details;
    details << "\"command\":\"" << name << "\",\"gear\":" << command.gear
            << ",\"vehicle_speed_request_kph\":"
            << command.vehicle_speed_request_kph
            << ",\"vehicle_speed_request_valid\":"
            << (command.vehicle_speed_request_valid ? "true" : "false")
            << ",\"motor_torque_nm\":";
    append_double_array(details, command.motor_torque_nm);
    details << ",\"motor_speed_rpm\":";
    append_double_array(details, command.motor_speed_rpm);
    details << ",\"steering_angle_deg\":";
    append_double_array(details, command.steering_angle_deg);
    details << ",\"steering_speed_degps\":";
    append_double_array(details, command.steering_speed_degps);
    details << ",\"brake_pressure_bar\":";
    append_double_array(details, command.brake_pressure_bar);
    details << ",\"fault_reset\":" << (command.fault_reset ? "true" : "false");
    event("control_parameters", details.str(), false);
  }

void ProtocolLogger::received(const CanFrame& frame, mine_teleop::vcu::State state) {
    std::ostringstream line;
    line << "{\"ts\":\"" << utc_timestamp()
         << "\",\"kind\":\"can_rx\",\"state\":\""
         << mine_teleop::vcu::state_name(state) << "\",\"frame\":"
         << frame_json(frame) << '}';
    write(line.str(), false);
  }

void ProtocolLogger::transmitted(
      const std::vector<CanFrame>& frames,
      mine_teleop::vcu::State state,
      std::uint64_t cycle,
      const std::vector<std::uint32_t>& failed_ids) {
    std::ostringstream line;
    line << "{\"ts\":\"" << utc_timestamp()
         << "\",\"kind\":\"can_tx_batch\",\"cycle\":" << cycle
         << ",\"state\":\"" << mine_teleop::vcu::state_name(state)
         << "\",\"send_ok\":" << (failed_ids.empty() ? "true" : "false")
         << ",\"failed_ids\":[";
    for (std::size_t index = 0; index < failed_ids.size(); ++index) {
      if (index != 0) line << ',';
      line << "\"0x" << std::uppercase << std::hex << std::setw(8)
           << std::setfill('0') << failed_ids[index] << "\"";
    }
    line << "],\"frames\":[";
    for (std::size_t index = 0; index < frames.size(); ++index) {
      if (index != 0) line << ',';
      line << frame_json(frames[index]);
    }
    line << "]}";
    write(line.str(), false);
  }

std::string ProtocolLogger::feedback_fields(
      const mine_teleop::vcu::Feedback& feedback,
      mine_teleop::vcu::State state) {
    std::ostringstream details;
    details << "\"state\":\"" << mine_teleop::vcu::state_name(state)
            << "\",\"handshake_status\":" << feedback.handshake_status
            << ",\"handshake_valid\":" << (feedback.handshake_valid ? "true" : "false")
            << ",\"vmc_fault_code\":" << feedback.vmc_fault_code
            << ",\"vmc_fault_code_valid\":"
            << (feedback.vmc_fault_code_valid ? "true" : "false")
            << ",\"gear\":" << feedback.gear
            << ",\"gear_valid\":" << (feedback.gear_valid ? "true" : "false")
            << ",\"driver_gear_request\":" << feedback.driver_gear_request
            << ",\"driver_gear_request_valid\":"
            << (feedback.driver_gear_request_valid ? "true" : "false")
            << ",\"parking_brake_switch\":" << feedback.parking_brake_switch
            << ",\"parking_brake_switch_valid\":"
            << (feedback.parking_brake_switch_valid ? "true" : "false")
            << ",\"brake_pedal_switch\":" << feedback.brake_pedal_switch
            << ",\"brake_pedal_switch_valid\":"
            << (feedback.brake_pedal_switch_valid ? "true" : "false")
            << ",\"emergency_switch\":" << feedback.emergency_switch
            << ",\"speed_mps\":" << std::fixed << std::setprecision(3)
            << feedback.speed_mps
            << ",\"speed_valid\":" << (feedback.speed_valid ? "true" : "false")
            << ",\"parking_brake_status\":";
    append_array(details, feedback.parking_brake_status);
    details << ",\"parking_brake_valid\":";
    append_array(details, feedback.parking_brake_valid);
    details << ",\"motor_mode\":";
    append_array(details, feedback.motor_mode);
    details << ",\"motor_mode_valid\":";
    append_array(details, feedback.motor_mode_valid);
    details << ",\"motor_torque_nm\":";
    append_double_array(details, feedback.motor_torque_nm);
    details << ",\"motor_torque_valid\":";
    append_array(details, feedback.motor_torque_valid);
    details << ",\"motor_speed_rpm\":";
    append_double_array(details, feedback.motor_speed_rpm);
    details << ",\"motor_speed_valid\":";
    append_array(details, feedback.motor_speed_valid);
    details << ",\"motor_current_a\":";
    append_double_array(details, feedback.motor_current_a);
    details << ",\"motor_inverter_status\":";
    append_array(details, feedback.motor_inverter_status);
    details << ",\"motor_fault_level\":";
    append_array(details, feedback.motor_fault_level);
    details << ",\"steering_mode\":";
    append_array(details, feedback.steering_mode);
    details << ",\"steering_angle_deg\":";
    append_double_array(details, feedback.steering_angle_deg);
    details << ",\"steering_valid\":";
    append_array(details, feedback.steering_valid);
    details << ",\"brake_mode\":";
    append_array(details, feedback.brake_mode);
    details << ",\"brake_pressure_bar\":";
    append_double_array(details, feedback.brake_pressure_bar);
    details << ",\"brake_valid\":";
    append_array(details, feedback.brake_valid);
    details << ",\"brake_fault_level\":";
    append_array(details, feedback.brake_fault_level);
    details << ",\"brake_fault_code\":";
    append_array(details, feedback.brake_fault_code);
    return details.str();
  }

void ProtocolLogger::feedback(
      const mine_teleop::vcu::Feedback& feedback,
      mine_teleop::vcu::State state) {
    event("feedback_snapshot", feedback_fields(feedback, state), false);
  }

void ProtocolLogger::rotate() {
    stream_.flush();
    stream_.close();
    std::error_code error;
    const auto report_rotation_error = [&] {
      if (!error) return;
      report_write_failure(
          "vcu_log_rotation_failed",
          error.message());
      error.clear();
    };
    if (rotations_ > 0) {
      std::filesystem::remove(
          path_.string() + "." + std::to_string(rotations_),
          error);
      report_rotation_error();
      for (int index = rotations_ - 1; index >= 1; --index) {
        const auto source = std::filesystem::path(
            path_.string() + "." + std::to_string(index));
        const auto target = std::filesystem::path(
            path_.string() + "." + std::to_string(index + 1));
        if (std::filesystem::exists(source, error)) {
          report_rotation_error();
          error.clear();
          std::filesystem::rename(source, target, error);
          report_rotation_error();
        } else {
          report_rotation_error();
        }
      }
      error.clear();
      if (std::filesystem::exists(path_, error)) {
        report_rotation_error();
        error.clear();
        std::filesystem::rename(path_, path_.string() + ".1", error);
        report_rotation_error();
      } else {
        report_rotation_error();
      }
    } else {
      std::filesystem::remove(path_, error);
      report_rotation_error();
    }
    stream_.open(path_, std::ios::out | std::ios::trunc);
    bytes_ = 0;
    if (!stream_.is_open()) {
      report_write_failure(
          "vcu_log_rotation_reopen_failed",
          "log rotation could not reopen the active VCU log file");
    }
  }

void ProtocolLogger::write(const std::string& line, bool force_flush) {
    std::lock_guard<std::mutex> lock(write_mutex_);
    if (!stream_.is_open()) return;
    if (bytes_ + line.size() + 1U > max_bytes_) rotate();
    if (!stream_.is_open()) return;
    stream_ << line << '\n';
    if (!stream_) {
      report_write_failure(
          "vcu_log_write_failed",
          "writing the VCU JSONL log failed");
      return;
    }
    bytes_ += line.size() + 1U;
    const auto now = Clock::now();
    if (force_flush ||
        std::chrono::duration<double>(now - last_flush_).count() >= 1.0) {
      stream_.flush();
      if (!stream_) {
        report_write_failure(
            "vcu_log_flush_failed",
            "flushing the VCU JSONL log failed");
        return;
      }
      last_flush_ = now;
    }
  }

void ProtocolLogger::report_write_failure(
      std::string_view issue_code,
      std::string_view error) {
    if (write_failure_reported_) return;
    write_failure_reported_ = true;
    emit_bridge_diagnostic(
        "vehicle_vcu_log_write_failed",
        issue_code,
        "vcu_log_write",
        error,
        "Stop field testing, preserve available logs, and repair filesystem space/permissions.",
        "\"log_path\":\"" + json_escape(path_.string()) + "\"");
  }

bool SocketCan::open(const std::string& interface_name) {
#if defined(MINE_TELEOP_CHASSIS_TESTING)
    if (interface_name == "mt-test") {
      const char* configured_fd = std::getenv("MINE_TELEOP_CHASSIS_TEST_FD");
      if (configured_fd == nullptr || configured_fd[0] == '\0') {
        set_error("adopt_test_fd", EINVAL);
        return false;
      }
      char* end = nullptr;
      errno = 0;
      const long parsed_fd = std::strtol(configured_fd, &end, 10);
      if (errno != 0 || end == configured_fd || *end != '\0' ||
          parsed_fd < 0 || parsed_fd > std::numeric_limits<int>::max()) {
        set_error("adopt_test_fd", EINVAL);
        return false;
      }
      fd_ = ::dup(static_cast<int>(parsed_fd));
      if (fd_ < 0) {
        set_error("adopt_test_fd", errno);
        return false;
      }
      const int flags = ::fcntl(fd_, F_GETFL, 0);
      if (flags < 0 || ::fcntl(fd_, F_SETFL, flags | O_NONBLOCK) < 0) {
        const int error = errno;
        close();
        set_error("adopt_test_fd_nonblocking", error);
        return false;
      }
      last_errno_ = 0;
      last_stage_ = "adopt_test_fd";
      return true;
    }
#endif
    if (interface_name.empty() || interface_name.size() >= IFNAMSIZ) {
      set_error("validate_interface", EINVAL);
      return false;
    }
    fd_ = ::socket(PF_CAN, SOCK_RAW, CAN_RAW);
    if (fd_ < 0) {
      set_error("socket", errno);
      return false;
    }

    ifreq request{};
    std::memcpy(request.ifr_name, interface_name.c_str(), interface_name.size() + 1U);
    if (::ioctl(fd_, SIOCGIFINDEX, &request) < 0) {
      const int error = errno;
      close();
      set_error("resolve_interface_index", error);
      return false;
    }

    sockaddr_can address{};
    address.can_family = AF_CAN;
    address.can_ifindex = request.ifr_ifindex;
    if (::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
      const int error = errno;
      close();
      set_error("bind", error);
      return false;
    }

    const int flags = ::fcntl(fd_, F_GETFL, 0);
    if (flags < 0) {
      const int error = errno;
      close();
      set_error("fcntl_get_flags", error);
      return false;
    }
    if (::fcntl(fd_, F_SETFL, flags | O_NONBLOCK) < 0) {
      const int error = errno;
      close();
      set_error("fcntl_set_nonblocking", error);
      return false;
    }
    last_errno_ = 0;
    last_stage_ = "open";
    return true;
  }

void SocketCan::close() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

int SocketCan::receive(CanFrame& output) const {
    can_frame frame{};
    const auto read_size = ::read(fd_, &frame, sizeof(frame));
    if (read_size < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
      set_error("read", errno);
      return -errno;
    }
    if (read_size != static_cast<ssize_t>(sizeof(frame))) {
      set_error("read_size", EMSGSIZE);
      return -EMSGSIZE;
    }
    if ((frame.can_id & CAN_ERR_FLAG) != 0U || (frame.can_id & CAN_RTR_FLAG) != 0U) {
      last_frame_flags_ = frame.can_id;
      return 2;
    }

    output = CanFrame{};
    output.extended = (frame.can_id & CAN_EFF_FLAG) != 0U;
    output.id = frame.can_id & (output.extended ? CAN_EFF_MASK : CAN_SFF_MASK);
    output.dlc = std::min<std::uint8_t>(frame.can_dlc, 8);
    std::copy_n(frame.data, output.dlc, output.data.begin());
    return 1;
  }

bool SocketCan::send(const CanFrame& input) const {
    can_frame frame{};
    frame.can_id = input.id | (input.extended ? CAN_EFF_FLAG : 0U);
    frame.can_dlc = std::min<std::uint8_t>(input.dlc, 8);
    std::copy_n(input.data.begin(), frame.can_dlc, frame.data);
    const auto written = ::write(fd_, &frame, sizeof(frame));
    if (written == static_cast<ssize_t>(sizeof(frame))) return true;
    set_error("write", written < 0 ? errno : EIO);
    return false;
  }

void SocketCan::set_error(std::string stage, int error) const {
    last_stage_ = std::move(stage);
    last_errno_ = error;
  }

}  // namespace mine_teleop_chassis_internal

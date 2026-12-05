#include "core_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace mine_teleop {
using namespace internal;

VehicleControlService::VehicleControlService(
    const VehicleConfig& config,
    std::string driver_id,
    std::string session_id,
    std::string control_token,
    std::unique_ptr<VehicleAdapter> adapter,
    int telemetry_interval_ms,
    std::function<std::int64_t()> monotonic_clock)
    : vehicle_id_(config.vehicle_id),
      driver_id_(std::move(driver_id)),
      session_id_(std::move(session_id)),
      control_token_(std::move(control_token)),
      commissioning_mode_(config.field_safety.commissioning_mode),
      receiver_(
          config.vehicle_id,
          driver_id_,
          session_id_,
          config.control.max_command_gap_ms,
          kProtocolVersion,
          true,
          control_token_),
      monotonic_clock_(monotonic_clock ? std::move(monotonic_clock) : [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
      }),
      safety_(
          config.control.degraded_timeout_ms,
          config.control.control_timeout_ms,
          config.control.deceleration_profile),
      adapter_(std::move(adapter)),
      require_feedback_before_control_(config.field_safety.require_can_feedback_before_control),
      critical_video_required_(std::any_of(config.cameras.begin(), config.cameras.end(), [](const auto& camera) {
        return camera.enabled && camera.critical_for_control;
      })),
      mock_control_diagnostic_(config.runtime.mock_control_diagnostic),
      max_speed_kph_(config.field_safety.max_speed_kph),
      max_throttle_(config.field_safety.max_throttle),
      full_scale_motor_torque_nm_(config.field_safety.full_scale_motor_torque_nm),
      max_brake_pressure_bar_(config.field_safety.max_brake_pressure_bar),
      max_steering_angle_deg_(config.field_safety.max_steering_angle_deg),
      default_speed_pid_kp_(config.field_safety.speed_pid_kp),
      default_speed_pid_ki_(config.field_safety.speed_pid_ki),
      default_speed_pid_kd_(config.field_safety.speed_pid_kd),
      default_speed_pid_derivative_filter_tau_ms_(
          config.field_safety.speed_pid_derivative_filter_tau_ms),
      default_speed_pid_max_dt_ms_(config.field_safety.speed_pid_max_dt_ms),
      default_motor_torque_rise_rate_nm_per_s_(
          config.field_safety.motor_torque_rise_rate_nm_per_s),

      telemetry_interval_ms_(telemetry_interval_ms),
      degraded_timeout_ms_(config.control.degraded_timeout_ms),
      transient_hold_(config.control.transient_hold) {
  validate_mock_control_diagnostic(config);
  if (mock_control_diagnostic_ && dynamic_cast<MockVehicleAdapter*>(adapter_.get()) == nullptr)
    throw std::invalid_argument("mock control diagnostic requires the built-in mock adapter");
  if (!adapter_) throw std::invalid_argument("vehicle adapter is required");
  if (telemetry_interval_ms_ <= 0) throw std::invalid_argument("telemetry interval must be positive");
  control_limits_ = vehicle_control_limits(config);
}

VehicleControlService::~VehicleControlService() {
  try {
    close();
  } catch (...) {
  }
}

void VehicleControlService::start(std::int64_t /*timestamp_ms*/) {
  if (started_) return;
  adapter_->open();
  try {
    adapter_->clear_runtime_control_profile();
  } catch (...) {
    adapter_->close();
    throw;
  }
  safety_.mark_ready(monotonic_clock_());
  started_ = true;
}

SessionControlProfileResult VehicleControlService::profile_result(
    const SessionControlProfileRequest& request,
    std::int64_t timestamp_ms,
    bool accepted,
    bool idempotent,
    std::string reason) const {
  SessionControlProfileResult result;
  result.vehicle_id = vehicle_id_;
  result.driver_id = driver_id_;
  result.session_id = session_id_;
  result.seq = request.seq == 0 ? 1 : request.seq;
  result.sent_at_utc_ms = std::max<std::int64_t>(timestamp_ms, 0);
  result.accepted = accepted;
  result.idempotent = idempotent;
  result.applied_revision = accepted ? result.seq : 0;
  result.reason = std::move(reason);
  result.effective_profile = active_session_profile_;
  return result;
}

SessionControlProfileResult VehicleControlService::receive_session_profile(
    const SessionControlProfileRequest& request,
    std::int64_t timestamp_ms) {
  if (!started_) throw std::runtime_error("vehicle control service is not started");
  if (timestamp_ms < 0) {
    throw std::invalid_argument("receive_time_ms must be non-negative");
  }
  try {
    ProtocolMetadata{
        request.protocol_version,
        request.vehicle_id,
        request.driver_id,
        request.session_id,
        request.seq,
        request.sent_at_utc_ms}
        .validate();
    if (request.control_token.empty()) {
      throw std::invalid_argument("control_token is required");
    }
  } catch (const std::exception& error) {
    return profile_result(
        request,
        timestamp_ms,
        false,
        false,
        std::string("invalid_profile:") + error.what());
  }
  if (request.vehicle_id != vehicle_id_) {
    return profile_result(request, timestamp_ms, false, false, "wrong_vehicle");
  }
  if (request.driver_id != driver_id_) {
    return profile_result(request, timestamp_ms, false, false, "wrong_driver");
  }
  if (request.session_id != session_id_) {
    return profile_result(request, timestamp_ms, false, false, "wrong_session");
  }
  if (request.control_token != control_token_) {
    return profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "control_token_invalid");
  }
  if (last_session_profile_request_) {
    if (request.seq < last_session_profile_request_->seq) {
      return profile_result(request, timestamp_ms, false, false, "old_seq");
    }
    if (request.seq == last_session_profile_request_->seq) {
      const auto& previous = *last_session_profile_request_;
      const bool is_identical_request =
          request.protocol_version == previous.protocol_version &&
          request.vehicle_id == previous.vehicle_id &&
          request.driver_id == previous.driver_id &&
          request.session_id == previous.session_id &&
          request.seq == previous.seq &&
          request.control_token == previous.control_token &&
          request.profile == previous.profile;
      if (!is_identical_request) {
        return profile_result(
            request,
            timestamp_ms,
            false,
            false,
            "profile_seq_conflict");
      }
      if (!active_session_profile_ && last_session_profile_result_ &&
          last_session_profile_result_->accepted) {
        return profile_result(
            request,
            timestamp_ms,
            false,
            true,
            "session_profile_cleared");
      }
      auto replay = *last_session_profile_result_;
      replay.sent_at_utc_ms = timestamp_ms;
      replay.idempotent = true;
      replay.effective_profile = active_session_profile_;
      last_session_profile_result_ = replay;
      return replay;
    }
  }
  try {
    request.profile.validate();
  } catch (const std::exception& error) {
    return profile_result(
        request,
        timestamp_ms,
        false,
        false,
        std::string("invalid_profile:") + error.what());
  }
  const auto timestamp_delta_ms = timestamp_ms - request.sent_at_utc_ms;
  if (timestamp_delta_ms > kSessionControlProfileMaxAgeMs) {
    return profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "profile_age_exceeded");
  }
  if (timestamp_delta_ms < -kSessionControlProfileMaxAgeMs) {
    return profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "profile_timestamp_in_future");
  }

  const auto cache_result = [&](SessionControlProfileResult result) {
    last_session_profile_request_ = request;
    last_session_profile_result_ = result;
    return result;
  };
  const double target_speed_ceiling_kph = max_speed_kph_ * max_throttle_;
  if (request.profile.target_speed_kph > target_speed_ceiling_kph + 1e-9) {
    return cache_result(profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "target_speed_exceeds_vehicle_limit"));
  }
  if (request.profile.max_motor_torque_nm >
      full_scale_motor_torque_nm_ + 1e-9) {
    return cache_result(profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "motor_torque_exceeds_vehicle_limit"));
  }
  if (request.profile.max_brake_pressure_bar >
      max_brake_pressure_bar_ + 1e-9) {
    return cache_result(profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "brake_pressure_exceeds_vehicle_limit"));
  }
  if (request.profile.max_steering_angle_deg >
      max_steering_angle_deg_ + 1e-9) {
    return cache_result(profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "steering_exceeds_vehicle_limit"));
  }

  const double current_torque_limit = active_session_profile_
      ? active_session_profile_->max_motor_torque_nm
      : 0.0;
  const double current_target_speed = active_session_profile_
      ? active_session_profile_->target_speed_kph
      : 0.0;
  const bool torque_increase =
      request.profile.max_motor_torque_nm > current_torque_limit + 1e-9;
  const bool target_speed_increase =
      request.profile.target_speed_kph > current_target_speed + 1e-9;
  const bool torque_decrease =
      request.profile.max_motor_torque_nm + 1e-9 < current_torque_limit;
  const bool target_speed_decrease =
      request.profile.target_speed_kph + 1e-9 < current_target_speed;
  SessionControlProfile empty_profile{};
  empty_profile.speed_pid_kp = default_speed_pid_kp_;
  empty_profile.speed_pid_ki = default_speed_pid_ki_;
  empty_profile.speed_pid_kd = default_speed_pid_kd_;
  empty_profile.speed_pid_derivative_filter_tau_ms =
      default_speed_pid_derivative_filter_tau_ms_;
  empty_profile.speed_pid_max_dt_ms = default_speed_pid_max_dt_ms_;
  empty_profile.motor_torque_rise_rate_nm_per_s =
      default_motor_torque_rise_rate_nm_per_s_;
  const auto& current_profile = active_session_profile_
      ? *active_session_profile_
      : empty_profile;
  const bool brake_parameters_changed =
      request.profile.max_brake_pressure_bar !=
          current_profile.max_brake_pressure_bar ||
      request.profile.service_brake_pressure_bar !=
          current_profile.service_brake_pressure_bar ||
      request.profile.hard_brake_pressure_bar !=
          current_profile.hard_brake_pressure_bar;
  const bool steering_changed =
      request.profile.max_steering_angle_deg !=
      current_profile.max_steering_angle_deg;
  const bool pid_parameters_changed =
      request.profile.speed_pid_kp != current_profile.speed_pid_kp ||
      request.profile.speed_pid_ki != current_profile.speed_pid_ki ||
      request.profile.speed_pid_kd != current_profile.speed_pid_kd ||
      request.profile.speed_pid_derivative_filter_tau_ms !=
          current_profile.speed_pid_derivative_filter_tau_ms ||
      request.profile.speed_pid_max_dt_ms !=
          current_profile.speed_pid_max_dt_ms ||
      request.profile.motor_torque_rise_rate_nm_per_s !=
          current_profile.motor_torque_rise_rate_nm_per_s;
  const auto adapter_status = adapter_->status();
  const bool mock_bench_bypass =
      commissioning_mode_ == "bench" && adapter_status.adapter_type == "mock";
  const bool first_profile = !active_session_profile_;
  if ((first_profile || target_speed_increase || torque_increase ||
       brake_parameters_changed || steering_changed || pid_parameters_changed ||
       request.profile.parking_idle_timeout_ms != current_profile.parking_idle_timeout_ms ||
       request.profile.consecutive_late_frame_limit != current_profile.consecutive_late_frame_limit ||
       request.profile.critical_camera_stale_brake_ms != current_profile.critical_camera_stale_brake_ms ||
       request.profile.control_recovery_timeout_ms != current_profile.control_recovery_timeout_ms) &&
      !mock_bench_bypass) {
    VcuHandshakeStatus handshake_status;
    bool handshake_status_available = false;
    try {
      handshake_status = adapter_->vcu_handshake_status();
      handshake_status_available = true;
    } catch (...) {
    }
    if (!handshake_status_available || !handshake_status.parking_ready) {
      return cache_result(profile_result(
          request,
          timestamp_ms,
          false,
          false,
          "parking_ready_required_for_profile_increase"));
    }
    if (handshake_status.state != "standby" &&
        handshake_status.state != "disarmed") {
      return cache_result(profile_result(
          request,
          timestamp_ms,
          false,
          false,
          "standby_or_disarmed_required_for_profile_change"));
    }
  }

  try {
    const auto applied_revision =
        adapter_->configure_runtime_control_profile(
            request.profile,
            request.seq);
    if (applied_revision != request.seq) {
      throw std::runtime_error(
          "adapter applied a runtime control revision inconsistent with request seq");
    }
    if ((target_speed_decrease || torque_decrease) &&
        !brake_parameters_changed && !steering_changed &&
        !pid_parameters_changed &&
        last_effective_command_ &&
        safety_.state() == SafetyState::ControlActive) {
      auto reapplied = *last_effective_command_;
      const double profile_throttle_limit = max_speed_kph_ > 0.0
          ? request.profile.target_speed_kph / max_speed_kph_
          : 0.0;
      reapplied.throttle = std::min(
          reapplied.throttle,
          std::min(max_throttle_, profile_throttle_limit));
      if (control_braking_wait_ || recovery_brake_hold_) apply_recovery_brake(reapplied.gear);
      else adapter_->apply_control(reapplied);
      last_effective_command_ = std::move(reapplied);
    }
  } catch (...) {
    try {
      adapter_->apply_safe_stop(
          ControlOutput{"N", 0.0, 0.0, 1.0, true},
          {VehicleStopSource::SoftwareFault,
           VehicleStopReason::ControlApplyFailed});
    } catch (...) {
    }
    clear_session_profile();
    return cache_result(profile_result(
        request,
        timestamp_ms,
        false,
        false,
        "adapter_session_profile_apply_failed"));
  }

  active_session_profile_ = request.profile;
  transient_hold_.reset();
  hold_output_.reset();
  receiver_.set_consecutive_late_frame_limit(request.profile.consecutive_late_frame_limit);
  if (safety_.state() == SafetyState::TimeoutBrake && mock_bench_bypass) {
    if (safety_.reset_to_standby()) {
      timeout_profile_revoked_ = false;
      adapter_safe_stop_active_ = false;
      control_braking_wait_ = false;
      recovery_brake_hold_ = false;
      driver_control_link_ready_ = true;
      operator_input_ready_ = true;
      recovery_samples_healthy_ = true;
      timing_rearm_required_ = true;
    }
  }
  return cache_result(profile_result(
      request,
      timestamp_ms,
      true,
      false,
      "accepted"));
}

ReceiveResult VehicleControlService::receive_command(const ControlCommand& command, std::int64_t timestamp_ms) {
  if (!started_) throw std::runtime_error("vehicle control service is not started");
  const auto arrival_monotonic_ms = monotonic_clock_();
  ReceiveResult result;
  if (command.estop) {
    result = receiver_.accept(command, timestamp_ms, arrival_monotonic_ms);
    if (result.accepted && result.command) {
      // Latch a valid ESTOP and revoke traction authority before any adapter
      // call. A failed physical stop must never lose the outer safety latch.
      safety_.on_valid_command(*result.command, arrival_monotonic_ms);
      end_transient_hold("estop");
      clear_session_profile();
    } else {
      evaluate_control_watchdog();
    }
  } else {
    // The receive path can keep running even if the periodic loop is delayed.
    // Advance the same watchdog here so fresh packets cannot bypass a hard
    // timeout merely because tick() has not been scheduled.
    evaluate_control_watchdog();
    if (active_session_profile_ && safety_.state() == SafetyState::Hold &&
        safety_.last_valid_receive_ms() && arrival_monotonic_ms - *safety_.last_valid_receive_ms() >=
            control_limits_.at("read_only_control_safety").at("degraded_timeout_ms").get<int>()) {
      if (transient_hold_enabled() && !control_braking_wait_ && !recovery_brake_hold_)
        handle_transient_action(transient_hold_.set_cause(detail::TransientCause::ControlGap, true, arrival_monotonic_ms),
            ControlRecoveryCause::ControlLink, timestamp_ms);
      else
        set_control_braking_wait(true, timestamp_ms, ControlRecoveryCause::ControlLink);
    }
    result = receiver_.accept(command, timestamp_ms, arrival_monotonic_ms);
  }
  if (!result.accepted || !result.command) {
    const bool timing_violation = result.reason == "command_gap_exceeded";
    if (timing_violation && active_session_profile_ &&
        (safety_.state() == SafetyState::ControlActive ||
         safety_.state() == SafetyState::Hold)) {
      if (transient_hold_enabled() && !control_braking_wait_ && !recovery_brake_hold_) {
        // Late commands are one more transient cause: hold instead of braking.
        handle_transient_action(transient_hold_.set_cause(detail::TransientCause::LateCommands, true, arrival_monotonic_ms),
            ControlRecoveryCause::ControlLink, timestamp_ms);
      } else {
        timing_rearm_required_ = true;
        safety_.require_input_rearm();
        set_control_braking_wait(true, timestamp_ms, ControlRecoveryCause::ControlLink);
        evaluate_control_watchdog();
        result.issue_code = "control_input_rearm_required";
      }
    }
    return result;
  }
  auto& effective = *result.command;
  if (!effective.estop && effective.mock_control_diagnostic != mock_control_diagnostic_)
    return {false, "control_diagnostic_scope_mismatch", std::nullopt, {}};
  if (!effective.estop && !active_session_profile_) {
    // A hard timeout already owns the staged watchdog stop. Do not replace it
    // with SessionProfileRequired when the next packet observes the revocation.
    if (!adapter_safe_stop_active_ &&
        safety_.state() != SafetyState::TimeoutBrake) {
      adapter_->apply_safe_stop(
          ControlOutput{"N", 0.0, 0.0, 1.0, false, true},
          {VehicleStopSource::SoftwareFault,
           VehicleStopReason::SessionProfileRequired});
    }
    return {false, "session_control_profile_required", std::nullopt, {}};
  }
  if (!effective.estop) {
    const bool hold_mode = transient_hold_enabled();
    if (!hold_mode && transient_hold_.active()) {
      transient_hold_.reset();
      hold_output_.reset();
    }
    // Only authenticated, fresh, in-order commands may change the driver's
    // view-health report. It withdraws motion before this command can apply.
    // The vehicle's enabled camera configuration owns this gate. With no
    // critical cameras, a stale/unknown browser video report cannot enable it.
    driver_critical_video_ready_ = !critical_video_required_ || effective.critical_video_ready;
    // Only a stale/recovering view is transient; the driver marks anything else a fault.
    driver_critical_video_transient_ = hold_mode && !driver_critical_video_ready_ && effective.critical_video_transient;
    operator_input_ready_ = effective.operator_input_ready;
    driver_control_link_ready_ = effective.control_link_ready;
    recovery_samples_healthy_ = effective.recovery_sample_healthy;
    const bool historical_brake_event = effective.recovery_brake_revision != recovery_brake_revision_;
    recovery_bad_sample_revision_ = effective.recovery_bad_sample_revision;
    recovery_brake_revision_ = effective.recovery_brake_revision;
    if (historical_brake_event) set_control_braking_wait(true, timestamp_ms, ControlRecoveryCause::ReadinessHistory);
    const bool video_fault = !driver_critical_video_ready_ && !driver_critical_video_transient_;
    if (video_fault || !operator_input_ready_ || !driver_control_link_ready_)
      set_control_braking_wait(true, timestamp_ms, !driver_control_link_ready_ ? ControlRecoveryCause::ControlLink
          : !operator_input_ready_ ? ControlRecoveryCause::InputLease : ControlRecoveryCause::CriticalVideo);
    if (hold_mode && !control_braking_wait_) {
      // This authenticated, fresh command clears the gap and lateness causes; a
      // hold ends only after consecutive fresh commands with every cause gone.
      handle_transient_action(transient_hold_.set_cause(detail::TransientCause::ControlGap, false, arrival_monotonic_ms),
          ControlRecoveryCause::ControlLink, timestamp_ms);
      handle_transient_action(transient_hold_.set_cause(detail::TransientCause::LateCommands, false, arrival_monotonic_ms),
          ControlRecoveryCause::ControlLink, timestamp_ms);
      handle_transient_action(transient_hold_.set_cause(detail::TransientCause::DriverVideoStale,
          driver_critical_video_transient_, arrival_monotonic_ms), ControlRecoveryCause::CriticalVideo, timestamp_ms);
      handle_transient_action(transient_hold_.note_fresh_command(arrival_monotonic_ms),
          ControlRecoveryCause::ControlLink, timestamp_ms);
    }
  }
  const bool has_motion_request =
      effective.throttle > 1e-9 || std::abs(effective.steering) > 1e-9;
  if (!effective.estop && control_braking_wait_ && !has_motion_request &&
      last_effective_command_ && effective.gear != last_effective_command_->gear) {
    // Preserve the vehicle's active gear on neutral recovery heartbeats when the
    // driver's route-recovery gear lags behind an already applied gear shift,
    // instead of rejecting every heartbeat and starving the 800 ms watchdog.
    effective.gear = last_effective_command_->gear;
    if (result.command) result.command->gear = last_effective_command_->gear;
    result.warnings.emplace_back("control_recovery_gear_preserved");
  }
  if (!effective.estop && (control_braking_wait_ || timing_rearm_required_ ||
      (safety_.state() == SafetyState::Hold && !transient_hold_.active())) &&
      has_motion_request) {
    // Recovery is intentionally explicit: a command gap withdraws traction,
    // and a fresh neutral command must be applied before any prior held input
    // can produce torque again. Brake remains allowed during this re-arm.
    result.accepted = false;
    result.reason = "degraded_neutral_required";
    result.command.reset();
    result.issue_code = "control_input_rearm_required";
    return result;
  }
  const auto vehicle_limited_throttle =
      std::min(effective.throttle, max_throttle_);
  const double session_throttle_limit = active_session_profile_
      ? (max_speed_kph_ > 0.0
             ? active_session_profile_->target_speed_kph / max_speed_kph_
             : 0.0)
      : max_throttle_;
  const auto limited_throttle = std::min(
      vehicle_limited_throttle,
      session_throttle_limit);
  const double session_steering_angle_limit = active_session_profile_
      ? active_session_profile_->max_steering_angle_deg
      : max_steering_angle_deg_;
  const auto steering_limit =
      std::min(max_steering_angle_deg_, session_steering_angle_limit) / 30.0;
  const auto limited_steering =
      std::clamp(effective.steering, -steering_limit, steering_limit);
  if (vehicle_limited_throttle != effective.throttle) {
    result.warnings.emplace_back("vehicle_max_throttle_applied");
  }
  if (limited_throttle != vehicle_limited_throttle) {
    result.warnings.emplace_back("session_target_speed_applied");
  }
  if (limited_throttle != effective.throttle) {
    effective.throttle = limited_throttle;
  }
  if (limited_steering != effective.steering) {
    result.warnings.emplace_back(
        active_session_profile_ &&
                session_steering_angle_limit + 1e-9 < max_steering_angle_deg_
            ? "session_max_steering_applied"
            : "vehicle_max_steering_applied");
    effective.steering = limited_steering;
  }
  bool feedback_poll_failed = false;
  if (!result.command->estop) {
    try {
      adapter_->poll_feedback();
    } catch (const std::exception&) {
      feedback_poll_failed = true;
    }
  }
  const bool adapter_safety_observed = refresh_adapter_safe_stop_state();
  if (!result.command->estop && adapter_safe_stop_active_) {
    return {false, "adapter_safe_stop_active", std::nullopt, result.warnings};
  }
  if (!result.command->estop) {
    if (!adapter_safety_observed) {
      safety_.mark_fault();
      adapter_->apply_safe_stop(
          safety_.current_output(monotonic_clock_()),
          {VehicleStopSource::SoftwareFault,
           VehicleStopReason::AdapterSafetyStatusUnavailable});
      clear_session_profile();
      return {false, "adapter_safety_status_unavailable", std::nullopt, result.warnings};
    }
    if (feedback_poll_failed && require_feedback_before_control_) {
      safety_.mark_fault();
      adapter_->apply_safe_stop(
          safety_.current_output(monotonic_clock_()),
          {VehicleStopSource::SoftwareFault,
           VehicleStopReason::CanFeedbackMissing});
      clear_session_profile();
      return {false, "can_feedback_poll_failed", std::nullopt, result.warnings};
    }
    if (require_feedback_before_control_ && !adapter_->feedback_ready()) {
      adapter_->apply_safe_stop(
          ControlOutput{"N", 0.0, 0.0, 1.0, false, true},
          {VehicleStopSource::SoftwareFault,
           VehicleStopReason::CanFeedbackMissing});
      clear_session_profile();
      return {false, "can_feedback_missing", std::nullopt, result.warnings};
    }
  }
  auto safety_command = *result.command;
  if (!safety_command.estop && active_session_profile_) {
    safety_command.brake = vehicle_normalized_brake_request(
        safety_command.brake,
        active_session_profile_->max_brake_pressure_bar,
        max_brake_pressure_bar_);
  }
  bool holding = false;
  if (!safety_command.estop &&
      safety_.state() != SafetyState::Estop &&
      safety_.state() != SafetyState::Fault) {
    try {
      const bool fresh_motion = !control_braking_wait_ &&
          (result.command->throttle > 1e-9 || std::abs(result.command->steering) > 1e-9);
      holding = transient_hold_enabled() && transient_hold_.active() && hold_output_.has_value();
      if (control_braking_wait_ || (recovery_brake_hold_ && !fresh_motion)) {
        apply_recovery_brake(result.command->gear);
        result.command->brake = safety_command.brake = 1.0;
        result.warnings.emplace_back("control_recovery_safety_brake_applied");
      } else if (holding) {
        // Fresh commands keep arriving but the hold has not resumed yet: keep
        // withholding traction, and never release the driver's own braking.
        hold_output_->brake = std::max(safety_command.brake, transient_hold_.config().hold_brake);
        apply_hold_output();
        result.warnings.emplace_back("transient_hold_traction_withheld");
      } else {
        adapter_->apply_control(*result.command);
        // Rejected actuator/gear transactions must leave the independent
        // brake held. Release only after fresh motion was actually accepted.
        if (fresh_motion) recovery_brake_hold_ = false;
      }
    } catch (const VehicleAdapterControlRejected& error) {
      result.accepted = false;
      result.reason = "adapter_control_rejected";
      result.command.reset();
      result.issue_code = error.issue_code();
      return result;
    }
    safety_.on_valid_command(safety_command, arrival_monotonic_ms);
    if (!control_braking_wait_) timing_rearm_required_ = false;
    // During a hold the gear and steering stay at the last fresh pre-hold command.
    if (!holding) last_effective_command_ = *result.command;
    return result;
  }

  // ESTOP is a safety latch, not an ordinary actuator transaction: preserve
  // it even when the adapter cannot apply the physical stop. Ordinary commands
  // received while ESTOP/Fault is already latched must not reach apply_control.
  safety_.on_valid_command(safety_command, arrival_monotonic_ms);
  if (!adapter_safe_stop_active_ ||
      safety_.state() == SafetyState::Estop ||
      safety_.state() == SafetyState::Fault) {
    if (safety_.state() == SafetyState::Estop ||
        safety_.state() == SafetyState::Fault) {
      clear_session_profile();
    }
    const VehicleStopContext stop_context = safety_.state() == SafetyState::Estop
        ? VehicleStopContext{
              VehicleStopSource::DriverPage,
              VehicleStopReason::OperatorEstop}
        : VehicleStopContext{
              VehicleStopSource::SoftwareFault,
              VehicleStopReason::VcuStateFault};
    adapter_->apply_safe_stop(
        safety_.current_output(monotonic_clock_()),
        stop_context);
  }
  return result;
}

bool VehicleControlService::request_vcu_handshake() {
  if (!started_) throw std::runtime_error("vehicle control service is not started");
  if (!active_session_profile_) return false;
  if (safety_.state() == SafetyState::Estop ||
      safety_.state() == SafetyState::Fault) {
    return false;
  }
  if (!adapter_->request_vcu_handshake()) return false;
  if (!safety_.reset_to_standby()) return false;
  timeout_profile_revoked_ = false;
  adapter_safe_stop_active_ = false;
  control_braking_wait_ = false;
  recovery_brake_hold_ = false;
  driver_control_link_ready_ = true;
  operator_input_ready_ = true;
  recovery_samples_healthy_ = true;
  return true;
}

bool VehicleControlService::disconnect_vcu_handshake() {
  if (!started_) throw std::runtime_error("vehicle control service is not started");
  const bool disconnected = adapter_->disconnect_vcu_handshake();
  if (disconnected) {
    adapter_safe_stop_active_ = true;
    clear_session_profile();
  }
  return disconnected;
}

void VehicleControlService::tick(std::int64_t timestamp_ms) {
  if (!started_) throw std::runtime_error("vehicle control service is not started");
  bool feedback_poll_failed = false;
  try {
    adapter_->poll_feedback();
  } catch (const std::exception&) {
    feedback_poll_failed = true;
  }
  const bool adapter_safety_observed = refresh_adapter_safe_stop_state();
  if ((!adapter_safety_observed || feedback_poll_failed) &&
      !adapter_safe_stop_active_ &&
      require_feedback_before_control_ &&
      safety_.state() != SafetyState::Estop &&
      safety_.state() != SafetyState::Fault) {
    safety_.mark_fault();
  }
  evaluate_control_watchdog();
  if (transient_hold_enabled()) {
    const auto cause = transient_recovery_cause();
    handle_transient_action(transient_hold_.tick(monotonic_clock_()), cause, timestamp_ms);
  }
  apply_recovery_brake();
  if (transient_hold_enabled() && transient_hold_.active()) apply_hold_output();
  const auto telemetry_monotonic_ms = monotonic_clock_();
  if (!last_telemetry_ms_ || telemetry_monotonic_ms - *last_telemetry_ms_ >= telemetry_interval_ms_) {
    try {
      if (telemetry_history_.size() == kMaxVehicleTelemetryHistory) telemetry_history_.pop_front();
      telemetry_history_.push_back(build_telemetry(timestamp_ms));
      last_telemetry_ms_ = telemetry_monotonic_ms;
    } catch (...) {
      // Control safety was already evaluated above from the same adapter. A
      // failed observability snapshot must not tear down an adapter-owned stop
      // or prevent the outer fault path from keeping the vehicle stopped.
    }
  }
}

bool VehicleControlService::transient_hold_enabled() const {
  return transient_hold_.config().enabled && active_session_profile_.has_value();
}

ControlRecoveryCause VehicleControlService::transient_recovery_cause() const {
  const auto causes = transient_hold_.causes();
  const auto video = static_cast<unsigned>(detail::TransientCause::DriverVideoStale) |
      static_cast<unsigned>(detail::TransientCause::VehicleVideoStale);
  return (causes & video) != 0 ? ControlRecoveryCause::CriticalVideo : ControlRecoveryCause::ControlLink;
}

void VehicleControlService::record_transient_event(std::string_view event) {
  auto details = transient_hold_.status(monotonic_clock_(), active_session_profile_.has_value());
  details["event"] = std::string(event);
  if (transient_hold_events_.size() >= 16) transient_hold_events_.pop_front();
  transient_hold_events_.push_back(std::move(details));
}

std::vector<Json> VehicleControlService::drain_transient_hold_events() {
  std::vector<Json> events(transient_hold_events_.begin(), transient_hold_events_.end());
  transient_hold_events_.clear();
  return events;
}

void VehicleControlService::apply_hold_output() {
  if (!hold_output_ || !active_session_profile_ || adapter_safe_stop_active_ ||
      (safety_.state() != SafetyState::ControlActive && safety_.state() != SafetyState::Hold)) return;
  // The same non-latching output family as the recovery brake: it keeps the
  // handshake and profile, never refreshes the control watchdog, and the bridge
  // apply watchdog still sees a successful apply every tick.
  adapter_->apply_safe_stop(*hold_output_, {});
}

void VehicleControlService::end_transient_hold(std::string_view reason) {
  if (!transient_hold_.active()) return;
  if (transient_hold_.escalate_active(monotonic_clock_(), reason) == detail::TransientHoldAction::Escalate) {
    hold_output_.reset();
    record_transient_event("vehicle_transient_hold_escalated");
  }
}

double VehicleControlService::current_brake_floor() const {
  if (control_braking_wait_ || recovery_brake_hold_) return 1.0;
  return transient_hold_.active() ? transient_hold_.config().hold_brake : 0.0;
}

bool VehicleControlService::handle_transient_action(detail::TransientHoldAction action,
    ControlRecoveryCause cause, std::int64_t timestamp_ms) {
  switch (action) {
    case detail::TransientHoldAction::Enter: {
      // Traction is withdrawn; gear and steering stay at the last fresh command
      // and the brake is the driver's own request, raised to the light-brake floor.
      ControlOutput output;
      output.gear = last_effective_command_ ? last_effective_command_->gear : "N";
      if (output.gear.empty()) output.gear = "N";
      output.steering = last_effective_command_ ? last_effective_command_->steering : 0.0;
      const double operator_brake = last_effective_command_ && active_session_profile_
          ? vehicle_normalized_brake_request(last_effective_command_->brake,
                active_session_profile_->max_brake_pressure_bar, max_brake_pressure_bar_)
          : 0.0;
      output.brake = std::max(operator_brake, transient_hold_.config().hold_brake);
      hold_output_ = output;
      apply_hold_output();
      record_transient_event("vehicle_transient_hold_entered");
      return false;
    }
    case detail::TransientHoldAction::Resume:
      hold_output_.reset();
      record_transient_event("vehicle_transient_hold_resumed");
      return false;
    case detail::TransientHoldAction::Escalate:
      hold_output_.reset();
      record_transient_event("vehicle_transient_hold_escalated");
      set_control_braking_wait(true, timestamp_ms, cause);
      return true;
    case detail::TransientHoldAction::None:
    case detail::TransientHoldAction::Hold:
      return false;
  }
  return false;
}

void VehicleControlService::observe_vehicle_video_transient(bool stale, std::int64_t timestamp_ms) {
  vehicle_video_transient_ = stale;
  if (!transient_hold_enabled() || control_braking_wait_ || recovery_brake_hold_) return;
  handle_transient_action(transient_hold_.set_cause(detail::TransientCause::VehicleVideoStale, stale, monotonic_clock_()),
      ControlRecoveryCause::CriticalVideo, timestamp_ms);
}

void VehicleControlService::note_transport_epoch_changed(std::int64_t timestamp_ms) {
  if (!transient_hold_.active()) return;
  handle_transient_action(transient_hold_.escalate_active(monotonic_clock_(), "transport_epoch_changed"),
      ControlRecoveryCause::ControlLink, timestamp_ms);
}

void VehicleControlService::set_control_braking_wait(bool waiting, std::int64_t /*timestamp_ms*/, ControlRecoveryCause cause) {
  if (control_braking_wait_ == waiting) return;
  // Any other fault that starts a braking wait ends an active hold first.
  if (waiting) end_transient_hold("fault_during_hold");
  control_braking_wait_ = waiting;
  if (waiting) {
    recovery_cause_ = cause;
    const bool active_driving_session = active_session_profile_.has_value() &&
        (safety_.state() == SafetyState::ControlActive || safety_.state() == SafetyState::Hold);
    if (active_driving_session) {
      recovery_brake_hold_ = true;
      timing_rearm_required_ = true;
      safety_.require_input_rearm();
    }
  } else {
    transient_hold_.escalation_cleared();
    if (recovery_brake_hold_) {
      timing_rearm_required_ = true;
      safety_.require_input_rearm();
    } else {
      timing_rearm_required_ = false;
    }
  }
  evaluate_control_watchdog();
  if (waiting) apply_recovery_brake();
}

void VehicleControlService::apply_recovery_brake(std::string_view gear_override) {
  if ((!control_braking_wait_ && !recovery_brake_hold_) || !active_session_profile_ || adapter_safe_stop_active_ ||
      (safety_.state() != SafetyState::ControlActive && safety_.state() != SafetyState::Hold)) return;
  const auto gear = !gear_override.empty() ? std::string(gear_override)
      : last_effective_command_ ? last_effective_command_->gear : adapter_->read_telemetry().gear;
  // This is the existing non-latching safety output, not a synthetic received
  // command. It keeps the handshake and profile but never refreshes 800 ms.
  adapter_->apply_safe_stop(ControlOutput{gear, 0.0, 0.0, 1.0, false, false}, {});
}

void VehicleControlService::evaluate_control_watchdog() {
  const auto now = monotonic_clock_();
  safety_.tick(now);
  if (safety_.state() != SafetyState::TimeoutBrake) {
    timeout_profile_revoked_ = false;
  }
  // A control gap becomes a hold instead of an immediate braking wait. DEGRADED alone is not a gap:
  // require_input_rearm() also forces it (for example when a braking wait is released) while commands keep
  // arriving, so the gap itself, measured from the last valid command, must have reached the threshold.
  const auto last_valid = safety_.last_valid_receive_ms();
  if (transient_hold_enabled() && !control_braking_wait_ && !recovery_brake_hold_ && !transient_hold_.escalated() &&
      safety_.state() == SafetyState::Hold && last_valid && now - *last_valid >= degraded_timeout_ms_ &&
      handle_transient_action(transient_hold_.set_cause(detail::TransientCause::ControlGap, true, now),
          ControlRecoveryCause::ControlLink, 0))
    return;  // Escalation already re-entered this function through set_control_braking_wait.
  if (safety_.state() == SafetyState::Hold || safety_.state() == SafetyState::TimeoutBrake ||
      safety_.state() == SafetyState::Estop || safety_.state() == SafetyState::Fault) {
    // Revoke software traction authority before touching the adapter. This
    // remains true even when the physical safe-stop call reports an error.
    if (safety_.state() == SafetyState::TimeoutBrake) {
      if (!timeout_profile_revoked_) {
        timeout_profile_revoked_ = true;
        end_transient_hold("hard_timeout");
        clear_session_profile();
      }
    } else if (safety_.state() != SafetyState::Hold) {
      end_transient_hold("safety_latched");
      clear_session_profile();
    }
    const bool adapter_owns_recoverable_stop =
        adapter_safe_stop_active_ &&
        (safety_.state() == SafetyState::Hold ||
         safety_.state() == SafetyState::TimeoutBrake);
    if (!adapter_owns_recoverable_stop) {
      VehicleStopContext stop_context{
          VehicleStopSource::SoftwareFault,
          VehicleStopReason::VcuStateFault};
      if (safety_.state() == SafetyState::Hold ||
          safety_.state() == SafetyState::TimeoutBrake) {
        stop_context = {
            VehicleStopSource::Watchdog,
            VehicleStopReason::OuterControlTimeout};
      } else if (safety_.state() == SafetyState::Estop) {
        stop_context = {
            VehicleStopSource::DriverPage,
            VehicleStopReason::OperatorEstop};
      }
      if (safety_.state() == SafetyState::Hold &&
          (control_braking_wait_ || recovery_brake_hold_)) {
        // Receive can reject old motion before its ordinary apply path runs.
        // Never pulse the previous command's brake value between recovery
        // safety outputs, including when rearm first enters DEGRADED.
        apply_recovery_brake();
      } else if (safety_.state() == SafetyState::Hold && transient_hold_enabled() &&
                 transient_hold_.active() && hold_output_) {
        apply_hold_output();
      } else {
        auto output = safety_.current_output(monotonic_clock_());
        // The floor raises only the brake value. Latching still follows the
        // staged profile because full_emergency_brake was computed before it,
        // and the staged output must not drop below a brake already being held.
        if (safety_.state() == SafetyState::TimeoutBrake) output.brake = std::max(output.brake, current_brake_floor());
        adapter_->apply_safe_stop(output, stop_context);
      }
    }
    // DEGRADED is the recoverable 300 ms control-gap state: traction has
    // already been withdrawn above, but the acknowledged session limits must
    // remain installed so one fresh packet can re-arm receiver timing and a
    // subsequent fresh neutral command can restore active control before the
    // hard timeout. Hard-timeout/latching states still require a new parked
    // handshake after the profile has been revoked above.
  }
}

bool VehicleControlService::reset_estop(
    bool local_confirmed,
    std::string_view authorized_by,
    std::int64_t /*timestamp_ms*/) {
  if (safety_.state() != SafetyState::Estop || !local_confirmed || authorized_by.empty()) {
    return false;
  }
  std::string adapter_gear;
  try {
    const auto telemetry = adapter_->read_telemetry();
    const auto handshake = adapter_->vcu_handshake_status();
    adapter_gear = telemetry.gear;
    adapter_safe_stop_active_ = telemetry.estop || handshake.disarming;
    if (handshake.disarming) return false;
  } catch (...) {
    return false;
  }

  // Clear only the adapter's recoverable software stop before releasing the
  // outer ESTOP latch. Preserve the actual gear so a stopped D/R vehicle does
  // not enter WaitGear before the bridge can clear its software stop. A
  // physical or hard safety latch rejects this ordinary zero-output apply;
  // keep the outer latch and service alive in that case.
  try {
    adapter_->apply_safe_stop(
        ControlOutput{adapter_gear, 0.0, 0.0, 0.0, false},
        {});
  } catch (...) {
    adapter_safe_stop_active_ = true;
    return false;
  }

  const bool reset = safety_.reset_estop(local_confirmed, authorized_by, monotonic_clock_());
  if (!reset) return false;
  adapter_safe_stop_active_ = false;
  static_cast<void>(refresh_adapter_safe_stop_state());
  return true;
}

void VehicleControlService::close(VehicleStopContext context) {
  if (!started_) return;
  // The adapter close is the only path that runs the bridge's reverse VCU
  // handshake and confirms the electronic parking brakes. A failed service-
  // brake apply must not skip it: that would leave the vehicle unparked when
  // the control process exits. Preserve the first failure for diagnostics.
  std::exception_ptr safe_stop_error;
  try {
    adapter_->apply_safe_stop(
        ControlOutput{"N", 0.0, 0.0, 1.0, true},
        context);
  } catch (...) {
    safe_stop_error = std::current_exception();
  }
  clear_session_profile();
  started_ = false;
  std::exception_ptr adapter_close_error;
  try {
    adapter_->close();
  } catch (...) {
    adapter_close_error = std::current_exception();
  }
  if (adapter_close_error) std::rethrow_exception(adapter_close_error);
  if (safe_stop_error) std::rethrow_exception(safe_stop_error);
}

Json VehicleControlService::control_timing(std::int64_t /*timestamp_ms*/) const {
  const auto last_valid = safety_.last_valid_receive_ms();
  return {{"timer_domain", "steady_clock"},
          {"consecutive_late_frame_limit", receiver_.consecutive_late_frame_limit()},
          {"consecutive_late_frames", receiver_.consecutive_late_frames()},
          {"last_valid_command_seq", last_effective_command_ ? last_effective_command_->seq : 0},
          {"control_braking_wait", control_braking_wait_},
          {"recovery_brake_hold", recovery_brake_hold_},
          {"control_recovery_cause", (control_braking_wait_ || recovery_brake_hold_) ? to_string(recovery_cause_) : ""},
          {"critical_video_required", critical_video_required_},
          {"mock_control_diagnostic", mock_control_diagnostic_},
          {"driver_critical_video_ready", driver_critical_video_ready_},
          {"driver_time_sync_ready", true},
          {"operator_input_ready", operator_input_ready_},
          {"driver_control_link_ready", driver_control_link_ready_},
          {"recovery_samples_healthy", recovery_samples_healthy_},
          {"recovery_bad_sample_revision", recovery_bad_sample_revision_},
          {"recovery_brake_revision", recovery_brake_revision_},
          {"rearm_required", control_braking_wait_ || timing_rearm_required_ ||
              (safety_.state() == SafetyState::Hold && receiver_.consecutive_late_frame_limit() == 1 &&
               !(transient_hold_enabled() && !transient_hold_.escalated()))},
          {"transient_hold", transient_hold_.status(monotonic_clock_(), active_session_profile_.has_value())},
          {"driver_critical_video_transient", driver_critical_video_transient_},
          {"vehicle_video_transient", vehicle_video_transient_},
          {"last_valid_control_age_ms", last_valid ? Json(std::max<std::int64_t>(0, monotonic_clock_() - *last_valid)) : Json(nullptr)},
          {"control_timeout_ms", control_limits_.at("read_only_control_safety").at("control_timeout_ms")}};
}

std::pair<int, int> VehicleControlService::recovery_timing() const {
  if (active_session_profile_) return {active_session_profile_->critical_camera_stale_brake_ms,
                                      active_session_profile_->control_recovery_timeout_ms};
  return {control_limits_.at("default_critical_camera_stale_brake_ms").get<int>(),
          control_limits_.at("default_control_recovery_timeout_ms").get<int>()};
}

Json VehicleControlService::build_telemetry(std::int64_t timestamp_ms) {
  const auto telemetry = adapter_->read_telemetry();
  return {
      {"event", "vehicle_telemetry"},
      {"protocol_version", kProtocolVersion},
      {"vehicle_id", vehicle_id_},
      {"driver_id", driver_id_},
      {"session_id", session_id_},
      {"seq", ++telemetry_sequence_},
      {"sent_at_utc_ms", timestamp_ms},
      {"safety_state", to_string(safety_.state())},
      {"control_timing", control_timing(timestamp_ms)},
      {"speed_mps", telemetry.speed_mps},
      {"gear", telemetry.gear},
      {"steering_feedback", telemetry.steering_feedback},
      {"throttle_feedback", telemetry.throttle_feedback},
      {"brake_feedback", telemetry.brake_feedback},
      {"estop", telemetry.estop},
      {"stop_source", telemetry.stop_source},
      {"stop_reason", telemetry.stop_reason},
      {"stop_sequence", telemetry.stop_sequence},
      {"can_feedback", telemetry.can_feedback.to_json()},
      {"vehicle_adapter", adapter_->status().to_json()},
      {"vcu_handshake", adapter_->vcu_handshake_status().to_json()},
      {"control_limits", control_limits()},
      {"session_control_profile", session_control_profile()},
  };
}

bool VehicleControlService::refresh_adapter_safe_stop_state() noexcept {
  try {
    const auto telemetry = adapter_->read_telemetry();
    const auto handshake = adapter_->vcu_handshake_status();
    adapter_safe_stop_active_ = telemetry.estop || handshake.disarming;
    if (adapter_safe_stop_active_) clear_session_profile();
    return true;
  } catch (...) {
    // Preserve an already observed adapter-owned stop. Otherwise callers move
    // active control into their existing outer fault/safe-stop path.
    return false;
  }
}

void VehicleControlService::clear_session_profile() noexcept {
  timing_rearm_required_ = false;
  recovery_brake_hold_ = false;
  active_session_profile_.reset();
  last_effective_command_.reset();
  if (last_session_profile_result_) {
    last_session_profile_result_->accepted = false;
    last_session_profile_result_->idempotent = false;
    last_session_profile_result_->applied_revision = 0;
    last_session_profile_result_->reason = "session_profile_cleared";
    last_session_profile_result_->effective_profile.reset();
  }
  try {
    adapter_->clear_runtime_control_profile();
  } catch (...) {
  }
}

Json vehicle_control_limits(const VehicleConfig& config) {
  Json deceleration_profile = Json::array();
  for (const auto& stage : config.control.deceleration_profile) {
    deceleration_profile.push_back(
        {{"after_ms", stage.after_ms}, {"brake", stage.brake}});
  }
  const Json read_only_control_safety = {
      {"control_rate_hz", config.control.rate_hz},
      {"max_command_gap_ms", config.control.max_command_gap_ms},
      {"degraded_timeout_ms", config.control.degraded_timeout_ms},
      {"control_timeout_ms", config.control.control_timeout_ms},
      {"deceleration_profile", std::move(deceleration_profile)},
      {"speed_feedback_timeout_ms",
       config.field_safety.speed_feedback_timeout_ms},
      {"hard_overspeed_margin_kph",
       config.field_safety.hard_overspeed_margin_kph},
      {"require_can_feedback_before_control",
       config.field_safety.require_can_feedback_before_control},
      {"require_local_estop_reset",
       config.field_safety.require_local_estop_reset},
      {"require_time_sync", config.field_safety.require_time_sync},
      {"max_time_sync_uncertainty_ms",
       config.field_safety.max_time_sync_uncertainty_ms},
      {"time_sync_interval_ms", config.field_safety.time_sync_interval_ms},
      {"time_sync_samples", config.field_safety.time_sync_samples},
      {"commissioning_mode", config.field_safety.commissioning_mode},
  };
  return {
      {"max_speed_kph", config.field_safety.max_speed_kph},
      {"default_critical_camera_stale_brake_ms", config.runtime.critical_camera_stale_brake_ms},
      {"default_control_recovery_timeout_ms", config.runtime.control_recovery_timeout_ms},
      {"max_throttle", config.field_safety.max_throttle},
      {"full_scale_motor_torque_nm", config.field_safety.full_scale_motor_torque_nm},
      {"max_brake_pressure_bar", config.field_safety.max_brake_pressure_bar},
      {"max_steering_angle_deg", config.field_safety.max_steering_angle_deg},
      {"default_speed_pid_kp", config.field_safety.speed_pid_kp},
      {"default_speed_pid_ki", config.field_safety.speed_pid_ki},
      {"default_speed_pid_kd", config.field_safety.speed_pid_kd},
      {"default_speed_pid_derivative_filter_tau_ms",
       config.field_safety.speed_pid_derivative_filter_tau_ms},
      {"default_speed_pid_max_dt_ms", config.field_safety.speed_pid_max_dt_ms},
      {"default_motor_torque_rise_rate_nm_per_s",
       config.field_safety.motor_torque_rise_rate_nm_per_s},
      {"motor_torque_rise_rate_limits_nm_per_s",
       {{"min", 0.0}, {"max", kMaxMotorTorqueRiseRateNmPerSecond}}},
      {"speed_pid_limits",
       {
           {"kp", {{"min", 0.0}, {"max", kMaxSpeedPidGain}}},
           {"ki", {{"min", 0.0}, {"max", kMaxSpeedPidGain}}},
           {"kd", {{"min", 0.0}, {"max", kMaxSpeedPidGain}}},
           {"derivative_filter_tau_ms",
            {{"min", 0.0}, {"max", kMaxSpeedPidDerivativeFilterTauMs}}},
           {"max_dt_ms",
            {{"min", kMinSpeedPidMaxDtMs}, {"max", kMaxSpeedPidMaxDtMs}}},
       }},
      {"speed_feedback_timeout_ms", config.field_safety.speed_feedback_timeout_ms},
      {"hard_overspeed_margin_kph", config.field_safety.hard_overspeed_margin_kph},
      {"speed_feedback_timeout_ms_read_only", true},
      {"hard_overspeed_margin_kph_read_only", true},
      {"read_only_control_safety", read_only_control_safety},
  };
}

Json VehicleControlService::control_limits() const {
  return control_limits_;
}

Json VehicleControlService::session_control_profile() const {
  return {
      {"last_request_seq", last_session_profile_request_
           ? Json(last_session_profile_request_->seq)
           : Json(nullptr)},
      {"active", active_session_profile_.has_value()},
      {"accepted", last_session_profile_result_
           ? last_session_profile_result_->accepted
           : false},
      {"idempotent", last_session_profile_result_
           ? last_session_profile_result_->idempotent
           : false},
      {"applied_revision", last_session_profile_result_
           ? last_session_profile_result_->applied_revision
           : 0},
      {"reason", last_session_profile_result_
           ? last_session_profile_result_->reason
           : "not_received"},
      {"effective_profile", active_session_profile_
           ? active_session_profile_->to_json()
           : Json(nullptr)},
  };
}

Json VehicleControlService::summary() const {
  return {
      {"event", "vehicle_control_summary"},
      {"vehicle_id", vehicle_id_},
      {"session_id", session_id_},
      {"safety_state", to_string(safety_.state())},
      {"telemetry_count", telemetry_sequence_},
      {"telemetry_retained_count", telemetry_history_.size()},
      {"vehicle_adapter", adapter_->status().to_json()},
      {"vcu_handshake", adapter_->vcu_handshake_status().to_json()},
      {"control_limits", control_limits()},
      {"session_control_profile", session_control_profile()},
  };
}

}  // namespace mine_teleop

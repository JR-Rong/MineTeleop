#include "core_internal.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace mine_teleop {
using namespace internal;

std::string_view to_string(ControlRecoveryCause cause) {
  switch (cause) {
    case ControlRecoveryCause::CriticalVideo: return "critical_video";
    case ControlRecoveryCause::InputLease: return "input_lease";
    case ControlRecoveryCause::ControlLink: return "control_link";
    case ControlRecoveryCause::ReadinessHistory: return "readiness_history";
  }
  return "unknown";
}

std::string_view to_string(SafetyState state) {
  switch (state) {
    case SafetyState::Init:
      return "INIT";
    case SafetyState::Standby:
      return "STANDBY";
    case SafetyState::ControlActive:
      return "CONTROL_ACTIVE";
    case SafetyState::Hold:
      return "HOLD";
    case SafetyState::TimeoutBrake:
      return "TIMEOUT_BRAKE";
    case SafetyState::Estop:
      return "ESTOP";
    case SafetyState::Fault:
      return "FAULT";
  }
  return "FAULT";
}

SafetyStateMachine::SafetyStateMachine(
    int degraded_timeout_ms,
    int control_timeout_ms,
    std::vector<DecelerationStage> profile)
    : degraded_timeout_ms_(degraded_timeout_ms),
      control_timeout_ms_(control_timeout_ms),
      profile_(std::move(profile)) {
  if (degraded_timeout_ms_ <= 0 || control_timeout_ms_ <= degraded_timeout_ms_) {
    throw std::invalid_argument("control timeout must be greater than degraded timeout");
  }
  normalize_and_validate_deceleration_profile(profile_);
}

void SafetyStateMachine::mark_ready(std::int64_t /*now_ms*/) {
  if (state_ == SafetyState::Init) state_ = SafetyState::Standby;
}

void SafetyStateMachine::on_valid_command(const ControlCommand& command, std::int64_t timestamp_ms) {
  if (command.estop) {
    last_valid_command_ = command;
    last_valid_receive_ms_ = timestamp_ms;
    state_ = SafetyState::Estop;
    return;
  }
  if (state_ == SafetyState::Estop || state_ == SafetyState::Fault) return;
  last_valid_command_ = command;
  last_valid_receive_ms_ = timestamp_ms;
  timeout_entered_ms_.reset();
  state_ = SafetyState::ControlActive;
}

void SafetyStateMachine::tick(std::int64_t timestamp_ms) {
  if (state_ == SafetyState::Init || state_ == SafetyState::Standby || state_ == SafetyState::Estop ||
      state_ == SafetyState::Fault || !last_valid_receive_ms_) {
    return;
  }
  const auto elapsed = timestamp_ms - *last_valid_receive_ms_;
  if (elapsed >= control_timeout_ms_) {
    if (state_ != SafetyState::TimeoutBrake) timeout_entered_ms_ = timestamp_ms;
    state_ = SafetyState::TimeoutBrake;
  } else if (elapsed >= degraded_timeout_ms_) {
    state_ = SafetyState::Hold;
  }
}

ControlOutput SafetyStateMachine::current_output(std::int64_t timestamp_ms) const {
  const auto gear = last_valid_command_ ? last_valid_command_->gear : "N";
  const auto steering = last_valid_command_ ? last_valid_command_->steering : 0.0;
  switch (state_) {
    case SafetyState::ControlActive:
      if (last_valid_command_) {
        return {gear, steering, last_valid_command_->throttle, last_valid_command_->brake, false};
      }
      break;
    case SafetyState::Hold:
      return {gear, steering, 0.0, last_valid_command_ ? last_valid_command_->brake : 0.0, false};
    case SafetyState::TimeoutBrake:
      {
        const double brake = brake_for_timeout(timestamp_ms);
        return {gear, 0.0, 0.0, brake, false, brake >= 1.0};
      }
    case SafetyState::Estop:
      return {gear, 0.0, 0.0, 1.0, true, true};
    case SafetyState::Fault:
      return {gear, 0.0, 0.0, 1.0, false, true};
    case SafetyState::Init:
    case SafetyState::Standby:
      break;
  }
  return {};
}

bool SafetyStateMachine::reset_estop(
    bool local_confirmed,
    std::string_view authorized_by,
    std::int64_t /*now_ms*/) {
  if (state_ != SafetyState::Estop || !local_confirmed || authorized_by.empty()) return false;
  enter_standby();
  return true;
}

bool SafetyStateMachine::reset_to_standby() {
  if (state_ == SafetyState::Estop || state_ == SafetyState::Fault) return false;
  enter_standby();
  return true;
}

void SafetyStateMachine::enter_standby() {
  last_valid_command_.reset();
  last_valid_receive_ms_.reset();
  timeout_entered_ms_.reset();
  state_ = SafetyState::Standby;
}

void SafetyStateMachine::mark_fault() { state_ = SafetyState::Fault; }

void SafetyStateMachine::require_input_rearm() {
  if (state_ == SafetyState::ControlActive) state_ = SafetyState::Hold;
}

double SafetyStateMachine::brake_for_timeout(std::int64_t timestamp_ms) const {
  const auto entered = timeout_entered_ms_.value_or(timestamp_ms);
  const auto elapsed = timestamp_ms - entered;
  double chosen = 0.0;
  for (const auto& stage : profile_) {
    if (elapsed >= stage.after_ms) chosen = stage.brake;
  }
  return chosen;
}


}  // namespace mine_teleop

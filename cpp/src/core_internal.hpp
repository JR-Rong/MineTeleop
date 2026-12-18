#pragma once

#include "mine_teleop/core.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace mine_teleop::internal {

inline constexpr double kChassisControlMaxTargetSpeedMps = 20.0;
inline constexpr double kChassisControlMaxTargetSpeedKph = kChassisControlMaxTargetSpeedMps * 3.6;
inline constexpr double kChassisControlMaxSteeringAngleDeg = 30.0;
inline constexpr int kMinSpeedFeedbackTimeoutMs = 20;
inline constexpr int kMaxSpeedFeedbackTimeoutMs = 500;
inline constexpr int kMinSpeedPidMaxDtMs = 20;
inline constexpr int kMaxSpeedPidMaxDtMs = 200;
inline constexpr double kMaxSpeedPidGain = 100.0;
inline constexpr double kMaxSpeedPidDerivativeFilterTauMs = 2000.0;
inline constexpr double kMaxHardOverspeedMarginKph = 36.0;

inline void require_finite_range(double value, double minimum, double maximum, std::string_view label) {
  if (!std::isfinite(value) || value < minimum || value > maximum) {
    throw std::invalid_argument(std::string(label) + " must be a finite value in [" +
                                std::to_string(minimum) + ", " + std::to_string(maximum) + "]");
  }
}

inline double vehicle_normalized_brake_request(
    double session_normalized_brake,
    double session_max_brake_pressure_bar,
    double vehicle_max_brake_pressure_bar) {
  require_finite_range(session_normalized_brake, 0.0, 1.0, "session_normalized_brake");
  require_finite_range(session_max_brake_pressure_bar, 0.0, kMaxOrdinaryBrakePressureBar, "session_max_brake_pressure_bar");
  require_finite_range(vehicle_max_brake_pressure_bar, 0.0, kMaxOrdinaryBrakePressureBar, "vehicle_max_brake_pressure_bar");
  if (session_normalized_brake <= 0.0 || session_max_brake_pressure_bar <= 0.0 || vehicle_max_brake_pressure_bar <= 0.0) {
    return 0.0;
  }
  const double requested_bar = session_normalized_brake * session_max_brake_pressure_bar;
  return std::clamp(requested_bar / vehicle_max_brake_pressure_bar, 0.0, 1.0);
}

inline void normalize_and_validate_deceleration_profile(std::vector<DecelerationStage>& profile) {
  constexpr double kBrakeComparisonTolerance = 1e-9;
  if (profile.empty()) {
    throw std::invalid_argument("deceleration profile must not be empty");
  }
  if (profile.front().after_ms != 0) {
    throw std::invalid_argument(
        "deceleration profile must start at after_ms 0");
  }
  double previous_brake = 0.0;
  int previous_after_ms = -1;
  for (auto& stage : profile) {
    if (stage.after_ms < 0) {
      throw std::invalid_argument(
          "deceleration after_ms must be non-negative");
    }
    if (previous_after_ms >= 0 && stage.after_ms <= previous_after_ms) {
      throw std::invalid_argument(
          "deceleration after_ms values must be strictly increasing");
    }
    require_finite_range(stage.brake, 0.0, 1.0, "deceleration brake");
    if (stage.brake + kBrakeComparisonTolerance < previous_brake) {
      throw std::invalid_argument(
          "deceleration brake stages must be non-decreasing");
    }
    if (stage.brake < previous_brake) stage.brake = previous_brake;
    previous_brake = stage.brake;
    previous_after_ms = stage.after_ms;
  }
  if (std::abs(profile.back().brake - 1.0) >
      kBrakeComparisonTolerance) {
    throw std::invalid_argument(
        "deceleration profile must end with full safety brake 1.0");
  }
  profile.back().brake = 1.0;
}


}  // namespace mine_teleop::internal

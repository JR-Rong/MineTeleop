#pragma once

#include "global_variables.h"
#include "mine_teleop/vcu.hpp"
#include "mine_teleop/detail/traction_diagnostics.hpp"
#include "mine_teleop_chassis_bridge.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <linux/can.h>
#include <linux/can/raw.h>
#include <memory>
#include <mutex>
#include <net/if.h>
#include <stdexcept>
#include <sstream>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <thread>
#include <unordered_map>
#include <unistd.h>
#include <vector>

// Initialize is implemented by ChassisControl but only declared by its
// monolithic public header, which duplicates types from the internal headers
// needed for GetControlInfo(). Keep one type definition set and declare the
// function here.
bool Initialize(const VehicleParam& vehicle, const std::string& can_channel);

#ifndef MINE_TELEOP_CHASSIS_SOURCE_SHA256
#define MINE_TELEOP_CHASSIS_SOURCE_SHA256 "unavailable"
#endif


namespace mine_teleop_chassis_internal {

static_assert(MINE_TELEOP_CHASSIS_MIN_DBC_MOTOR_TORQUE_NM ==
              mine_teleop::vcu::kMotorTorqueMinimumNm);
static_assert(MINE_TELEOP_CHASSIS_MAX_DBC_MOTOR_TORQUE_NM ==
              mine_teleop::vcu::kMotorTorqueMaximumNm);

using Clock = std::chrono::steady_clock;
using mine_teleop::vcu::CanFrame;
using mine_teleop::vcu::Command;
using mine_teleop::vcu::ParallelController;

constexpr int kWheelCount = 8;
constexpr double kWheelRadiusM = 0.55;
constexpr double kTrackM = 2.2;
constexpr double kWheelBaseM = 4.4;
constexpr double kMaxSteeringAngleRad = 0.5235987755982988;  // 30 degrees
constexpr double kRadiansToDegrees = 57.29577951308232;
constexpr double kFeedbackTimeoutSeconds = 0.5;
constexpr double kDisarmTimeoutSeconds = 15.0;
constexpr double kAutomaticParkingBrakePressureBar = 100.0;
constexpr std::uintmax_t kDefaultLogMaxBytes = 128U * 1024U * 1024U;
constexpr int kDefaultLogRotations = 10;
constexpr std::array<std::uint32_t, 29> kCriticalFeedbackIds{
    0x18F0F5D0U, 0x18F2F5D0U, 0x18F3F5D0U, 0x18F5F5D0U, 0x18CFF4D0U,
    0x18A0F4D0U, 0x18A3F4D0U, 0x18A6F4D0U, 0x18A9F4D0U,
    0x18ACF4D0U, 0x18AFF4D0U, 0x18B2F4D0U, 0x18B5F4D0U,
    0x18A1F4D0U, 0x18A4F4D0U, 0x18A7F4D0U, 0x18AAF4D0U,
    0x18ADF4D0U, 0x18B0F4D0U, 0x18B3F4D0U, 0x18B6F4D0U,
    0x18C0F4D0U, 0x18C1F4D0U, 0x18C2F4D0U, 0x18C3F4D0U,
    0x18C8F4D0U, 0x18C9F4D0U, 0x18CAF4D0U, 0x18CBF4D0U,
};

struct SpeedControlSettings {
  bool enabled{false};
  double hard_speed_limit_mps{0.0};
  int speed_feedback_timeout_ms{MINE_TELEOP_CHASSIS_MAX_SPEED_FEEDBACK_TIMEOUT_MS};
  MineTeleopChassisSpeedPidConfig pid{1.0, 0.0, 0.0, 0.0, 100};
  double hard_overspeed_margin_mps{1.0};
  double motor_torque_rise_rate_nm_per_s{
      MINE_TELEOP_CHASSIS_DEFAULT_MOTOR_TORQUE_RISE_RATE_NM_PER_SECOND};
};

struct RuntimeControlSettings {
  int parking_idle_timeout_ms{-1};
  bool active{false};
  std::uint64_t revision{0};
  double target_speed_limit_mps{0.0};
  double max_motor_torque_nm{0.0};
  double max_brake_pressure_bar{0.0};
  double max_steering_request{0.0};
  double motor_torque_rise_rate_nm_per_s{
      MINE_TELEOP_CHASSIS_DEFAULT_MOTOR_TORQUE_RISE_RATE_NM_PER_SECOND};
};

struct ControlIntent {
  int gear{1};
  double target_speed_mps{0.0};
  double normalized_longitudinal{0.0};
  std::array<double, mine_teleop::vcu::kSteeringAxisCount> steering{};
  std::uint64_t generation{0};
};

constexpr std::array<const char*, 15> kTractionGateReasons{
    "no_traction_intent", "speed_control_disabled", "profile_not_active",
    "physical_emergency", "hard_overspeed", "control_watchdog", "software_estop",
    "parking_not_released_or_idle", "non_driving_gear", "vcu_not_ready",
    "speed_feedback_stale", "gear_feedback_stale_or_mismatch", "zero_target_speed",
    "initial_ready_not_latched", "chassis_control_fault"};

struct TractionEvaluation {
  ControlIntent intent;
  RuntimeControlSettings profile;
  std::uint32_t gate_mask{0};
  bool evaluated{false};
  bool pid_active{false};
  bool automatic_parking{false};
  bool idle_park{false};
  bool parking_released{false};
  bool critical_feedback_fresh{false};
  double pid_output{0.0};
  double dt_seconds{0.0};
  std::array<double, mine_teleop::vcu::kMotorCount> generated_torque_nm{};
};

struct StopContext {
  std::uint32_t source{MINE_TELEOP_CHASSIS_STOP_SOURCE_NONE};
  std::uint32_t reason{MINE_TELEOP_CHASSIS_STOP_REASON_NONE};
};


bool valid_stop_source(std::uint32_t value);
bool valid_stop_reason(std::uint32_t value);
std::string_view stop_source_name(std::uint32_t value);
std::string_view stop_reason_name(std::uint32_t value);
int handshake_state_code(mine_teleop::vcu::State state);
bool is_disarming(mine_teleop::vcu::State state);
bool speed_safety_active_state(mine_teleop::vcu::State state);
bool stationary_arming_state(mine_teleop::vcu::State state);
double clamp_value(double value, double minimum, double maximum);
float clamp_float(double value, double minimum, double maximum);
WheelParam make_wheel_param(int index);
VehicleParam make_vehicle_param();
VehicleState make_vehicle_state(
    double current_speed_mps,
    int target_gear,
    double target_vx,
    double target_ax,
    const double* steering_values,
    int steering_count);
Command command_from_chassis_control(int gear, double target_vx_mps);
std::string utc_timestamp();
std::string json_escape(std::string_view value);
void emit_bridge_diagnostic(
    std::string_view event,
    std::string_view issue_code,
    std::string_view stage,
    std::string_view error,
    std::string_view operator_action,
    std::string_view extra = {});
std::string frame_json(const CanFrame& frame);
template <std::size_t Size>
void append_double_array(
    std::ostringstream& output,
    const std::array<double, Size>& values) {
  output << '[';
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0) output << ',';
    output << std::fixed << std::setprecision(3) << values[index];
  }
  output << ']';
}

template <typename T, std::size_t Size>
void append_array(std::ostringstream& output, const std::array<T, Size>& values) {
  output << '[';
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (index != 0) output << ',';
    output << values[index];
  }
  output << ']';
}
std::uintmax_t positive_environment_integer(const char* name, std::uintmax_t fallback);

class ProtocolLogger {
 public:
  bool open(const std::string& can_interface);
  void close();
  void event(
      const std::string& name,
      const std::string& details,
      bool force_flush = false);
  void issue(
      const std::string& name,
      std::string_view issue_code,
      std::string_view stage,
      std::string_view error,
      std::string_view operator_action,
      std::string_view safety_action,
      const std::string& details = {},
      bool force_flush = true);
  void command(const std::string& name, const Command& command);
  void received(const CanFrame& frame, mine_teleop::vcu::State state);
  void transmitted(
      const std::vector<CanFrame>& frames,
      mine_teleop::vcu::State state,
      std::uint64_t cycle,
      const std::vector<std::uint32_t>& failed_ids);
  std::string feedback_fields(
      const mine_teleop::vcu::Feedback& feedback,
      mine_teleop::vcu::State state);
  void feedback(
      const mine_teleop::vcu::Feedback& feedback,
      mine_teleop::vcu::State state);
  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  void rotate();
  void write(const std::string& line, bool force_flush);
  void report_write_failure(std::string_view issue_code, std::string_view error);

  std::filesystem::path path_;
  std::ofstream stream_;
  std::uintmax_t max_bytes_{kDefaultLogMaxBytes};
  std::uintmax_t bytes_{0};
  int rotations_{kDefaultLogRotations};
  Clock::time_point last_flush_{};
  std::mutex write_mutex_;
  bool write_failure_reported_{false};
};

class SocketCan {
 public:
  bool open(const std::string& interface_name);
  void close();
  int receive(CanFrame& output) const;
  bool send(const CanFrame& input) const;
  [[nodiscard]] int last_errno() const { return last_errno_; }
  [[nodiscard]] const std::string& last_stage() const { return last_stage_; }
  [[nodiscard]] canid_t last_frame_flags() const { return last_frame_flags_; }

 private:
  void set_error(std::string stage, int error) const;
  int fd_{-1};
  mutable int last_errno_{0};
  mutable std::string last_stage_;
  mutable canid_t last_frame_flags_{0};
};

}  // namespace mine_teleop_chassis_internal

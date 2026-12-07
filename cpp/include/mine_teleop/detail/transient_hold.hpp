#pragma once

// Unified HOLD policy for transient control-link and video freshness loss.
// Pure steady_clock state machine: no 60s sliding budget window, no capability negotiation.
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace mine_teleop::detail {

struct TransientHoldConfig {
  bool enabled{true};
  int max_hold_ms{700};
  double hold_brake{0.15};
  int resume_fresh_commands{2};

  void validate() const {
    const auto fail = [](const char* text) { throw std::invalid_argument(text); };
    if (max_hold_ms < 100 || max_hold_ms > 1500) fail("control.transient_hold.max_hold_ms must be 100..1500");
    if (!(hold_brake >= 0.0 && hold_brake <= 0.3)) fail("control.transient_hold.hold_brake must be 0..0.3");
    if (resume_fresh_commands < 1 || resume_fresh_commands > 5)
      fail("control.transient_hold.resume_fresh_commands must be 1..5");
  }
};

enum class TransientCause : unsigned {
  ControlGap = 1U << 0U,
  LateCommands = 1U << 1U,
  DriverVideoStale = 1U << 2U,
  VehicleVideoStale = 1U << 3U,
};

inline constexpr std::string_view to_string(TransientCause cause) {
  switch (cause) {
    case TransientCause::ControlGap: return "control_gap";
    case TransientCause::LateCommands: return "late_commands";
    case TransientCause::DriverVideoStale: return "driver_video_stale";
    case TransientCause::VehicleVideoStale: return "vehicle_video_stale";
  }
  return "unknown";
}

enum class TransientHoldAction { None, Enter, Hold, Resume, Escalate };

class TransientHoldPolicy {
 public:
  explicit TransientHoldPolicy(TransientHoldConfig config = {}) : config_(config) {
    if (config_.enabled) config_.validate();
  }

  [[nodiscard]] const TransientHoldConfig& config() const { return config_; }
  [[nodiscard]] bool active() const { return entered_ms_.has_value(); }
  [[nodiscard]] bool escalated() const { return escalated_; }
  [[nodiscard]] unsigned causes() const { return causes_; }
  [[nodiscard]] std::string_view escalation_reason() const { return last_reason_; }

  TransientHoldAction set_cause(TransientCause cause, bool present, std::int64_t now_ms) {
    if (!config_.enabled || escalated_) return TransientHoldAction::None;
    if (!observe_clock(now_ms)) return escalate(now_ms, "clock_reversed");
    const auto bit = static_cast<unsigned>(cause);
    if (!present) {
      causes_ &= ~bit;
      return active() ? TransientHoldAction::Hold : TransientHoldAction::None;
    }
    causes_ |= bit;
    fresh_commands_ = 0;
    if (active()) return TransientHoldAction::Hold;
    entered_ms_ = now_ms;
    return TransientHoldAction::Enter;
  }

  TransientHoldAction note_fresh_command(std::int64_t now_ms) {
    if (!config_.enabled || escalated_ || !active()) return TransientHoldAction::None;
    if (!observe_clock(now_ms)) return escalate(now_ms, "clock_reversed");
    if (causes_ != 0) {
      fresh_commands_ = 0;
      return TransientHoldAction::Hold;
    }
    if (++fresh_commands_ < config_.resume_fresh_commands) return TransientHoldAction::Hold;
    finish(now_ms, "resumed", {});
    return TransientHoldAction::Resume;
  }

  TransientHoldAction tick(std::int64_t now_ms) {
    if (!config_.enabled || escalated_ || !active()) return TransientHoldAction::None;
    if (!observe_clock(now_ms)) return escalate(now_ms, "clock_reversed");
    if (now_ms - *entered_ms_ >= config_.max_hold_ms) return escalate(now_ms, "hold_duration_exceeded");
    return TransientHoldAction::Hold;
  }

  TransientHoldAction escalate_active(std::int64_t now_ms, std::string_view reason) {
    if (!active() || escalated_) return TransientHoldAction::None;
    return escalate(now_ms, reason);
  }

  void escalation_cleared() {
    escalated_ = false;
    causes_ = 0;
    fresh_commands_ = 0;
  }

  void reset() {
    entered_ms_.reset();
    last_now_.reset();
    causes_ = 0;
    fresh_commands_ = 0;
    escalated_ = false;
    last_ = nullptr;
    last_reason_.clear();
  }

  [[nodiscard]] nlohmann::json status(std::int64_t now_ms, bool session_active = true) const {
    return {{"enabled", config_.enabled && session_active}, {"active", active()}, {"causes", cause_names(causes_)},
            {"entered_at_monotonic_ms", entered_ms_ ? nlohmann::json(*entered_ms_) : nlohmann::json(nullptr)},
            {"elapsed_ms", entered_ms_ && now_ms >= *entered_ms_ ? nlohmann::json(now_ms - *entered_ms_) : nlohmann::json(nullptr)},
            {"max_hold_ms", config_.max_hold_ms}, {"hold_brake", config_.hold_brake},
            {"escalated", escalated_}, {"last", last_}};
  }

 private:
  static nlohmann::json cause_names(unsigned causes) {
    auto names = nlohmann::json::array();
    for (const auto cause : {TransientCause::ControlGap, TransientCause::LateCommands,
                             TransientCause::DriverVideoStale, TransientCause::VehicleVideoStale})
      if (causes & static_cast<unsigned>(cause)) names.push_back(std::string(to_string(cause)));
    return names;
  }

  bool observe_clock(std::int64_t now_ms) {
    if (now_ms < 0 || (last_now_ && now_ms < *last_now_)) return false;
    last_now_ = now_ms;
    return true;
  }

  TransientHoldAction escalate(std::int64_t now_ms, std::string_view reason) {
    if (!entered_ms_) entered_ms_ = last_now_.value_or(std::max<std::int64_t>(0, now_ms));
    finish(std::max(now_ms, *entered_ms_), "escalated", reason);
    escalated_ = true;
    return TransientHoldAction::Escalate;
  }

  void finish(std::int64_t now_ms, std::string_view outcome, std::string_view reason) {
    const auto start = *entered_ms_;
    const auto duration = std::max<std::int64_t>(0, now_ms - start);
    last_ = {{"causes", cause_names(causes_)}, {"duration_ms", duration}, {"outcome", std::string(outcome)},
             {"escalation_reason", reason.empty() ? nlohmann::json(nullptr) : nlohmann::json(std::string(reason))}};
    last_reason_ = std::string(reason);
    entered_ms_.reset();
    causes_ = 0;
    fresh_commands_ = 0;
  }

  TransientHoldConfig config_;
  std::optional<std::int64_t> entered_ms_;
  std::optional<std::int64_t> last_now_;
  unsigned causes_{0};
  int fresh_commands_{0};
  bool escalated_{false};
  nlohmann::json last_ = nullptr;
  std::string last_reason_;
};

enum class VehicleVideoLaneState { Fresh, Stale, Fault };

inline VehicleVideoLaneState classify_vehicle_video_lane(bool disabled, bool faulted, bool has_freshness,
    bool invalid_sample_blocked, bool encoded_fresh, bool awaiting_recovery_frames) {
  if (disabled || faulted || !has_freshness || invalid_sample_blocked) return VehicleVideoLaneState::Fault;
  if (!encoded_fresh || awaiting_recovery_frames) return VehicleVideoLaneState::Stale;
  return VehicleVideoLaneState::Fresh;
}

inline bool vehicle_video_lane_blocks_control(VehicleVideoLaneState state, bool hold_mode) {
  return state == VehicleVideoLaneState::Fault || (state == VehicleVideoLaneState::Stale && !hold_mode);
}

}  // namespace mine_teleop::detail

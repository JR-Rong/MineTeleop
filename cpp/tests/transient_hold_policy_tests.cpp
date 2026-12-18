#include "mine_teleop/detail/transient_hold.hpp"
#include <iostream>
#include <stdexcept>
using namespace mine_teleop::detail;
namespace {
void require(bool value, const char* why) { if (!value) throw std::runtime_error(why); }
void resume_within_window() {
  TransientHoldPolicy policy;
  require(policy.config().enabled, "unified HOLD must be enabled by default");
  require(policy.set_cause(TransientCause::ControlGap, true, 1000) == TransientHoldAction::Enter, "gap did not enter hold");
  require(policy.tick(1500) == TransientHoldAction::Hold, "hold ended early");
  require(policy.set_cause(TransientCause::ControlGap, false, 1550) == TransientHoldAction::Hold, "clearing a cause ended the hold");
  require(policy.note_fresh_command(1550) == TransientHoldAction::Hold, "one fresh command resumed");
  require(policy.note_fresh_command(1600) == TransientHoldAction::Resume && !policy.active(), "second fresh command did not resume");
  require(policy.status(1600).at("last").at("outcome") == "resumed", "resume outcome not recorded");
}
void cause_reappearing_resets_fresh_count() {
  TransientHoldPolicy policy;
  policy.set_cause(TransientCause::DriverVideoStale, true, 0);
  policy.set_cause(TransientCause::DriverVideoStale, false, 100);
  require(policy.note_fresh_command(100) == TransientHoldAction::Hold, "first fresh command after clearing");
  policy.set_cause(TransientCause::DriverVideoStale, true, 150);
  policy.set_cause(TransientCause::DriverVideoStale, false, 200);
  require(policy.note_fresh_command(200) == TransientHoldAction::Hold, "fresh count survived a new stall");
  require(policy.note_fresh_command(250) == TransientHoldAction::Resume, "no resume after two consecutive fresh commands");
}
void escalate_at_max_hold_and_no_sliding_budget_window() {
  TransientHoldPolicy policy;
  for (int i = 0; i < 12; ++i) {
    const std::int64_t t = i * 1000;
    require(policy.set_cause(TransientCause::LateCommands, true, t) == TransientHoldAction::Enter, "repeated hold rejected by deleted budget window");
    policy.set_cause(TransientCause::LateCommands, false, t + 50);
    policy.note_fresh_command(t + 50);
    require(policy.note_fresh_command(t + 100) == TransientHoldAction::Resume, "hold did not resume");
  }
  policy.set_cause(TransientCause::ControlGap, true, 20000);
  require(policy.tick(20699) == TransientHoldAction::Hold, "escalated before 700 ms");
  require(policy.tick(20700) == TransientHoldAction::Escalate && policy.escalated(), "did not escalate at 700 ms");
  require(policy.escalation_reason() == "hold_duration_exceeded", "wrong escalation reason");
  require(policy.set_cause(TransientCause::ControlGap, true, 20800) == TransientHoldAction::None, "escalated policy re-entered a hold");
  policy.escalation_cleared();
  require(policy.set_cause(TransientCause::ControlGap, true, 25000) == TransientHoldAction::Enter, "cleared policy cannot hold again");
}
void lane_classification() {
  require(classify_vehicle_video_lane(false, false, true, false, true, false) == VehicleVideoLaneState::Fresh, "fresh lane misclassified");
  require(classify_vehicle_video_lane(false, false, true, false, false, false) == VehicleVideoLaneState::Stale, "stale lane misclassified");
  require(classify_vehicle_video_lane(false, false, true, false, true, true) == VehicleVideoLaneState::Stale, "awaiting recovery misclassified");
  require(classify_vehicle_video_lane(true, false, true, false, true, false) == VehicleVideoLaneState::Fault, "disabled lane not fault");
  require(classify_vehicle_video_lane(false, true, true, false, true, false) == VehicleVideoLaneState::Fault, "faulted lane not fault");
  require(classify_vehicle_video_lane(false, false, true, true, true, false) == VehicleVideoLaneState::Fault, "invalid sample not fault");
  require(!vehicle_video_lane_blocks_control(VehicleVideoLaneState::Stale, true), "stale blocked under hold");
  require(vehicle_video_lane_blocks_control(VehicleVideoLaneState::Stale, false), "stale did not block without hold");
  require(vehicle_video_lane_blocks_control(VehicleVideoLaneState::Fault, true), "fault did not block under hold");
}
} // namespace

int main() {
  try {
    resume_within_window();
    cause_reappearing_resets_fresh_count();
    escalate_at_max_hold_and_no_sliding_budget_window();
    lane_classification();
    std::cout << "PASS transient_hold_policy_tests\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << error.what() << "\n";
    return 1;
  }
}

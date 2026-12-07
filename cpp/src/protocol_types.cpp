#include "core_internal.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace mine_teleop {
using namespace internal;

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::string_view to_string(SessionState state) {
  switch (state) {
    case SessionState::Offline:
      return "offline";
    case SessionState::Online:
      return "online";
    case SessionState::Reserved:
      return "reserved";
    case SessionState::Connecting:
      return "connecting";
    case SessionState::Active:
      return "active";
    case SessionState::Degraded:
      return "degraded";
    case SessionState::Stopping:
      return "stopping";
    case SessionState::Closed:
      return "closed";
  }
  throw std::invalid_argument("unknown session state");
}

SessionState session_state_from_string(std::string_view value) {
  if (value == "offline") return SessionState::Offline;
  if (value == "online") return SessionState::Online;
  if (value == "reserved") return SessionState::Reserved;
  if (value == "connecting") return SessionState::Connecting;
  if (value == "active") return SessionState::Active;
  if (value == "degraded") return SessionState::Degraded;
  if (value == "stopping") return SessionState::Stopping;
  if (value == "closed") return SessionState::Closed;
  throw std::invalid_argument("unsupported session state");
}

void ProtocolMetadata::validate() const {
  if (protocol_version != kProtocolVersion) throw std::invalid_argument("unsupported protocol_version");
  if (vehicle_id.empty()) throw std::invalid_argument("vehicle_id is required");
  if (driver_id.empty()) throw std::invalid_argument("driver_id is required");
  if (session_id.empty()) throw std::invalid_argument("session_id is required");
  if (seq == 0) throw std::invalid_argument("seq must be positive");
  if (sent_at_utc_ms < 0) throw std::invalid_argument("sent_at_utc_ms must be non-negative");
}

Json ProtocolMetadata::to_json() const {
  return {
      {"protocol_version", protocol_version},
      {"vehicle_id", vehicle_id},
      {"driver_id", driver_id},
      {"session_id", session_id},
      {"seq", seq},
      {"sent_at_utc_ms", sent_at_utc_ms},
  };
}

ProtocolMetadata ProtocolMetadata::from_json(const Json& value) {
  if (!value.is_object()) throw std::invalid_argument("protocol message must be a JSON object");
  ProtocolMetadata metadata;
  try {
    metadata.protocol_version = value.at("protocol_version").get<int>();
    metadata.vehicle_id = value.at("vehicle_id").get<std::string>();
    metadata.driver_id = value.at("driver_id").get<std::string>();
    metadata.session_id = value.at("session_id").get<std::string>();
    metadata.seq = value.at("seq").get<std::uint64_t>();
    metadata.sent_at_utc_ms = value.at("sent_at_utc_ms").get<std::int64_t>();
  } catch (const Json::exception& error) {
    throw std::invalid_argument(std::string("invalid protocol metadata: ") + error.what());
  }
  metadata.validate();
  return metadata;
}

void ControlCommand::validate() const {
  ProtocolMetadata{protocol_version, vehicle_id, driver_id, session_id, seq, sent_at_utc_ms}.validate();
  if (control_token.empty()) {
    throw std::invalid_argument("control_token is required");
  }
  static const std::unordered_set<std::string> allowed_gears{"P", "R", "N", "D"};
  if (!allowed_gears.contains(gear)) {
    throw std::invalid_argument("gear must be one of P/R/N/D");
  }
  require_finite_range(steering, -1.0, 1.0, "steering");
  require_finite_range(throttle, 0.0, 1.0, "throttle");
  require_finite_range(brake, 0.0, 1.0, "brake");
  if (!estop && !control_link_ready && operator_input_ready)
    throw std::invalid_argument("control link wait must also withdraw operator input readiness");
  if (!estop && critical_video_transient && critical_video_ready)
    throw std::invalid_argument("critical_video_transient requires critical_video_ready=false");
}

Json ControlCommand::to_json() const {
  auto value = ProtocolMetadata{protocol_version, vehicle_id, driver_id, session_id, seq, sent_at_utc_ms}.to_json();
  value["type"] = "control_command";
  value["gear"] = gear;
  value["steering"] = steering;
  value["throttle"] = throttle;
  value["brake"] = brake;
  value["estop"] = estop;
  value["operator_active"] = operator_active;
  value["mock_control_diagnostic"] = mock_control_diagnostic;
  value["critical_video_ready"] = critical_video_ready;
  value["control_time_sync_ready"] = control_time_sync_ready;
  value["operator_input_ready"] = operator_input_ready;
  value["control_link_ready"] = control_link_ready;
  value["recovery_sample_healthy"] = recovery_sample_healthy;
  value["recovery_bad_sample_revision"] = recovery_bad_sample_revision;
  value["recovery_brake_revision"] = recovery_brake_revision;
  value["control_token"] = control_token;
  if (critical_video_transient) value["critical_video_transient"] = true;
  return value;
}

ControlCommand ControlCommand::from_json(const Json& value) {
  if (!value.is_object()) {
    throw std::invalid_argument("control command must be a JSON object");
  }
  if (value.value("type", "") != "control_command") {
    throw std::invalid_argument("type must be control_command");
  }
  ControlCommand command;
  try {
    const auto metadata = ProtocolMetadata::from_json(value);
    command.protocol_version = metadata.protocol_version;
    command.vehicle_id = metadata.vehicle_id;
    command.driver_id = metadata.driver_id;
    command.session_id = metadata.session_id;
    command.seq = metadata.seq;
    command.sent_at_utc_ms = metadata.sent_at_utc_ms;
    command.gear = value.at("gear").get<std::string>();
    command.steering = value.at("steering").get<double>();
    command.throttle = value.at("throttle").get<double>();
    command.brake = value.at("brake").get<double>();
    command.estop = value.value("estop", false);
    command.operator_active = value.value("operator_active", false);
    command.mock_control_diagnostic = value.value("mock_control_diagnostic", false);
    command.critical_video_ready = value.value("critical_video_ready", true);
    // New readiness metadata is mandatory for motion/heartbeat transport.
    // An authenticated ESTOP never depends on a newer producer schema.
    command.control_time_sync_ready = command.estop || value.value("control_time_sync_ready", true);
    command.operator_input_ready = command.estop || value.at("operator_input_ready").get<bool>();
    command.recovery_sample_healthy = command.estop || value.at("recovery_sample_healthy").get<bool>();
    if (!command.estop) {
      for (const auto* field : {"recovery_bad_sample_revision", "recovery_brake_revision"}) {
        const auto& revision = value.at(field);
        if (!revision.is_number_unsigned() &&
            !(revision.is_number_integer() && revision.get<std::int64_t>() >= 0))
          throw std::invalid_argument(std::string(field) + " must be a non-negative integer");
      }
      command.recovery_bad_sample_revision = value.at("recovery_bad_sample_revision").get<std::uint64_t>();
      command.recovery_brake_revision = value.at("recovery_brake_revision").get<std::uint64_t>();
    }
    // Optional diagnostic cause, with safety mirrored in the mandatory input
    // readiness bit. A V7 relay that strips it still causes independent braking.
    command.control_link_ready = command.estop || value.value("control_link_ready", true);
    command.control_token = value.at("control_token").get<std::string>();
    if (value.contains("critical_video_transient")) {
      const auto& flag = value.at("critical_video_transient");
      if (!flag.is_boolean() && !command.estop)
        throw std::invalid_argument("critical_video_transient must be a boolean");
      command.critical_video_transient = !command.estop && flag.is_boolean() && flag.get<bool>();
    }
  } catch (const Json::exception& error) {
    throw std::invalid_argument(std::string("invalid control command: ") + error.what());
  }
  command.validate();
  return command;
}

void NativeControlIntent::validate() const {
  if (ui_instance_id.empty() || ui_instance_id.size() > 128 ||
      !std::all_of(ui_instance_id.begin(), ui_instance_id.end(), [](unsigned char value) {
        return std::isalnum(value) || value == '-' || value == '_';
      })) {
    throw std::invalid_argument("ui_instance_id is invalid");
  }
  if (intent_seq == 0) throw std::invalid_argument("intent_seq must be positive");
  static const std::unordered_set<std::string> allowed_gears{"P", "R", "N", "D"};
  if (!allowed_gears.contains(gear)) {
    throw std::invalid_argument("intent gear must be one of P/R/N/D");
  }
  require_finite_range(steering, -1.0, 1.0, "intent steering");
  require_finite_range(throttle, 0.0, 1.0, "intent throttle");
  require_finite_range(brake, 0.0, 1.0, "intent brake");
  if (critical_video_transient && critical_video_ready)
    throw std::invalid_argument("critical_video_transient requires critical_video_ready=false");
}

bool NativeControlIntent::is_neutral() const {
  return !estop && std::abs(steering) <= 1e-9 && throttle <= 1e-9 && brake <= 1e-9;
}

NativeControlIntentStore::NativeControlIntentStore(int lease_ms)
    : lease_ms_(lease_ms) {
  if (lease_ms_ < 100 || lease_ms_ > 1000) {
    throw std::invalid_argument("native control intent lease must be between 100ms and 1000ms");
  }
}

std::pair<std::string, std::uint64_t> NativeControlIntentStore::ownership_scope() const {
  std::lock_guard lock(mutex_);
  return {owner_ui_instance_id_, ui_control_epoch_};
}

NativeControlIntentUpdate NativeControlIntentStore::update(
    NativeControlIntent intent,
    std::int64_t received_at_monotonic_ms,
    std::optional<std::uint64_t> expected_ui_control_epoch,
    bool takeover,
    std::optional<std::int64_t> applied_at_monotonic_ms) {
  intent.validate();
  if (received_at_monotonic_ms < 0) {
    throw std::invalid_argument("intent receive time must be non-negative");
  }
  const auto applied_at = applied_at_monotonic_ms.value_or(received_at_monotonic_ms);
  if (applied_at < received_at_monotonic_ms) throw std::invalid_argument("intent apply time predates receive time");
  std::lock_guard lock(mutex_);
  const bool incoming_estop = intent.estop;
  const bool incoming_neutral = intent.is_neutral();
  const bool incoming_brake_only = !intent.estop && intent.throttle <= 1e-9 &&
      std::abs(intent.steering) <= 1e-9;
  const auto rejected = [&](std::string reason, bool duplicate = false) {
    return NativeControlIntentUpdate{false, duplicate, requires_fresh_input_,
        std::move(reason), preserve_brake_during_rearm_, ui_control_epoch_,
        accepted_sample_id_, accepted_refresh_sample_id_, refresh_sample_id_,
        consecutive_refresh_anomalies_, refresh_sample_healthy_};
  };
  const bool changing_owner = !incoming_estop && owner_ui_instance_id_ != intent.ui_instance_id;
  const bool same_ui = latest_ && latest_->ui_instance_id == intent.ui_instance_id;
  if (!incoming_estop) {
    // HTTP acceptance order can differ from socket ingress order across pages.
    // A late neutral from any page must not rewind the current input lease.
    if ((latest_ && received_at_monotonic_ms < received_at_monotonic_ms_) ||
        (last_observed_owner_received_at_monotonic_ms_ &&
            received_at_monotonic_ms < *last_observed_owner_received_at_monotonic_ms_)) {
      return rejected("old_intent_arrival");
    }
    if (changing_owner && !owner_ui_instance_id_.empty()) {
      if (!takeover) return rejected("input_page_not_current");
      if (!expected_ui_control_epoch || *expected_ui_control_epoch != ui_control_epoch_) {
        return rejected("input_page_takeover_conflict");
      }
    } else if (expected_ui_control_epoch && *expected_ui_control_epoch != ui_control_epoch_) {
      // A lost handshake response may be retried, but only a neutral
      // handshake from the current owner can use its preceding epoch.
      const bool handshake_retry = takeover && incoming_neutral && same_ui &&
          ui_control_epoch_ > 0 && *expected_ui_control_epoch == ui_control_epoch_ - 1;
      if (!handshake_retry) return rejected("input_page_epoch_mismatch");
    }
    if (changing_owner && !incoming_neutral) return rejected("fresh_neutral_required");
    if (changing_owner && ui_control_epoch_ == std::numeric_limits<std::uint64_t>::max()) {
      return rejected("input_page_epoch_exhausted");
    }
  }
  // ESTOP is session-sticky. Normalize the incoming value before replay and
  // fingerprint checks so a producer which refreshes the same sequence with
  // estop=false cannot create a false conflict after the latch has already
  // forced that stored intent to true. Actuation fields are irrelevant while
  // ESTOP is active, so keep the wire command unambiguously fail-safe.
  if (estop_latched_ || intent.estop) {
    intent.estop = true;
    intent.steering = 0.0;
    intent.throttle = 0.0;
    intent.brake = 0.0;
  }
  auto prior = same_ui ? latest_ : std::optional<NativeControlIntent>{};
  if (owner_ui_instance_id_ == intent.ui_instance_id && last_observed_owner_intent_ &&
      (!prior || last_observed_owner_intent_->intent_seq >= prior->intent_seq)) {
    prior = last_observed_owner_intent_;
  }
  if (prior && estop_latched_) {
    prior->estop = true;
    prior->steering = prior->throttle = prior->brake = 0.0;
  }
  if (prior && intent.intent_seq < prior->intent_seq) {
    return rejected("old_intent_seq");
  }
  if (prior && intent.intent_seq == prior->intent_seq && intent != *prior) {
    return rejected("intent_seq_conflict");
  }
  if (latest_ && applied_at - received_at_monotonic_ms_ >= lease_ms_ &&
      !latest_->is_neutral() && !latest_->estop) {
    // Expiry is also checked at ingress: a delayed refresh must not revive
    // held motion simply because the periodic sender has not sampled yet.
    requires_fresh_input_ = true;
    preserve_brake_during_rearm_ = false;
  }
  const bool new_refresh_sample = !incoming_estop &&
      (!last_refresh_received_at_monotonic_ms_ ||
          received_at_monotonic_ms > *last_refresh_received_at_monotonic_ms_);
  if (!incoming_estop && !changing_owner) {
    // Even a legitimate refresh blocked by expiry/re-arm establishes arrival
    // and sequence fences; older data cannot later masquerade as recovery.
    last_observed_owner_intent_ = intent;
    last_observed_owner_received_at_monotonic_ms_ = received_at_monotonic_ms;
  }
  if (!incoming_estop && applied_at - received_at_monotonic_ms >= lease_ms_) {
    if (new_refresh_sample) {
      last_refresh_received_at_monotonic_ms_ = received_at_monotonic_ms;
      ++refresh_sample_id_;
      refresh_sample_healthy_ = false;
      ++refresh_bad_sample_revision_;
      if (consecutive_refresh_anomalies_ == 2) ++refresh_brake_revision_;
      consecutive_refresh_anomalies_ = std::min(3U, consecutive_refresh_anomalies_ + 1U);
      if (consecutive_refresh_anomalies_ >= 3) {
        requires_fresh_input_ = true;
        preserve_brake_during_rearm_ = false;
      }
    }
    return rejected("local_input_request_expired");
  }
  // A sticky ESTOP must not make an originally non-neutral command from a
  // replacement UI look safe enough to bypass the fresh-neutral interlock.
  // A newly requested ESTOP remains allowed to preempt that interlock.
  if (requires_fresh_input_ && !incoming_neutral && !incoming_estop &&
      !(preserve_brake_during_rearm_ && incoming_brake_only)) {
    return rejected("fresh_neutral_required", same_ui && intent.intent_seq == latest_->intent_seq);
  }

  const bool duplicate = same_ui && intent.intent_seq == latest_->intent_seq;
  if (changing_owner) {
    owner_ui_instance_id_ = intent.ui_instance_id;
    ++ui_control_epoch_;
    requires_fresh_input_ = true;
    preserve_brake_during_rearm_ = false;
    last_observed_owner_intent_ = intent;
    last_observed_owner_received_at_monotonic_ms_ = received_at_monotonic_ms;
  }
  if (requires_fresh_input_ && incoming_neutral) {
    requires_fresh_input_ = false;
    preserve_brake_during_rearm_ = false;
  }
  if (intent.estop) estop_latched_ = true;
  if (incoming_estop && latest_ && !same_ui) {
    // A legal ESTOP from a retired page retains priority without transferring
    // ordinary input ownership or resetting the current owner's sequence.
    latest_->estop = true;
    latest_->steering = latest_->throttle = latest_->brake = 0.0;
  } else {
    latest_ = std::move(intent);
  }
  if (!duplicate) ++accepted_sample_id_;
  if (new_refresh_sample) {
    last_refresh_received_at_monotonic_ms_ = received_at_monotonic_ms;
    ++refresh_sample_id_;
    refresh_sample_healthy_ = true;
    consecutive_refresh_anomalies_ = 0;
    ++accepted_refresh_sample_id_;
  }
  received_at_monotonic_ms_ = incoming_estop
      ? std::max(received_at_monotonic_ms_, received_at_monotonic_ms) : received_at_monotonic_ms;
  return {true, duplicate, requires_fresh_input_, duplicate ? "refreshed" : "accepted",
          requires_fresh_input_ && preserve_brake_during_rearm_, ui_control_epoch_,
          accepted_sample_id_, accepted_refresh_sample_id_, refresh_sample_id_,
          consecutive_refresh_anomalies_, refresh_sample_healthy_};
}

void NativeControlIntentStore::begin_session(std::int64_t received_at_monotonic_ms) {
  if (received_at_monotonic_ms < 0) throw std::invalid_argument("intent receive time must be non-negative");
  std::lock_guard lock(mutex_);
  latest_ = NativeControlIntent{"native-session-bootstrap", 1, "N", 0.0, 0.0, 0.0, false};
  received_at_monotonic_ms_ = received_at_monotonic_ms;
  requires_fresh_input_ = true;
  preserve_brake_during_rearm_ = false;
  estop_latched_ = false;
  owner_ui_instance_id_.clear();
  ui_control_epoch_ = accepted_sample_id_ = accepted_refresh_sample_id_ = 0;
  last_refresh_received_at_monotonic_ms_.reset();
  last_observed_owner_intent_.reset();
  last_observed_owner_received_at_monotonic_ms_.reset();
  refresh_sample_id_ = 0;
  consecutive_refresh_anomalies_ = 0;
  refresh_sample_healthy_ = false;
  refresh_bad_sample_revision_ = refresh_brake_revision_ = 0;
}

NativeControlIntentSample NativeControlIntentStore::sample(std::int64_t now_monotonic_ms) {
  if (now_monotonic_ms < 0) {
    throw std::invalid_argument("intent sample time must be non-negative");
  }
  std::lock_guard lock(mutex_);
  if (!latest_) return {};
  const auto age_ms = std::max<std::int64_t>(0, now_monotonic_ms - received_at_monotonic_ms_);
  const bool fresh = age_ms < lease_ms_ && consecutive_refresh_anomalies_ < 3;
  if (!fresh && !latest_->is_neutral() && !latest_->estop) {
    requires_fresh_input_ = true;
    preserve_brake_during_rearm_ = false;
  }
  auto effective = *latest_;
  if (requires_fresh_input_ && !effective.estop) {
    effective.steering = 0.0;
    effective.throttle = 0.0;
    if (!preserve_brake_during_rearm_ || !fresh) effective.brake = 0.0;
  }
  effective.estop = estop_latched_;
  return {true, fresh, requires_fresh_input_, std::move(effective), age_ms,
      ui_control_epoch_, accepted_sample_id_, accepted_refresh_sample_id_, owner_ui_instance_id_,
      refresh_sample_id_, consecutive_refresh_anomalies_, refresh_sample_healthy_,
      refresh_bad_sample_revision_, refresh_brake_revision_};
}

void NativeControlIntentStore::invalidate(bool preserve_brake) {
  std::lock_guard lock(mutex_);
  requires_fresh_input_ = true;
  preserve_brake_during_rearm_ = preserve_brake;
}

void NativeControlIntentStore::reset() {
  std::lock_guard lock(mutex_);
  latest_.reset();
  received_at_monotonic_ms_ = 0;
  requires_fresh_input_ = true;
  preserve_brake_during_rearm_ = false;
  estop_latched_ = false;
  owner_ui_instance_id_.clear();
  ui_control_epoch_ = accepted_sample_id_ = accepted_refresh_sample_id_ = 0;
  last_refresh_received_at_monotonic_ms_.reset();
  last_observed_owner_intent_.reset();
  last_observed_owner_received_at_monotonic_ms_.reset();
  refresh_sample_id_ = 0;
  consecutive_refresh_anomalies_ = 0;
  refresh_sample_healthy_ = false;
  refresh_bad_sample_revision_ = refresh_brake_revision_ = 0;
}

void SessionControlProfile::validate() const {
  if (critical_camera_stale_brake_ms < 100 || critical_camera_stale_brake_ms > 3000 ||
      control_recovery_timeout_ms < 1000 || control_recovery_timeout_ms > 30000)
    throw std::invalid_argument("critical camera profile timing is outside its allowed range");
  if (consecutive_late_frame_limit < 1 || consecutive_late_frame_limit > 5)
    throw std::invalid_argument("consecutive_late_frame_limit must be in [1, 5]");
  if (parking_idle_timeout_ms < 0 || parking_idle_timeout_ms > 1000)
    throw std::invalid_argument("parking_idle_timeout_ms must be in [0, 1000]");
  if (profile_version != kSessionControlProfileVersion) {
    throw std::invalid_argument("session control profile version must be 7");
  }
  require_finite_range(target_speed_kph, 0.0, kChassisControlMaxTargetSpeedKph, "target_speed_kph");
  require_finite_range(
      max_motor_torque_nm,
      0.0,
      kMaxFullScaleMotorTorqueNm,
      "max_motor_torque_nm");
  require_finite_range(
      max_brake_pressure_bar,
      0.0,
      kMaxOrdinaryBrakePressureBar,
      "max_brake_pressure_bar");
  require_finite_range(
      service_brake_pressure_bar,
      0.0,
      kMaxOrdinaryBrakePressureBar,
      "service_brake_pressure_bar");
  require_finite_range(
      hard_brake_pressure_bar,
      0.0,
      kMaxOrdinaryBrakePressureBar,
      "hard_brake_pressure_bar");
  if (service_brake_pressure_bar > hard_brake_pressure_bar ||
      hard_brake_pressure_bar > max_brake_pressure_bar) {
    throw std::invalid_argument(
        "brake pressure must satisfy service <= hard <= max");
  }
  require_finite_range(
      max_steering_angle_deg,
      0.0,
      kChassisControlMaxSteeringAngleDeg,
      "max_steering_angle_deg");
  require_finite_range(speed_pid_kp, 0.0, kMaxSpeedPidGain, "speed_pid_kp");
  if (speed_pid_kp <= 0.0) {
    throw std::invalid_argument("speed_pid_kp must be positive");
  }
  require_finite_range(speed_pid_ki, 0.0, kMaxSpeedPidGain, "speed_pid_ki");
  require_finite_range(speed_pid_kd, 0.0, kMaxSpeedPidGain, "speed_pid_kd");
  require_finite_range(
      speed_pid_derivative_filter_tau_ms,
      0.0,
      kMaxSpeedPidDerivativeFilterTauMs,
      "speed_pid_derivative_filter_tau_ms");
  if (speed_pid_max_dt_ms < kMinSpeedPidMaxDtMs ||
      speed_pid_max_dt_ms > kMaxSpeedPidMaxDtMs) {
    throw std::invalid_argument("speed_pid_max_dt_ms must be in [20, 200]");
  }
  require_finite_range(
      motor_torque_rise_rate_nm_per_s,
      0.0,
      kMaxMotorTorqueRiseRateNmPerSecond,
      "motor_torque_rise_rate_nm_per_s");
}

Json SessionControlProfile::to_json() const {
  validate();
  return {
      {"profile_version", profile_version},
      {"parking_idle_timeout_ms", parking_idle_timeout_ms},
      {"consecutive_late_frame_limit", consecutive_late_frame_limit},
      {"critical_camera_stale_brake_ms", critical_camera_stale_brake_ms},
      {"control_recovery_timeout_ms", control_recovery_timeout_ms},
      {"target_speed_kph", target_speed_kph},
      {"max_motor_torque_nm", max_motor_torque_nm},
      {"max_brake_pressure_bar", max_brake_pressure_bar},
      {"service_brake_pressure_bar", service_brake_pressure_bar},
      {"hard_brake_pressure_bar", hard_brake_pressure_bar},
      {"max_steering_angle_deg", max_steering_angle_deg},
      {"speed_pid_kp", speed_pid_kp},
      {"speed_pid_ki", speed_pid_ki},
      {"speed_pid_kd", speed_pid_kd},
      {"speed_pid_derivative_filter_tau_ms", speed_pid_derivative_filter_tau_ms},
      {"speed_pid_max_dt_ms", speed_pid_max_dt_ms},
      {"motor_torque_rise_rate_nm_per_s", motor_torque_rise_rate_nm_per_s},
  };
}

SessionControlProfile SessionControlProfile::from_json(const Json& value) {
  if (!value.is_object()) {
    throw std::invalid_argument("session control profile must be a JSON object");
  }
  SessionControlProfile profile;
  try {
    if (!value.at("profile_version").is_number_integer() ||
        value.at("profile_version") != kSessionControlProfileVersion)
      throw std::invalid_argument("session control profile version must be integer 7");
    if (!value.at("critical_camera_stale_brake_ms").is_number_integer() ||
        value.at("critical_camera_stale_brake_ms") < 100 || value.at("critical_camera_stale_brake_ms") > 3000 ||
        !value.at("control_recovery_timeout_ms").is_number_integer() ||
        value.at("control_recovery_timeout_ms") < 1000 || value.at("control_recovery_timeout_ms") > 30000)
      throw std::invalid_argument("critical camera profile timing must use bounded integer milliseconds");
    profile.critical_camera_stale_brake_ms = value.at("critical_camera_stale_brake_ms").get<int>();
    profile.control_recovery_timeout_ms = value.at("control_recovery_timeout_ms").get<int>();
    if (!value.at("consecutive_late_frame_limit").is_number_integer() ||
        value.at("consecutive_late_frame_limit") < 1 || value.at("consecutive_late_frame_limit") > 5)
      throw std::invalid_argument("consecutive_late_frame_limit must be an integer in [1, 5]");
    profile.consecutive_late_frame_limit = value.at("consecutive_late_frame_limit").get<int>();
    if (!value.at("parking_idle_timeout_ms").is_number_integer() ||
        value.at("parking_idle_timeout_ms") < 0 || value.at("parking_idle_timeout_ms") > 1000)
      throw std::invalid_argument("parking_idle_timeout_ms must be an integer");
    profile.parking_idle_timeout_ms = value.at("parking_idle_timeout_ms").get<int>();
    profile.profile_version = value.at("profile_version").get<int>();
    profile.target_speed_kph = value.at("target_speed_kph").get<double>();
    profile.max_motor_torque_nm = value.at("max_motor_torque_nm").get<double>();
    profile.max_brake_pressure_bar =
        value.at("max_brake_pressure_bar").get<double>();
    profile.service_brake_pressure_bar =
        value.at("service_brake_pressure_bar").get<double>();
    profile.hard_brake_pressure_bar =
        value.at("hard_brake_pressure_bar").get<double>();
    profile.max_steering_angle_deg =
        value.at("max_steering_angle_deg").get<double>();
    profile.speed_pid_kp = value.at("speed_pid_kp").get<double>();
    profile.speed_pid_ki = value.at("speed_pid_ki").get<double>();
    profile.speed_pid_kd = value.at("speed_pid_kd").get<double>();
    profile.speed_pid_derivative_filter_tau_ms =
        value.at("speed_pid_derivative_filter_tau_ms").get<double>();
    profile.speed_pid_max_dt_ms =
        value.at("speed_pid_max_dt_ms").get<int>();
    profile.motor_torque_rise_rate_nm_per_s =
        value.at("motor_torque_rise_rate_nm_per_s").get<double>();
  } catch (const Json::exception& error) {
    throw std::invalid_argument(
        std::string("invalid session control profile: ") + error.what());
  }
  profile.validate();
  return profile;
}

void SessionControlProfileRequest::validate() const {
  ProtocolMetadata{
      protocol_version, vehicle_id, driver_id, session_id, seq, sent_at_utc_ms}
      .validate();
  if (control_token.empty()) {
    throw std::invalid_argument("control_token is required");
  }
  profile.validate();
}

Json SessionControlProfileRequest::to_json() const {
  validate();
  auto value = ProtocolMetadata{
                   protocol_version,
                   vehicle_id,
                   driver_id,
                   session_id,
                   seq,
                   sent_at_utc_ms}
                   .to_json();
  value["type"] = "session_control_profile";
  value["control_token"] = control_token;
  const auto profile_json = profile.to_json();
  for (const auto& [key, field] : profile_json.items()) value[key] = field;
  return value;
}

SessionControlProfileRequest SessionControlProfileRequest::from_json(
    const Json& value) {
  if (!value.is_object() ||
      value.value("type", "") != "session_control_profile") {
    throw std::invalid_argument(
        "type must be session_control_profile");
  }
  SessionControlProfileRequest request;
  try {
    const auto metadata = ProtocolMetadata::from_json(value);
    request.protocol_version = metadata.protocol_version;
    request.vehicle_id = metadata.vehicle_id;
    request.driver_id = metadata.driver_id;
    request.session_id = metadata.session_id;
    request.seq = metadata.seq;
    request.sent_at_utc_ms = metadata.sent_at_utc_ms;
    request.control_token = value.at("control_token").get<std::string>();
    request.profile = SessionControlProfile::from_json(value);
  } catch (const Json::exception& error) {
    throw std::invalid_argument(
        std::string("invalid session control profile request: ") + error.what());
  }
  request.validate();
  return request;
}

void SessionControlProfileResult::validate() const {
  ProtocolMetadata{
      protocol_version, vehicle_id, driver_id, session_id, seq, sent_at_utc_ms}
      .validate();
  if (reason.empty()) throw std::invalid_argument("profile result reason is required");
  if (effective_profile) effective_profile->validate();
  if (accepted && !effective_profile) {
    throw std::invalid_argument("accepted profile result requires an effective profile");
  }
  if (accepted && applied_revision != seq) {
    throw std::invalid_argument(
        "accepted profile result requires applied_revision equal to seq");
  }
  if (!accepted && applied_revision != 0) {
    throw std::invalid_argument(
        "rejected profile result requires applied_revision zero");
  }
}

Json SessionControlProfileResult::to_json() const {
  validate();
  auto value = ProtocolMetadata{
                   protocol_version,
                   vehicle_id,
                   driver_id,
                   session_id,
                   seq,
                   sent_at_utc_ms}
                   .to_json();
  value["event"] = "session_control_profile_result";
  value["last_request_seq"] = seq;
  value["active"] = effective_profile.has_value();
  value["accepted"] = accepted;
  value["idempotent"] = idempotent;
  value["applied_revision"] = applied_revision;
  value["reason"] = reason;
  value["effective_profile"] = effective_profile
      ? effective_profile->to_json()
      : Json(nullptr);
  return value;
}

SessionControlProfileResult SessionControlProfileResult::from_json(
    const Json& value) {
  if (!value.is_object() ||
      value.value("event", "") != "session_control_profile_result") {
    throw std::invalid_argument("event must be session_control_profile_result");
  }
  SessionControlProfileResult result;
  std::uint64_t last_request_seq = 0;
  bool active = false;
  try {
    const auto metadata = ProtocolMetadata::from_json(value);
    result.protocol_version = metadata.protocol_version;
    result.vehicle_id = metadata.vehicle_id;
    result.driver_id = metadata.driver_id;
    result.session_id = metadata.session_id;
    result.seq = metadata.seq;
    result.sent_at_utc_ms = metadata.sent_at_utc_ms;
    last_request_seq = value.at("last_request_seq").get<std::uint64_t>();
    active = value.at("active").get<bool>();
    result.accepted = value.at("accepted").get<bool>();
    result.idempotent = value.at("idempotent").get<bool>();
    result.applied_revision =
        value.at("applied_revision").get<std::uint64_t>();
    result.reason = value.at("reason").get<std::string>();
    if (!value.at("effective_profile").is_null()) {
      result.effective_profile =
          SessionControlProfile::from_json(value.at("effective_profile"));
    }
  } catch (const Json::exception& error) {
    throw std::invalid_argument(
        std::string("invalid session control profile result: ") + error.what());
  }
  if (last_request_seq != result.seq) {
    throw std::invalid_argument(
        "session control profile result last_request_seq does not match seq");
  }
  if (active != result.effective_profile.has_value()) {
    throw std::invalid_argument(
        "session control profile result active flag does not match effective_profile");
  }
  result.validate();
  return result;
}


void LatestControlCommandMailbox::publish(ControlCommand command) {
  command.validate();
  std::lock_guard lock(mutex_);
  if (latest_) {
    ++dropped_count_;
  }
  latest_ = std::move(command);
}

std::optional<ControlCommand> LatestControlCommandMailbox::pop_latest() {
  std::lock_guard lock(mutex_);
  auto command = std::move(latest_);
  latest_.reset();
  return command;
}

std::size_t LatestControlCommandMailbox::pending_count() const {
  std::lock_guard lock(mutex_);
  return latest_ ? 1U : 0U;
}

std::uint64_t LatestControlCommandMailbox::dropped_count() const {
  std::lock_guard lock(mutex_);
  return dropped_count_;
}

ControlReceiver::ControlReceiver(
    std::string vehicle_id,
    std::string driver_id,
    std::string session_id,
    int max_command_gap_ms,
    int protocol_version,
    bool control_authority,
    std::string control_token,
    int timestamp_warning_skew_ms)
    : vehicle_id_(std::move(vehicle_id)),
      driver_id_(std::move(driver_id)),
      session_id_(std::move(session_id)),
      max_command_gap_ms_(max_command_gap_ms),
      protocol_version_(protocol_version),
      control_authority_(control_authority),
      control_token_(std::move(control_token)),
      timestamp_warning_skew_ms_(timestamp_warning_skew_ms) {
  if (vehicle_id_.empty() || driver_id_.empty() || session_id_.empty()) {
    throw std::invalid_argument("vehicle_id, driver_id, and session_id are required");
  }
  if (max_command_gap_ms_ <= 0 || timestamp_warning_skew_ms_ < 0) {
    throw std::invalid_argument("control receiver timing values are invalid");
  }
}

void ControlReceiver::set_consecutive_late_frame_limit(int limit) {
  if (limit < 1 || limit > 5) throw std::invalid_argument("late frame limit must be in [1, 5]");
  if (limit != consecutive_late_frame_limit_) {
    consecutive_late_frame_limit_ = limit;
    consecutive_late_frames_ = 0;
    last_timing_violation_seq_.reset();
  }
}

ReceiveResult ControlReceiver::accept(const ControlCommand& command, std::int64_t receive_time_ms) {
  return accept(command, receive_time_ms, receive_time_ms);
}

ReceiveResult ControlReceiver::accept(const ControlCommand& command, std::int64_t receive_time_ms,
    std::int64_t arrival_monotonic_ms) {
  if (receive_time_ms < 0 || arrival_monotonic_ms < 0) {
    throw std::invalid_argument("receive_time_ms must be non-negative");
  }
  try {
    command.validate();
  } catch (const std::exception& error) {
    return {false, std::string("invalid_command:") + error.what(), std::nullopt, {}};
  }
  if (command.protocol_version != protocol_version_) return {false, "wrong_protocol_version", std::nullopt, {}};
  if (command.vehicle_id != vehicle_id_) return {false, "wrong_vehicle", std::nullopt, {}};
  if (command.driver_id != driver_id_) return {false, "wrong_driver", std::nullopt, {}};
  if (command.session_id != session_id_) return {false, "wrong_session", std::nullopt, {}};
  if (!control_authority_) return {false, "control_authority_missing", std::nullopt, {}};
  if (command.control_token != control_token_) {
    return {false, "control_token_invalid", std::nullopt, {}};
  }
  if (last_seq_ && command.seq <= *last_seq_) return {false, "old_seq", std::nullopt, {}};
  if (!command.estop && last_timing_violation_seq_ && command.seq <= *last_timing_violation_seq_)
    return {false, "old_seq", std::nullopt, {}};
  if (last_valid_receive_ms_ && arrival_monotonic_ms < *last_valid_receive_ms_) {
    return {false, "receive_time_reversed", std::nullopt, {}};
  }
  if (last_valid_receive_ms_ && arrival_monotonic_ms - *last_valid_receive_ms_ > max_command_gap_ms_ && !command.estop && consecutive_late_frame_limit_ == 1) {
    // Drop the first command after a monotonic gap, but re-arm timing so the
    // next fresh heartbeat can recover instead of permanently locking out control.
    last_valid_receive_ms_ = arrival_monotonic_ms;
    return {false, "command_gap_exceeded", std::nullopt, {}};
  }
  last_seq_ = command.seq;
  last_valid_receive_ms_ = arrival_monotonic_ms;
  consecutive_late_frames_ = 0;
  std::vector<std::string> warnings;
  if (std::llabs(receive_time_ms - command.sent_at_utc_ms) > timestamp_warning_skew_ms_) {
    warnings.emplace_back("driver_timestamp_skew");
  }
  return {true, "accepted", command, std::move(warnings)};
}


double dynamic_adapter_target_speed_mps(const ControlCommand& command, double max_speed_mps) {
  if (!std::isfinite(max_speed_mps) || max_speed_mps < 0.0) {
    throw std::invalid_argument("max_speed_mps must be finite and non-negative");
  }
  const bool driving_gear = command.gear == "D" || command.gear == "R";
  // This is only the local PID setpoint; it is never forwarded as a VCU
  // vehicle-speed request. Analog throttle selects a proportional target
  // speed, while the independent hard limit is passed in the current
  // versioned open config.
  return driving_gear && command.brake == 0.0
      ? std::clamp(command.throttle, 0.0, 1.0) * max_speed_mps
      : 0.0;
}

double dynamic_adapter_target_acceleration(
    const ControlCommand& command,
    double traction_ceiling,
    double session_max_brake_pressure_bar,
    double vehicle_max_brake_pressure_bar) {
  command.validate();
  require_finite_range(traction_ceiling, 0.0, 1.0, "traction_ceiling");
  // Treat braking as an independent, dominant request. A malformed or stale
  // producer must never turn simultaneous throttle and brake into traction.
  const double brake_ratio = vehicle_normalized_brake_request(
      command.brake,
      session_max_brake_pressure_bar,
      vehicle_max_brake_pressure_bar);
  return command.brake > 0.0
      ? -brake_ratio
      : (command.throttle > 0.0 ? traction_ceiling : 0.0);
}


}  // namespace mine_teleop

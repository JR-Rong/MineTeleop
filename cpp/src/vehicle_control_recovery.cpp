#include "vehicle_media_internal.hpp"

namespace mine_teleop {
using namespace media_internal;

void VehicleMediaRuntime::Impl::stop_control_for_pipeline_fault(std::string_view issue_code) {
    std::optional<std::string> close_error;
    GstWebRTCDataChannel* channel_to_close = nullptr;
    {
      std::lock_guard lock(control_mutex);
      control_service_issue_code = std::string(issue_code);
      invalidate_native_control_trusted_gear_locked();
      if (control_service_started && control_service) {
        try {
          // close() applies the local safe-stop output before closing the
          // adapter.  This must happen in the faulting thread rather than wait
          // for a potentially blocked HTTP/media main loop.
          control_service->close({
              VehicleStopSource::SoftwareFault,
              VehicleStopReason::MediaPipelineFailed});
        } catch (const std::exception& error) {
          close_error = error.what();
        }
      }
      control_service_started = false;
      control_service.reset();
      send_vcu_handshake_status_locked("media_pipeline_failed");
      if (control_channel != nullptr) {
        channel_to_close = GST_WEBRTC_DATA_CHANNEL(g_object_ref(control_channel));
      }
    }
    if (close_error) {
      emit_diagnostic(
          "vehicle_vcu_safe_stop_failed",
          "vcu_safe_stop_or_close_failed",
          "media_pipeline_safety",
          *close_error,
          "Use the physical emergency stop, keep the vehicle isolated, and inspect the VCU/CAN log.",
          true,
          {{"safety_action", "physical_estop_required"}});
    }
    if (channel_to_close != nullptr) {
      gst_webrtc_data_channel_close(channel_to_close);
      g_object_unref(channel_to_close);
    }
  }

void VehicleMediaRuntime::Impl::set_pipeline_error(
    std::string value,
    std::string issue_code,
    std::string stage,
    std::string operator_action,
    bool retryable,
    Json details) {
    bool first = false;
    {
      std::lock_guard lock(error_mutex);
      if (pipeline_error.empty()) {
        pipeline_error = value;
        pipeline_issue_code = issue_code;
        pipeline_error_stage = stage;
        pipeline_operator_action = operator_action;
        pipeline_error_retryable = retryable;
        first = true;
      }
    }
    if (first) {
      // Publish teardown before emitting diagnostics.  DataChannel handlers,
      // VCU ticks, and adapter startup all gate on this atomic flag, so a
      // pipeline fault cannot leave one more control cycle runnable while the
      // media thread works its way back to the outer loop.
      stop_requested = true;
      wake_native_control_feedback();
      stop_control_for_pipeline_fault(issue_code);
      details["codec"] = (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(active_candidate.codec));
      details["backend"] = (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(active_candidate.backend));
      details["safety_action"] = "local_full_stop";
      emit_diagnostic(
          "vehicle_media_pipeline_failed",
          issue_code,
          stage,
          value,
          operator_action,
          retryable,
          std::move(details));
    }
  }

void VehicleMediaRuntime::Impl::emit_camera_failure(
    const Lane& lane,
    std::string_view error,
    int failure_count,
    const CameraFailureDecision& decision) const {
    const auto issue = classify_camera_issue(error);
    const auto failed_source_sequence = lane.source == nullptr
        ? std::optional<std::uint32_t>{}
        : lane.source->last_v4l2_sequence();
    const auto failed_source_sequence_gap = lane.source == nullptr
        ? std::uint64_t{0}
        : lane.source->last_v4l2_sequence_gap();
    const auto safety_action = decision.inhibit_control
        ? (decision.lane_action == CameraFailureAction::ReopenLane
               ? "braking_wait_and_reopen_camera_lane"
               : "braking_wait_and_disable_failed_camera_lane")
        : (decision.lane_action == CameraFailureAction::ReopenLane
               ? "reopen_noncritical_camera_lane_only"
               : "disable_noncritical_camera_lane_only");
    emit_diagnostic(
        "vehicle_camera_failed",
        issue.code,
        issue.stage,
        error,
        issue.action,
        issue.retryable,
        {
            {"camera_id", lane.camera.id},
            {"device", lane.camera.device},
            {"source_kind", camera_source_kind_name(classify_camera_source(lane.camera))},
            {"profile", lane.camera.realtime_profile},
            {"configured_width", lane.profile.width},
            {"configured_height", lane.profile.height},
            {"configured_fps", lane.profile.fps},
            {"capture_codec", lane.input.codec},
            {"capture_width", lane.input.width},
            {"capture_height", lane.input.height},
            {"capture_fps", lane.input.fps},
            {"captured_frames", lane.captured.load()},
            {"pushed_frames", lane.pushed.load()},
            {"encoded_frames", lane.encoded.load()},
            {"dropped_frames", lane.dropped.load()},
            {"source_sequence_valid", failed_source_sequence.has_value()},
            {"source_sequence", failed_source_sequence.value_or(0)},
            {"source_sequence_gap", failed_source_sequence_gap},
            {"capture_diagnostics", lane.source == nullptr ? Json::object() : lane.source->capture_diagnostics()},
            {"last_capture_age_ms", lane.last_capture_steady_ms.load() == 0 ? -1 :
                steady_now_ms() - lane.last_capture_steady_ms.load()},
            {"critical_for_control", lane.camera.critical_for_control},
            {"failure_count", failure_count},
            {"reopen_attempts", lane.camera.reopen_attempts},
            {"safety_action", safety_action},
        });
  }

[[nodiscard]] std::string_view VehicleMediaRuntime::Impl::recovery_inhibition_issue() const {
    return control_recovery_latch->cause_for(signaling.session_id()) == ControlRecoveryCause::CriticalVideo
        ? "critical_camera_failed" : "control_recovery_timeout";
  }

void VehicleMediaRuntime::Impl::inhibit_control_for_recovery(const Lane* lane, std::string_view failure) {
    if (control_inhibited.exchange(true)) return;
    const auto cause = control_recovery_latch->cause_for(signaling.session_id());
    const std::string issue(recovery_inhibition_issue());

    std::optional<std::string> latch_error;
    try {
      static_cast<void>(control_recovery_latch->inhibit(signaling.session_id()));
    } catch (const std::exception& error) {
      // The runtime-local latch already blocks commands.  Continue the safe
      // stop even if a programming or lifecycle error prevents the shared
      // session latch from being updated.
      latch_error = error.what();
    }

    std::optional<std::string> close_error;
    GstWebRTCDataChannel* channel_to_close = nullptr;
    {
      std::lock_guard lock(control_mutex);
      control_service_issue_code = issue;
      invalidate_native_control_trusted_gear_locked();
      if (control_service_started && control_service) {
        try {
          control_service->close({
              (cause == ControlRecoveryCause::InputLease || cause == ControlRecoveryCause::ControlLink)
                  ? VehicleStopSource::Watchdog : VehicleStopSource::SoftwareFault,
              cause == ControlRecoveryCause::CriticalVideo ? VehicleStopReason::CriticalCameraFailed
                  : (cause == ControlRecoveryCause::InputLease || cause == ControlRecoveryCause::ControlLink) ? VehicleStopReason::OuterControlTimeout
                  : VehicleStopReason::MediaPipelineFailed});
        } catch (const std::exception& error) {
          close_error = error.what();
        }
      }
      control_service_started = false;
      control_service.reset();
      send_vcu_handshake_status_locked(issue);
      if (control_channel != nullptr) {
        channel_to_close = GST_WEBRTC_DATA_CHANNEL(g_object_ref(control_channel));
      }
    }

    const auto last_encoded_ms = lane ? lane->last_encoded_steady_ms.load() : 0;
    emit_diagnostic(
        "vehicle_control_recovery_timeout",
        issue,
        "control_recovery",
        std::string(failure),
        "Keep the vehicle stopped; the recovery deadline expired. End this session and complete a fresh VCU handshake before driving again.",
        false,
        {{"camera_id", lane ? lane->camera.id : ""},
         {"device", lane ? lane->camera.device : ""},
         {"recovery_cause", to_string(cause)},
         {"safety_action", "local_full_stop_control_channel_closed_video_continues"},
         {"captured_frames", lane ? lane->captured.load() : 0},
         {"encoded_frames", lane ? lane->encoded.load() : 0},
         {"last_encoded_age_ms", last_encoded_ms > 0
             ? Json(steady_now_ms() - last_encoded_ms) : Json(nullptr)},
         {"startup_timeout_ms", kCriticalCameraStartupTimeoutMs}});
    if (latch_error) {
      emit_diagnostic(
          "vehicle_control_inhibition_latch_failed",
          "control_recovery_latch_failed",
          "camera_safety",
          *latch_error,
          "Keep the vehicle stopped, end the current session, and do not resume control until a fresh session and VCU handshake succeed.",
          false,
          {{"camera_id", lane ? lane->camera.id : ""},
           {"safety_action", "local_full_stop_physical_estop_if_state_uncertain"}});
    }
    if (close_error) {
      emit_diagnostic(
          "vehicle_vcu_safe_stop_failed",
          "vcu_safe_stop_or_close_failed",
          "camera_safety",
          *close_error,
          "Use the physical emergency stop, keep the vehicle isolated, and inspect the VCU JSONL log/CAN interface.",
          true,
          {{"camera_id", lane ? lane->camera.id : ""},
           {"safety_action", "physical_estop_required_video_continues"}});
    }
    if (channel_to_close != nullptr) {
      gst_webrtc_data_channel_close(channel_to_close);
      g_object_unref(channel_to_close);
    }
  }

[[nodiscard]] bool VehicleMediaRuntime::Impl::critical_cameras_ready() const {
    if (control_recovery_latch->braking_wait_for(signaling.session_id())) return false;
    return std::all_of(lanes.begin(), lanes.end(), [&](const auto& lane) {
      return !lane->camera.critical_for_control ||
          (!lane->disabled.load() && !lane->camera_faulted.load() && lane->send_freshness &&
           !lane->send_freshness->invalid_sample_blocked.load() &&
           camera_encoded_frame_fresh(lane->send_freshness->last_fresh_frame_ms.load(),
               steady_now_ms(), lane->send_freshness->max_age_ms.load()));
    });
  }

[[nodiscard]] std::pair<int, int> VehicleMediaRuntime::Impl::recovery_timing_configured() {
    std::lock_guard lock(control_mutex);
    return control_service_started && control_service ? control_service->recovery_timing()
        : std::pair{config.runtime.critical_camera_stale_brake_ms, config.runtime.control_recovery_timeout_ms};
  }

void VehicleMediaRuntime::Impl::apply_control_recovery_phase(ControlRecoveryPhase phase, const Lane* failed_lane, bool new_wait) {
    if (phase == ControlRecoveryPhase::Locked) {
      const auto lane = failed_lane ? failed_lane : [&]() -> const Lane* {
        for (const auto& candidate : lanes) if (candidate->camera.critical_for_control) return candidate.get();
        return nullptr;
      }();
      inhibit_control_for_recovery(lane, "control readiness did not recover before the braking-wait deadline");
      return;
    }
    const auto [stale_brake_ms, recovery_timeout_ms] = recovery_timing_configured();
    const bool waiting = phase == ControlRecoveryPhase::BrakingWait;
    if (new_wait) for (const auto& lane : lanes)
      lane->video_wait_encoded_baseline = lane->send_freshness ? lane->send_freshness->fresh_frames.load() : 0;
    bool changed = false;
    bool soft_brake_request_active = false;
    bool soft_brake_applied_this_transition = false;
    Json control_snapshot;
    Json critical_lanes;
    Json mock_ice_output_markers = Json::object();
    std::int64_t sampled_at_monotonic_ms = 0;
    const auto sample_readiness = [&] {
      sampled_at_monotonic_ms = steady_now_ms();
      critical_lanes = Json::array();
      for (const auto& lane : lanes) {
        if (!lane->camera.critical_for_control) continue;
        const auto last_capture = lane->last_capture_steady_ms.load();
        const auto last_encoded = lane->last_encoded_steady_ms.load();
        const auto last_mock_rtp = lane->mock_last_rtp_output_steady_ms.load();
        critical_lanes.push_back({{"camera_id", lane->camera.id}, {"device", lane->camera.device},
          {"captured_frames", lane->captured.load()}, {"encoded_frames", lane->encoded.load()},
            {"last_capture_age_ms", last_capture > 0 ? Json(std::max<std::int64_t>(0, sampled_at_monotonic_ms - last_capture)) : Json(nullptr)},
            {"last_encoded_age_ms", last_encoded > 0 ? Json(std::max<std::int64_t>(0, sampled_at_monotonic_ms - last_encoded)) : Json(nullptr)},
            {"mock_rtp_output_events", lane->mock_rtp_output_events.load()},
            {"mock_last_rtp_output_age_ms", last_mock_rtp > 0 ? Json(std::max<std::int64_t>(0, sampled_at_monotonic_ms - last_mock_rtp)) : Json(nullptr)},
            {"mock_rtp_output_max_gap_ms", lane->mock_rtp_output_max_gap_ms.load()},
            {"recovery_encoded_baseline", lane->video_wait_encoded_baseline.load()},
            {"encoded_queue_backpressure_count", lane->encoded_queue_backpressure.load()},
          {"send_freshness_scope", "capture_pts_to_send_queue_source_monotonic_not_network_delivery"},
          {"fresh_send_frames", lane->send_freshness == nullptr ? 0 : lane->send_freshness->fresh_frames.load()},
          {"send_blocked", lane->send_freshness != nullptr && lane->send_freshness->blocked.load()},
          {"send_invalid_sample_blocked", lane->send_freshness != nullptr && lane->send_freshness->invalid_sample_blocked.load()},
          {"send_stale_access_units_dropped", lane->send_freshness == nullptr ? 0 : lane->send_freshness->dropped_stale.load()},
          {"send_invalid_access_units_dropped", lane->send_freshness == nullptr ? 0 : lane->send_freshness->dropped_invalid.load()},
          {"last_forwarded_frame_age_ms", lane->send_freshness == nullptr ? Json(nullptr) : Json(lane->send_freshness->last_forwarded_age_ms.load())},
            {"failure_count", lane->failure_count.load()}, {"camera_faulted", lane->camera_faulted.load()},
            {"disabled", lane->disabled.load()}});
      }
      const auto [ice_samples, ice_dropped] = mock_ice_marker_counters->snapshot();
      auto ice_streams = Json::array();
      for (const auto& sample : ice_samples) {
        ice_streams.push_back({{"ssrc", sample.ssrc}, {"marker_events", sample.count},
            {"last_marker_age_ms", sample.last_ms > 0 ? Json(std::max<std::int64_t>(0, sampled_at_monotonic_ms - sample.last_ms)) : Json(nullptr)},
            {"max_marker_gap_ms", sample.max_gap_ms}});
      }
      mock_ice_output_markers = {{"streams", std::move(ice_streams)}, {"dropped_sources", ice_dropped}};
    };
    try {
      std::lock_guard lock(control_mutex);
      if (control_service_started && control_service) {
        changed = control_service->control_braking_wait() != waiting;
        const bool record_transition = changed || new_wait || phase == ControlRecoveryPhase::Recovered ||
            (waiting && control_service_issue_code != "control_recovery_braking_wait");
        const auto before = record_transition
            ? std::optional(control_service->adapter_status()) : std::nullopt;
        if (record_transition) sample_readiness();
        control_service->set_control_braking_wait(waiting, signaling.now_ms(), control_recovery_latch->cause_for(signaling.session_id()));
        if (before) {
          const auto after = control_service->adapter_status();
          const auto state = control_service->safety_state();
          const bool profile_active = control_service->session_control_profile().value("active", false);
          const auto timing = control_service->control_timing(signaling.now_ms());
          soft_brake_request_active = profile_active && after.opened &&
              (state == SafetyState::ControlActive || state == SafetyState::Hold) &&
              (waiting || timing.value("recovery_brake_hold", false));
          soft_brake_applied_this_transition = soft_brake_request_active &&
              after.safe_stop_count > before->safe_stop_count;
          control_snapshot = {{"control_service_active", true}, {"session_profile_active", profile_active},
              {"safety_state", to_string(state)}, {"control_timing", timing},
              {"adapter_safe_stop_count_before", before->safe_stop_count},
              {"adapter_safe_stop_count_after", after.safe_stop_count}};
        }
      }
      if (waiting && control_service_started) {
        changed = changed || control_service_issue_code != "control_recovery_braking_wait";
        control_service_issue_code = "control_recovery_braking_wait";
      }
      else if (control_service_issue_code == "control_recovery_braking_wait") control_service_issue_code.clear();
      if (changed || phase == ControlRecoveryPhase::Recovered)
        send_vcu_handshake_status_locked(waiting ? "control_braking_wait" : "control_recovered");
    } catch (const std::exception& error) {
      // A failed physical brake must revoke control immediately, including
      // when this transition runs inside a capture thread's error handler.
      set_pipeline_error(
          "control recovery safety output failed: " + std::string(error.what()),
          "control_recovery_brake_failed", "control_recovery",
          "Keep the vehicle stopped and inspect the adapter/CAN failure; use the physical emergency stop if braking is unavailable.",
          false);
      return;
    }
    if (changed || new_wait || phase == ControlRecoveryPhase::Recovered) {
      // Sample at the transition: five-second media reports cannot explain a
      // short encoded-frame gap. These counters describe software outputs;
      // physical brake completion still requires correlated CAN feedback.
      if (sampled_at_monotonic_ms == 0) sample_readiness();
      if (control_snapshot.is_null())
        control_snapshot = {{"control_service_active", false}, {"session_profile_active", false}};
      const auto service_cause = control_snapshot.value("control_timing", Json::object()).value("control_recovery_cause", "");
      emit_diagnostic(
        waiting ? "vehicle_control_braking_wait" : "vehicle_control_recovered",
        waiting ? "control_recovery_braking_wait" : "control_recovered",
        "control_recovery", "",
        !soft_brake_request_active ? "Control authority is inactive; readiness changes do not restore driving authority."
            : waiting ? "Keep motion input neutral while control readiness recovers; the session and profile remain installed."
                : "Control readiness recovered; release old motion controls and provide fresh neutral input before driving again.",
        true, {{"stale_brake_ms", stale_brake_ms},
               {"recovery_timeout_ms", recovery_timeout_ms},
               {"recovery_stable_ms", kControlRecoveryStableMs},
               {"recovery_deadline_monotonic_ms", control_recovery_latch->deadline_for(signaling.session_id()).has_value() ? Json(*control_recovery_latch->deadline_for(signaling.session_id())) : Json(nullptr)},
               {"camera_id", failed_lane ? failed_lane->camera.id : ""},
               {"failed_camera_present", failed_lane != nullptr},
               {"time_sync", signaling.time_sync_status().to_json()},
               {"readiness_sampled_at_monotonic_ms", sampled_at_monotonic_ms},
               {"critical_lanes", std::move(critical_lanes)},
               {"mock_ice_output_markers", std::move(mock_ice_output_markers)},
               {"control_snapshot", std::move(control_snapshot)},
               {"soft_brake_request_active", soft_brake_request_active},
               {"soft_brake_applied_this_transition", soft_brake_applied_this_transition},
               {"recovery_cause", to_string(control_recovery_latch->cause_for(signaling.session_id()))},
               {"recovery_latched_cause", to_string(control_recovery_latch->cause_for(signaling.session_id()))},
               {"control_service_recovery_cause", service_cause},
               {"safety_action", !soft_brake_request_active ? "readiness_observed_control_not_active"
                   : waiting ? "brake_with_session_retained" : "fresh_neutral_input_requested"}});
    }
  }

void VehicleMediaRuntime::Impl::pause_control_for_critical_camera(Lane& lane) {
    std::lock_guard phase_lock(control_recovery_phase_mutex);
    lane.camera_faulted = true;
    const auto timing = recovery_timing_configured();
    const bool was_waiting = control_recovery_latch->braking_wait_for(signaling.session_id());
    apply_control_recovery_phase(control_recovery_latch->observe_recovery(
        signaling.session_id(), false, steady_now_ms(), timing.second), &lane, !was_waiting);
  }

void VehicleMediaRuntime::Impl::enforce_control_recovery() {
    // Observe and apply one transition together: a capture failure must not
    // race a previously observed Ready phase that would release its brake.
    std::lock_guard phase_lock(control_recovery_phase_mutex);
    if (!config.runtime.control_enabled || stop_requested || control_inhibited) return;
    const auto now_ms = steady_now_ms();
    const auto [stale_brake_ms, recovery_timeout_ms] = recovery_timing_configured();
    const bool was_waiting = control_recovery_latch->braking_wait_for(signaling.session_id());
    const bool startup_grace = control_recovery_latch->startup_grace_active(signaling.session_id(), now_ms);
    bool ready = true;
    auto cause = ControlRecoveryCause::CriticalVideo;
    const Lane* failed_lane = nullptr;
    // A negotiated transient hold absorbs stale and IDR-wait video stalls on the
    // vehicle: only fault-class lane events (invalid samples, disabled or faulted
    // cameras) reach the recovery latch. Without it every rule below is unchanged.
    bool hold_mode = false;
    {
      std::lock_guard lock(control_mutex);
      hold_mode = control_service_started && control_service && control_service->transient_hold_enabled();
    }
    std::vector<ReadinessSampleRevision> revisions;
    for (const auto& lane : lanes) {
      if (!lane->camera.critical_for_control || !lane->send_freshness) continue;
      const auto fault = lane->send_freshness->invalid_brake_revision.load();
      revisions.push_back({"video:" + lane->camera.id, fault, fault});
    }
    bool vehicle_video_stale = false;
    for (const auto& lane : lanes) {
      if (!lane->camera.critical_for_control) continue;
      if (lane->send_freshness) lane->send_freshness->max_age_ms = stale_brake_ms;
      const bool has_freshness = lane->send_freshness != nullptr;
      const bool awaiting_recovery = (was_waiting || vehicle_video_hold_active) && has_freshness &&
          lane->send_freshness->fresh_frames.load() < lane->video_wait_encoded_baseline.load() + 3;
      const auto lane_state = detail::classify_vehicle_video_lane(lane->disabled.load(), lane->camera_faulted.load(),
          has_freshness, has_freshness && lane->send_freshness->invalid_sample_blocked.load(),
          has_freshness && camera_encoded_frame_fresh(lane->send_freshness->last_fresh_frame_ms.load(), now_ms, stale_brake_ms),
          awaiting_recovery);
      if (detail::vehicle_video_lane_blocks_control(lane_state, hold_mode)) {
        ready = false;
        failed_lane = lane.get();
        break;
      }
      if (lane_state == detail::VehicleVideoLaneState::Stale) vehicle_video_stale = true;
    }
    // A new stall restarts the "three fresh encoded frames" recovery window.
    if (hold_mode && vehicle_video_stale && !vehicle_video_hold_active)
      for (const auto& lane : lanes)
        lane->video_wait_encoded_baseline = lane->send_freshness ? lane->send_freshness->fresh_frames.load() : 0;
    vehicle_video_hold_active = hold_mode && vehicle_video_stale;
    bool receive_path_waiting = false;
    std::vector<Json> transient_events;
    {
      std::lock_guard lock(control_mutex);
      if (control_service_started && control_service) {
        receive_path_waiting = control_service->control_braking_wait();
        // An already active receive-path wait may have healthy current flags
        // (late packets or a coalesced historical event). Preserve its actual
        // source instead of latching the default camera cause in the observer.
        if (receive_path_waiting && !failed_lane) cause = control_service->control_recovery_cause();
        revisions.push_back({"driver", control_service->recovery_bad_sample_revision(),
            control_service->recovery_brake_revision()});
        // A stale or recovering driver view is transient only under a negotiated hold.
        const bool driver_video_fault = hold_mode ? control_service->driver_critical_video_fault()
                                                  : !control_service->driver_critical_video_ready();
        ready = ready && !driver_video_fault;
        if (driver_video_fault) cause = ControlRecoveryCause::CriticalVideo;
        control_service->observe_vehicle_video_transient(vehicle_video_hold_active, signaling.now_ms());
        transient_events = control_service->drain_transient_hold_events();
        if (was_waiting || receive_path_waiting)
          ready = ready && control_service->recovery_samples_healthy() &&
              control_service->control_timing(signaling.now_ms()).value("consecutive_late_frames", 0) == 0;
        if (!control_service->operator_input_ready()) { ready = false; cause = ControlRecoveryCause::InputLease; }
        if (!control_service->driver_control_link_ready()) { ready = false; cause = ControlRecoveryCause::ControlLink; }
      }
    }
    // Report hold transitions now: the startup-grace return below must not drop events
    // that were already drained from the service.
    for (auto& event : transient_events) {
      const auto name = event.value("event", std::string("vehicle_transient_hold"));
      const bool escalated = name == "vehicle_transient_hold_escalated";
      event["severity"] = escalated ? "warning" : "info";
      emit_diagnostic(name, name, "transient_hold", "",
          escalated ? "The link or video did not recover within the hold limit; follow the braking-wait guidance."
                    : "No action is required.",
          true, std::move(event));
    }
    if (receive_path_waiting && !was_waiting)
      static_cast<void>(control_recovery_latch->observe_recovery(signaling.session_id(), false,
          now_ms, recovery_timeout_ms, cause));
    // Startup still grants no authority while waiting for its first frames.
    // A readiness wait retains the same session. Command and feedback absence
    // remain governed by their independent watchdogs, not this stable window.
    if (startup_grace && !was_waiting && cause == ControlRecoveryCause::CriticalVideo) return;
    const auto phase = control_recovery_latch->observe_readiness(
        signaling.session_id(), ready, now_ms, recovery_timeout_ms, cause, revisions);
    apply_control_recovery_phase(phase, failed_lane, !was_waiting && phase == ControlRecoveryPhase::BrakingWait);
  }

// Called with control_mutex held. This grants no offline authority: both
// the authenticated native socket and the regular cloud lease must be live.
bool VehicleMediaRuntime::Impl::cloud_control_authority_live_locked() const {
    return native_control_websocket_connected.load() && native_control_transport_cloud_capable.load() &&
        signaling.control_lease_expiry() > signaling.now_ms();
  }

void VehicleMediaRuntime::Impl::start_control_when_cameras_ready() {
    if (!config.runtime.control_enabled || control_inhibited || !critical_cameras_ready()) return;
    {
      std::lock_guard lock(control_mutex);
      if (stop_requested || (!(control_link_open && control_channel != nullptr) && !cloud_control_authority_live_locked()) ||
          control_service_started || (control_service_issue_code != "critical_camera_not_ready" && !control_service_issue_code.empty())) {
        return;
      }
    }
    const bool adapter_ready = start_control_service();
    send_vcu_handshake_status(adapter_ready ? "critical_cameras_ready" : "adapter_start_failed");
    if (adapter_ready) return;

    GstWebRTCDataChannel* channel_to_close = nullptr;
    {
      std::lock_guard lock(control_mutex);
      if (control_service_issue_code == "critical_camera_not_ready") return;
      if (control_channel != nullptr) {
        channel_to_close = GST_WEBRTC_DATA_CHANNEL(g_object_ref(control_channel));
      }
    }
    if (channel_to_close != nullptr) {
      gst_webrtc_data_channel_close(channel_to_close);
      g_object_unref(channel_to_close);
    }
  }

[[nodiscard]] bool VehicleMediaRuntime::Impl::start_control_service() {
    if (!config.runtime.control_enabled) return false;
    try {
      {
        std::lock_guard lock(control_mutex);
        if (control_service_started && control_service) return true;
        // The on-open callback can race session teardown.  Recheck lifecycle
        // state while holding the same mutex used by stop_pipeline before
        // opening CAN, otherwise a late callback could resurrect the adapter
        // after the session has already closed.
        if (stop_requested || (!(control_link_open && control_channel != nullptr) && !cloud_control_authority_live_locked())) {
          return false;
        }
        if (control_inhibited) {
          control_service_issue_code = std::string(recovery_inhibition_issue());
          return false;
        }
        if (!critical_cameras_ready()) {
          control_service_issue_code = "critical_camera_not_ready";
          return false;
        }
        if (!control_recovery_latch->arm_for_control(signaling.session_id())) {
          control_service_issue_code = std::string(recovery_inhibition_issue());
          return false;
        }
        invalidate_native_control_trusted_gear_locked();
        control_service_issue_code.clear();
        control_service = std::make_unique<VehicleControlService>(
            config,
            signaling.driver_id(),
            signaling.session_id(),
            signaling.control_token(),
            create_vehicle_adapter(config));
        control_service->start(signaling.now_ms());
        // A critical camera can fail while a vendor adapter is synchronously
        // opening.  The latch is set before it waits for this mutex, so check
        // again before publishing the adapter as ready or accepting commands.
        if (stop_requested || control_inhibited) {
          try {
            control_service->close(
                control_inhibited
                    ? VehicleStopContext{
                          VehicleStopSource::SoftwareFault,
                          VehicleStopReason::CriticalCameraFailed}
                    : VehicleStopContext{
                          VehicleStopSource::Session,
                          VehicleStopReason::SessionLost});
          } catch (const std::exception& error) {
            emit_diagnostic(
                "vehicle_vcu_safe_stop_failed",
                "vcu_safe_stop_or_close_failed",
                "camera_safety",
                error.what(),
                "Use the physical emergency stop and keep the vehicle isolated.",
                true,
                {{"safety_action", "physical_estop_required_video_continues"}});
          }
          control_service.reset();
          control_service_issue_code = control_inhibited
              ? std::string(recovery_inhibition_issue())
              : "media_pipeline_failed";
          return false;
        }
        control_service_started = true;
        last_vehicle_telemetry_seq = 0;
      }
      emit_diagnostic(
          "vehicle_vcu_adapter_ready",
          "vcu_adapter_ready",
          "vcu_adapter_start",
          "",
          "No action is required.",
          true,
          {{"adapter_type", config.vehicle_adapter.type},
           {"can_interface", config.vehicle_adapter.can_interface},
           {"can_bitrate", config.hardware.can_bitrate},
           {"can_tx_queue_length", config.hardware.can_tx_queue_length},
           {"bridge_library_path", config.vehicle_adapter.bridge_library_path.string()}});
      return true;
    } catch (const std::exception& error) {
      const std::string start_error = error.what();
      {
        std::lock_guard lock(control_mutex);
        control_service_started = false;
        control_service.reset();
        control_service_issue_code = "vcu_adapter_start_failed";
      }
      emit_diagnostic(
          "vehicle_vcu_adapter_start_failed",
          "vcu_adapter_start_failed",
          "vcu_adapter_start",
          start_error,
          "Check the adapter type, bridge library and dependencies, CAN interface state and bitrate, "
          "configured tx queue length, and VCU log path.",
          true,
          {{"adapter_type", config.vehicle_adapter.type},
           {"can_interface", config.vehicle_adapter.can_interface},
           {"can_bitrate", config.hardware.can_bitrate},
           {"can_tx_queue_length", config.hardware.can_tx_queue_length},
           {"bridge_library_path", config.vehicle_adapter.bridge_library_path.string()},
           {"safety_action", "control_not_started_video_continues"}});
      return false;
    }
  }

void VehicleMediaRuntime::Impl::configure_control_data_channel() {
    if (!config.runtime.control_enabled) return;
    GstStructure* options = gst_structure_new(
        "mine-teleop-control-data-channel",
        "ordered",
        G_TYPE_BOOLEAN,
        FALSE,
        "max-retransmits",
        G_TYPE_INT,
        0,
        "protocol",
        G_TYPE_STRING,
        "mine-teleop-control-v1",
        "negotiated",
        G_TYPE_BOOLEAN,
        FALSE,
        nullptr);
    GstWebRTCDataChannel* channel = nullptr;
    g_signal_emit_by_name(webrtc, "create-data-channel", "control", options, &channel);
    gst_structure_free(options);
    if (channel == nullptr) {
      set_pipeline_error(
          "webrtcbin failed to create the control data channel",
          "control_data_channel_create_failed",
          "webrtc_data_channel",
          "Check GStreamer SCTP/DataChannel plugins and webrtcbin state.",
          false);
      throw std::runtime_error("webrtcbin failed to create the control data channel");
    }
    g_signal_connect(channel, "on-open", G_CALLBACK(on_control_channel_open), this);
    g_signal_connect(channel, "on-close", G_CALLBACK(on_control_channel_close), this);
    g_signal_connect(channel, "on-error", G_CALLBACK(on_control_channel_error), this);
    g_signal_connect(channel, "on-message-string", G_CALLBACK(on_control_message_string), this);
    {
      std::lock_guard lock(control_mutex);
      if (stop_requested) {
        g_signal_handlers_disconnect_by_data(channel, this);
        gst_webrtc_data_channel_close(channel);
        g_object_unref(channel);
        return;
      }
      // Both native feedback and DataChannel messages use this session's
      // ordering. Replacing only the media channel must not roll it back.
      const auto status_session_id = signaling.session_id();
      if (control_status_session_id != status_session_id) {
        control_status_session_id = status_session_id;
        control_status_seq = 0;
        last_control_rejection_status_seq = 0;
        last_control_rejection_status_issue_code.clear();
        last_control_rejection_status_ms.reset();
      }
      control_channel = channel;
    }
  }

// Runs under control_mutex, including receive-triggered watchdog decisions.
// Arrival is diagnostic evidence only; rejected packets never renew control.
void VehicleMediaRuntime::Impl::observe_control_hard_stop_locked(std::int64_t timestamp_ms) noexcept {
    if (!config.runtime.control_log_commands || !control_service) return;
    const auto state = control_service->safety_state();
    const bool hard = state == SafetyState::TimeoutBrake || state == SafetyState::Fault || state == SafetyState::Estop;
    if (!hard) { last_observed_hard_stop_state.reset(); return; }
    if (last_observed_hard_stop_state == state) return;
    last_observed_hard_stop_state = state;
    try {
      const auto timing = control_service->control_timing(timestamp_ms);
      enqueue_control_trace({
          {"stage", "control_hard_stop_transition"}, {"event_at_utc_ms", timestamp_ms},
          {"session_id", signaling.session_id()}, {"vehicle_id", config.vehicle_id},
          {"safety_state", to_string(state)}, {"session_profile_active", control_service->session_control_profile().value("active", false)},
          {"control_timing", timing},
          {"last_parsed_control_arrival_seq", last_parsed_control_arrival_seq},
          {"last_parsed_control_arrival_age_ms", last_parsed_control_arrival_ms
              ? Json(std::max<std::int64_t>(0, timestamp_ms - *last_parsed_control_arrival_ms)) : Json(nullptr)},
          {"last_evaluated_control_seq", last_evaluated_control_seq},
          {"last_evaluated_control_reason", bounded_control_trace_text(last_evaluated_control_reason)},
          {"last_accepted_control_seq", last_accepted_control_seq},
          {"last_accepted_control_age_ms", timing.at("last_valid_control_age_ms")},
          {"last_accepted_control_utc_age_ms", last_control_received_at_ms.load() > 0
              ? Json(std::max<std::int64_t>(0, timestamp_ms - last_control_received_at_ms.load())) : Json(nullptr)},
          {"control_status_seq", control_status_seq},
          {"accepted_commands_total", accepted_control_commands.load()},
          {"rejected_commands_total", rejected_control_commands.load()},
          {"native_wss_last_message_at_utc_ms", native_control_websocket_last_message_at_ms.load()},
          {"watchdog_ticks_total", native_control_watchdog_ticks_total.load()},
          {"watchdog_skipped_intervals_total", native_control_watchdog_skipped_intervals_total.load()}});
    } catch (...) { note_control_trace_drop(); }
  }

void VehicleMediaRuntime::Impl::tick_control_service() {
    std::unique_lock lock(control_mutex);
    if (stop_requested || control_inhibited || !control_service_started || !control_service) return;
    const auto timestamp_ms = signaling.now_ms();
    emergency_stop_receiver.observe_latched(control_service->safety_state() == SafetyState::Estop);
    try {
      if (direct_authority_stop_failed) throw std::runtime_error("direct authority worker/physical brake failed; stop is unconfirmed");
      if (direct_authority.observe_expiry(steady_now_ms())) {
        invalidate_native_control_trusted_gear_locked();
        control_service->set_control_braking_wait(true, timestamp_ms, ControlRecoveryCause::ControlLink);
      }
      control_service->tick(timestamp_ms);
      observe_control_hard_stop_locked(timestamp_ms);
    } catch (const std::exception& error) {
      emit_diagnostic(
          "vehicle_vcu_runtime_failed",
          "vcu_runtime_operation_failed",
          "vcu_control_tick",
          error.what(),
          "Inspect the VCU JSONL log and CAN interface; keep the vehicle stopped.",
          true,
          {{"safety_action", "local_full_stop_control_disabled_video_continues"}});
      try {
        control_service->close({
            VehicleStopSource::SoftwareFault,
            VehicleStopReason::VcuStateFault});
      } catch (const std::exception& close_error) {
        emit_diagnostic(
            "vehicle_vcu_safe_stop_failed",
            "vcu_safe_stop_or_close_failed",
            "vcu_control_tick",
            close_error.what(),
            "Use the physical emergency stop, keep the vehicle isolated, and inspect the VCU JSONL log/CAN interface.",
            true,
            {{"safety_action", "physical_estop_required_video_continues"}});
      }
      control_service_started = false;
      invalidate_native_control_trusted_gear_locked();
      control_service.reset();
      control_service_issue_code = "vcu_runtime_operation_failed";
      send_vcu_handshake_status_locked("adapter_runtime_failed");
      GstWebRTCDataChannel* channel_to_close = nullptr;
      if (control_channel != nullptr) {
        channel_to_close = GST_WEBRTC_DATA_CHANNEL(g_object_ref(control_channel));
      }
      lock.unlock();
      if (channel_to_close != nullptr) {
        gst_webrtc_data_channel_close(channel_to_close);
        g_object_unref(channel_to_close);
      }
      return;
    }
    if ((control_link_open || control_transport_fence.negotiated() || cloud_control_authority_live_locked()) &&
        (!last_vcu_status_ms || timestamp_ms - *last_vcu_status_ms >= 500)) {
      send_vcu_handshake_status_locked("status_update");
      last_vcu_status_ms = timestamp_ms;
    }
    if (control_link_open || control_transport_fence.negotiated() || cloud_control_authority_live_locked()) send_latest_vehicle_telemetry_locked();
  }

}  // namespace mine_teleop

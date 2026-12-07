#!/usr/bin/env bash
set -euo pipefail

repository_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
media_source="$repository_root/cpp/src/media.cpp"
media_header="$repository_root/cpp/include/mine_teleop/media.hpp"
media_signaling="$repository_root/cpp/src/vehicle_signaling_client.cpp"
media_control_link="$repository_root/cpp/src/vehicle_control_link.cpp"
media_control_recovery="$repository_root/cpp/src/vehicle_control_recovery.cpp"
media_gst_pipeline="$repository_root/cpp/src/vehicle_gst_pipeline.cpp"
media_runtime="$(mktemp)"
vehicle_app="$repository_root/cpp/apps/mine_teleop.cpp"
vehicle_launcher="$repository_root/cpp/apps/mine_teleop_launcher.cpp"
vcu_bridge="$(mktemp)"
trap 'rm -f "$media_runtime" "$vcu_bridge"' EXIT
cat "$media_signaling" "$media_control_link" "$media_control_recovery" "$media_gst_pipeline" > "$media_runtime"
cat "$repository_root/deployments/chassis-control-bridge/chassis_control_bridge.cpp" \
    "$repository_root/deployments/chassis-control-bridge/chassis_bridge_io.cpp" > "$vcu_bridge"
vcu_header="$repository_root/cpp/include/mine_teleop/vcu.hpp"
vcu_source="$repository_root/cpp/src/vcu.cpp"
control_core="$repository_root/cpp/src/vehicle_adapter.cpp"
catalog="$repository_root/docs/24-vehicle-runtime-diagnostics.md"
vehicle_deployer="$repository_root/scripts/deploy/deploy_vehicle_bundle.sh"

require_text() {
  local file="$1"
  local text="$2"
  if ! grep -F --quiet "$text" "$file"; then
    printf 'runtime diagnostics contract missing: file=%s text=%s\n' "$file" "$text" >&2
    exit 1
  fi
}

camera_contract=(
  'camera media source configuration is invalid|camera_config_invalid'
  'camera is not a vendor SDK source|camera_source_type_invalid'
  'cannot create media pipe|camera_bridge_pipe_failed'
  'cannot fork media process|camera_bridge_fork_failed'
  'camera process exited|camera_bridge_exited'
  'MJPEG frame exceeded|camera_frame_too_large'
  'timed out waiting for camera frame|camera_frame_timeout'
  'timed out waiting for V4L2 frame|camera_frame_timeout'
  'media poll failed|camera_poll_failed'
  'media read failed|camera_bridge_read_failed'
  'cannot open V4L2 camera|camera_open_failed'
  'VIDIOC_QUERYCAP failed|camera_querycap_failed'
  'must support V4L2 capture and streaming|camera_node_not_capture_capable'
  'VIDIOC_S_FMT MJPEG failed|camera_mjpeg_format_rejected'
  'VIDIOC_S_FMT CCG2 YUYV failed|camera_ccg2_yuyv_format_rejected'
  'driver negotiated unexpected dimensions|camera_ccg2_dimensions_mismatch'
  'driver returned bytesperline|camera_ccg2_layout_invalid'
  'UYVY frame is shorter|camera_uyvy_buffer_error'
  'V4L2_PIX_FMT_UYVY|camera_uyvy_format_invalid'
  'UYVY bytesperline|camera_uyvy_layout_invalid'
  'does not provide native MJPEG|camera_native_mjpeg_unavailable'
  'VIDIOC_S_PARM failed|camera_fps_rejected'
  'mmap buffers are unavailable|camera_mmap_buffers_unavailable'
  'VIDIOC_QUERYBUF failed|camera_query_buffer_failed'
  'mmap failed|camera_mmap_failed'
  'VIDIOC_QBUF failed|camera_queue_buffer_failed'
  'VIDIOC_STREAMON failed|camera_stream_on_failed'
  'VIDIOC_DQBUF failed|camera_dequeue_buffer_failed'
  'invalid capture buffer|camera_invalid_capture_buffer'
  'invalid MJPEG frame|camera_invalid_mjpeg_frame'
  'native JPEG encoder failed|camera_test_jpeg_encode_failed'
)

for contract in "${camera_contract[@]}"; do
  error_text="${contract%%|*}"
  issue_code="${contract#*|}"
  require_text "$media_source" "$error_text"
  require_text "$media_runtime" "$issue_code"
  require_text "$catalog" "$issue_code"
done

require_text "$media_header" 'enum class CameraSourceKind { TestSource, Mvs, Aravis, V4l2, Ccg2, V4l2Uyvy }'
for source_classifier_consumer in "$media_source" "$media_runtime" "$vehicle_app"; do
  require_text "$source_classifier_consumer" 'classify_camera_source('
done
if grep -F --quiet 'camera_device_missing' "$media_runtime" ||
   grep -F --quiet 'camera_device_missing' "$catalog" ||
   grep -F --quiet 'device does not exist' "$media_runtime"; then
  printf 'camera recovery contract failed: a transiently missing V4L2 node bypasses bounded reopen\n' >&2
  exit 1
fi

for text in \
  '"vehicle_camera_failed"' \
  '"camera_id", lane.camera.id' \
  '"device", lane.camera.device' \
  '"operator_action"' \
  '"safety_action"'; do
  require_text "$media_runtime" "$text"
done

# Media must negotiate independently of VCU adapter availability.  The
# adapter is started only after the WebRTC DataChannel opens; adapter startup
# and runtime failures disable control but must not become media-pipeline
# errors that tear down the camera tracks.
control_open_block="$(sed -n '/void VehicleMediaRuntime::Impl::on_control_channel_open/,/void VehicleMediaRuntime::Impl::on_control_channel_close/p' "$media_control_link")"
control_message_block="$(sed -n '/void VehicleMediaRuntime::Impl::handle_control_message(/,/void VehicleMediaRuntime::Impl::send_vcu_handshake_status(/p' "$media_control_link")"
control_start_block="$(sed -n '/bool VehicleMediaRuntime::Impl::start_control_service()/,/void VehicleMediaRuntime::Impl::configure_control_data_channel()/p' "$media_control_recovery")"
control_channel_block="$(sed -n '/void VehicleMediaRuntime::Impl::configure_control_data_channel()/,/void VehicleMediaRuntime::Impl::tick_control_service()/p' "$media_control_recovery")"
control_tick_block="$(sed -n '/void VehicleMediaRuntime::Impl::tick_control_service()/,/^}  \/\/ namespace mine_teleop/p' "$media_control_recovery")"
pipeline_fault_block="$(sed -n '/void VehicleMediaRuntime::Impl::stop_control_for_pipeline_fault(/,/void VehicleMediaRuntime::Impl::set_pipeline_error(/p' "$media_control_recovery")"
critical_camera_block="$(sed -n '/void VehicleMediaRuntime::Impl::inhibit_control_for_recovery(/,/bool VehicleMediaRuntime::Impl::critical_cameras_ready()/p' "$media_control_recovery")"

for contract in \
  'control DataChannel open starts the VCU adapter|self->start_control_service()' \
  'session teardown cannot resurrect the VCU adapter|stop_requested || (!(control_link_open && control_channel != nullptr) && !cloud_control_authority_live_locked())' \
  'adapter startup failure keeps video alive|control_not_started_video_continues' \
  'adapter startup failure closes only the unsafe control channel|gst_webrtc_data_channel_close(channel)' \
  'adapter runtime failure reports a control-only fault|adapter_runtime_failed' \
  'adapter runtime failure keeps video alive|local_full_stop_control_disabled_video_continues' \
  'adapter runtime failure closes the unsafe control channel|gst_webrtc_data_channel_close(channel_to_close)'; do
  description="${contract%%|*}"
  text="${contract#*|}"
  if ! grep -F --quiet "$text" <<<"$control_open_block$control_start_block$control_tick_block"; then
    printf 'media/control isolation contract missing: %s\n' "$description" >&2
    exit 1
  fi
done
require_text "$media_runtime" '!control_link_opened_this_attempt'
if ! grep -F --quiet 'VehicleStopReason::MediaPipelineFailed' <<<"$pipeline_fault_block"; then
  printf 'media/control isolation contract missing: media pipeline close provenance\n' >&2
  exit 1
fi
if ! grep -F --quiet 'VehicleStopReason::CriticalCameraFailed' <<<"$critical_camera_block"; then
  printf 'media/control isolation contract missing: critical camera close provenance\n' >&2
  exit 1
fi
for text in 'VehicleStopReason::OuterControlTimeout' 'VehicleStopReason::MediaPipelineFailed' 'ControlRecoveryCause::InputLease' 'ControlRecoveryCause::CriticalVideo'; do
  if ! grep -F --quiet "$text" <<<"$critical_camera_block"; then
    printf 'control recovery close provenance missing: %s\n' "$text" >&2
    exit 1
  fi
done
# A media readiness change after hard stop is not another driving stop or an
# authority recovery. Keep transition-only evidence that distinguishes a
# capture/encoder gap, driver readiness and an actual software brake call.
recovery_transition_block="$(sed -n '/void VehicleMediaRuntime::Impl::apply_control_recovery_phase(/,/void VehicleMediaRuntime::Impl::pause_control_for_critical_camera(/p' "$media_control_recovery")"
hard_transition_block="$(sed -n '/void VehicleMediaRuntime::Impl::observe_control_hard_stop_locked(/,/void VehicleMediaRuntime::Impl::tick_control_service()/p' "$media_control_recovery")"
for text in '"control_hard_stop_transition"' '"last_parsed_control_arrival_age_ms"' \
  '"last_evaluated_control_reason"' '"last_accepted_control_age_ms"' \
  '"watchdog_skipped_intervals_total"'; do
  if ! grep -F --quiet "$text" <<<"$hard_transition_block"; then
    printf 'first hard stop diagnostics missing: %s\n' "$text" >&2
    exit 1
  fi
done
for block in "$control_message_block" "$control_tick_block"; do
  if ! grep -F --quiet 'observe_control_hard_stop_locked(' <<<"$block"; then
    printf 'first hard stop diagnostics missing: receive/tick observation\n' >&2
    exit 1
  fi
done
for text in \
  '"critical_lanes", std::move(critical_lanes)' \
  '"last_capture_age_ms"' \
  '"last_encoded_age_ms"' \
  '"recovery_encoded_baseline"' \
  '"control_service_active"' \
  '"session_profile_active"' \
  '"safety_state", to_string(state)' \
  '"control_timing", timing' \
  '"soft_brake_request_active"' \
  '"soft_brake_applied_this_transition"' \
  'after.safe_stop_count > before->safe_stop_count' \
  'state == SafetyState::ControlActive || state == SafetyState::Hold' \
  'readiness_observed_control_not_active' \
  'if (record_transition) sample_readiness()'; do
  if ! grep -F --quiet "$text" <<<"$recovery_transition_block"; then
    printf 'control recovery transition diagnostics missing: %s\n' "$text" >&2
    exit 1
  fi
done
if ! grep -F --quiet 'VehicleStopReason::VcuStateFault' <<<"$control_tick_block"; then
  printf 'media/control isolation contract missing: adapter runtime fault close provenance\n' >&2
  exit 1
fi
# Profile and handshake callbacks must reject a stale DataChannel before they
# can publish a rejection/status to the replacement channel. Legacy browser
# actuation is rejected; negotiated native DC bytes must pass MAC and the common
# transport fence. The executable contract checks ordering; this check retains
# all boundaries rather than requiring the retired unconditional DC rejection.
if [[ "$(grep -F -c 'if (transport == ControlMessageTransport::DataChannel && control_channel != channel) return;' <<<"$control_message_block")" -lt 3 ]] ||
   [[ "$(grep -F -c 'stop_requested || control_inhibited || !control_service_started' <<<"$control_message_block")" -lt 2 ]] ||
   ! grep -F --quiet 'if (transport == ControlMessageTransport::DataChannel && !message.contains("control_transport") && !message.contains("emergency_stop"))' <<<"$control_message_block" ||
   ! grep -F --quiet '!detail::verify_transport_message(message, signaling.transport_mac_key(), false)' <<<"$control_message_block" ||
   ! grep -F --quiet 'control_transport_fence.admit(command,' <<<"$control_message_block" ||
   ! grep -F --quiet 'if (!decision.admitted)' <<<"$control_message_block" ||
   ! grep -F --quiet 'legacy_data_channel_control_disabled' <<<"$control_message_block"; then
  printf 'media/control isolation contract missing: stale or tearing-down DataChannel commands are rejected\n' >&2
  exit 1
fi

require_text "$media_header" 'kCameraAppSrcMaxBuffers = 2'
require_text "$media_source" '(uyvy ? " max-bytes=0" : " max-bytes=524288")'
require_text "$media_source" 'caps=video/x-raw,format=UYVY'
require_text "$media_source" '! jpegdec'
require_text "$media_runtime" 'camera_input_caps_mismatch'
require_text "$catalog" 'camera_input_caps_mismatch'

for text in \
  'camera_failure_decision' \
  'inhibit_control_for_recovery' \
  'stop_control_for_pipeline_fault(issue_code)' \
  'enforce_control_recovery' \
  'camera_encoded_frame_fresh' \
  'camera_lane_reopen_scheduled' \
  'camera_reopen_exhausted'; do
  require_text "$media_runtime" "$text"
done

# Expiry of the sustained-fault deadline creates a session-scoped safety latch. Encoded frames
# may still drain from bounded queues after the source has failed, and another
# critical lane may remain healthy, so no media callback may clear the latch
# inside the same VehicleMediaRuntime or while the service reconstructs it for
# the same cloud session. Recovery requires a new session, a rebuilt
# profile/VCU/status DataChannel and control-only WSS, and a fresh VCU handshake.
if grep -F --quiet 'control_inhibited.exchange(false)' "$media_runtime" ||
   grep -F --quiet 'vehicle_control_inhibition_cleared' "$media_runtime" ||
   grep -F --quiet 'clear_control_inhibition_if_recovered' "$media_runtime"; then
  printf 'media/control isolation contract failed: critical-camera inhibition can clear inside one cloud session\n' >&2
  exit 1
fi
require_text "$media_runtime" 'Keep the vehicle stopped; the recovery deadline expired. End this session and complete a fresh VCU handshake before driving again.'
require_text "$catalog" '必须结束当前 session，在新 session 重建该 DataChannel、control-only WSS 并重新完成 VCU 握手'
require_text "$media_runtime" 'control_recovery_latch->enter_session(signaling.session_id())'
require_text "$media_runtime" 'control_recovery_latch->inhibit(signaling.session_id())'
require_text "$vehicle_app" 'std::make_shared<mine_teleop::SessionControlRecoveryLatch>()'
require_text "$vehicle_app" 'control_recovery_latch);'

service_loop_block="$(sed -n '/int run_vehicle_media_loop/,/^}/p' "$vehicle_app")"
latch_line="$(grep -n -m1 'std::make_shared<mine_teleop::SessionControlRecoveryLatch>()' <<<"$service_loop_block" | cut -d: -f1)"
loop_line="$(grep -n -m1 '  while (true)' <<<"$service_loop_block" | cut -d: -f1)"
if [[ -z "$latch_line" || -z "$loop_line" || "$latch_line" -ge "$loop_line" ]]; then
  printf 'media/control isolation contract failed: critical-camera latch is not shared across runtime reconstruction\n' >&2
  exit 1
fi
if [[ "$(grep -F -c 'configure_control_data_channel();' "$media_runtime")" -ne 1 ]]; then
  printf 'media/control isolation contract failed: control DataChannel is recreated inside one media attempt\n' >&2
  exit 1
fi

if grep -F --quiet 'control_service->start' <<<"$control_channel_block"; then
  printf 'media/control isolation contract failed: VCU adapter still starts before media PLAYING\n' >&2
  exit 1
fi
if grep -F --quiet 'set_pipeline_error' <<<"$control_start_block"; then
  printf 'media/control isolation contract failed: adapter startup can still fail the media pipeline\n' >&2
  exit 1
fi
if grep -F --quiet 'set_pipeline_error' <<<"$control_tick_block"; then
  printf 'media/control isolation contract failed: adapter runtime failure can still stop video\n' >&2
  exit 1
fi

for issue_code in \
  vcu_log_directory_create_failed \
  vcu_log_file_open_failed \
  vcu_log_write_failed \
  vcu_log_rotation_failed \
  socketcan_open_failed \
  socketcan_receive_failed \
  can_error_or_rtr_frame_received \
  can_rx_unrecognized_or_invalid \
  vcu_critical_feedback_timeout \
  vcu_arming_feedback_timeout \
  vcu_arming_feedback_timeout_recovered \
  socketcan_send_failed \
  vcu_tx_deadline_missed \
  vcu_handshake_gate_rejected \
  vcu_handshake_revoked \
  vcu_vmc_fault_code_changed \
  vcu_stop_provenance_latched \
  vcu_stop_provenance_cleared \
  vcu_control_apply_timeout \
  vcu_physical_emergency_latched \
  vcu_arming_state_motion \
  vcu_hard_overspeed \
  vcu_hard_overspeed_latched \
  vcu_chassis_control_fault \
  vcu_runtime_control_profile_inactive \
  vcu_runtime_control_profile_limit_exceeded \
  vcu_drive_gear_change_moving_or_stale \
  vcu_control_runtime_unavailable \
  vcu_control_command_invalid \
  vcu_disarm_timeout; do
  require_text "$vcu_bridge" "$issue_code"
  require_text "$catalog" "$issue_code"
done

for event_name in \
  arming_feedback_timeout \
  arming_feedback_timeout_recovered \
  handshake_revoked \
  vmc_fault_code_changed \
  stop_provenance_latched \
  stop_provenance_cleared; do
  require_text "$vcu_bridge" "\"$event_name\""
  require_text "$catalog" "$event_name"
done

for field in \
  stop_source \
  stop_reason \
  stop_sequence; do
  require_text "$vcu_bridge" "$field"
  require_text "$control_core" "$field"
  require_text "$catalog" "$field"
done

for source_name in \
  page_disconnect \
  page_request \
  session_loss \
  watchdog \
  software_fault \
  physical_estop; do
  require_text "$control_core" "\"$source_name\""
  require_text "$catalog" "$source_name"
done

require_text "$vcu_header" 'kWvcuDriverIntention2 = 0x18F6F5D0U'
for decoded_field in \
  vmc_fault_code \
  parking_brake_switch \
  brake_pedal_switch; do
  require_text "$vcu_source" "$decoded_field"
  require_text "$vcu_bridge" "$decoded_field"
  require_text "$catalog" "$decoded_field"
done
require_text "$catalog" '0x18F2F5D0'
require_text "$catalog" '0x18F6F5D0'

# A bundle with an ABI-incompatible bridge must fail before the deployer
# removes the currently installed runtime. The installed and override-config
# checks must keep using the same explicit bridge gate.
require_text "$vehicle_deployer" '"$REMOTE_DIR/.extracting/bin/mine-teleop-run" config-check'
require_text "$vehicle_deployer" '"version":6'
if [[ "$(grep -F -c -- '--chassis-bridge-library' "$vehicle_deployer")" -lt 3 ]]; then
  printf 'vehicle deployment contract failed: ABI gate is missing from one or more config checks\n' >&2
  exit 1
fi
preflight_line="$(grep -n -m1 -F '"$REMOTE_DIR/.extracting/bin/mine-teleop-run" config-check' "$vehicle_deployer" | cut -d: -f1)"
replacement_line="$(grep -n -m1 -F 'rm -rf "$REMOTE_DIR/bin" "$REMOTE_DIR/lib"' "$vehicle_deployer" | cut -d: -f1)"
if [[ -z "$preflight_line" || -z "$replacement_line" || "$preflight_line" -ge "$replacement_line" ]]; then
  printf 'vehicle deployment contract failed: ABI preflight does not precede installed runtime replacement\n' >&2
  exit 1
fi

for issue_code in \
  runtime_log_ready \
  runtime_log_open_failed \
  runtime_log_pipe_failed \
  runtime_log_initial_write_failed \
  runtime_log_signal_setup_failed \
  runtime_log_fork_failed \
  runtime_log_write_failed; do
  require_text "$vehicle_launcher" "$issue_code"
  require_text "$catalog" "$issue_code"
done

for issue_code in \
  vcu_drive_gear_change_moving_or_stale \
  vcu_control_apply_rejected; do
  require_text "$media_runtime" "$issue_code"
  require_text "$catalog" "$issue_code"
done
require_text "$media_runtime" 'control_command_rejected'

for text in \
  'auto signaling_sequence = std::make_shared<mine_teleop::MediaSignalingSequence>()' \
  'classify_media_signaling_error(error)' \
  'vehicle_media_signaling_sequence_conflict' \
  'server_issue_code'; do
  require_text "$vehicle_app" "$text"
done

printf 'runtime_diagnostics_contract=passed camera_mappings=%d\n' "${#camera_contract[@]}"

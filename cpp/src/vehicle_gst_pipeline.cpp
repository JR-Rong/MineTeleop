#include "vehicle_media_internal.hpp"
#include "nx_wifi_lease.hpp"

namespace mine_teleop {
using namespace media_internal;

VehicleMediaRuntime::Impl::Impl(
    VehicleConfig next_config,
    std::string signaling_url,
    std::string device_token,
    int next_frame_timeout_ms,
    std::optional<std::string> next_forced_codec,
    int next_simulate_primary_failure_after_frames,
    std::string connection_id,
    std::shared_ptr<MediaSignalingSequence> signaling_sequence,
    std::shared_ptr<SessionControlRecoveryLatch> next_control_recovery_latch)
    : config(std::move(next_config)),
      signaling(
          std::move(signaling_url),
          config.vehicle_id,
          std::move(device_token),
          std::move(connection_id),
          std::move(signaling_sequence),
          config.cloud.resolve_entries,
          config.cloud.ca_bundle),
      control_recovery_latch(
          next_control_recovery_latch
              ? std::move(next_control_recovery_latch)
              : std::make_shared<SessionControlRecoveryLatch>()),
      frame_timeout_ms(next_frame_timeout_ms),
      forced_codec(std::move(next_forced_codec)),
      simulate_primary_failure_after_frames(next_simulate_primary_failure_after_frames) {
    validate_mock_control_diagnostic(config);
    if (frame_timeout_ms <= 0) throw std::invalid_argument("frame timeout must be positive");
    if (simulate_primary_failure_after_frames < 0) {
      throw std::invalid_argument("simulated primary failure frame count must be non-negative");
    }
    start_control_trace_worker();
  }

VehicleMediaRuntime::Impl::~Impl() {
    try {
      // stop_pipeline closes control_service before joining either native
      // control thread, so no late delivery can postpone the final safe stop.
      stop_pipeline();
    } catch (...) {
    }
    stop_control_trace_worker();
  }

GstPadProbeReturn VehicleMediaRuntime::Impl::count_encoded(GstPad*, GstPadProbeInfo* info, gpointer user_data) {
    auto* lane = static_cast<Lane*>(user_data);
    if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) != 0) {
      auto* event = GST_PAD_PROBE_INFO_EVENT(info);
      if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT) {
        const GstSegment* segment = nullptr;
        gst_event_parse_segment(event, &segment);
        gst_segment_copy_into(segment, &lane->encoder_output_segment);
        lane->encoder_segment_start_ms = segment->start / GST_MSECOND;
      } else if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP) {
        gst_segment_init(&lane->encoder_output_segment, GST_FORMAT_UNDEFINED);
      }
      return GST_PAD_PROBE_OK;
    }
    if ((GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) != 0) {
      ++lane->encoded;
      const auto encoded_at_ms = lane->owner->signaling.now_ms();
      lane->last_encoded_ms = encoded_at_ms;
      lane->last_encoded_steady_ms = steady_now_ms();
      GstBuffer* buffer = GST_PAD_PROBE_INFO_BUFFER(info);
      const auto latency = buffer == nullptr ? std::nullopt : encoded_frame_latency_ms(
          lane->encoder_output_segment, GST_BUFFER_PTS(buffer),
          lane->last_encoded_steady_ms.load() - lane->pipeline_started_steady_ms);
      lane->encode_latency_current_valid = latency.has_value();
      if (buffer != nullptr && GST_BUFFER_PTS_IS_VALID(buffer)) {
        lane->encoder_output_pts_ms = GST_BUFFER_PTS(buffer) / GST_MSECOND;
      }
      if (latency) {
        const auto latency_ms = *latency;
        lane->capture_to_encoded_latency.add(latency_ms);
        ++lane->encode_latency_samples;
        lane->encode_latency_total_ms += latency_ms;
        auto observed = lane->encode_latency_max_ms.load();
        while (latency_ms > observed && !lane->encode_latency_max_ms.compare_exchange_weak(observed, latency_ms)) {
        }
      } else {
        ++lane->encode_latency_invalid_samples;
      }
    }
    return GST_PAD_PROBE_OK;
  }

void VehicleMediaRuntime::Impl::on_ice_candidate(GstElement* peer, guint mline_index, gchar* candidate, gpointer user_data) {
    // GStreamer 1.28 emits a final empty candidate after ICE gathering is
    // complete.  Trickle ICE endpoints accept only real candidates; the empty
    // marker must not be sent as an application signaling message.
    if (candidate == nullptr || *candidate == '\0') return;
    const auto state = *static_cast<std::shared_ptr<MediaSignalState>*>(user_data);
    std::lock_guard lock(state->mutex);
    if (state->peer != peer || state->owner == nullptr || state->negotiation_id.empty() || !state->local_description_ready) return;
    auto* self = state->owner;
    const auto ufrag = candidate_ufrag(Json{{"candidate", candidate}});
    if (!ufrag.empty() && std::find(state->local_ufrags.begin(), state->local_ufrags.end(), ufrag) == state->local_ufrags.end()) return;
    const auto count = ++self->local_ice_candidate_count;
    if (count <= 64) {
      auto summary = detail::ice_candidate_summary(candidate);
      summary.update({{"candidate_count", count}, {"sdp_mline_index", mline_index}, {"media_negotiation_id", state->negotiation_id}});
      self->emit_diagnostic(
          "vehicle_webrtc_ice_candidate_discovered",
          "webrtc_local_ice_candidate_available",
          "ice_gathering",
          "",
          "No action is required; this is a connectivity milestone.",
          true,
          std::move(summary));
    }
    Json payload{{"candidate", candidate}, {"sdpMLineIndex", mline_index},
        {"media_negotiation_id", state->negotiation_id}};
    if (state->offer_queued) {
      state->pending.emplace_back("ice_candidate", std::move(payload));
    } else if (state->pending_local_candidates.size() < 128) {
      state->pending_local_candidates.push_back(std::move(payload));
    } else {
      self->set_pipeline_error("WebRTC local ICE candidate buffer exceeds limit",
          "webrtc_ice_buffer_limit", "ice_gathering",
          "Inspect interface/candidate count before retrying the media connection.", false);
    }
  }

// The single definition of the isolated zero-speed mock bench. It gates the
// bench-only diagnostics below and is the attestation, carried in the offer,
// that a native mock client requires before it will send any control.
bool VehicleMediaRuntime::Impl::isolated_mock_bench_attested() const {
    return detail::isolated_mock_bench(config.vehicle_id, config.vehicle_adapter.type,
        config.field_safety.max_speed_kph, config.field_safety.commissioning_mode);
  }

bool VehicleMediaRuntime::Impl::isolated_mock_trace() const {
    return detail::isolated_mock_trace_enabled(
        kBenchExperimentsCompiled, config.runtime.control_log_commands, isolated_mock_bench_attested());
  }

void VehicleMediaRuntime::Impl::on_offer_created(GstPromise* promise, gpointer user_data) {
    const auto* context = static_cast<MediaOfferContext*>(user_data);
    const auto state = context->state;
    const auto negotiation_id = context->negotiation_id;
    MediaPeerReference source{GST_ELEMENT(gst_object_ref(context->peer))};
    if (gst_promise_wait(promise) != GST_PROMISE_RESULT_REPLIED) {
      gst_promise_unref(promise);
      std::lock_guard lock(state->mutex);
      if (state->peer != source.value || state->owner == nullptr || state->negotiation_id != negotiation_id) return;
      state->owner->set_pipeline_error(
          "WebRTC offer promise failed",
          "webrtc_offer_promise_failed",
          "webrtc_offer",
          "Inspect webrtcbin/GStreamer errors and verify that all media lanes are linked.",
          true);
      return;
    }
    const auto* reply = gst_promise_get_reply(promise);
    GstWebRTCSessionDescription* offer = nullptr;
    gst_structure_get(reply, "offer", GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &offer, nullptr);
    gst_promise_unref(promise);
    if (offer == nullptr) {
      std::lock_guard lock(state->mutex);
      if (state->peer != source.value || state->owner == nullptr || state->negotiation_id != negotiation_id) return;
      state->owner->set_pipeline_error(
          "WebRTC offer is missing",
          "webrtc_offer_missing",
          "webrtc_offer",
          "Inspect webrtcbin/GStreamer negotiation errors.",
          true);
      return;
    }

    gchar* text = gst_sdp_message_as_text(offer->sdp);
    Json tracks = Json::array();
    {
    std::lock_guard lock(state->mutex);
    if (state->peer != source.value || state->owner == nullptr || state->negotiation_id != negotiation_id) {
      g_free(text); gst_webrtc_session_description_free(offer); return;
    }
    auto* self = state->owner;
    for (const auto& lane : self->lanes) {
      tracks.push_back({
          {"camera_id", lane->camera.id},
          {"codec", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.codec))},
          {"backend", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.backend))},
          {"width", lane->profile.width},
          {"height", lane->profile.height},
          {"fps", lane->profile.fps},
          {"bitrate_kbps", lane->profile.bitrate_kbps},
      });
    }
    }
    {
      std::lock_guard lock(state->mutex);
      if (state->peer != source.value || state->owner == nullptr || state->negotiation_id != negotiation_id) {
        g_free(text); gst_webrtc_session_description_free(offer); return;
      }
      state->local_ufrags = ice_ufrags(text == nullptr ? "" : text);
      state->local_description_ready = true;
    }
    GstPromise* local = gst_promise_new();
    // The captured source is held alive; an old promise never touches the
    // replacement self->webrtc. Candidate callbacks may run during this call.
    g_signal_emit_by_name(source.value, "set-local-description", offer, local);
    gst_promise_interrupt(local);
    gst_promise_unref(local);
    {
    std::lock_guard lock(state->mutex);
    if (state->peer == source.value && state->owner != nullptr && state->negotiation_id == negotiation_id) {
    auto* self = state->owner;
    state->pending.emplace_back("webrtc_offer", Json{
         {"type", "offer"},
         {"control_transport_capability", self->signaling.transport_mac_key().size() >= 32 ? detail::kControlTransportCapability : std::string_view{}},
         {"isolated_mock_bench_capability", self->isolated_mock_bench_attested() ? detail::kIsolatedMockBenchCapability : std::string_view{}},
         {"control_tolerance_ms", self->config.control.transient_hold.enabled ? (self->config.control.degraded_timeout_ms + self->config.control.transient_hold.max_hold_ms) : 0},

         {"emergency_stop_capability", self->config.runtime.experimental_direct_authority_max_ms > 0 && self->signaling.transport_mac_key().size() >= 32 ? detail::kEmergencyStopCapability : std::string_view{}},
         {"feedback_transport_capability", self->config.runtime.experimental_direct_authority_max_ms > 0 && self->signaling.transport_mac_key().size() >= 32 ? detail::kFeedbackTransportCapability : std::string_view{}},
         {"sdp", text == nullptr ? "" : text},
         {"media_negotiation_id", negotiation_id},
         {"ice_route_mode", state->ice_route_mode},
         {"legacy_bootstrap_allowed", state->attempt_count == 1 && state->offer_count == 1},
         {"codec", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.codec))},
         {"backend", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.backend))},
         {"media_tracks", std::move(tracks)}});
    state->offer_queued = true;
    for (auto& candidate : state->pending_local_candidates)
      state->pending.emplace_back("ice_candidate", std::move(candidate));
    state->pending_local_candidates.clear();
    self->emit_diagnostic(
        "vehicle_webrtc_offer_created",
        "webrtc_offer_created",
        "webrtc_offer",
        "",
        "No action is required; wait for the controller answer.",
        true,
        {{"track_count", self->lanes.size()},
         {"codec", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.codec))},
         {"backend", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.backend))}});
    }
    }
    g_free(text);
    gst_webrtc_session_description_free(offer);
  }

void VehicleMediaRuntime::Impl::on_answer_applied(GstPromise* promise, gpointer user_data) {
    // The promise owns the context. Copy the attempt identity before unref;
    // teardown can retire this peer while the asynchronous operation finishes.
    const auto* context = static_cast<MediaOfferContext*>(user_data);
    const auto state = context->state;
    const auto negotiation_id = context->negotiation_id;
    MediaPeerReference source{GST_ELEMENT(gst_object_ref(context->peer))};
    const bool replied = gst_promise_wait(promise) == GST_PROMISE_RESULT_REPLIED;
    const auto* reply = replied ? gst_promise_get_reply(promise) : nullptr;
    const bool rejected = reply != nullptr && gst_structure_has_field(reply, "error");
    gst_promise_unref(promise);
    std::lock_guard lock(state->mutex);
    if (state->peer != source.value || state->owner == nullptr || state->negotiation_id != negotiation_id) return;
    state->answer_apply_pending = false;
    state->answer_applied = replied && !rejected;
    auto* self = state->owner;
    if (!state->answer_applied) {
      // GStreamer error text can contain SDP fields. Publish a bounded issue
      // code, never the description or the raw promise reply.
      self->set_pipeline_error(
          rejected ? "GStreamer rejected the controller WebRTC answer" : "WebRTC answer promise did not complete successfully",
          rejected ? "webrtc_answer_rejected" : "webrtc_answer_promise_failed",
          "webrtc_answer",
          "Inspect matching offer/answer codec and media sections, GStreamer version, and negotiation state before retrying.",
          true);
      return;
    }
    self->emit_diagnostic(
        "vehicle_webrtc_answer_applied", "webrtc_answer_applied", "webrtc_answer", "",
        "No action is required; wait for ICE/DTLS connection and video frames.", true,
        {{"codec", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.codec))},
         {"backend", (self->config.runtime.mock_control_diagnostic ? std::string("none") : to_string(self->active_candidate.backend))}});
  }

void VehicleMediaRuntime::Impl::on_negotiation_needed(GstElement* webrtc, gpointer user_data) {
    const auto state = *static_cast<std::shared_ptr<MediaSignalState>*>(user_data);
    std::unique_ptr<MediaOfferContext> context;
    {
      std::lock_guard lock(state->mutex);
      if (state->peer != webrtc || state->owner == nullptr) return;
      // Fixed lanes use a new webrtcbin for every retry. Keep this peer's
      // epoch immutable, including the check-to-description-emission gap.
      // Same-peer renegotiation and ICE restart are not supported here.
      if (!state->negotiation_id.empty()) return;
      state->negotiation_id = random_token(12);
      state->local_description_ready = false; state->offer_queued = false;
      state->local_ufrags.clear(); state->pending_local_candidates.clear();
      ++state->offer_count;
      state->remote_ufrags.clear(); state->pending_remote_candidates.clear();
      std::erase_if(state->pending, [](const auto& value) {
        return value.first == "webrtc_offer" || value.first == "ice_candidate";
      });
      context.reset(new MediaOfferContext{
          state, GST_ELEMENT(gst_object_ref(webrtc)), state->negotiation_id});
    }
    GstPromise* promise = gst_promise_new_with_change_func(on_offer_created, context.release(),
        +[](gpointer value) { delete static_cast<MediaOfferContext*>(value); });
    g_signal_emit_by_name(webrtc, "create-offer", nullptr, promise);
  }

void VehicleMediaRuntime::Impl::queue_signal(std::string type, Json payload) {
    std::lock_guard lock(media_signal_state->mutex);
    if (media_signal_state->peer != nullptr)
      media_signal_state->pending.emplace_back(std::move(type), std::move(payload));
  }

void VehicleMediaRuntime::Impl::emit_diagnostic(
    std::string_view event,
    std::string_view issue_code,
    std::string_view stage,
    std::string_view error,
    std::string_view operator_action,
    bool retryable,
    Json details) const {
    details["event"] = event;
    details["issue_code"] = issue_code;
    details["stage"] = stage;
    details["subsystem"] = "vehicle_media";
    if (!details.contains("severity")) details["severity"] = error.empty() ? "info" : "error";
    details["retryable"] = retryable;
    details["event_at_utc_ms"] = signaling.now_ms();
    details["vehicle_id"] = config.vehicle_id;
    details["driver_id"] = signaling.driver_id();
    details["session_id"] = signaling.session_id();
    details["operator_action"] = operator_action;
    if (!error.empty()) details["error"] = error;
    std::lock_guard lock(diagnostic_mutex);
    std::cout << details.dump() << std::endl;
  }

[[nodiscard]] std::string VehicleMediaRuntime::Impl::current_pipeline_error() const {
    std::lock_guard lock(error_mutex);
    return pipeline_error;
  }

[[nodiscard]] Json VehicleMediaRuntime::Impl::current_pipeline_failure() const {
    std::lock_guard lock(error_mutex);
    return {
        {"issue_code", pipeline_issue_code},
        {"stage", pipeline_error_stage},
        {"operator_action", pipeline_operator_action},
        {"retryable", pipeline_error_retryable},
        {"error", pipeline_error},
    };
  }

[[nodiscard]] std::vector<VideoCodec> VehicleMediaRuntime::Impl::negotiate_codecs(int timeout_ms) {
    if (forced_codec.has_value()) return {parse_video_codec(*forced_codec)};
    const auto preferred = parse_video_codec(config.hardware.preferred_codec);
    const auto fallback = parse_video_codec(config.hardware.fallback_codec);
    const auto deadline = signaling.now_ms() + std::max(0, timeout_ms);
    do {
      try {
        const auto response = signaling.poll("media_capabilities");
        for (const auto& message : response.value("messages", Json::array())) {
          if (message.value("type", "") != "media_capabilities") continue;
          const auto payload = message.value("payload", Json::object());
          std::vector<std::string> codecs = payload.value("codecs", std::vector<std::string>{});
          const auto supports = [&](VideoCodec codec) {
            const auto expected = to_string(codec);
            return std::any_of(codecs.begin(), codecs.end(), [&](const auto& value) {
              std::string normalized(value);
              std::transform(normalized.begin(), normalized.end(), normalized.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
              });
              return normalized == expected || (codec == VideoCodec::H265 && normalized == "hevc") ||
                     (codec == VideoCodec::H264 && normalized == "avc");
            });
          };
          std::vector<VideoCodec> result;
          if (supports(preferred)) result.push_back(preferred);
          if (fallback != preferred && supports(fallback)) result.push_back(fallback);
          if (!result.empty()) return result;
          throw std::runtime_error("driver does not advertise H.264 or H.265 WebRTC decoding");
        }
      } catch (const std::exception& error) {
        if (signaling.now_ms() >= deadline) throw;
        last_negotiation_warning = error.what();
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } while (signaling.now_ms() < deadline);
    return {fallback};
  }

[[nodiscard]] std::string VehicleMediaRuntime::Impl::build_pipeline(const VideoEncoder* encoder) {
    std::ostringstream pipeline_text;
    pipeline_text << "webrtcbin name=webrtc bundle-policy=max-bundle latency=0 ice-transport-policy="
                  << config.cloud.ice_transport_policy << ' ';
    if (!lanes.empty() && encoder == nullptr) throw std::logic_error("video lanes require encoder");
    // The first offer precedes camera frames. Advertise the same SSRC that the
    // payloader will send, or GStreamer 1.20 invents an unrelated SDP identity.
    const auto ssrc_base = static_cast<guint>(g_random_int_range(1, G_MAXINT - 128));
    int payload_type = 96;
    for (const auto& lane : lanes) {
      const auto id = pipeline_identifier(lane->camera.id);
      const auto parser = encoder->codec() == VideoCodec::H265 ? "h265parse" : "h264parse";
      const auto payloader = encoder->codec() == VideoCodec::H265 ? "rtph265pay" : "rtph264pay";
      const auto encoding_name = encoder->codec() == VideoCodec::H265 ? "H265" : "H264";
      const auto elementary_caps = encoder->codec() == VideoCodec::H265 ? "video/x-h265" : "video/x-h264";
      const auto fps = std::max(1, lane->profile.fps);
      const auto keyframe_interval = lane->camera.critical_for_control
          ? realtime_keyframe_interval_frames(fps, config.runtime.critical_camera_stale_brake_ms)
          : fps;
      VideoEncoderSettings settings{lane->profile.bitrate_kbps, keyframe_interval};
      pipeline_text
          << build_camera_input_pipeline("source_" + id, lane->input, lane->profile)
          << "! " << encoder->pipeline_stage(settings, "encoder_" + id) << ' '
          << "! " << parser << " config-interval=-1 "
          << "! " << elementary_caps << ",stream-format=byte-stream,alignment=au "
          << "! " << build_encoded_frame_queue("send_queue_" + id, 2)
          << "! " << payloader << " name=pay_" << id << " config-interval=-1 pt=" << payload_type
          << " ssrc=" << ssrc_base + payload_type << ' '
          << "! application/x-rtp,media=video,encoding-name=" << encoding_name << ",payload=" << payload_type
          << ",ssrc=(uint)" << ssrc_base + payload_type
          << (encoder->codec() == VideoCodec::H265
                  ? ",profile-id=(string)1,tier-flag=(string)0,tx-mode=(string)SRST"
                  : ",packetization-mode=(string)1")
          << " ! webrtc. ";
      ++payload_type;
    }
    return pipeline_text.str();
  }

void VehicleMediaRuntime::Impl::on_selected_ice_pair(NiceAgent* agent, guint stream, guint component,
    NiceCandidate* local, NiceCandidate* remote, gpointer data) {
    if (!local || !remote) return;
    const auto state = *static_cast<std::shared_ptr<MediaSignalState>*>(data);
    std::lock_guard lock(state->mutex);
    auto* self = state->owner;
    if (!self || !state->peer || self->ice_agent != agent) return;
    const auto describe = [](NiceCandidate* value) {
      char address[NICE_ADDRESS_STRING_LEN]{};
      nice_address_to_string(&value->addr, address);
      auto result = detail::ice_address_summary(address);
      result["candidate_type"] = value->type == NICE_CANDIDATE_TYPE_HOST ? "host" :
          value->type == NICE_CANDIDATE_TYPE_SERVER_REFLEXIVE ? "srflx" :
          value->type == NICE_CANDIDATE_TYPE_PEER_REFLEXIVE ? "prflx" : "relay";
      result["protocol"] = value->transport == NICE_CANDIDATE_TRANSPORT_UDP ? "udp" : "tcp";
      return result;
    };
    if (!state->selected_pair.empty()) ++state->selected_pair_changes;
    state->selected_pair = {{"local", describe(local)}, {"remote", describe(remote)},
        {"stream", stream}, {"component", component}, {"source", "libnice-new-selected-pair-full"},
        {"selected_at_monotonic_ms", steady_now_ms()}};
    self->emit_diagnostic("vehicle_ice_selected_pair", "ice_pair_selected", "ice_connectivity", "",
        "Inspect candidate generation separately from selected path; this event is not a latency measurement.", true,
        {{"media_negotiation_id", state->negotiation_id}, {"pair", state->selected_pair}, {"changes", state->selected_pair_changes}});
  }

// Diagnostic only: the selected pair is never required to stream media.
// Upstream documents the libnice "agent" property as unsafe to rely on, so
// its absence must not fail the pipeline.
bool VehicleMediaRuntime::Impl::observe_ice_agent() {
    GObject* ice = nullptr;
    g_object_get(webrtc, "ice-agent", &ice, nullptr);
    if (ice) {
      if (g_object_class_find_property(G_OBJECT_GET_CLASS(ice), "agent")) g_object_get(ice, "agent", &ice_agent, nullptr);
      g_object_unref(ice);
    }
    if (!ice_agent) {
      std::string negotiation;
      { std::lock_guard lock(media_signal_state->mutex); negotiation = media_signal_state->negotiation_id; }
      emit_diagnostic("vehicle_ice_selected_pair_unavailable", "ice_selected_pair_unavailable", "ice_connectivity", "",
          "Media continues; selected-pair diagnostics are unavailable on this GStreamer build.", true,
          {{"media_negotiation_id", negotiation}});
      return false;
    }
    auto* state = new std::shared_ptr<MediaSignalState>(media_signal_state);
    g_signal_connect_data(ice_agent, "new-selected-pair-full", G_CALLBACK(on_selected_ice_pair), state,
        +[](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<MediaSignalState>*>(data); }, static_cast<GConnectFlags>(0));
    return true;
  }

void VehicleMediaRuntime::Impl::configure_ice_servers() {
    const auto applied = detail::configure_webrtc_ice_servers(webrtc,
        ice_configuration.value("ice_servers", Json::array()), ice_route_policy->mode() != "direct");
    emit_diagnostic("vehicle_ice_configuration", "ice_configuration_applied", "ice_configuration", "",
        "ICE servers originate from authenticated signaling, not vehicle YAML ice keys.", true,
        {{"source", "authenticated_signaling"}, {"route_mode", ice_route_policy->mode()},
         {"stun_applied", applied.at("stun_applied")}, {"turn_available", detail::ice_has_turn(ice_configuration)}, {"turn_applied", applied.at("turn_applied")},
         {"address_families", {"ipv4", "ipv6"}}, {"direct_timeout_ms", config.cloud.ice_direct_timeout_ms}});
  }

void VehicleMediaRuntime::Impl::prepare_lanes() {
    lanes.clear();
    for (const auto& camera : config.enabled_cameras()) {
      auto lane = std::make_unique<Lane>();
      lane->owner = this;
      lane->camera = camera;
      lane->profile = config.realtime_profile(camera.realtime_profile);
      lane->input = camera_input_spec(camera, lane->profile);
      lanes.push_back(std::move(lane));
    }
  }

[[nodiscard]] std::unique_ptr<CameraFrameSource> VehicleMediaRuntime::Impl::create_camera_source(const Lane& lane) const {
    MediaProfile capture = lane.profile;
    capture.codec = lane.input.codec;
    capture.width = lane.input.width;
    capture.height = lane.input.height;
    capture.fps = lane.input.fps;
    capture.encoder = "native";
    return std::make_unique<CameraFrameSource>(lane.camera, std::move(capture), frame_timeout_ms);
  }

[[nodiscard]] bool VehicleMediaRuntime::Impl::wait_for_camera_reopen(int backoff_ms) const {
    auto remaining = std::chrono::milliseconds(backoff_ms);
    while (!stop_requested && remaining > std::chrono::milliseconds::zero()) {
      const auto slice = std::min(remaining, std::chrono::milliseconds(50));
      std::this_thread::sleep_for(slice);
      remaining -= slice;
    }
    return !stop_requested;
  }

bool VehicleMediaRuntime::Impl::start_pipeline(const EncoderCandidate& candidate, int capture_interval_ms) {
    active_candidate = candidate;
    {
      std::lock_guard lock(error_mutex);
      pipeline_error.clear();
      pipeline_issue_code.clear();
      pipeline_error_stage.clear();
      pipeline_operator_action.clear();
      pipeline_error_retryable = false;
    }
    stop_requested = false;
    // Cancellation is terminal for this runtime, including an encoder retry.
    if (service_stop_token.stop_requested()) { stop_requested = true; return false; }
    local_ice_candidate_count = 0;
    remote_ice_candidate_count = 0;
    answer_received_at_ms.reset();
    control_not_open_warning_fired = false;
    control_link_opened_this_attempt = false;
    prepare_lanes();
    auto encoder_choice = config.runtime.mock_control_diagnostic ? nullptr : create_video_encoder(candidate);
    if (encoder_choice && encoder_choice->factory_name().empty()) {
      set_pipeline_error(
          (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.backend)) + " " + (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.codec)) + " encoder factory is unavailable",
          "encoder_factory_unavailable",
          "encoder_selection",
          "Install/enable the requested encoder or configure a working fallback backend.",
          false);
      return false;
    }
    GError* parse_error = nullptr;
    const auto description = build_pipeline(encoder_choice.get());
    pipeline = parse_initialized_gstreamer_pipeline(description.c_str(), &parse_error);
    if (parse_error != nullptr || pipeline == nullptr) {
      const std::string message = parse_error != nullptr ? parse_error->message : "unknown pipeline parse error";
      if (parse_error != nullptr) g_error_free(parse_error);
      if (pipeline != nullptr) {
        gst_object_unref(pipeline);
        pipeline = nullptr;
      }
      set_pipeline_error(
          "cannot build GStreamer WebRTC pipeline: " + message,
          "gstreamer_pipeline_build_failed",
          "pipeline_build",
          "Check installed GStreamer plugins and the selected encoder/codec.",
          false);
      return false;
    }
    // With no RTP lanes parse_launch returns the single webrtcbin itself.
    // Wrap it in a pipeline so the bus, state and lifetime match normal mode.
    if (config.runtime.mock_control_diagnostic) {
      auto* transport = pipeline;
      pipeline = gst_pipeline_new(nullptr);
      gst_bin_add(GST_BIN(pipeline), transport);
    }
    mock_ice_marker_counters->clear();
    if (isolated_mock_trace()) {
      detail::install_ice_output_marker_probe(pipeline, mock_ice_marker_counters);
    }
    webrtc = gst_bin_get_by_name(GST_BIN(pipeline), "webrtc");
    if (webrtc == nullptr) {
      set_pipeline_error(
          "WebRTC pipeline does not contain webrtcbin",
          "gstreamer_webrtcbin_missing",
          "pipeline_build",
          "Install the GStreamer WebRTC plugin and verify the packaged plugin path.",
          false);
      stop_pipeline();
      return false;
    }
    media_signal_state->begin_attempt(this, webrtc, signaling.session_id());
    media_signal_state->ice_route_mode = ice_route_policy->mode();
    ice_route_policy->begin_attempt();
    const auto connect_media_signal = [&](const char* name, GCallback callback) {
      auto* state = new std::shared_ptr<MediaSignalState>(media_signal_state);
      g_signal_connect_data(webrtc, name, callback, state,
          +[](gpointer data, GClosure*) { delete static_cast<std::shared_ptr<MediaSignalState>*>(data); },
          static_cast<GConnectFlags>(0));
    };
    connect_media_signal("on-negotiation-needed", G_CALLBACK(on_negotiation_needed));
    connect_media_signal("on-ice-candidate", G_CALLBACK(on_ice_candidate));
    try {
      configure_ice_servers();
      observe_ice_agent();
    } catch (const std::exception& error) {
      set_pipeline_error(
          "ICE server configuration failed: " + std::string(error.what()),
          "webrtc_ice_server_config_failed",
          "ice_configuration",
          "Check STUN/TURN URLs, TURN credentials, and the selected ICE transport policy.",
          false);
      stop_pipeline();
      throw;
    }

    // Supported GStreamer versions keep webrtcbin closed while it is in NULL.
    // Creating a DataChannel in that state returns nullptr, so transition the complete
    // pipeline to READY before asking webrtcbin to create the control channel.
    const auto ready_state = gst_element_set_state(pipeline, GST_STATE_READY);
    if (ready_state == GST_STATE_CHANGE_FAILURE) {
      set_pipeline_error(
          "GStreamer WebRTC pipeline failed to enter READY state",
          "gstreamer_ready_state_failed",
          "pipeline_ready",
          "Inspect GStreamer plugin, device, and encoder initialization errors.",
          true);
      stop_pipeline();
      return false;
    }
    configure_control_data_channel();
    // Setting the last codec preference can immediately trigger negotiation.
    // The first immutable offer must already include the control DataChannel.
    if (detail::configure_webrtc_video_transceivers(webrtc) != lanes.size()) {
      throw std::runtime_error("WebRTC video transceiver count differs from configured camera lanes");
    }

    for (const auto& lane : lanes) {
      const auto id = pipeline_identifier(lane->camera.id);
      lane->appsrc = gst_bin_get_by_name(GST_BIN(pipeline), ("source_" + id).c_str());
      lane->encoder = gst_bin_get_by_name(GST_BIN(pipeline), ("encoder_" + id).c_str());
      lane->send_queue = gst_bin_get_by_name(GST_BIN(pipeline), ("send_queue_" + id).c_str());
      auto* payloader = gst_bin_get_by_name(GST_BIN(pipeline), ("pay_" + id).c_str());
      auto* rtp_src_pad = payloader == nullptr ? nullptr : gst_element_get_static_pad(payloader, "src");
      if (payloader != nullptr) gst_object_unref(payloader);
      if (lane->appsrc == nullptr || lane->encoder == nullptr || lane->send_queue == nullptr ||
          rtp_src_pad == nullptr) {
        if (rtp_src_pad != nullptr) gst_object_unref(rtp_src_pad);
        set_pipeline_error(
            "media pipeline lane is incomplete: " + lane->camera.id,
            "gstreamer_camera_lane_incomplete",
            "pipeline_link",
            "Check the camera element names and appsrc/encoder/queue/RTP payloader elements.",
            false,
            {{"camera_id", lane->camera.id}, {"device", lane->camera.device}});
        stop_pipeline();
        return false;
      }
      isolate_bundled_rtp_lane_eos(rtp_src_pad, stop_requested);
      lane->mock_rtp_output_events.store(0, std::memory_order_relaxed);
      lane->mock_last_rtp_output_steady_ms.store(0, std::memory_order_relaxed);
      lane->mock_rtp_output_max_gap_ms.store(0, std::memory_order_relaxed);
      if (isolated_mock_trace()) {
        gst_pad_add_probe(rtp_src_pad, static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST),
            +[](GstPad*, GstPadProbeInfo*, gpointer data) -> GstPadProbeReturn {
              auto* current = static_cast<Lane*>(data);
              current->mock_rtp_output_events.fetch_add(1, std::memory_order_relaxed);
              const auto now = steady_now_ms();
              const auto previous = current->mock_last_rtp_output_steady_ms.exchange(now, std::memory_order_relaxed);
              if (previous > 0 && now >= previous) {
                const auto gap = now - previous;
                auto maximum = current->mock_rtp_output_max_gap_ms.load(std::memory_order_relaxed);
                while (gap > maximum && !current->mock_rtp_output_max_gap_ms.compare_exchange_weak(
                           maximum, gap, std::memory_order_relaxed)) {}
              }
              return GST_PAD_PROBE_OK;
            }, lane.get(), nullptr);
      }
      gst_object_unref(rtp_src_pad);
      g_signal_connect(lane->send_queue, "overrun", G_CALLBACK(+[](GstElement*, gpointer data) {
        ++static_cast<Lane*>(data)->encoded_queue_backpressure;
      }), lane.get());
      lane->send_freshness = std::make_unique<detail::EncodedSendFreshness>(
          static_cast<std::uint64_t>(config.runtime.critical_camera_stale_brake_ms));
      auto* send_src = gst_element_get_static_pad(lane->send_queue, "src");
      detail::attach_encoded_send_freshness(send_src, *lane->send_freshness);
      gst_object_unref(send_src);
      auto* encoder_sink = gst_element_get_static_pad(lane->encoder, "sink");
      if (encoder_sink != nullptr) {
        gst_pad_add_probe(encoder_sink, GST_PAD_PROBE_TYPE_BUFFER,
            +[](GstPad*, GstPadProbeInfo*, gpointer data) -> GstPadProbeReturn {
              ++static_cast<Lane*>(data)->raw_to_encoder;
              return GST_PAD_PROBE_OK;
            }, lane.get(), nullptr);
        gst_object_unref(encoder_sink);
      }
      GstPad* encoder_src = gst_element_get_static_pad(lane->encoder, "src");
      if (encoder_src != nullptr) {
        gst_pad_add_probe(encoder_src, static_cast<GstPadProbeType>(
            GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM), count_encoded, lane.get(), nullptr);
        gst_object_unref(encoder_src);
      }
      auto* factory = gst_element_get_factory(lane->encoder);
      auto* gstreamer_version = gst_version_string();
      emit_diagnostic("vehicle_media_lane_configured", "media_lane_diagnostics_ready", "pipeline_config",
          "", "Use the capture, encoder and receiver counters to locate the first stalled stage.", true,
          {{"camera_id", lane->camera.id}, {"gstreamer_version", gstreamer_version},
           {"encoder_factory", factory == nullptr ? "" : GST_OBJECT_NAME(factory)},
           {"diagnostics_schema_version", 2}});
      g_free(gstreamer_version);
    }

    const auto state = gst_element_set_state(pipeline, GST_STATE_PLAYING);
    if (state == GST_STATE_CHANGE_FAILURE) {
      set_pipeline_error(
          "GStreamer WebRTC pipeline failed to enter PLAYING state",
          "gstreamer_playing_state_failed",
          "pipeline_playing",
          "Inspect the GStreamer bus, camera availability, and encoder initialization.",
          true);
      stop_pipeline();
      return false;
    }
    // GStreamer 1.20 does not necessarily re-emit negotiation-needed when
    // codec preferences are set after READY. All fixed tracks and the control
    // channel now exist; the callback's epoch guard keeps this request unique.
    on_negotiation_needed(webrtc, &media_signal_state);
    started_ms = signaling.now_ms();
    for (const auto& lane : lanes) {
      lane->pipeline_started_ms = started_ms;
      lane->pipeline_started_steady_ms = steady_now_ms();
      lane->send_freshness->origin_steady_ms = lane->pipeline_started_steady_ms;
      lane->thread = std::thread([this, lane = lane.get(), capture_interval_ms] {
        std::uint64_t sequence = 0;
        bool recovery_pending = false;
        auto next_capture_sample_ms = std::int64_t{0};
        std::int64_t previous_capture_sample_ms = 0;
        std::uint64_t previous_capture_sample_frames = 0;
        const bool pace_test_source =
            classify_camera_source(lane->camera) == CameraSourceKind::TestSource &&
            capture_interval_ms == 0;
        const auto test_source_interval =
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::seconds(1)) /
            static_cast<std::int64_t>(std::max(1, lane->profile.fps));
        auto next_test_source_frame = std::chrono::steady_clock::now();
        while (!stop_requested && !lane->disabled.load()) {
          try {
            if (!lane->source) lane->source = create_camera_source(*lane);
            if (pace_test_source) {
              const auto current = std::chrono::steady_clock::now();
              if (current < next_test_source_frame) {
                std::this_thread::sleep_until(next_test_source_frame);
              } else if (current - next_test_source_frame > test_source_interval) {
                next_test_source_frame = current;
              }
            }
            auto frame = lane->source->next(++sequence);
            if (stop_requested) break;
            if (lane->input.codec == "uyvy" &&
                (frame.codec != lane->input.codec || frame.width != lane->input.width ||
                 frame.height != lane->input.height)) {
              throw std::runtime_error(
                  "camera frame does not match configured input caps: " + lane->camera.id);
            }
            lane->source_sequence_valid = frame.source_sequence_valid;
            lane->source_sequence = frame.source_sequence;
            lane->source_sequence_gap = frame.source_sequence_gap;
            lane->source_timeperframe_numerator = frame.source_timeperframe_numerator;
            lane->source_timeperframe_denominator = frame.source_timeperframe_denominator;
            if (frame.source_sequence_valid && frame.source_sequence_gap > 0) {
              lane->dropped.fetch_add(frame.source_sequence_gap);
              emit_diagnostic(
                  "vehicle_camera_sequence_gap",
                  "camera_v4l2_sequence_gap",
                  "v4l2_capture",
                  "V4L2 capture sequence skipped one or more buffers.",
                  "Inspect the reported sequence/gap, PCIe link health, camera link status, and the CCG2 driver log.",
                  true,
                  {{"camera_id", lane->camera.id},
                   {"device", lane->camera.device},
                   {"source_sequence", frame.source_sequence},
                   {"source_sequence_gap", frame.source_sequence_gap}});
            }
            frame.captured_at_ms = signaling.from_steady_time(frame.captured_steady_at);
            ++lane->captured;
            const auto captured_steady_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                frame.captured_steady_at.time_since_epoch()).count();
            const auto previous_capture_ms = lane->last_capture_steady_ms.exchange(captured_steady_ms);
            const auto capture_gap_ms = previous_capture_ms == 0 ? 0 : captured_steady_ms - previous_capture_ms;
            auto observed_gap = lane->capture_interval_max_ms.load();
            while (capture_gap_ms > observed_gap && !lane->capture_interval_max_ms.compare_exchange_weak(
                observed_gap, capture_gap_ms)) {}
            lane->last_capture_ms = frame.captured_at_ms;
            if (captured_steady_ms >= next_capture_sample_ms) {
              next_capture_sample_ms = captured_steady_ms + 5000;
              const auto sampled_frames = lane->captured.load();
              const auto sample_duration_ms = previous_capture_sample_ms > 0 ? captured_steady_ms - previous_capture_sample_ms : 0;
              const Json observed_fps = sample_duration_ms > 0
                  ? Json((sampled_frames - previous_capture_sample_frames) * 1000.0 / sample_duration_ms) : Json(nullptr);
              previous_capture_sample_ms = captured_steady_ms;
              previous_capture_sample_frames = sampled_frames;
              emit_diagnostic("vehicle_camera_capture_sample", "camera_capture_sample", "camera_capture",
                  "", "Compare observed delivery FPS with the capture request. Nominal settings do not verify sensor cadence; report device limitations and validate the raw drop-only fallback when delivery is faster.", true,
                  {{"camera_id", lane->camera.id}, {"device", lane->camera.device},
                   {"captured_frames", lane->captured.load()},
                   {"raw_to_encoder_frames", lane->raw_to_encoder.load()}, {"encoded_frames", lane->encoded.load()},
                   {"fresh_send_frames", lane->send_freshness->fresh_frames.load()},
                   {"requested_capture_fps", lane->input.fps}, {"target_encode_fps", lane->profile.fps},
                   {"capture_fps_observed", observed_fps}, {"capture_fps_sample_duration_ms", sample_duration_ms},
                   {"capture_interval_ms", capture_gap_ms}, {"capture_interval_max_ms", lane->capture_interval_max_ms.load()},
                   {"payload_bytes", frame.payload.size()}, {"source_sequence", frame.source_sequence},
                   {"capture_diagnostics", lane->source->capture_diagnostics()}});
            }
            const bool recovered_this_frame = recovery_pending;
            if (recovered_this_frame) {
              recovery_pending = false;
              {
                std::lock_guard lock(lane->error_mutex);
                lane->error.clear();
                lane->camera_faulted = false;
              }
              emit_diagnostic(
                  "vehicle_camera_recovered",
                  "camera_lane_recovered",
                  "camera_reopen",
                  "",
                  lane->camera.critical_for_control
                      ? "Video capture resumed; keep braking until encoded output and the driver view are fresh."
                      : "No action is required; this optional camera lane resumed without changing vehicle control authority.",
                  true,
                  {{"camera_id", lane->camera.id},
                   {"device", lane->camera.device},
                   {"critical_for_control", lane->camera.critical_for_control},
                   {"reopen_count", lane->reopen_count.load()},
                   {"sequence", sequence}});
            }
            if (!lane->first_frame_reported.exchange(true)) {
              emit_diagnostic(
                  "vehicle_camera_first_frame",
                  "camera_first_frame_received",
                  "camera_capture",
                  "",
                  "No action is required; camera capture is producing frames.",
                  true,
                  {{"camera_id", lane->camera.id},
                   {"device", lane->camera.device},
                   {"source_kind", camera_source_kind_name(classify_camera_source(lane->camera))},
                   {"frame_codec", frame.codec},
                   {"frame_width", frame.width},
                   {"frame_height", frame.height},
                   {"frame_fps", frame.fps},
                   {"payload_bytes", frame.payload.size()},
                   {"source_bytes_per_line", frame.source_bytes_per_line},
                   {"source_size_image", frame.source_size_image},
                   {"source_bytes_used", frame.source_bytes_used},
                   {"source_sequence_valid", frame.source_sequence_valid},
                   {"source_sequence", frame.source_sequence},
                   {"source_sequence_gap", frame.source_sequence_gap},
                   {"source_timeperframe_numerator", frame.source_timeperframe_numerator},
                   {"source_timeperframe_denominator", frame.source_timeperframe_denominator},
                   {"sequence", sequence}});
            }
            const auto elapsed_ms = captured_steady_ms - lane->pipeline_started_steady_ms;
            if (elapsed_ms < 0) {
              // A driver buffer can predate pipeline admission. Discard this
              // independent raw/JPEG frame instead of relabelling it as new.
              ++lane->dropped;
              continue;
            }
            GstBuffer* buffer = gst_buffer_new_allocate(nullptr, frame.payload.size(), nullptr);
            if (buffer == nullptr) throw std::runtime_error("cannot allocate GStreamer camera buffer");
            gst_buffer_fill(buffer, 0, frame.payload.data(), frame.payload.size());
            GST_BUFFER_PTS(buffer) = static_cast<GstClockTime>(elapsed_ms) * GST_MSECOND;
            GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
            GST_BUFFER_DURATION(buffer) = GST_SECOND / static_cast<GstClockTime>(std::max(1, lane->input.fps));
            if (recovered_this_frame) {
              GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
            }
            const auto flow = gst_app_src_push_buffer(GST_APP_SRC(lane->appsrc), buffer);
            if (flow != GST_FLOW_OK) {
              ++lane->dropped;
              if (flow != GST_FLOW_FLUSHING && flow != GST_FLOW_EOS) {
                throw std::runtime_error("GStreamer appsrc rejected camera frame: " + std::to_string(flow));
              }
              break;
            }
            ++lane->pushed;
            if (pace_test_source) {
              next_test_source_frame += test_source_interval;
            } else if (capture_interval_ms > 0) {
              std::this_thread::sleep_for(std::chrono::milliseconds(capture_interval_ms));
            }
          } catch (const std::exception& error) {
            if (stop_requested) break;
            const std::string failure = error.what();
            const auto issue = classify_camera_issue(failure);
            const bool gstreamer_failure =
                failure.starts_with("cannot allocate GStreamer camera buffer");
            if (gstreamer_failure) {
              set_pipeline_error(
                  "camera lane " + lane->camera.id + ": " + failure,
                  std::string(issue.code),
                  std::string(issue.stage),
                  std::string(issue.action),
                  issue.retryable,
                  {{"camera_id", lane->camera.id},
                   {"device", lane->camera.device},
                   {"failure_scope", "gstreamer_pipeline"}});
              break;
            }
            const auto failure_count = ++lane->failure_count;
            const auto decision = camera_failure_decision(lane->camera, failure_count, issue.retryable);
            // For a critical lane, withdraw motion and brake before any
            // potentially blocking diagnostic output or device/process cleanup.
            if (decision.inhibit_control) {
              pause_control_for_critical_camera(*lane);
            }
            {
              std::lock_guard lock(lane->error_mutex);
              lane->error = failure;
            }
            emit_camera_failure(*lane, failure, failure_count, decision);
            lane->source.reset();

            if (decision.lane_action == CameraFailureAction::DisableLane) {
              lane->disabled = true;
              if (lane->appsrc != nullptr) {
                static_cast<void>(gst_app_src_end_of_stream(GST_APP_SRC(lane->appsrc)));
              }
              emit_diagnostic(
                  "vehicle_camera_lane_disabled",
                  "camera_reopen_exhausted",
                  "camera_reopen",
                  failure,
                  lane->camera.critical_for_control
                      ? "Keep braking while repairing the critical camera; this disabled lane cannot recover in the current runtime and will reach the safety-stop deadline."
                      : "Repair the optional camera before the next session; the other camera lanes and current control authority remain active.",
                  false,
                  {{"camera_id", lane->camera.id},
                   {"device", lane->camera.device},
                   {"critical_for_control", lane->camera.critical_for_control},
                   {"failure_count", failure_count},
                   {"reopen_count", lane->reopen_count.load()},
                   {"safety_action", lane->camera.critical_for_control
                                          ? "braking_wait_disable_failed_camera_lane_video_continues"
                                          : "disable_noncritical_camera_lane_only"}});
              break;
            }

            const auto reopen_count = ++lane->reopen_count;
            recovery_pending = true;
            emit_diagnostic(
                "vehicle_camera_reopen_scheduled",
                "camera_lane_reopen_scheduled",
                "camera_reopen",
                failure,
                lane->camera.critical_for_control
                    ? "The vehicle is braking while this camera reopens; timely video recovery retains the session and requires fresh motion input."
                    : "The runtime will reopen only this noncritical camera source after the bounded backoff.",
                true,
                {{"camera_id", lane->camera.id},
                 {"device", lane->camera.device},
                 {"critical_for_control", lane->camera.critical_for_control},
                 {"reopen_count", reopen_count},
                 {"reopen_attempts", lane->camera.reopen_attempts},
                 {"retry_after_ms", lane->camera.reopen_backoff_ms},
                 {"safety_action", lane->camera.critical_for_control
                                        ? "braking_wait_reopen_camera_lane_video_continues"
                                        : "reopen_noncritical_camera_lane_only"}});
            if (!wait_for_camera_reopen(lane->camera.reopen_backoff_ms)) break;
            next_test_source_frame = std::chrono::steady_clock::now();
          }
        }
      });
    }
    try {
      start_native_control_transport();
    } catch (const std::exception& error) {
      set_pipeline_error(
          "cannot start native control transport: " + std::string(error.what()),
          "native_control_transport_start_failed",
          "native_control_signaling",
          "Keep the vehicle stopped and inspect native thread/runtime resource availability.",
          true,
          {{"transport", "native_signaling_websocket"},
           {"watchdog_interval_ms", kNativeControlWatchdogInterval.count()},
           {"websocket_connect_timeout_ms",
            kNativeControlWebSocketConnectTimeout.count()}});
      return false;
    }
    return true;
  }

// The caller owns control_mutex. Used by both cancellation and teardown so
// slow media/signaling cleanup cannot keep an adapter accepting commands.
void VehicleMediaRuntime::Impl::close_control_service_locked() {
    invalidate_native_control_trusted_gear_locked();
    if (control_service_started && control_service) {
      try { control_service->close(); }
      catch (const std::exception& error) {
        emit_diagnostic("vehicle_vcu_safe_stop_failed", "vcu_safe_stop_or_close_failed", "vcu_adapter_close",
            error.what(), "Keep the vehicle isolated and inspect the VCU JSONL log/CAN interface before restart.",
            true, {{"safety_action", "local_full_stop_requested"}});
      }
    }
    control_service_started = false;
    control_service.reset();
  }

void VehicleMediaRuntime::Impl::stop_pipeline() {
    stop_requested = true;
    wake_native_control_feedback();
    {
      std::lock_guard lock(media_signal_state->mutex);
      media_signal_state->owner = nullptr; media_signal_state->peer = nullptr;
      media_signal_state->compatibility_issue.clear();
      media_signal_state->negotiation_id.clear(); media_signal_state->remote_ufrags.clear();
      media_signal_state->local_description_ready = false;
      media_signal_state->offer_queued = false;
      media_signal_state->answer_apply_pending = false;
      media_signal_state->answer_applied = false;
      media_signal_state->local_ufrags.clear();
      media_signal_state->pending_local_candidates.clear();
      media_signal_state->pending_remote_candidates.clear(); media_signal_state->pending.clear();
    }
    GstWebRTCDataChannel* channel_to_close = nullptr;
    {
      std::lock_guard lock(control_mutex);
      channel_to_close = std::exchange(control_channel, nullptr);
      control_link_open = false;
      close_control_service_locked();
    }
    // The independent watchdog and WSS receiver can be waiting for
    // control_mutex, but neither can produce adapter output after the guarded
    // close/reset above. Join only after that fail-safe boundary has completed.
    stop_native_control_transport_threads();
    if (channel_to_close != nullptr) {
      g_signal_handlers_disconnect_by_data(channel_to_close, this);
      gst_webrtc_data_channel_close(channel_to_close);
      g_object_unref(channel_to_close);
    }
    // Let capture threads observe stop_requested and finish before EOS.  A
    // source may return its last frame while teardown is in progress; joining
    // first prevents a push-after-EOS race on appsrc.
    for (const auto& lane : lanes) {
      if (lane->thread.joinable()) lane->thread.join();
      lane->source.reset();
    }
    if (pipeline != nullptr) {
      for (const auto& lane : lanes) {
        if (lane->appsrc != nullptr) gst_app_src_end_of_stream(GST_APP_SRC(lane->appsrc));
      }
      if (GstBus* bus = gst_element_get_bus(pipeline)) {
        if (GstMessage* message = gst_bus_timed_pop_filtered(
                bus, 200 * GST_MSECOND, static_cast<GstMessageType>(GST_MESSAGE_EOS | GST_MESSAGE_ERROR))) {
          gst_message_unref(message);
        }
        gst_object_unref(bus);
      }
      gst_element_set_state(pipeline, GST_STATE_NULL);
    }
    for (const auto& lane : lanes) {
      if (lane->appsrc != nullptr) {
        gst_object_unref(lane->appsrc);
        lane->appsrc = nullptr;
      }
      if (lane->encoder != nullptr) {
        gst_object_unref(lane->encoder);
        lane->encoder = nullptr;
      }
      if (lane->send_queue != nullptr) {
        gst_object_unref(lane->send_queue);
        lane->send_queue = nullptr;
      }
    }
    if (ice_agent != nullptr) { g_object_unref(ice_agent); ice_agent = nullptr; }
    if (webrtc != nullptr) {
      gst_object_unref(webrtc);
      webrtc = nullptr;
    }
    if (pipeline != nullptr) {
      gst_object_unref(pipeline);
      pipeline = nullptr;
    }
  }

void VehicleMediaRuntime::Impl::process_control_management(const Json& message, const Json& payload) {
        const auto sent = payload.value("sent_at_utc_ms", std::int64_t{0});
        const auto now = signaling.now_ms();
        const auto seq = message.value("seq", std::uint64_t{0});
        bool allowed = false;
        { std::lock_guard control_lock(control_mutex);
          allowed = (control_transport_fence.negotiated() || direct_authority.valid(steady_now_ms())) && native_control_websocket_connected.load() &&
              native_control_transport_cloud_capable.load() && signaling.control_lease_expiry() > now &&
              payload.value("protocol", "") == detail::kControlTransportCapability &&
              payload.value("session_id", "") == signaling.session_id() && payload.value("vehicle_id", "") == config.vehicle_id &&
              payload.value("driver_id", "") == signaling.driver_id() && payload.value("control_token", "") == signaling.control_token() &&
              sent >= now - config.control.max_command_gap_ms && sent <= now + config.control.max_command_gap_ms &&
              seq > last_control_management_seq;
          if (allowed) last_control_management_seq = seq;
        }
        if (allowed) handle_control_message(nullptr, payload.at("message").dump(), ControlMessageTransport::NativeSignaling, nullptr);
  }

void VehicleMediaRuntime::Impl::flush_outgoing_signals() {
    std::deque<std::pair<std::string, Json>> values;
    {
      std::lock_guard lock(media_signal_state->mutex);
      values.swap(media_signal_state->pending);
    }
    for (const auto& [type, payload] : values) {
      if (type == "webrtc_offer" || type == "ice_candidate") {
        std::lock_guard lock(media_signal_state->mutex);
        if (media_signal_state->peer == nullptr ||
            payload.value("media_negotiation_id", "") != media_signal_state->negotiation_id) continue;
      }
      signaling.send(type, payload);
    }
  }

void VehicleMediaRuntime::Impl::apply_remote_ice(const Json& payload) {
    const auto candidate = payload.value("candidate", "");
    if (candidate.empty()) return;
    if (candidate.size() > 8192) throw std::runtime_error("WebRTC ICE candidate exceeds limit");
    GstElement* source = nullptr;
    std::string negotiation;
    {
      std::lock_guard lock(media_signal_state->mutex);
      auto& state = *media_signal_state;
      if (state.ice_route_mode == "direct" && detail::ice_candidate_summary(candidate)["candidate_type"] == "relay") return;
      if (state.peer == nullptr || state.negotiation_id.empty()) return;
      const auto id = payload.value("media_negotiation_id", "");
      if (!id.empty() && id != state.negotiation_id) return;
      const auto ufrag = candidate_ufrag(payload);
      if (state.remote_ufrags.empty()) {
        // Even tagged trickle candidates wait for the corresponding answer.
        // This keeps pre-answer candidates within the application scope fence.
        if (id.empty() && ufrag.empty() && (state.attempt_count != 1 || state.offer_count != 1)) return;
        if (state.pending_remote_candidates.size() >= 128) throw std::runtime_error("WebRTC ICE candidate buffer exceeds limit");
        state.pending_remote_candidates.push_back(payload); return;
      }
      if (!ufrag.empty()) {
        if (std::find(state.remote_ufrags.begin(), state.remote_ufrags.end(), ufrag) == state.remote_ufrags.end()) return;
      } else if (id.empty() && (state.attempt_count != 1 || state.offer_count != 1)) return;
      source = GST_ELEMENT(gst_object_ref(state.peer));
      negotiation = state.negotiation_id;
    }
    MediaPeerReference reference{source};
    const auto index = payload.value("sdpMLineIndex", 0U);
    g_signal_emit_by_name(source, "add-ice-candidate", index, candidate.c_str());
    std::lock_guard lock(media_signal_state->mutex);
    if (media_signal_state->peer != source || media_signal_state->negotiation_id != negotiation) return;
    const auto count = ++remote_ice_candidate_count;
    auto summary = detail::ice_candidate_summary(candidate);
    summary.update({{"candidate_count", count}, {"sdp_mline_index", index}, {"media_negotiation_id", negotiation}});
    if (count <= 64) emit_diagnostic("vehicle_webrtc_remote_ice_candidate_received",
        "webrtc_remote_ice_candidate_available", "ice_connectivity", "",
        "No action is required; this is a connectivity milestone.", true,
        std::move(summary));
  }

Json VehicleMediaRuntime::Impl::media_scope_status() const {
    std::lock_guard lock(media_signal_state->mutex);
    return {{"id", media_signal_state->negotiation_id},
        {"ice_route_mode", media_signal_state->ice_route_mode},
        {"selected_pair", media_signal_state->selected_pair},
        {"selected_pair_changes", media_signal_state->selected_pair_changes},
        {"answer_apply_pending", media_signal_state->answer_apply_pending},
        {"answer_applied", media_signal_state->answer_applied},
        {"issue_code", media_signal_state->compatibility_issue},
        {"next_action", media_signal_state->compatibility_issue.empty() ? "" :
            "Keep control stopped. Update controller and vehicle packages together, reopen the control page, and start a fresh session."}};
  }

void VehicleMediaRuntime::Impl::process_signaling() {
    const auto response = signaling.poll("webrtc_answer,ice_candidate,media_fallback,control_management");
    for (const auto& message : response.value("messages", Json::array())) {
      const auto type = message.value("type", "");
      const auto payload = message.value("payload", Json::object());
      if (type == "control_management") { process_control_management(message, payload); continue; }
      if (type == "webrtc_answer") {
        GstElement* source = nullptr;
        std::string negotiation_id, route_mode;
        {
          std::lock_guard lock(media_signal_state->mutex);
          if (media_signal_state->peer == nullptr || media_signal_state->negotiation_id.empty()) continue;
          const auto id = payload.value("media_negotiation_id", "");
          if (!id.empty() && id != media_signal_state->negotiation_id) continue;
          // An untagged legacy answer cannot be associated with a retry.
          // Keep first-connection compatibility, then require the offer id.
          if (id.empty() && !media_signal_state->remote_ufrags.empty()) continue;
          if (id.empty() && (media_signal_state->attempt_count != 1 || media_signal_state->offer_count != 1)) {
            if (media_signal_state->compatibility_issue.empty()) {
              media_signal_state->compatibility_issue = "media_negotiation_scope_missing";
              emit_diagnostic("vehicle_media_scope_rejected", "media_negotiation_scope_missing", "webrtc_answer",
                  "The retry answer does not identify its offer.",
                  "Keep control stopped. Update controller and vehicle packages together, reopen the control page, and start a fresh session.",
                  false, {{"media_negotiation_id", media_signal_state->negotiation_id}});
            }
            continue;
          }
          source = GST_ELEMENT(gst_object_ref(media_signal_state->peer));
          negotiation_id = media_signal_state->negotiation_id;
          route_mode = media_signal_state->ice_route_mode;
        }
        MediaPeerReference reference{source};
        const auto sdp_text = route_mode == "direct" ? detail::ice_direct_sdp(payload.value("sdp", "")) : payload.value("sdp", "");
        GstSDPMessage* sdp = nullptr;
        if (gst_sdp_message_new(&sdp) != GST_SDP_OK ||
            gst_sdp_message_parse_buffer(
                reinterpret_cast<const guint8*>(sdp_text.data()), sdp_text.size(), sdp) != GST_SDP_OK) {
          if (sdp != nullptr) gst_sdp_message_free(sdp);
          std::lock_guard lock(media_signal_state->mutex);
          if (media_signal_state->peer != source || media_signal_state->negotiation_id != negotiation_id) continue;
          set_pipeline_error(
              "driver returned an invalid WebRTC answer SDP",
              "webrtc_answer_sdp_invalid",
              "webrtc_answer",
              "Inspect the controller SDP and ensure browser/server codec negotiation matches the vehicle offer.",
              false);
          return;
        }
        auto* answer = gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_ANSWER, sdp);
        std::deque<Json> pending;
        {
          std::lock_guard lock(media_signal_state->mutex);
          if (media_signal_state->peer != source || media_signal_state->negotiation_id != negotiation_id) {
            gst_webrtc_session_description_free(answer); continue;
          }
          media_signal_state->compatibility_issue.clear();
          media_signal_state->remote_ufrags = ice_ufrags(sdp_text);
          pending.swap(media_signal_state->pending_remote_candidates);
          media_signal_state->answer_apply_pending = true;
          media_signal_state->answer_applied = false;
        }
        auto* context = new MediaOfferContext{
            media_signal_state, GST_ELEMENT(gst_object_ref(source)), negotiation_id};
        GstPromise* promise = gst_promise_new_with_change_func(on_answer_applied, context,
            +[](gpointer value) { delete static_cast<MediaOfferContext*>(value); });
        g_signal_emit_by_name(source, "set-remote-description", answer, promise);
        gst_webrtc_session_description_free(answer);
        for (const auto& candidate : pending) apply_remote_ice(candidate);
        std::lock_guard lock(media_signal_state->mutex);
        if (media_signal_state->peer != source || media_signal_state->negotiation_id != negotiation_id) continue;
        answer_received = true;
        answer_received_at_ms = signaling.now_ms();
      } else if (type == "ice_candidate") {
        apply_remote_ice(payload);
      } else if (type == "media_fallback" && active_candidate.codec == VideoCodec::H265) {
        {
          std::lock_guard lock(media_signal_state->mutex);
          const auto id = payload.value("media_negotiation_id", "");
          if (!id.empty() && id != media_signal_state->negotiation_id) continue;
        }
        codec_fallback_requested = true;
        set_pipeline_error(
            "browser requested H.264 fallback: " + payload.value("reason", "decode failure"),
            "browser_codec_fallback_requested",
            "browser_decode",
            "Verify browser codec support; the runtime will retry with H.264.",
            true);
      }
    }
  }

void VehicleMediaRuntime::Impl::poll_bus() {
    if (pipeline == nullptr) return;
    GstBus* bus = gst_element_get_bus(pipeline);
    if (bus == nullptr) return;
    while (GstMessage* message = gst_bus_pop(bus)) {
      if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError* error = nullptr;
        gchar* debug = nullptr;
        gst_message_parse_error(message, &error, &debug);
        std::string value = error != nullptr ? error->message : "unknown GStreamer error";
        if (debug != nullptr && *debug != '\0') value += ": " + std::string(debug);
        if (error != nullptr) g_error_free(error);
        g_free(debug);
        const auto source = GST_MESSAGE_SRC(message);
        const auto failed = std::find_if(lanes.begin(), lanes.end(), [&](const auto& lane) {
          return source != nullptr && (source == GST_OBJECT(lane->encoder) || source == GST_OBJECT(lane->appsrc) ||
                                       source == GST_OBJECT(lane->send_queue));
        });
        if (failed != lanes.end()) {
          // A known camera branch can fail while control and other RTP tracks
          // remain usable. Stop that branch, then let the video deadline own
          // the hard stop instead of tearing down the whole control session.
          auto& lane = **failed;
          lane.disabled = true;
          if (lane.camera.critical_for_control) pause_control_for_critical_camera(lane);
          { std::lock_guard lock(lane.error_mutex); lane.error = value; }
          emit_diagnostic("vehicle_camera_encoder_failed", "camera_encoder_bus_error", "camera_encoder",
              value, "Inspect this camera encoder; critical video remains in braking wait until recovery or its deadline.",
              false, {{"camera_id", lane.camera.id}, {"source_element", GST_OBJECT_NAME(source)},
                      {"critical_for_control", lane.camera.critical_for_control},
                      {"safety_action", lane.camera.critical_for_control ? "brake_with_session_retained" : "disable_noncritical_camera_lane_only"}});
        } else {
          // Shared transport/DataChannel failures can damage the independent
          // control authority too; retain their original fail-safe shutdown.
          set_pipeline_error(
              std::move(value), "gstreamer_bus_error", "pipeline_runtime",
              "Inspect the GStreamer error/debug text and the shared transport element.",
              true, {{"source_element", source == nullptr ? "" : GST_OBJECT_NAME(source)}});
        }
      } else if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_WARNING) {
        ++gstreamer_warning_count;
        const auto current = steady_now_ms();
        if (gstreamer_warning_count <= 10 || current >= next_gstreamer_warning_log_ms) {
          next_gstreamer_warning_log_ms = current + 5000;
          GError* warning = nullptr;
          gchar* debug = nullptr;
          gst_message_parse_warning(message, &warning, &debug);
          emit_diagnostic("vehicle_media_pipeline_warning", "gstreamer_bus_warning", "pipeline_runtime",
              warning == nullptr ? "unknown GStreamer warning" : std::string(warning->message).substr(0, 2048),
              "Correlate the source element, capture samples and receiver loss/decode counters.", true,
              {{"source_element", GST_MESSAGE_SRC(message) == nullptr ? "" : GST_OBJECT_NAME(GST_MESSAGE_SRC(message))},
               {"severity", "warning"},
               {"debug", debug == nullptr ? "" : std::string(debug).substr(0, 2048)},
               {"warning_count", gstreamer_warning_count}});
          if (warning != nullptr) g_error_free(warning);
          g_free(debug);
        }
      }
      gst_message_unref(message);
    }
    gst_object_unref(bus);
  }

[[nodiscard]] std::uint64_t VehicleMediaRuntime::Impl::total_encoded() const {
    std::uint64_t count = 0;
    for (const auto& lane : lanes) count += lane->encoded.load();
    return count;
  }

[[nodiscard]] bool VehicleMediaRuntime::Impl::frame_target_reached(int frame_count) const {
    if (frame_count <= 0) return false;
    return std::all_of(lanes.begin(), lanes.end(), [&](const auto& lane) {
      // A lane that exhausted its bounded reopen budget cannot contribute any
      // more frames.  Let finite diagnostic runs terminate; a disabled
      // critical lane still fails acceptance through control_inhibited.
      if (lane->disabled.load()) return true;
      return lane->encoded.load() >= static_cast<std::uint64_t>(frame_count);
    });
  }

[[nodiscard]] Json VehicleMediaRuntime::Impl::lane_metrics(std::int64_t elapsed_ms) const {
    Json result = Json::array();
    for (const auto& lane : lanes) {
      std::string error;
      {
        std::lock_guard lock(lane->error_mutex);
        error = lane->error;
      }
      const auto appsrc_queued_buffers = lane->appsrc == nullptr
          ? guint64{0}
          : gst_app_src_get_current_level_buffers(GST_APP_SRC(lane->appsrc));
      guint encoded_queued_buffers = 0;
      if (lane->send_queue != nullptr) {
        g_object_get(lane->send_queue, "current-level-buffers", &encoded_queued_buffers, nullptr);
      }
      result.push_back({
          {"camera_id", lane->camera.id},
          {"critical_for_control", lane->camera.critical_for_control},
          {"lane_state", lane->disabled.load() ? "disabled" : (error.empty() ? "active" : "recovering")},
          {"captured_frames", lane->captured.load()},
          {"pushed_frames", lane->pushed.load()},
          {"raw_to_encoder_frames", lane->raw_to_encoder.load()},
          {"encoded_frames", lane->encoded.load()},
          {"dropped_frames", lane->dropped.load()},
          {"pipeline_backlog_or_drop_frames", lane->pushed.load() > lane->encoded.load() ? lane->pushed.load() - lane->encoded.load() : 0},
          {"appsrc_queued_buffers", appsrc_queued_buffers},
          {"appsrc_queue_limit_buffers", kCameraAppSrcMaxBuffers},
          {"encoded_queued_buffers", encoded_queued_buffers},
          {"encoded_queue_backpressure_count", lane->encoded_queue_backpressure.load()},
          {"send_freshness_scope", "capture_pts_to_send_queue_source_monotonic_not_network_delivery"},
          {"fresh_send_frames", lane->send_freshness == nullptr ? 0 : lane->send_freshness->fresh_frames.load()},
          {"send_blocked", lane->send_freshness != nullptr && lane->send_freshness->blocked.load()},
          {"send_invalid_sample_blocked", lane->send_freshness != nullptr && lane->send_freshness->invalid_sample_blocked.load()},
          {"send_stale_access_units_dropped", lane->send_freshness == nullptr ? 0 : lane->send_freshness->dropped_stale.load()},
          {"send_invalid_access_units_dropped", lane->send_freshness == nullptr ? 0 : lane->send_freshness->dropped_invalid.load()},
          {"send_waiting_idr_access_units_dropped", lane->send_freshness == nullptr ? 0 : lane->send_freshness->dropped_waiting_idr.load()},
          {"send_key_unit_requests", lane->send_freshness == nullptr ? 0 : lane->send_freshness->key_unit_requests.load()},
          {"last_forwarded_frame_age_ms", lane->send_freshness == nullptr ? Json(nullptr) : Json(lane->send_freshness->last_forwarded_age_ms.load())},
          {"failure_count", lane->failure_count.load()},
          {"reopen_count", lane->reopen_count.load()},
          {"encoded_fps", lane->encoded.load() * 1000.0 / static_cast<double>(std::max<std::int64_t>(1, elapsed_ms))},
          {"capture_to_encoded_ms", lane->encode_latency_samples.load() == 0
                                           ? 0.0
                                           : static_cast<double>(lane->encode_latency_total_ms.load()) /
                                                 static_cast<double>(lane->encode_latency_samples.load())},
          {"capture_to_encoded_max_ms", lane->encode_latency_max_ms.load()},
          {"capture_to_encoded_distribution", lane->capture_to_encoded_latency.json()},
          {"capture_to_encoded_valid", lane->encode_latency_current_valid.load()},
          {"capture_to_encoded_samples", lane->encode_latency_samples.load()},
          {"capture_to_encoded_invalid_samples", lane->encode_latency_invalid_samples.load()},
          {"encoder_output_pts_ms", lane->encoder_output_pts_ms.load()},
          {"encoder_segment_start_ms", lane->encoder_segment_start_ms.load()},
          {"last_capture_age_ms", lane->last_capture_steady_ms.load() == 0 ? -1 :
              steady_now_ms() - lane->last_capture_steady_ms.load()},
          {"last_encoded_age_ms", lane->last_encoded_steady_ms.load() == 0 ? -1 :
              steady_now_ms() - lane->last_encoded_steady_ms.load()},
          {"capture_interval_max_ms", lane->capture_interval_max_ms.load()},
          {"width", lane->profile.width},
          {"height", lane->profile.height},
          {"target_fps", lane->profile.fps},
          {"capture_codec", lane->input.codec},
          {"capture_width", lane->input.width},
          {"capture_height", lane->input.height},
          {"capture_fps", lane->input.fps},
          {"source_sequence_valid", lane->source_sequence_valid.load()},
          {"source_sequence", lane->source_sequence.load()},
          {"source_sequence_gap", lane->source_sequence_gap.load()},
          {"source_timeperframe_numerator", lane->source_timeperframe_numerator.load()},
          {"source_timeperframe_denominator", lane->source_timeperframe_denominator.load()},
          {"error", error},
      });
    }
    return result;
  }

Json VehicleMediaRuntime::Impl::run(int frame_count, int duration_ms, int capture_interval_ms, std::stop_token token) {
    service_stop_token = token;
    std::stop_callback cancellation(token, [this] {
      stop_requested = true;
      wake_native_control_feedback();
      std::lock_guard lock(control_mutex);
      try { close_control_service_locked(); } catch (...) { control_inhibited = true; }
    });
    const auto check_stop = [&] {
      if (token.stop_requested()) throw std::runtime_error("vehicle media stop requested");
    };
    check_stop();
    const bool continuous = frame_count == 0 && duration_ms == 0;
    if (!continuous && frame_count <= 0 && duration_ms < 0) {
      throw std::invalid_argument("frame_count or duration_ms is required");
    }
    if (capture_interval_ms < 0) throw std::invalid_argument("capture interval must be non-negative");
    failover_count = 0;
    last_negotiation_warning.clear();
    try {
      const auto initial_time_sync = signaling.synchronize_time(
          config.field_safety.time_sync_samples, config.field_safety.max_time_sync_uncertainty_ms);
      if (!initial_time_sync.acceptable(config.field_safety.max_time_sync_uncertainty_ms)) {
        emit_diagnostic(
            "vehicle_media_time_sync_degraded",
            "media_time_sync_uncertainty_exceeded",
            "time_sync",
            "wall-clock uncertainty exceeds advisory budget; steady_clock owns realtime safety",
            "Time sync is diagnostic only; inspect network RTT if log timestamps drift.",
            true,
            {{"uncertainty_ms", initial_time_sync.uncertainty_ms},
             {"limit_ms", config.field_safety.max_time_sync_uncertainty_ms}});
      }
    } catch (const std::exception& error) {
      emit_diagnostic(
          "vehicle_media_time_sync_degraded",
          "media_initial_time_sync_failed",
          "time_sync",
          error.what(),
          "Time sync is diagnostic only; realtime control uses steady_clock.",
          true);
    }
    try {
      signaling.register_online();
      try {
        if (config.runtime.control_log_commands && !signaling.registration_diagnostics().empty())
          enqueue_control_trace(signaling.registration_diagnostics());
      } catch (...) { note_control_trace_drop(); }
    } catch (const std::exception& error) {
      emit_diagnostic(
          "vehicle_media_signaling_failed",
          "vehicle_signaling_registration_failed",
          "signaling_register",
          error.what(),
          "Check the signaling URL, TLS trust, device token, DNS/resolve overrides, and server health.",
          true);
      throw;
    }
    std::cout << Json({
                     {"event", "vehicle_media_waiting_for_session"},
                     {"vehicle_id", config.vehicle_id},
                     {"poll_interval_ms", config.runtime.teleop_poll_interval_ms},
                 }).dump()
              << std::endl;
    const auto session_deadline = signaling.now_ms() + 5000;
    while (true) {
      check_stop();
      bool discovered = false;
      try {
        discovered = signaling.discover_session();
      } catch (const std::exception& error) {
        emit_diagnostic(
            "vehicle_media_signaling_failed",
            "vehicle_session_discovery_failed",
            "session_discovery",
            error.what(),
            "Check signaling-server health and whether this vehicle connection generation is current.",
            true);
        throw;
      }
      if (discovered) break;
      if (!continuous && signaling.now_ms() >= session_deadline) {
        emit_diagnostic(
            "vehicle_media_session_wait_failed",
            "active_driver_session_timeout",
            "session_discovery",
            "timed out waiting for an active driver session",
            "Log in on the controller and request control for this vehicle ID.",
            true);
        throw std::runtime_error("timed out waiting for an active driver session");
      }
      std::this_thread::sleep_for(
          std::chrono::milliseconds(config.runtime.teleop_poll_interval_ms));
    }
    // discover_session has verified the vehicle, driver and session. The
    // per-vehicle socket exists only on explicitly provisioned NX devices.
    detail::NxWifiLease wifi(config.vehicle_id);
    const auto update_wifi = [&] {
      wifi.update(config.runtime.control_enabled && signaling.control_lease_expiry() > signaling.now_ms(), steady_now_ms());
    };
    update_wifi();
    control_transport_fence.reset(config.vehicle_id, signaling.driver_id(), signaling.session_id(), signaling.control_token());
    emergency_stop_receiver.reset(config.vehicle_id, signaling.driver_id(), signaling.session_id(), signaling.control_token());
    feedback_transport_fence.reset(); latest_feedback_status.clear(); pending_control_status.clear();
    const bool inherited_control_inhibition =
        control_recovery_latch->enter_session(signaling.session_id());
    control_inhibited.store(inherited_control_inhibition);
    if (inherited_control_inhibition) {
      emit_diagnostic(
          "vehicle_control_inhibition_retained",
          "control_recovery_inhibition_retained",
          "camera_safety",
          "a sustained control fault already inhibited control for this active session",
          "Keep the vehicle stopped. End this session, start a new session, and complete a fresh VCU handshake before driving again.",
          false,
          {{"safety_action", "control_disabled_video_may_continue"}});
    }
    try {
      ice_configuration = signaling.ice_servers();
    } catch (const std::exception& error) {
      emit_diagnostic(
          "vehicle_media_signaling_failed",
          "ice_server_fetch_failed",
          "ice_server_fetch",
          error.what(),
          "Check signaling-server/TURN configuration and session authorization.",
          true);
      throw;
    }
    ice_route_policy = std::make_unique<detail::IceRoutePolicy>(config.cloud.ice_direct_timeout_ms,
        detail::ice_has_turn(ice_configuration), config.cloud.ice_transport_policy == "relay");
    std::vector<VideoCodec> codecs;
    try {
      if (!config.runtime.mock_control_diagnostic) codecs = negotiate_codecs(3000);
    } catch (const std::exception& error) {
      emit_diagnostic(
          "vehicle_media_negotiation_failed",
          "media_codec_negotiation_failed",
          "codec_negotiation",
          error.what(),
          "Check browser-advertised codecs and vehicle preferred/fallback codec configuration.",
          false);
      throw;
    }
    std::vector<EncoderCandidate> candidates;
    // Transport-only attempt: no encoder probing, codec negotiation or media element.
    // The placeholder never reaches create_video_encoder and is labelled unassessed.
    if (config.runtime.mock_control_diagnostic) candidates.push_back({EncoderBackend::Nvenc, VideoCodec::H264});
    for (const auto codec : codecs) {
      const auto codec_candidates = encoder_candidate_order(config.hardware, codec);
      candidates.insert(candidates.end(), codec_candidates.begin(), codec_candidates.end());
    }
    if (candidates.empty()) {
      emit_diagnostic(
          "vehicle_media_negotiation_failed",
          "video_encoder_candidates_empty",
          "encoder_selection",
          "no video encoder candidates are configured",
          "Configure a supported codec and encoder backend; the CPU backend supports H.264 only.",
          false);
      throw std::runtime_error("no video encoder candidates are configured");
    }
    Json attempts = Json::array();
    Json errors = Json::array();
    Json final_lanes = Json::array();
    std::int64_t total_started_ms = signaling.now_ms();
    EncoderCandidate successful = candidates.front();

    for (std::size_t candidate_index = 0; candidate_index < candidates.size();) {
      check_stop();
      answer_received = false;
      simulated_failure_fired = false;
      codec_fallback_requested = false;
      bool route_retry = false;
      bool peer_connected = false;
      const auto candidate = candidates[candidate_index];
      const auto attempt_started = signaling.now_ms();
      if (!start_pipeline(candidate, capture_interval_ms)) {
        check_stop();
        const auto error = current_pipeline_error();
        attempts.push_back({
            {"backend", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.backend))},
            {"codec", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.codec))},
            {"passed", false},
            {"failure", current_pipeline_failure()},
            {"error", error}});
        errors.push_back(error);
        stop_pipeline();
        if (candidate_index + 1 < candidates.size()) ++failover_count;
        ++candidate_index;
        continue;
      }
      const auto deadline = duration_ms > 0 ? total_started_ms + duration_ms : std::numeric_limits<std::int64_t>::max();
      auto next_media_status_ms = signaling.now_ms();
      auto next_media_log_monotonic_ms = steady_now_ms();
      while (!frame_target_reached(frame_count) && (continuous || signaling.now_ms() < deadline)) {
        check_stop();
        while (g_main_context_iteration(nullptr, false)) {
          check_stop();
        }
        try {
          flush_outgoing_signals();
          process_signaling();
          update_wifi();
        } catch (const std::exception& error) {
          bool preserve_direct = false;
          if (detail::transient_cloud_failure(error)) {
            std::lock_guard lock(control_mutex);
            const auto now = steady_now_ms();
            const auto last = native_control_last_accepted_monotonic_ms.load();
            preserve_direct = direct_authority.valid(now) && control_transport_fence.path() == detail::ControlPath::DataChannel &&
                control_link_open && !control_inhibited && control_service_started && control_service &&
                control_service->safety_state() == SafetyState::ControlActive && last > 0 && now >= last &&
                now - last < config.control.degraded_timeout_ms;
          }
          if (!preserve_direct) {
          emit_diagnostic(
              "vehicle_media_signaling_failed",
              "session_signaling_exchange_failed",
              "session_signaling",
              error.what(),
              "Check signaling-server reachability, session state, and connection generation.",
              true,
              {{"safety_action", "local_full_stop"}});
          throw;
          }
          // Preserve only the already-authorized healthy PC; no grant, ICE
          // restart, VCU connect or parameter increase can occur offline.
        }
        poll_bus();
        if (!current_pipeline_error().empty()) break;
        GstWebRTCPeerConnectionState peer_state = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
        g_object_get(webrtc, "connection-state", &peer_state, nullptr);
        if (!peer_connected && peer_state == GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED) {
          peer_connected = true;
          emit_diagnostic("vehicle_ice_connected", "ice_connection_established", "ice_connectivity", "",
              "Peer connected; this does not establish video freshness or control readiness.", true,
              {{"media_negotiation", media_scope_status()}, {"attempt_elapsed_ms", signaling.now_ms() - attempt_started}});
        }
        bool answer_ready = false;
        {
          std::lock_guard lock(media_signal_state->mutex);
          answer_ready = media_signal_state->answer_applied;
        }
        if (ice_route_policy->allow_relay_retry(steady_now_ms(), answer_ready,
              peer_state == GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED, peer_state == GST_WEBRTC_PEER_CONNECTION_STATE_FAILED)) {
          route_retry = true;
          set_pipeline_error("direct ICE attempt failed or exceeded its connection budget", "ice_direct_fallback",
              "ice_connectivity", "Starting a fresh media negotiation with configured TURN servers; control remains gated.", true);
          break;
        }
        enforce_control_recovery();
        start_control_when_cameras_ready();
        // The independent native-control watchdog thread owns the VCU tick;
        // media HTTP latency must not schedule control safety progression.
        // Dedicated time sampling keeps media and control transport progressing.
        if (signaling.now_ms() >= next_media_status_ms) {
          const Json status = {
              {"vehicle_id", config.vehicle_id}, {"session_id", signaling.session_id()}, {"reported_at_utc_ms", signaling.now_ms()},
              {"mock_control_diagnostic", config.runtime.mock_control_diagnostic},
              {"adapter_type", config.vehicle_adapter.type},
              {"codec", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.codec))},
              {"backend", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.backend))},
              {"media_negotiation", media_scope_status()},
              {"control_issue_code", control_inhibited.load() ? std::string(recovery_inhibition_issue()) : control_recovery_latch->braking_wait_for(signaling.session_id()) ? "control_recovery_braking_wait" : ""},
              {"control_recovery", control_recovery_latch->recovery_status_for(signaling.session_id())},
              {"time_sync", signaling.time_sync_status().to_json()},
              {"lanes", lane_metrics(std::max<std::int64_t>(1, signaling.now_ms() - attempt_started))}};
          if (steady_now_ms() >= next_media_log_monotonic_ms) {
            std::cout << Json({
                {"event", "vehicle_media_status"},
                {"event_at_utc_ms", signaling.now_ms()},
                {"event_at_monotonic_ms", steady_now_ms()},
                {"vehicle_id", config.vehicle_id},
                {"session_id", signaling.session_id()},
                {"status", status}}).dump() << '\n';
            next_media_log_monotonic_ms = steady_now_ms() + 5000;
          }
          queue_signal(
              "media_status", status);
          next_media_status_ms = signaling.now_ms() + 1000;
        }
        if (simulate_primary_failure_after_frames > 0 && candidate_index == 0 && !simulated_failure_fired &&
            total_encoded() >= static_cast<std::uint64_t>(simulate_primary_failure_after_frames)) {
          simulated_failure_fired = true;
          set_pipeline_error(
              "simulated primary encoder failure",
              "simulated_encoder_failure",
              "encoder_runtime",
              "No operator action is required in a deliberate failover test.",
              true);
        }
        if (config.runtime.control_enabled && answer_received_at_ms &&
            !control_link_open && !control_link_opened_this_attempt &&
            !control_not_open_warning_fired &&
            signaling.now_ms() - *answer_received_at_ms >= 5000) {
          control_not_open_warning_fired = true;
          emit_diagnostic(
              "vehicle_control_data_channel_not_ready",
              "control_data_channel_open_timeout",
              "webrtc_data_channel",
              "control DataChannel did not open within 5000 ms after the WebRTC answer",
              "Check ICE/DTLS connectivity, TURN reachability, browser console errors, and SCTP plugins.",
              true,
              {{"timeout_ms", 5000},
               {"local_ice_candidates", local_ice_candidate_count.load()},
               {"remote_ice_candidates", remote_ice_candidate_count.load()},
               {"safety_action", "local_full_stop"}});
        }
        if (!current_pipeline_error().empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
      }
      flush_outgoing_signals();
      const auto elapsed = std::max<std::int64_t>(1, signaling.now_ms() - attempt_started);
      final_lanes = lane_metrics(elapsed);
      const bool answer_applied = media_scope_status().value("answer_applied", false);
      if (current_pipeline_error().empty() && !answer_received) {
        set_pipeline_error(
            "controller WebRTC answer was not received",
            "webrtc_answer_missing",
            "webrtc_answer",
            "Check controller login/session state, signaling messages, and browser WebRTC offer handling.",
            true);
      }
      if (current_pipeline_error().empty() && !answer_applied) {
        set_pipeline_error(
            "controller WebRTC answer application did not complete before the attempt ended",
            "webrtc_answer_not_applied", "webrtc_answer",
            "Inspect the matching answer completion and GStreamer negotiation state.", true);
      }
      if (!config.runtime.mock_control_diagnostic && current_pipeline_error().empty() && total_encoded() == 0) {
        set_pipeline_error(
            "no encoded video frames were produced",
            "video_frames_not_encoded",
            "encoder_runtime",
            "Inspect camera capture counters, GStreamer bus errors, and encoder availability.",
            true);
      }
      const auto error = current_pipeline_error();
      const bool passed = error.empty() && answer_applied && (config.runtime.mock_control_diagnostic || total_encoded() > 0) && !control_inhibited;
      attempts.push_back({
          {"backend", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.backend))},
          {"codec", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(candidate.codec))},
          {"passed", passed},
          {"answer_received", answer_received},
          {"answer_applied", answer_applied},
          {"peer_connected_observed", peer_connected},
          {"media_negotiation", media_scope_status()},
          {"duration_ms", elapsed},
          {"lanes", final_lanes},
          {"failure", current_pipeline_failure()},
          {"error", error},
      });
      stop_pipeline();
      attempts.back()["lanes"] = final_lanes;
      if (passed) {
        successful = candidate;
        break;
      }
      errors.push_back(error);
      if (route_retry) {
        // A connected direct path can outlive the original short-lived TURN
        // credentials. Fetch again only after the control-safe teardown. A
        // transient signaling failure keeps the previous list rather than
        // ending the runtime; a stop request still propagates.
        auto [refreshed_ice, ice_refreshed] = detail::refresh_ice_configuration(
            [this] { return signaling.ice_servers(); }, check_stop, ice_configuration);
        if (!ice_refreshed)
          emit_diagnostic("vehicle_ice_refresh_fallback", "ice_refresh_failed", "ice_configuration", "",
              "Retrying with the previous ICE list; TURN credentials may be expired.", true);
        ice_configuration = std::move(refreshed_ice);
        emit_diagnostic("vehicle_ice_relay_fallback", "ice_direct_fallback", "ice_connectivity", "",
            "A new Peer/negotiation is required; prior control readiness is not restored.", true,
            {{"fallback_count", ice_route_policy->fallbacks()}, {"next_mode", ice_route_policy->mode()}, {"safety_action", "control_closed_before_retry"}});
        continue; // Retry the same encoder, after stop_pipeline closed control.
      }
      if (codec_fallback_requested) {
        while (candidate_index + 1 < candidates.size() && candidates[candidate_index + 1].codec == candidate.codec) {
          ++candidate_index;
        }
      }
      if (candidate_index + 1 < candidates.size()) ++failover_count;
      ++candidate_index;
    }

    const auto total_elapsed = std::max<std::int64_t>(1, signaling.now_ms() - total_started_ms);
    bool fps_passed = !final_lanes.empty();
    for (const auto& lane : final_lanes) {
      const auto encoded_fps = lane.value("encoded_fps", 0.0);
      if (encoded_fps < config.hardware.min_realtime_fps) {
        if (lane.value("critical_for_control", true)) fps_passed = false;
        emit_diagnostic(
            "vehicle_camera_performance_failed",
            "camera_encoded_fps_below_minimum",
            "media_acceptance",
            "encoded FPS is below the configured minimum",
            "Check USB bandwidth, capture mode, encoder load, and pipeline backlog.",
            true,
            {{"camera_id", lane.value("camera_id", "")},
             {"encoded_fps", encoded_fps},
             {"minimum_fps", config.hardware.min_realtime_fps},
             {"captured_frames", lane.value("captured_frames", 0)},
             {"encoded_frames", lane.value("encoded_frames", 0)}});
      }
      const auto max_latency_ms = lane.value("capture_to_encoded_max_ms", 0);
      if (max_latency_ms > config.hardware.max_end_to_end_latency_ms) {
        emit_diagnostic(
            "vehicle_camera_performance_warning",
            "camera_capture_to_encode_latency_high",
            "media_acceptance",
            "capture-to-encode latency exceeds the configured end-to-end budget",
            "Check encoder saturation, CPU/GPU load, and pipeline backlog.",
            true,
            {{"camera_id", lane.value("camera_id", "")},
             {"capture_to_encoded_max_ms", max_latency_ms},
             {"max_end_to_end_latency_ms", config.hardware.max_end_to_end_latency_ms}});
      }
    }
    const bool passed = !attempts.empty() && attempts.back().value("passed", false) &&
        (config.runtime.mock_control_diagnostic || fps_passed) && !control_inhibited;
    Json summary = {
        {"event", "vehicle_media_webrtc_summary"},
        {"runtime", "cpp"},
        {"passed", passed},
        {"vehicle_id", config.vehicle_id},
        {"session_id", signaling.session_id()},
        {"transport", "webrtc-srtp"},
        {"codec", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(successful.codec))},
        {"encoder_backend", (config.runtime.mock_control_diagnostic ? std::string("none") : to_string(successful.backend))},
        {"camera_count", config.enabled_cameras().size()},
        {"duration_ms", total_elapsed},
        {"minimum_fps", config.hardware.min_realtime_fps},
        {"max_end_to_end_latency_ms", config.hardware.max_end_to_end_latency_ms},
        {"time_sync", signaling.time_sync_status().to_json()},
        {"fps_passed", fps_passed},
        {"video_assessed", !config.runtime.mock_control_diagnostic},
        {"mock_control_diagnostic", config.runtime.mock_control_diagnostic},
        {"control_inhibited", control_inhibited.load()},
        {"failover_count", failover_count},
        {"attempts", std::move(attempts)},
        {"errors", std::move(errors)},
        {"negotiation_warning", last_negotiation_warning},
        {"control_data_channel", {
             {"configured", config.runtime.control_enabled},
             {"ordered", false},
             {"max_retransmits", 0},
             {"ever_opened", control_link_ever_opened.load()},
             {"accepted_commands", accepted_control_commands.load()},
             {"rejected_commands", rejected_control_commands.load()},
             {"link_loss_count", control_link_loss_count.load()},
             {"last_received_at_utc_ms", last_control_received_at_ms.load()},
        }},
        {"native_control_signaling", {
             {"configured", config.runtime.control_enabled},
             {"transport", "native_signaling_websocket"},
             {"websocket_connected", native_control_websocket_connected.load()},
             {"websocket_connect_timeout_ms",
              kNativeControlWebSocketConnectTimeout.count()},
             {"websocket_receive_timeout_ms",
              kNativeControlWebSocketReceiveTimeout.count()},
             {"watchdog_interval_ms", kNativeControlWatchdogInterval.count()},
             {"connection_attempts_total",
              native_control_websocket_connection_attempts_total.load()},
             {"connections_total",
              native_control_websocket_connections_total.load()},
             {"reconnects_total",
              native_control_websocket_reconnects_total.load()},
             {"transport_errors_total",
              native_control_transport_errors_total.load()},
             {"protocol_errors_total",
              native_control_protocol_errors_total.load()},
             {"consecutive_errors",
              native_control_transport_consecutive_errors.load()},
             {"envelopes_received_total",
              native_control_websocket_envelopes_total.load()},
             {"messages_received_total",
              native_control_websocket_messages_total.load()},
             {"messages_superseded_total",
              native_control_websocket_superseded_messages_total.load()},
             {"post_error_discards_total",
              native_control_websocket_post_error_discards_total.load()},
             {"stale_nonzero_intent_discards_total",
              native_control_stale_nonzero_intents_discarded_total.load()},
             {"stale_safe_heartbeats_forwarded_total",
              native_control_stale_safe_heartbeats_forwarded_total.load()},
             {"stale_safe_heartbeats_accepted_total",
              native_control_stale_safe_heartbeats_accepted_total.load()},
             {"stale_safe_inactive_state_discards_total",
              native_control_stale_safe_inactive_state_discards_total.load()},
             {"stale_safe_native_gap_discards_total",
              native_control_stale_safe_native_gap_discards_total.load()},
             {"stale_safe_untrusted_gear_discards_total",
              native_control_stale_safe_untrusted_gear_discards_total.load()},
             {"fresh_gear_updates_total",
              native_control_fresh_gear_updates_total.load()},
             {"trusted_gear_invalidations_total",
              native_control_trusted_gear_invalidations_total.load()},
             {"estop_gear_freezes_total",
              native_control_estop_gear_freezes_total.load()},
             {"estop_gear_freezes_after_apply_error_total",
              native_control_estop_gear_freezes_after_apply_error_total.load()},
             {"estop_gear_overrides_total",
              native_control_estop_gear_overrides_total.load()},
             {"profile_not_ready_discards_total",
              native_control_profile_not_ready_discards_total.load()},
             {"handshake_not_ready_discards_total",
              native_control_handshake_not_ready_discards_total.load()},
             {"delivery_acks_sent_total",
              native_control_delivery_acks_sent_total.load()},
             {"delivery_acknowledgements_total",
              native_control_delivery_acknowledgements_total.load()},
             {"accepted_commands", accepted_control_commands.load()},
             {"rejected_commands", rejected_control_commands.load()},
             {"last_received_at_utc_ms", last_control_received_at_ms.load()},
             {"watchdog_ticks_total",
              native_control_watchdog_ticks_total.load()},
             {"watchdog_skipped_intervals_total",
              native_control_watchdog_skipped_intervals_total.load()},
             {"feedback_wakeups_total", native_control_feedback_wakeups_total.load()},
             {"feedback_wakeup_failures_total", native_control_feedback_wakeup_failures_total.load()},
             {"last_connected_at_utc_ms",
              native_control_websocket_last_connected_at_ms.load()},
             {"last_message_at_utc_ms",
              native_control_websocket_last_message_at_ms.load()},
             {"last_error_at_utc_ms",
              native_control_transport_last_error_at_ms.load()},
             {"freshness_cutoff_at_utc_ms",
              native_control_command_freshness_cutoff_at_ms.load()},
         }},
    };
    // The caller writes the summary after run() returns.  Drain and join the
    // trace worker first so a late final trace line cannot interleave with it.
    stop_control_trace_worker();
    return summary;
  }

VehicleMediaRuntime::VehicleMediaRuntime(
    VehicleConfig config,
    std::string signaling_url,
    std::string device_token,
    int frame_timeout_ms,
    std::optional<std::string> forced_codec,
    int simulate_primary_failure_after_frames,
    std::string connection_id,
    std::shared_ptr<MediaSignalingSequence> signaling_sequence,
    std::shared_ptr<SessionControlRecoveryLatch> control_recovery_latch)
    : impl_(std::make_unique<Impl>(
          std::move(config),
          std::move(signaling_url),
          std::move(device_token),
          frame_timeout_ms,
          std::move(forced_codec),
          simulate_primary_failure_after_frames,
          std::move(connection_id),
          std::move(signaling_sequence),
          std::move(control_recovery_latch))) {}

VehicleMediaRuntime::~VehicleMediaRuntime() = default;

Json VehicleMediaRuntime::run(int frame_count, int duration_ms, int capture_interval_ms, std::stop_token token) {
  return impl_->run(frame_count, duration_ms, capture_interval_ms, token);
}

}  // namespace mine_teleop

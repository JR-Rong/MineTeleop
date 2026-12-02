#include "vehicle_media_internal.hpp"

namespace mine_teleop {
using namespace media_internal;

// control_mutex must be held. A fresh gear is scoped to one active
// profile/VCU admission epoch and must never survive authority revocation.
void VehicleMediaRuntime::Impl::invalidate_native_control_trusted_gear_locked() noexcept {
    if (!native_control_last_accepted_fresh_gear) return;
    native_control_last_accepted_fresh_gear.reset();
    native_control_trusted_gear_invalidations_total.fetch_add(
        1,
        std::memory_order_relaxed);
  }

std::string VehicleMediaRuntime::Impl::bounded_control_trace_text(std::string_view value) {
    if (value.size() <= kControlTraceTextMaxBytes) return std::string(value);
    return std::string(value.substr(0, kControlTraceTextMaxBytes)) + "...[truncated]";
  }

void VehicleMediaRuntime::Impl::write_control_trace_batch_line(const Json& entry) const {
    const auto line = entry.dump();
    if (line.size() > kControlTraceBatchLineMaxBytes) {
      throw std::length_error("vehicle control trace batch exceeds the JSONL line limit");
    }
    std::osyncstream output(std::cout);
    output << line << '\n' << std::flush;
    output.emit();
    if (!output) throw std::runtime_error("cannot write vehicle control trace batch");
  }

void VehicleMediaRuntime::Impl::note_control_trace_drop() noexcept {
    control_trace_dropped_total.fetch_add(1, std::memory_order_relaxed);
    control_trace_cv.notify_one();
  }

void VehicleMediaRuntime::Impl::enqueue_control_trace(Json record) noexcept {
    if (!control_trace_accepting.load(std::memory_order_acquire)) {
      note_control_trace_drop();
      return;
    }
    try {
      if (!control_trace_queue.try_push(std::move(record))) {
        note_control_trace_drop();
        return;
      }
      control_trace_cv.notify_one();
    } catch (...) {
      note_control_trace_drop();
    }
  }

void VehicleMediaRuntime::Impl::control_trace_worker_loop_impl() {
    std::uint64_t reported_dropped_total = 0;
    std::uint64_t emitted_total = 0;
    std::uint64_t output_error_total = 0;
    std::uint64_t batch_seq = 0;
    for (;;) {
      std::vector<Json> records;
      bool final = false;
      {
        std::unique_lock lock(control_trace_mutex);
        control_trace_cv.wait_for(
            lock,
            std::chrono::seconds(1),
            [this] {
              return control_trace_stop_requested ||
                  control_trace_queue.pending() >= kControlTraceBatchMaxRecords;
            });
        records.reserve(kControlTraceBatchMaxRecords);
        Json record;
        for (std::size_t index = 0; index < kControlTraceBatchMaxRecords && control_trace_queue.try_pop(record); ++index) {
          records.push_back(std::move(record));
        }
        final = control_trace_stop_requested && control_trace_queue.drained();
      }

      const auto emit_batch = [this,
                               &reported_dropped_total,
                               &emitted_total,
                               &output_error_total,
                               &batch_seq](Json commands,
                                           std::size_t command_count,
                                           bool final) noexcept {
        const auto dropped_total = control_trace_dropped_total.load(std::memory_order_relaxed);
        const auto dropped_since_last = dropped_total - reported_dropped_total;
        try {
          const auto next_emitted_total = emitted_total + command_count;
          write_control_trace_batch_line({
              {"event", "vehicle_control_trace_batch"},
              {"event_at_utc_ms", signaling.now_ms()},
              {"vehicle_id", bounded_control_trace_text(config.vehicle_id)},
              {"batch_seq", ++batch_seq},
              {"final", final},
              {"queue_capacity", kControlTraceQueueCapacity},
              {"commands", std::move(commands)},
              {"enqueued_total", control_trace_queue.accepted_total()},
              {"emitted_total", next_emitted_total},
              {"dropped_since_last", dropped_since_last},
              {"dropped_total", dropped_total},
              {"output_error_total", output_error_total},
          });
          emitted_total = next_emitted_total;
          reported_dropped_total = dropped_total;
          return true;
        } catch (...) {
          ++output_error_total;
          control_trace_dropped_total.fetch_add(command_count, std::memory_order_relaxed);
          return false;
        }
      };

      std::size_t record_index = 0;
      bool final_batch_written = false;
      while (record_index < records.size()) {
        Json commands = Json::array();
        std::size_t commands_bytes = 2;
        std::size_t command_count = 0;
        while (record_index < records.size()) {
          std::size_t command_bytes = 0;
          try {
            command_bytes = records[record_index].dump().size();
          } catch (...) {
            ++output_error_total;
            note_control_trace_drop();
            ++record_index;
            continue;
          }
          if (command_bytes > kControlTraceBatchCommandsMaxBytes) {
            note_control_trace_drop();
            ++record_index;
            continue;
          }
          const auto separator_bytes = command_count == 0 ? 0U : 1U;
          if (command_count > 0 &&
              commands_bytes + separator_bytes + command_bytes >
                  kControlTraceBatchCommandsMaxBytes) {
            break;
          }
          commands.push_back(std::move(records[record_index++]));
          commands_bytes += separator_bytes + command_bytes;
          ++command_count;
        }
        if (command_count > 0) {
          const bool last = final && record_index == records.size();
          const bool written = emit_batch(std::move(commands), command_count, last);
          final_batch_written = last && written;
        }
      }

      const auto dropped_total = control_trace_dropped_total.load(std::memory_order_relaxed);
      if ((final && !final_batch_written) ||
          (records.empty() && dropped_total != reported_dropped_total)) {
        static_cast<void>(emit_batch(Json::array(), 0, final));
      }
      if (final) return;
    }
  }

void VehicleMediaRuntime::Impl::control_trace_worker_loop() noexcept {
    try {
      control_trace_worker_loop_impl();
    } catch (...) {
      // Diagnostic tracing must never terminate or alter the control runtime.
    }
  }

void VehicleMediaRuntime::Impl::start_control_trace_worker() noexcept {
    if (!config.runtime.control_log_commands) return;
    try {
      control_trace_worker = std::thread([this] { control_trace_worker_loop(); });
      control_trace_accepting.store(true, std::memory_order_release);
    } catch (...) {
      control_trace_accepting.store(false, std::memory_order_release);
    }
  }

void VehicleMediaRuntime::Impl::stop_control_trace_worker() {
    control_trace_accepting.store(false, std::memory_order_release);
    {
      std::lock_guard lock(control_trace_mutex);
      control_trace_stop_requested = true;
      control_trace_queue.close();
    }
    control_trace_cv.notify_all();
    if (control_trace_worker.joinable()) control_trace_worker.join();
  }

void VehicleMediaRuntime::Impl::on_control_channel_open(GstWebRTCDataChannel* channel, gpointer user_data) {
    auto* self = static_cast<Impl*>(user_data);
    bool stale_channel = false;
    {
      std::lock_guard lock(self->control_mutex);
      // A late GStreamer callback may arrive while the media attempt is being
      // torn down.  Only the currently published channel may open control.
      if (self->stop_requested || self->control_channel != channel) {
        stale_channel = true;
      } else {
        self->invalidate_native_control_trusted_gear_locked();
        self->control_link_open = true;
        self->control_link_ever_opened = true;
        self->control_link_opened_this_attempt = true;
      }
    }
    if (stale_channel) {
      gst_webrtc_data_channel_close(channel);
      return;
    }
    const bool cameras_ready = self->critical_cameras_ready();
    const bool control_inhibited = self->control_inhibited.load();
    bool adapter_ready = false;
    if (control_inhibited) {
      std::lock_guard lock(self->control_mutex);
      self->control_service_issue_code = std::string(self->recovery_inhibition_issue());
    } else if (cameras_ready) {
      adapter_ready = self->start_control_service();
    } else {
      std::lock_guard lock(self->control_mutex);
      self->control_service_issue_code = "critical_camera_not_ready";
    }
    self->send_vcu_handshake_status("driver_connected");
    std::cout << Json({
                     {"event", "vehicle_control_data_channel_open"},
                     {"event_at_utc_ms", self->signaling.now_ms()},
                     {"vehicle_id", self->config.vehicle_id},
                     {"driver_id", self->signaling.driver_id()},
                     {"session_id", self->signaling.session_id()},
                     {"ordered", false},
                     {"max_retransmits", 0},
                     {"adapter_ready", adapter_ready},
                     {"critical_cameras_ready", cameras_ready},
                     {"control_inhibited", control_inhibited},
                 }).dump()
              << '\n';
    bool waiting_for_camera = false;
    {
      std::lock_guard lock(self->control_mutex);
      waiting_for_camera = self->control_service_issue_code == "critical_camera_not_ready";
    }
    if (control_inhibited || (cameras_ready && !adapter_ready && !waiting_for_camera)) {
      // Closing only the control DataChannel protects older controller builds
      // from treating an unacknowledged ESTOP as delivered.  RTP/video stays
      // on the PeerConnection and continues independently.  The callback's
      // channel argument remains alive for the duration of this signal, while
      // the member may already have been detached by stop_pipeline().
      gst_webrtc_data_channel_close(channel);
    }
  }

void VehicleMediaRuntime::Impl::on_control_channel_close(GstWebRTCDataChannel* channel, gpointer user_data) {
    auto* self = static_cast<Impl*>(user_data);
    std::lock_guard lock(self->control_mutex);
    // stop_pipeline detaches the member before closing it, and a callback from
    // an older media attempt must not close the replacement attempt's adapter.
    if (self->control_channel != channel) return;
    const bool was_open = self->control_link_open.exchange(false);
    if (!was_open) return;
    self->invalidate_native_control_trusted_gear_locked();
    ++self->control_link_loss_count;
    if (self->control_transport_fence.negotiated() && self->control_service_started && self->control_service) {
      self->control_service->set_control_braking_wait(true, self->signaling.now_ms(), ControlRecoveryCause::ControlLink);
      return;
    }
    if (self->control_service_started && self->control_service) {
      try {
        self->control_service->close();
      } catch (const std::exception& error) {
        self->emit_diagnostic(
            "vehicle_vcu_safe_stop_failed",
            "vcu_safe_stop_or_close_failed",
            "vcu_data_channel_close",
            error.what(),
            "Keep the vehicle isolated and inspect the VCU JSONL log/CAN interface before restart.",
            true,
            {{"safety_action", "local_full_stop_requested"}});
      }
      self->control_service_started = false;
      self->control_service.reset();
    }
    std::cout << Json({
                     {"event", "vehicle_control_data_channel_closed"},
                     {"event_at_utc_ms", self->signaling.now_ms()},
                     {"vehicle_id", self->config.vehicle_id},
                     {"driver_id", self->signaling.driver_id()},
                     {"session_id", self->signaling.session_id()},
                     {"accepted_commands", self->accepted_control_commands.load()},
                     {"rejected_commands", self->rejected_control_commands.load()},
                     {"last_received_at_utc_ms", self->last_control_received_at_ms.load()},
                     {"safety_action", "local_full_stop"},
                 }).dump()
              << '\n';
  }

void VehicleMediaRuntime::Impl::on_control_channel_error(GstWebRTCDataChannel* channel, GError* error, gpointer user_data) {
    auto* self = static_cast<Impl*>(user_data);
    std::cout << Json({
                     {"event", "vehicle_control_data_channel_error"},
                     {"event_at_utc_ms", self->signaling.now_ms()},
                     {"vehicle_id", self->config.vehicle_id},
                     {"session_id", self->signaling.session_id()},
                     {"error", error == nullptr ? "unknown data channel error" : error->message},
                 }).dump()
              << '\n';
    on_control_channel_close(channel, user_data);
  }

void VehicleMediaRuntime::Impl::on_control_message_string(GstWebRTCDataChannel* channel, gchar* data, gpointer user_data) {
    auto* self = static_cast<Impl*>(user_data);
    self->handle_control_message(
        channel,
        data == nullptr ? "" : data,
        ControlMessageTransport::DataChannel,
        nullptr);
  }

void VehicleMediaRuntime::Impl::handle_control_message(
    GstWebRTCDataChannel* channel,
    std::string_view data,
    ControlMessageTransport transport,
    const NativeControlDeliveryTraceContext* delivery_trace,
    Json* native_feedback) {
    const auto callback_entered_monotonic_ms = steady_now_ms();
    const auto callback_entered_at_utc_ms = signaling.now_ms();
    const std::string transport_name(control_transport_name(transport));
    const auto delivery_cursor =
        delivery_trace == nullptr ? std::uint64_t{0} : delivery_trace->delivery_cursor;
    const auto cloud_queued_at_utc_ms =
        delivery_trace == nullptr ? std::int64_t{0} : delivery_trace->cloud_queued_at_utc_ms;
    const auto envelope_received_at_utc_ms = delivery_trace == nullptr
        ? std::int64_t{0}
        : delivery_trace->envelope_received_at_utc_ms;
    const auto envelope_received_monotonic_ms = delivery_trace == nullptr
        ? std::int64_t{0}
        : delivery_trace->envelope_received_monotonic_ms;
    const auto envelope_message_count =
        delivery_trace == nullptr ? std::size_t{0} : delivery_trace->envelope_message_count;
    const auto valid_message_count =
        delivery_trace == nullptr ? std::size_t{0} : delivery_trace->valid_message_count;
    const auto superseded_message_count = delivery_trace == nullptr
        ? std::size_t{0}
        : delivery_trace->superseded_message_count;
    if (data.empty() || data.size() > 64 * 1024) {
      ++rejected_control_commands;
      return;
    }
    try {
      const auto message = Json::parse(data);
      if (message.value("type", "") == "session_control_profile") {
        const auto request = SessionControlProfileRequest::from_json(message);
        std::lock_guard lock(control_mutex);
        if (transport != ControlMessageTransport::DataChannel && !control_transport_fence.negotiated() && !direct_authority.valid(steady_now_ms())) { ++rejected_control_commands; return; }
        if (transport == ControlMessageTransport::DataChannel && control_channel != channel) return;
        if (config.runtime.experimental_direct_authority_max_ms > 0 && direct_authority.configured() &&
            (transport == ControlMessageTransport::DataChannel || !direct_authority.valid(steady_now_ms()))) {
          ++rejected_control_commands; return; // Parameter changes require a live authenticated cloud delivery.
        }
        SessionControlProfileResult result;
        if (stop_requested || control_inhibited || !control_service_started ||
            !control_service || (!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked())) {
          result.protocol_version = request.protocol_version;
          result.vehicle_id = request.vehicle_id;
          result.driver_id = request.driver_id;
          result.session_id = request.session_id;
          result.seq = request.seq;
          result.sent_at_utc_ms = signaling.now_ms();
          result.accepted = false;
          result.reason = "driver_not_connected";
        } else {
          result = control_service->receive_session_profile(
              request,
              signaling.now_ms());
          if (result.accepted) invalidate_native_control_trusted_gear_locked();
        }
        send_session_control_profile_status_locked(result);
        std::cout << Json({
                         {"event", "vehicle_session_control_profile_received"},
                         {"event_at_utc_ms", signaling.now_ms()},
                         {"vehicle_id", config.vehicle_id},
                         {"driver_id", signaling.driver_id()},
                         {"session_id", signaling.session_id()},
                         {"request_seq", request.seq},
                         {"accepted", result.accepted},
                         {"idempotent", result.idempotent},
                         {"reason", result.reason},
                     }).dump()
                  << '\n';
        return;
      }
      if (message.value("event", "") == "vcu_handshake_command") {
        const auto action = message.value("action", "");
        std::lock_guard lock(control_mutex);
        if (transport != ControlMessageTransport::DataChannel && !control_transport_fence.negotiated() && !direct_authority.valid(steady_now_ms())) { ++rejected_control_commands; return; }
        if (transport == ControlMessageTransport::DataChannel && control_channel != channel) return;
        if (stop_requested || control_inhibited || !control_service_started ||
            !control_service || (!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked())) {
          send_vcu_handshake_status_locked("driver_not_connected");
          return;
        }
        if (action == "connect" && config.runtime.experimental_direct_authority_max_ms > 0 && direct_authority.configured() &&
            (transport == ControlMessageTransport::DataChannel || !direct_authority.valid(steady_now_ms()))) {
          ++rejected_control_commands; send_vcu_handshake_status_locked("authority_cloud_delivery_required"); return;
        }
        bool accepted = false;
        try {
          if (action == "connect") {
            accepted = control_service->request_vcu_handshake();
          } else if (action == "disconnect") {
            accepted = control_service->disconnect_vcu_handshake();
          }
        } catch (const std::exception& error) {
          emit_diagnostic(
              "vehicle_vcu_handshake_command_failed",
              "vcu_handshake_command_failed",
              "vcu_handshake_command",
              error.what(),
              "Inspect the VCU JSONL log and CAN interface before retrying the handshake.",
              true,
              {{"action", action}, {"safety_action", "local_full_stop"}});
          return;
        }
        if (accepted) invalidate_native_control_trusted_gear_locked();
        std::cout << Json({
                         {"event", "vehicle_vcu_handshake_command"},
                         {"event_at_utc_ms", signaling.now_ms()},
                         {"vehicle_id", config.vehicle_id},
                         {"driver_id", signaling.driver_id()},
                         {"session_id", signaling.session_id()},
                         {"action", action},
                         {"accepted", accepted},
                         {"vcu_handshake", control_service->vcu_handshake_status().to_json()},
                     }).dump()
                  << '\n';
        send_vcu_handshake_status_locked(
            accepted ? "command_accepted" : "command_rejected");
        return;
      }
      if (transport == ControlMessageTransport::DataChannel && !message.contains("control_transport") && !message.contains("emergency_stop")) {
        // Session profile and VCU handshake status still use the browser's
        // DataChannel, but periodic actuation commands have a single native
        // signaling path.  Reject mixed-version browser commands so one seq
        // cannot be applied once through each transport.
        const auto rejected_count = ++rejected_control_commands;
        if (rejected_count == 1 || rejected_count % 100 == 0) {
          std::cout << Json({
                           {"event", "vehicle_control_transport_rejected"},
                           {"event_at_utc_ms", signaling.now_ms()},
                           {"vehicle_id", config.vehicle_id},
                           {"driver_id", signaling.driver_id()},
                           {"session_id", signaling.session_id()},
                           {"transport", transport_name},
                           {"reason", "legacy_data_channel_control_disabled"},
                           {"rejected_commands", rejected_count},
                       }).dump()
                    << '\n';
        }
        return;
      }
      auto command = ControlCommand::from_json(message);
      const auto wire_requested_gear = command.gear;
      const auto intent_seq = message.value("intent_seq", std::uint64_t{0});
      if (intent_seq == 0) throw std::invalid_argument("intent_seq must be positive");
      if (!message.contains("intent_fresh") || !message.at("intent_fresh").is_boolean())
        throw std::invalid_argument("intent_fresh must be a boolean");
      const bool intent_fresh = message.at("intent_fresh").get<bool>();
      if (command.session_id != signaling.session_id() || command.vehicle_id != config.vehicle_id ||
          command.driver_id != signaling.driver_id() || command.control_token != signaling.control_token())
        throw std::invalid_argument("control result authority mismatch");
      if ((message.contains("control_transport") || message.contains("emergency_stop") || message.contains("feedback_request")) && !detail::verify_transport_message(message, signaling.transport_mac_key(), false))
        throw std::invalid_argument("native control authentication failed");
      std::string current_attempt;
      { std::lock_guard scope_lock(media_signal_state->mutex); current_attempt = media_signal_state->negotiation_id; }
      Json result_message = {{"event", "vehicle_control_result"}, {"protocol", detail::kControlTransportCapability},
          {"session_id", command.session_id}, {"vehicle_id", command.vehicle_id}, {"driver_id", command.driver_id},
          {"command_seq", command.seq}, {"intent_seq", intent_seq}, {"accepted", false},
          {"rearm_required", false}, {"control_status_seq", 0}, {"reason", "control_not_applied"},
          {"transport_admitted", false}, {"transport_selected", false}};
      if (config.runtime.experimental_direct_authority_max_ms > 0)
        result_message["command_received_path"] = transport == ControlMessageTransport::DataChannel ? "dc" : "wss";
      if (message.contains("control_transport")) {
        const auto stamp = detail::ControlTransportStamp::from_json(message.at("control_transport"));
        result_message["control_transport"] = stamp.to_json();
      }
      if (message.contains("feedback_request") && message.at("feedback_request").is_object() && message.at("feedback_request").dump().size() <= 1024)
        result_message["feedback_request"] = message.at("feedback_request");
      bool emergency_reserved = false, verified_stop_only = false;
      if (message.contains("emergency_stop") && message.at("emergency_stop").is_object() && message.at("emergency_stop").dump().size() <= 1024)
        result_message["emergency_stop"] = message.at("emergency_stop");
      struct PublishResult {
        std::function<void()> publish;
        ~PublishResult() { try { publish(); } catch (...) {} }
      } publish_result{[&, this] {
        if (signaling.transport_mac_key().size() < 32) return;
        const auto publish_started = steady_now_ms();
        std::lock_guard result_lock(control_mutex);
        const auto publish_lock_acquired = steady_now_ms();
        result_message["result_seq"] = ++control_result_seq;
        result_message["authority_epoch"] = control_transport_fence.epoch();
        if (direct_authority.configured()) result_message["direct_authority"] = direct_authority.status(steady_now_ms());
        if (message.contains("feedback_request")) result_message["feedback_transport"] = feedback_transport_fence.response(
            message.at("feedback_request"), direct_authority.reference(), current_attempt, control_status_seq);
        else if (feedback_transport_fence.negotiated()) result_message["feedback_transport"] = feedback_transport_fence.state();
        if (config.runtime.experimental_direct_authority_max_ms > 0) {
          if (control_service) emergency_stop_receiver.observe_latched(control_service->safety_state() == SafetyState::Estop);
          result_message["emergency_reset_epoch"] = emergency_stop_receiver.reset_epoch();
          if (message.contains("emergency_stop")) result_message["software_estop_latched"] = control_service && control_service->safety_state() == SafetyState::Estop;
        }
        if (signaling.transport_mac_key().size() >= 32)
          result_message["vehicle_mac"] = detail::transport_message_mac(result_message, signaling.transport_mac_key(), true);
        if (emergency_reserved) static_cast<void>(emergency_stop_receiver.complete(message, result_message));
        const bool selected_feedback = feedback_transport_fence.negotiated() && message.contains("feedback_request") && !command.estop;
        const bool probe = selected_feedback && message.at("feedback_request").value("probe", false);
        const bool via_wss = !selected_feedback || probe || feedback_transport_fence.path() == detail::ControlPath::Wss;
        const bool via_dc = selected_feedback ? probe || feedback_transport_fence.path() == detail::ControlPath::DataChannel :
            transport == ControlMessageTransport::DataChannel || message.contains("emergency_stop");
        if (via_wss) {
          latest_control_result = result_message;
          // The native WSS handler already sends its own result immediately.
          // Only an asynchronous publisher needs to interrupt its receive wait.
          if (!native_feedback) wake_native_control_feedback();
        }
        if (native_feedback && via_wss) *native_feedback = result_message;
        const bool dc_send_invoked = control_link_open && control_channel && via_dc &&
            (transport != ControlMessageTransport::DataChannel || control_channel == channel);
        const auto dc_send_started = steady_now_ms();
        if (dc_send_invoked)
          gst_webrtc_data_channel_send_string(control_channel, result_message.dump().c_str());
        const auto publish_completed = steady_now_ms();
        if (config.runtime.control_log_commands) {
          try {
            enqueue_control_trace({{"stage", "vehicle_result_published"},
                {"session_id", command.session_id}, {"trace_session_id", command.session_id},
                {"seq", command.seq}, {"result_seq", result_message.at("result_seq")},
                {"published_at_utc_ms", signaling.now_ms()},
                {"publish_started_monotonic_ms", publish_started},
                {"publish_completed_monotonic_ms", publish_completed},
                {"result_mutex_wait_ms", publish_lock_acquired - publish_started},
                {"result_prepare_ms", dc_send_started - publish_lock_acquired},
                {"dc_send_call_ms", publish_completed - dc_send_started},
                {"dc_send_invoked", dc_send_invoked}, {"wss_mailbox_updated", via_wss}});
          } catch (...) { note_control_trace_drop(); }
        }
      }};
      const bool stale_safe_heartbeat =
          !command.estop && !intent_fresh &&
          command.steering == 0.0 && command.throttle == 0.0 &&
          command.brake == 0.0;
      const auto control_mutex_wait_started_monotonic_ms = steady_now_ms();
      std::unique_lock lock(control_mutex);
      const auto control_mutex_acquired_monotonic_ms = steady_now_ms();
      const auto control_mutex_acquired_at_utc_ms = signaling.now_ms();
      const auto active_session_id = signaling.session_id();
      if (command.session_id == active_session_id && command.vehicle_id == config.vehicle_id) {
        last_parsed_control_arrival_ms = callback_entered_at_utc_ms;
        last_parsed_control_arrival_seq = command.seq;
      }
      const bool control_log_commands = config.runtime.control_log_commands;
      const auto queue_control_trace = [this,
                                        &command,
                                        callback_entered_at_utc_ms,
                                        callback_entered_monotonic_ms,
                                        control_mutex_wait_started_monotonic_ms,
                                        control_mutex_acquired_at_utc_ms,
                                        control_mutex_acquired_monotonic_ms,
                                        active_session_id,
                                        control_log_commands,
                                        intent_seq,
                                        intent_fresh,
                                        stale_safe_heartbeat,
                                        wire_requested_gear,
                                        transport_name,
                                        delivery_cursor,
                                        cloud_queued_at_utc_ms,
                                        envelope_received_at_utc_ms,
                                        envelope_received_monotonic_ms,
                                        envelope_message_count,
                                        valid_message_count,
                                        superseded_message_count](
                                           const ReceiveResult* result,
                                           std::string_view reason,
                                           bool receive_apply_invoked,
                                           std::optional<std::int64_t> receive_apply_started_at_utc_ms,
                                           std::optional<std::int64_t> receive_apply_started_monotonic_ms,
                                           std::optional<std::int64_t> receive_apply_completed_at_utc_ms,
                                           std::optional<std::int64_t> receive_apply_completed_monotonic_ms) noexcept {
        if (!control_log_commands) return;
        try {
          const auto completed_monotonic_ms = steady_now_ms();
          const auto completed_at_utc_ms = signaling.now_ms();
          Json warnings = Json::array();
          if (result != nullptr) {
            for (std::size_t index = 0;
                 index < std::min(result->warnings.size(), kControlTraceMaxWarnings);
                 ++index) {
              warnings.push_back(bounded_control_trace_text(result->warnings[index]));
            }
          }
          Json record = {
              {"stage", "receive_apply"},
              {"protocol_version", command.protocol_version},
              {"vehicle_id", bounded_control_trace_text(command.vehicle_id)},
              {"driver_id", bounded_control_trace_text(command.driver_id)},
              {"session_id", bounded_control_trace_text(command.session_id)},
              {"trace_session_id", bounded_control_trace_text(command.session_id)},
              {"active_session_id", bounded_control_trace_text(active_session_id)},
              {"transport", transport_name},
              {"seq", command.seq},
              {"intent_seq", intent_seq},
              {"intent_fresh", intent_fresh},
              {"critical_video_ready", command.critical_video_ready},
              {"control_time_sync_ready", command.control_time_sync_ready},
              {"operator_input_ready", command.operator_input_ready},
              {"control_link_ready", command.control_link_ready},
              {"stale_safe_heartbeat", stale_safe_heartbeat},
              {"delivery_cursor", delivery_cursor},
              {"cloud_queued_at_utc_ms", cloud_queued_at_utc_ms},
              {"vehicle_envelope_received_at_utc_ms", envelope_received_at_utc_ms},
              {"vehicle_envelope_received_monotonic_ms", envelope_received_monotonic_ms},
              {"envelope_message_count", envelope_message_count},
              {"valid_message_count", valid_message_count},
              {"superseded_message_count", superseded_message_count},
              {"sent_at_utc_ms", command.sent_at_utc_ms},
              {"callback_entered_at_utc_ms", callback_entered_at_utc_ms},
              {"callback_entered_monotonic_ms", callback_entered_monotonic_ms},
              {"driver_to_vehicle_callback_utc_delta_ms",
               callback_entered_at_utc_ms - command.sent_at_utc_ms},
              {"cloud_queue_to_vehicle_callback_utc_delta_ms",
               cloud_queued_at_utc_ms > 0
                   ? callback_entered_at_utc_ms - cloud_queued_at_utc_ms
                   : 0},
              {"vehicle_envelope_to_callback_ms",
               envelope_received_monotonic_ms > 0
                   ? std::max<std::int64_t>(
                         0,
                         callback_entered_monotonic_ms -
                             envelope_received_monotonic_ms)
                   : 0},
              {"control_mutex_wait_started_monotonic_ms", control_mutex_wait_started_monotonic_ms},
              {"received_at_utc_ms", control_mutex_acquired_at_utc_ms},
              {"control_mutex_acquired_at_utc_ms", control_mutex_acquired_at_utc_ms},
              {"control_mutex_acquired_monotonic_ms", control_mutex_acquired_monotonic_ms},
              {"control_mutex_wait_ms", std::max<std::int64_t>(
                                            0,
                                            control_mutex_acquired_monotonic_ms -
                                                control_mutex_wait_started_monotonic_ms)},
              {"callback_to_mutex_acquired_ms", std::max<std::int64_t>(
                                                      0,
                                                      control_mutex_acquired_monotonic_ms -
                                                          callback_entered_monotonic_ms)},
              {"receive_apply_invoked", receive_apply_invoked},
              {"receive_apply_started_at_utc_ms", receive_apply_started_at_utc_ms
                                                       ? Json(*receive_apply_started_at_utc_ms)
                                                       : Json(nullptr)},
              {"receive_apply_started_monotonic_ms", receive_apply_started_monotonic_ms
                                                       ? Json(*receive_apply_started_monotonic_ms)
                                                       : Json(nullptr)},
              {"receive_apply_completed_at_utc_ms", receive_apply_completed_at_utc_ms
                                                         ? Json(*receive_apply_completed_at_utc_ms)
                                                         : Json(nullptr)},
              {"receive_apply_completed_monotonic_ms", receive_apply_completed_monotonic_ms
                                                         ? Json(*receive_apply_completed_monotonic_ms)
                                                         : Json(nullptr)},
              {"receive_apply_processing_ms",
               receive_apply_started_monotonic_ms && receive_apply_completed_monotonic_ms
                   ? Json(std::max<std::int64_t>(
                         0,
                         *receive_apply_completed_monotonic_ms -
                             *receive_apply_started_monotonic_ms))
                   : Json(nullptr)},
              {"control_path_completed_before_trace_at_utc_ms", completed_at_utc_ms},
              {"control_path_completed_before_trace_monotonic_ms", completed_monotonic_ms},
              {"control_path_processing_before_trace_ms", std::max<std::int64_t>(
                                                              0,
                                                              completed_monotonic_ms -
                                                                  callback_entered_monotonic_ms)},
              {"accepted", result != nullptr && result->accepted},
              {"reason", bounded_control_trace_text(reason)},
              {"requested_gear", bounded_control_trace_text(wire_requested_gear)},
              {"transport_effective_gear", bounded_control_trace_text(command.gear)},
              {"estop_gear_overridden",
               command.estop && wire_requested_gear != command.gear},
              {"requested_steering", command.steering},
              {"requested_throttle", command.throttle},
              {"requested_brake", command.brake},
              {"requested_estop", command.estop},
              {"warnings", std::move(warnings)},
          };
          if (result != nullptr && result->command) {
            record["effective_gear"] = bounded_control_trace_text(result->command->gear);
            record["effective_steering"] = result->command->steering;
            record["effective_throttle"] = result->command->throttle;
            record["effective_brake"] = result->command->brake;
            record["effective_estop"] = result->command->estop;
          }
          enqueue_control_trace(std::move(record));
        } catch (...) {
          note_control_trace_drop();
        }
      };
      if (stop_requested || control_inhibited ||
          !control_service_started || !control_service || (!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked())) {
        ++rejected_control_commands;
        const std::string_view reason = stop_requested
            ? "runtime_stop_requested"
            : control_inhibited
            ? "control_inhibited"
            : (!control_service_started || !control_service)
            ? "control_service_unavailable"
            : "control_link_not_open";
        result_message["reason"] = std::string(reason);
        lock.unlock();
        queue_control_trace(
            nullptr,
            reason,
            false,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            std::nullopt);
        return;
      }
      if (transport == ControlMessageTransport::DataChannel && control_channel != channel) return;
      if (message.contains("emergency_stop")) {
        if (config.runtime.experimental_direct_authority_max_ms <= 0) { result_message["reason"] = "experimental_stop_disabled"; return; }
        emergency_stop_receiver.observe_latched(control_service->safety_state() == SafetyState::Estop);
        const auto stop = emergency_stop_receiver.inspect(message, signaling.transport_mac_key(), direct_authority.reference(),
            current_attempt, transport == ControlMessageTransport::DataChannel, signaling.now_ms(), config.control.max_command_gap_ms);
        if (stop.action == detail::EmergencyStopReceiver::Action::Cached || stop.action == detail::EmergencyStopReceiver::Action::Pending) {
          if (stop.action == detail::EmergencyStopReceiver::Action::Cached) {
            latest_control_result = stop.cached;
            if (!native_feedback) wake_native_control_feedback();
            if (native_feedback) *native_feedback = stop.cached;
            if (control_link_open && control_channel) gst_webrtc_data_channel_send_string(control_channel, stop.cached.dump().c_str());
          }
          publish_result.publish = [] {}; return; // No service call, no watchdog/lease refresh.
        }
        if (stop.action != detail::EmergencyStopReceiver::Action::ApplyOnce) { ++rejected_control_commands; result_message["reason"] = stop.reason; return; }
        emergency_reserved = verified_stop_only = true;
      }
      if (!command.estop && config.runtime.experimental_direct_authority_max_ms > 0 && direct_authority.configured() &&
          !direct_authority.allows(message.value("direct_authority", Json(nullptr)), steady_now_ms())) {
        ++rejected_control_commands; result_message["reason"] = "direct_authority_unavailable"; return;
      }
      if (message.contains("control_transport") || message.contains("feedback_request") || control_transport_fence.negotiated()) {
        const auto decision = control_transport_fence.admit(command,
            message.contains("control_transport") ? &message.at("control_transport") : nullptr,
            transport == ControlMessageTransport::DataChannel ? detail::ControlPath::DataChannel : detail::ControlPath::Wss,
            current_attempt, signaling.now_ms(), signaling.control_lease_expiry(), config.control.max_command_gap_ms,
            direct_authority.configured() ? direct_authority.valid(steady_now_ms()) :
                (native_control_websocket_connected.load() && native_control_transport_cloud_capable.load()), verified_stop_only);
        result_message["reason"] = decision.reason;
        result_message["transport_admitted"] = decision.admitted;
        result_message["transport_selected"] = decision.admitted && message.contains("control_transport") &&
            message.at("control_transport").value("action", "") == "select";
        if (!decision.admitted) {
          ++rejected_control_commands;
          lock.unlock();
          queue_control_trace(nullptr, decision.reason, false,
              std::nullopt, std::nullopt, std::nullopt, std::nullopt);
          return;
        }
        if (decision.changed) {
          invalidate_native_control_trusted_gear_locked();
          control_service->note_transport_epoch_changed(signaling.now_ms());
          control_service->set_control_braking_wait(true, signaling.now_ms(), ControlRecoveryCause::ControlLink);
        }
      } else {
        result_message["transport_admitted"] = true;
      }
      if (!command.estop && config.runtime.experimental_direct_authority_max_ms > 0 && message.contains("feedback_request")) {
        const auto before = feedback_transport_fence.state();
        static_cast<void>(feedback_transport_fence.select(message.at("feedback_request"), direct_authority.reference(), current_attempt, control_status_seq));
        if (before != feedback_transport_fence.state()) {
          pending_control_status.clear();
          // Re-publish current snapshots with new status publication sequences;
          // original CAN/evidence timestamps remain unchanged.
          for (const auto& [kind, snapshot] : latest_feedback_status) {
            if (kind == "control_command_rejected") continue; // Event notification is not a fresh state snapshot.
            auto status = snapshot; status["control_status_seq"] = ++control_status_seq;
            send_control_status_locked(std::move(status));
          }
        }
      }
      if (!command.estop && !intent_fresh && !stale_safe_heartbeat) {
        native_control_stale_nonzero_intents_discarded_total.fetch_add(
            1,
            std::memory_order_relaxed);
        lock.unlock();
        queue_control_trace(
            nullptr,
            "stale_nonzero_intent_discarded",
            false,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            std::nullopt);
        return;
      }
      if (command.estop) {
        const auto estop_gear = native_control_estop_frozen_gear
            ? *native_control_estop_frozen_gear
            : native_control_last_accepted_fresh_gear.value_or(command.gear);
        if (command.gear != estop_gear) {
          native_control_estop_gear_overrides_total.fetch_add(
              1,
              std::memory_order_relaxed);
        }
        command.gear = estop_gear;
      }
      if (!command.estop) {
        const bool profile_active =
            control_service->session_control_profile().value("active", false);
        bool handshake_ready = false;
        const auto adapter_status = control_service->adapter_status();
        const bool mock_bench_bypass =
            config.field_safety.commissioning_mode == "bench" &&
            adapter_status.adapter_type == "mock";
        if (mock_bench_bypass) {
          handshake_ready = true;
        } else {
          try {
            handshake_ready = control_service->vcu_handshake_status().ready;
          } catch (...) {
            handshake_ready = false;
          }
        }
        if (!profile_active || !handshake_ready) {
          invalidate_native_control_trusted_gear_locked();
          if (!profile_active) {
            native_control_profile_not_ready_discards_total.fetch_add(
                1,
                std::memory_order_relaxed);
          } else {
            native_control_handshake_not_ready_discards_total.fetch_add(
                1,
                std::memory_order_relaxed);
          }
          const std::string_view reason = !profile_active
              ? "session_profile_not_ready"
              : "vcu_handshake_not_ready";
          result_message["reason"] = std::string(reason);
          // Bootstrap and pre-handshake neutral packets are transport liveness
          // only. Feeding them to receive_command would trigger
          // SessionProfileRequired safe-stop and clear the profile needed to
          // complete the handshake.
          lock.unlock();
          queue_control_trace(
              nullptr,
              reason,
              false,
              std::nullopt,
              std::nullopt,
              std::nullopt,
              std::nullopt);
          return;
        }
      }
      if (stale_safe_heartbeat) {
        const auto previous_accepted_monotonic_ms = native_control_last_accepted_monotonic_ms.load();
        const auto gap = previous_accepted_monotonic_ms > 0 && control_mutex_acquired_monotonic_ms >= previous_accepted_monotonic_ms
            ? control_mutex_acquired_monotonic_ms - previous_accepted_monotonic_ms : -1;
        const auto heartbeat_gate = neutral_heartbeat_gate(control_service->safety_state(),
            control_service->control_braking_wait(), gap, config.control.degraded_timeout_ms);
        if (heartbeat_gate == NeutralHeartbeatGate::InactiveState) {
          native_control_stale_safe_inactive_state_discards_total.fetch_add(
              1,
              std::memory_order_relaxed);
          lock.unlock();
          queue_control_trace(
              nullptr,
              "stale_safe_heartbeat_control_not_active",
              false,
              std::nullopt,
              std::nullopt,
              std::nullopt,
              std::nullopt);
          return;
        }
        if (heartbeat_gate == NeutralHeartbeatGate::NativeGap) {
          // Close the scheduling race in which the independent watchdog has
          // not yet observed an already-expired native packet gap. Otherwise
          // receive_command could advance to DEGRADED and immediately recover
          // it with this stale neutral packet in the same call.
          native_control_stale_safe_native_gap_discards_total.fetch_add(
              1,
              std::memory_order_relaxed);
          lock.unlock();
          queue_control_trace(
              nullptr,
              "stale_safe_heartbeat_native_gap_elapsed",
              false,
              std::nullopt,
              std::nullopt,
              std::nullopt,
              std::nullopt);
          return;
        }
        if (!native_control_last_accepted_fresh_gear ||
            command.gear != *native_control_last_accepted_fresh_gear) {
          native_control_stale_safe_untrusted_gear_discards_total.fetch_add(
              1,
              std::memory_order_relaxed);
          lock.unlock();
          queue_control_trace(
              nullptr,
              "stale_safe_heartbeat_gear_untrusted",
              false,
              std::nullopt,
              std::nullopt,
              std::nullopt,
              std::nullopt);
          return;
        }
        // Browser input freshness and native transport liveness are separate
        // safety signals. A lease-expired command may maintain (but never
        // establish or recover) CONTROL_ACTIVE only after the native sender
        // has forced every actuator request to exact zero and retained the
        // last gear accepted from fresh operator input. A real WSS/process gap
        // still enters DEGRADED/TIMEOUT_BRAKE and requires fresh neutral input.
        native_control_stale_safe_heartbeats_forwarded_total.fetch_add(
            1,
            std::memory_order_relaxed);
      }
      const auto received_at_ms = control_mutex_acquired_at_utc_ms;
      const auto receive_apply_started_at_utc_ms = signaling.now_ms();
      const auto receive_apply_started_monotonic_ms = steady_now_ms();
      ReceiveResult result;
      std::int64_t receive_apply_completed_at_utc_ms = 0;
      std::int64_t receive_apply_completed_monotonic_ms = 0;
      try {
        result = control_service->receive_command(command, received_at_ms);
        last_evaluated_control_seq = command.seq;
        last_evaluated_control_reason = result.reason;
        receive_apply_completed_at_utc_ms = signaling.now_ms();
        receive_apply_completed_monotonic_ms = steady_now_ms();
      } catch (...) {
        const auto completed_at_utc_ms = signaling.now_ms();
        const auto completed_monotonic_ms = steady_now_ms();
        // receive_command validates token/sequence before latching ESTOP, but
        // the subsequent physical apply_safe_stop may throw. Freeze the chosen
        // gear when that outer ESTOP latch is observable so a later ESTOP
        // cannot rewrite it; an unauthenticated/replayed ESTOP never reaches
        // SafetyState::Estop and therefore cannot poison this state.
        if (command.estop && !native_control_estop_frozen_gear &&
            control_service &&
            control_service->safety_state() == SafetyState::Estop) {
          native_control_estop_frozen_gear = command.gear;
          native_control_estop_gear_freezes_total.fetch_add(
              1,
              std::memory_order_relaxed);
          native_control_estop_gear_freezes_after_apply_error_total.fetch_add(
              1,
              std::memory_order_relaxed);
        }
        lock.unlock();
        queue_control_trace(
            nullptr,
            "receive_apply_exception",
            true,
            receive_apply_started_at_utc_ms,
            receive_apply_started_monotonic_ms,
            completed_at_utc_ms,
            completed_monotonic_ms);
        throw;
      }
      std::uint64_t rearm_status_seq = 0;
      if (config.runtime.control_log_commands &&
          (result.reason == "command_gap_exceeded" ||
           result.issue_code == "control_input_rearm_required")) {
        const auto timing = control_service->control_timing(received_at_ms);
        enqueue_control_trace({{"stage", "control_timing_decision"}, {"session_id", command.session_id},
                               {"vehicle_id", command.vehicle_id}, {"seq", command.seq},
                               {"reason", result.reason}, {"control_timing", timing}});
      }
      if (result.accepted && result.command) {
        const auto accepted_count = ++accepted_control_commands;
        if (command.estop && !native_control_estop_frozen_gear) {
          native_control_estop_frozen_gear = command.gear;
          native_control_estop_gear_freezes_total.fetch_add(
              1,
              std::memory_order_relaxed);
        } else if (!command.estop && intent_fresh) {
          native_control_last_accepted_fresh_gear = result.command->gear;
          native_control_fresh_gear_updates_total.fetch_add(
              1,
              std::memory_order_relaxed);
        }
        if (stale_safe_heartbeat) {
          native_control_stale_safe_heartbeats_accepted_total.fetch_add(
              1,
              std::memory_order_relaxed);
        }
        last_control_received_at_ms = received_at_ms;
        last_accepted_control_seq = command.seq;
        native_control_last_accepted_monotonic_ms =
            control_mutex_acquired_monotonic_ms;
        if (accepted_count == 1 || accepted_count % 100 == 0) {
          std::cout << Json({
                           {"event", "vehicle_native_control_progress"},
                           {"event_at_utc_ms", received_at_ms},
                           {"vehicle_id", config.vehicle_id},
                           {"driver_id", signaling.driver_id()},
                           {"session_id", signaling.session_id()},
                           {"transport", transport_name},
                           {"accepted_commands", accepted_count},
                           {"rejected_commands", rejected_control_commands.load()},
                       }).dump()
                    << '\n';
        }
      } else {
        ++rejected_control_commands;
        const auto now_ms = signaling.now_ms();
        if (!result.issue_code.empty()) {
          rearm_status_seq = send_control_command_rejected_locked(command.seq, intent_seq, result.issue_code);
        }
        if (result.reason != last_control_rejection_reason ||
            !last_control_rejection_log_ms ||
            now_ms - *last_control_rejection_log_ms >= 5000) {
          last_control_rejection_reason = result.reason;
          last_control_rejection_log_ms = now_ms;
          const bool feedback_problem =
              result.reason == "can_feedback_missing" ||
              result.reason == "can_feedback_poll_failed";
          const auto diagnostic_issue_code = result.issue_code.empty()
              ? (feedback_problem
                     ? std::string("vcu_feedback_blocks_control")
                     : std::string("control_command_rejected"))
              : result.issue_code;
          emit_diagnostic(
              "vehicle_control_command_rejected",
              diagnostic_issue_code,
              feedback_problem ? "vcu_feedback_gate" : "control_validation",
              result.reason,
              result.issue_code == "vcu_drive_gear_change_moving_or_stale"
                  ? "Stop the vehicle, restore fresh speed and gear feedback, release the direction control, and select the intended gear again."
                  : result.issue_code == "control_input_rearm_required"
                  ? "Send fresh zero-traction/zero-steering input in the current gear, then release and press the controls again."
                  : feedback_problem
                  ? "Inspect VCU feedback freshness and the VCU JSONL log before requesting control."
                  : "Inspect command identity, sequence, timing, token, and configured safety limits.",
              true,
              {{"reason", result.reason},
               {"transport", transport_name},
               {"safety_action",
                result.issue_code == "vcu_drive_gear_change_moving_or_stale"
                    ? "traction_withdrawn_retained_gear"
                    : result.issue_code == "control_input_rearm_required"
                    ? "fresh_neutral_input_requested"
                    : "local_full_stop"}});
        }
      }
      observe_control_hard_stop_locked(received_at_ms);
      control_transport_fence.note_legacy_sequence(command.seq);
      result_message["accepted"] = result.accepted;
      result_message["reason"] = result.reason;
      result_message["rearm_required"] = result.issue_code == "control_input_rearm_required";
      result_message["control_status_seq"] = rearm_status_seq;
      if (native_feedback && signaling.transport_mac_key().size() < 32) {
        *native_feedback = {{"session_id", command.session_id}, {"vehicle_id", command.vehicle_id},
            {"driver_id", command.driver_id}, {"command_seq", command.seq}, {"intent_seq", intent_seq},
            {"accepted", result.accepted}, {"rearm_required", result.issue_code == "control_input_rearm_required"},
            {"control_status_seq", rearm_status_seq}};
      }
      lock.unlock();
      queue_control_trace(
          &result,
          result.reason,
          true,
          receive_apply_started_at_utc_ms,
          receive_apply_started_monotonic_ms,
          receive_apply_completed_at_utc_ms,
          receive_apply_completed_monotonic_ms);
    } catch (const std::exception& error) {
      ++rejected_control_commands;
      std::cout << Json({
                       {"event", "vehicle_control_message_rejected"},
                       {"event_at_utc_ms", signaling.now_ms()},
                       {"vehicle_id", config.vehicle_id},
                       {"session_id", signaling.session_id()},
                       {"transport", transport_name},
                       {"reason", "invalid_control_message"},
                       {"error", error.what()},
                   }).dump()
                << '\n';
    }
  }

void VehicleMediaRuntime::Impl::note_native_control_transport_error(
    std::string_view error,
    bool protocol_error) noexcept {
    const auto total =
        native_control_transport_errors_total.fetch_add(1, std::memory_order_relaxed) + 1;
    const auto consecutive =
        native_control_transport_consecutive_errors.fetch_add(1, std::memory_order_relaxed) + 1;
    if (protocol_error) {
      native_control_protocol_errors_total.fetch_add(1, std::memory_order_relaxed);
    }
    const auto error_at_ms = signaling.now_ms();
    native_control_transport_last_error_at_ms.store(error_at_ms, std::memory_order_relaxed);
    // An uncertain connection or protocol boundary invalidates every ordinary
    // command timestamped at or before it. The reconnect path therefore never
    // applies a retained command as catch-up traffic. ESTOP remains exempt.
    native_control_command_freshness_cutoff_at_ms.store(
        error_at_ms,
        std::memory_order_relaxed);
    native_control_websocket_connected.store(false, std::memory_order_relaxed);
    const auto now_monotonic_ms = steady_now_ms();
    const auto last_log_ms =
        native_control_transport_last_error_log_monotonic_ms.load(
            std::memory_order_relaxed);
    if (last_log_ms != 0 &&
        now_monotonic_ms - last_log_ms < kNativeControlDiagnosticInterval.count()) {
      return;
    }
    native_control_transport_last_error_log_monotonic_ms.store(
        now_monotonic_ms,
        std::memory_order_relaxed);
    try {
      emit_diagnostic(
          "vehicle_native_control_websocket_failed",
          protocol_error
              ? "native_control_websocket_protocol_failed"
              : "native_control_websocket_connection_failed",
          "native_control_signaling",
          error,
          "Check signaling-server reachability and protocol compatibility; the independent vehicle watchdog will withdraw traction if fresh commands do not resume.",
          true,
          {{"transport", "native_signaling_websocket"},
           {"protocol_error", protocol_error},
           {"consecutive_errors", consecutive},
           {"errors_total", total},
           {"safety_action", "local_watchdog_safe_stop"}});
    } catch (...) {
      // Observability must not terminate the receiver or watchdog threads.
    }
  }

void VehicleMediaRuntime::Impl::handle_native_control_websocket_envelope(
    WebSocketClient& websocket,
    const Json& envelope) {
    Json native_feedback = Json::object();
    const auto envelope_received_at_utc_ms = signaling.now_ms();
    const auto envelope_received_monotonic_ms = steady_now_ms();
    if (!envelope.is_object()) {
      throw std::invalid_argument("native control WebSocket envelope must be an object");
    }
    const auto event = envelope.value("event", "");
    if (event == "signaling_authority_lost") {
      std::lock_guard lock(control_mutex);
      if (direct_authority.configured()) {
        if (direct_authority.observe_authenticated_cloud_denial(envelope, native_control_websocket_authority_scope)) {
          brake_direct_authority_locked();
        }
        return; // A stale/duplicate denial also must not become a new connection fault.
      }
    }
    if (envelope.contains("error")) {
      // A cloud-declared rejection is not an absent/unreachable transport.
      { std::lock_guard lock(control_mutex);
        auto denial = envelope; denial["event"] = "signaling_authority_lost";
        if (direct_authority.observe_authenticated_cloud_denial(denial, native_control_websocket_authority_scope)) {
          brake_direct_authority_locked();
        }
      }
      throw std::runtime_error(
          envelope.value("error", "native control WebSocket was rejected"));
    }
    if (event == "control_authority_lease") {
      signaling.observe_lease(envelope.at("expires_at_utc_ms").get<std::int64_t>());
      return;
    }
    if (event == "signaling_delivery_acknowledged") {
      native_control_delivery_acknowledgements_total.fetch_add(
          1,
          std::memory_order_relaxed);
      return;
    }
    if (event != "signaling_messages") {
      throw std::invalid_argument(
          "native control WebSocket returned an unexpected event");
    }
    const auto delivery_cursor =
        envelope.at("delivery_cursor").get<std::uint64_t>();
    if (delivery_cursor == 0) {
      throw std::invalid_argument(
          "native control WebSocket delivery cursor must be positive");
    }
    const auto& messages = envelope.at("messages");
    if (!messages.is_array() || messages.empty()) {
      throw std::invalid_argument(
          "native control WebSocket messages must be a non-empty array");
    }

    native_control_websocket_envelopes_total.fetch_add(1, std::memory_order_relaxed);
    native_control_websocket_messages_total.fetch_add(
        messages.size(),
        std::memory_order_relaxed);
    std::optional<Json> newest;
    std::optional<Json> newest_estop;
    std::uint64_t newest_cursor = 0;
    std::uint64_t newest_estop_cursor = 0;
    std::size_t valid_messages = 0;
    std::string first_protocol_issue;
    for (const auto& message : messages) {
      try {
        if (!message.is_object() ||
            message.value("type", "") != "control_command") {
          throw std::invalid_argument("unexpected message type");
        }
        const auto message_cursor =
            message.at("delivery_cursor").get<std::uint64_t>();
        if (message_cursor == 0 || message_cursor > delivery_cursor) {
          throw std::invalid_argument("invalid message delivery cursor");
        }
        const auto& payload = message.at("payload");
        if (!payload.is_object()) {
          throw std::invalid_argument("control payload must be an object");
        }
        const auto command = ControlCommand::from_json(payload);
        const auto intent_seq = payload.at("intent_seq").get<std::uint64_t>();
        if (intent_seq == 0) {
          throw std::invalid_argument("intent_seq must be positive");
        }
        if (!payload.contains("intent_fresh") ||
            !payload.at("intent_fresh").is_boolean()) {
          throw std::invalid_argument("intent_fresh must be a boolean");
        }
        ++valid_messages;
        if (message_cursor >= newest_cursor) {
          newest = message;
          newest_cursor = message_cursor;
        }
        if (command.estop && message_cursor >= newest_estop_cursor) {
          newest_estop = message;
          newest_estop_cursor = message_cursor;
        }
      } catch (const std::exception& error) {
        if (first_protocol_issue.empty()) first_protocol_issue = error.what();
      }
    }
    const auto selected = newest_estop ? newest_estop : newest;
    if (!selected) {
      throw std::invalid_argument(
          first_protocol_issue.empty()
              ? "native control WebSocket contained no valid control command"
              : "invalid native control WebSocket message: " + first_protocol_issue);
    }
    if (valid_messages > 1) {
      native_control_websocket_superseded_messages_total.fetch_add(
          valid_messages - 1,
          std::memory_order_relaxed);
    }
    if (!first_protocol_issue.empty() && !newest_estop) {
      // A protocol-anomalous batch cannot authorize ordinary actuation. Only
      // a valid ESTOP is allowed to cross that error boundary below.
      throw std::invalid_argument(
          "native control WebSocket contained an invalid sibling message: " +
          first_protocol_issue);
    }

    const auto& payload = selected->at("payload");
    const auto command_sent_at_ms =
        payload.at("sent_at_utc_ms").get<std::int64_t>();
    const auto replay_cutoff_ms =
        native_control_command_freshness_cutoff_at_ms.load(
            std::memory_order_relaxed);
    if (!payload.value("estop", false) && replay_cutoff_ms > 0 &&
        command_sent_at_ms <= replay_cutoff_ms) {
      native_control_websocket_post_error_discards_total.fetch_add(
          1,
          std::memory_order_relaxed);
      if (config.runtime.control_log_commands) {
        try {
          enqueue_control_trace({
              {"stage", "post_transport_error_discarded"},
              {"protocol_version", payload.value("protocol_version", "")},
              {"vehicle_id", bounded_control_trace_text(payload.value("vehicle_id", ""))},
              {"driver_id", bounded_control_trace_text(payload.value("driver_id", ""))},
              {"session_id", bounded_control_trace_text(payload.value("session_id", ""))},
              {"trace_session_id", bounded_control_trace_text(payload.value("session_id", ""))},
              {"transport", "native_signaling_websocket"},
              {"seq", payload.value("seq", std::uint64_t{0})},
              {"intent_seq", payload.value("intent_seq", std::uint64_t{0})},
              {"delivery_cursor", selected->value("delivery_cursor", std::uint64_t{0})},
              {"sent_at_utc_ms", command_sent_at_ms},
              {"cloud_queued_at_utc_ms", selected->value("queued_at_utc_ms", std::int64_t{0})},
              {"vehicle_envelope_received_at_utc_ms", envelope_received_at_utc_ms},
              {"vehicle_envelope_received_monotonic_ms", envelope_received_monotonic_ms},
              {"accepted", false},
              {"reason", "post_transport_error_freshness_cutoff"},
          });
        } catch (...) {
          note_control_trace_drop();
        }
      }
    } else {
      const NativeControlDeliveryTraceContext delivery_trace{
          selected->value("delivery_cursor", std::uint64_t{0}),
          selected->value("queued_at_utc_ms", std::int64_t{0}),
          envelope_received_at_utc_ms,
          envelope_received_monotonic_ms,
          messages.size(),
          valid_messages,
          valid_messages > 0 ? valid_messages - 1 : 0,
      };
      handle_control_message(
          nullptr,
          payload.dump(),
          ControlMessageTransport::NativeSignaling,
          &delivery_trace, &native_feedback);
    }

    // Acknowledge the delivered view even when its ordinary command was
    // intentionally discarded. This prevents reconnect from replaying an old
    // mailbox entry; a newer controller sample is required to resume control.
    const auto ack_send_started_at_utc_ms = signaling.now_ms();
    const auto ack_send_started_monotonic_ms = steady_now_ms();
    try {
      Json delivery_ack = {{"event", "signaling_delivery_ack"},
                           {"delivery_cursor", delivery_cursor},
                           {"trace_session_id", payload.value("session_id", "")},
                           {"seq", payload.value("seq", std::uint64_t{0})},
                           {"intent_seq", payload.value("intent_seq", std::uint64_t{0})}};
      if (!native_feedback.empty()) delivery_ack["control_feedback"] = native_feedback;
      send_native_control_json(websocket, delivery_ack, "delivery_ack");
    } catch (const std::exception& error) {
      if (config.runtime.control_log_commands) {
        try {
          enqueue_control_trace({
              {"stage", "delivery_ack_send_failed"},
              {"vehicle_id", bounded_control_trace_text(config.vehicle_id)},
              {"driver_id", bounded_control_trace_text(payload.value("driver_id", ""))},
              {"session_id", bounded_control_trace_text(payload.value("session_id", ""))},
              {"trace_session_id", bounded_control_trace_text(payload.value("session_id", ""))},
              {"seq", payload.value("seq", std::uint64_t{0})},
              {"intent_seq", payload.value("intent_seq", std::uint64_t{0})},
              {"delivery_cursor", delivery_cursor},
              {"vehicle_ack_send_started_at_utc_ms", ack_send_started_at_utc_ms},
              {"vehicle_ack_send_started_monotonic_ms", ack_send_started_monotonic_ms},
              {"vehicle_ack_send_failed_at_utc_ms", signaling.now_ms()},
              {"vehicle_ack_send_failed_monotonic_ms", steady_now_ms()},
              {"error", bounded_control_trace_text(error.what())},
          });
        } catch (...) {
          note_control_trace_drop();
        }
      }
      throw;
    }
    const auto ack_send_completed_at_utc_ms = signaling.now_ms();
    const auto ack_send_completed_monotonic_ms = steady_now_ms();
    if (config.runtime.control_log_commands) {
      try {
        Json acknowledgement_trace = {
            {"stage", "delivery_ack_sent"},
            {"vehicle_feedback_present", !native_feedback.empty()},
            {"vehicle_feedback_accepted", native_feedback.value("accepted", false)},
            {"vehicle_feedback_reason", bounded_control_trace_text(native_feedback.value("reason", "feedback_unavailable"))},
            {"vehicle_feedback_transport_admitted", native_feedback.value("transport_admitted", false)},
            {"vehicle_feedback_rearm_required", native_feedback.value("rearm_required", false)},
            {"vehicle_feedback_status_seq", native_feedback.value("control_status_seq", std::uint64_t{0})},
            {"vehicle_id", bounded_control_trace_text(config.vehicle_id)},
            {"driver_id", bounded_control_trace_text(payload.value("driver_id", ""))},
            {"session_id", bounded_control_trace_text(payload.value("session_id", ""))},
            {"trace_session_id", bounded_control_trace_text(payload.value("session_id", ""))},
            {"seq", payload.value("seq", std::uint64_t{0})},
            {"intent_seq", payload.value("intent_seq", std::uint64_t{0})},
            {"delivery_cursor", delivery_cursor},
            {"vehicle_ack_send_started_at_utc_ms", ack_send_started_at_utc_ms},
            {"vehicle_ack_send_started_monotonic_ms", ack_send_started_monotonic_ms},
            {"vehicle_ack_send_completed_at_utc_ms", ack_send_completed_at_utc_ms},
            {"vehicle_ack_send_completed_monotonic_ms", ack_send_completed_monotonic_ms},
            {"vehicle_ack_send_call_ms", std::max<std::int64_t>(
                                                    0,
                                                    ack_send_completed_monotonic_ms -
                                                        ack_send_started_monotonic_ms)},
        };
        try {
          auto transport = websocket.transport_diagnostics();
          transport["peer_is_loopback"] = transport.contains("peer_address")
              ? Json(is_loopback_bind_address(transport.at("peer_address").get<std::string>())) : Json(nullptr);
          transport.erase("peer_address");
          acknowledgement_trace["transport_after_ack_send"] = std::move(transport);
        } catch (...) { acknowledgement_trace["transport_sample_unavailable"] = true; }
        enqueue_control_trace(std::move(acknowledgement_trace));
      } catch (...) {
        note_control_trace_drop();
      }
    }
    native_control_delivery_acks_sent_total.fetch_add(1, std::memory_order_relaxed);
    native_control_websocket_last_message_at_ms.store(
        signaling.now_ms(),
        std::memory_order_relaxed);
    if (!first_protocol_issue.empty()) {
      // A valid ESTOP above is deliberately applied before an anomalous
      // sibling causes a freshness barrier and reconnect.
      throw std::invalid_argument(
          "native control WebSocket contained an invalid sibling message: " +
          first_protocol_issue);
    }
  }

void VehicleMediaRuntime::Impl::send_native_control_json(WebSocketClient& websocket, const Json& message, std::string_view operation) {
    const auto started = steady_now_ms();
    const auto trace_send = [&](bool completed) noexcept {
      const auto elapsed = steady_now_ms() - started;
      if (!config.runtime.control_log_commands || (completed && elapsed < 5)) return;
      try {
        auto transport = websocket.transport_diagnostics();
        transport.erase("peer_address");
        enqueue_control_trace({
            {"stage", completed ? "vehicle_feedback_send_slow" : "vehicle_feedback_send_failed"},
            {"session_id", signaling.session_id()}, {"trace_session_id", signaling.session_id()},
            {"operation", operation}, {"event_at_utc_ms", signaling.now_ms()},
            {"command_seq", message.value("command_seq", message.value("seq", std::uint64_t{0}))},
            {"result_seq", message.value("result_seq", std::uint64_t{0})},
            {"send_call_ms", elapsed},
            {"send_timeout_ms", kNativeControlWebSocketSendTimeout.count()},
            {"send_io", websocket.last_send_diagnostics()}, {"transport", std::move(transport)}});
      } catch (...) { note_control_trace_drop(); }
    };
    try { websocket.send_json(message, kNativeControlWebSocketSendTimeout); }
    catch (...) { trace_send(false); throw; }
    trace_send(true);
  }

bool VehicleMediaRuntime::Impl::wait_for_native_control_reconnect(
    std::stop_token stop_token,
    std::chrono::milliseconds delay) const noexcept {
    auto remaining = delay;
    while (remaining.count() > 0 && !stop_token.stop_requested() &&
           !stop_requested.load()) {
      const auto slice = std::min(remaining, std::chrono::milliseconds(25));
      std::this_thread::sleep_for(slice);
      remaining -= slice;
    }
    return !stop_token.stop_requested() && !stop_requested.load();
  }

void VehicleMediaRuntime::Impl::wake_native_control_feedback() noexcept {
    if (native_control_feedback_wakeup && !native_control_feedback_wakeup->notify())
      native_control_feedback_wakeup_failures_total.fetch_add(1, std::memory_order_relaxed);
    // A failed notification retains the original bounded receive timeout.
  }

void VehicleMediaRuntime::Impl::native_control_websocket_loop(std::stop_token stop_token) noexcept {
    std::stop_callback cancellation(stop_token, [this] { wake_native_control_feedback(); });
    auto reconnect_delay = kNativeControlReconnectInitialDelay;
    while (!stop_token.stop_requested() && !stop_requested.load()) {
      native_control_websocket_connection_attempts_total.fetch_add(
          1,
          std::memory_order_relaxed);
      try {
        WebSocketClient websocket(
            kNativeControlWebSocketConnectTimeout,
            config.cloud.resolve_entries,
            config.cloud.ca_bundle);
        websocket.enable_read_diagnostics(config.runtime.control_log_commands);
        { std::lock_guard lock(control_mutex); native_control_websocket_authority_scope = direct_authority.scope(); }
        websocket.connect(
            signaling.native_control_websocket_url(),
            signaling.native_control_websocket_headers());
        if (stop_token.stop_requested() || stop_requested.load()) break;
        native_control_transport_cloud_capable.store(signaling.transport_mac_key().size() >= 32 && websocket.response_header("x-mine-teleop-transport-capabilities") == detail::kControlTransportCapability);
        native_control_websocket_connected.store(true, std::memory_order_relaxed);
        std::uint64_t last_result_sent = 0;
        const auto connections =
            native_control_websocket_connections_total.fetch_add(
                1,
                std::memory_order_relaxed) +
            1;
        if (connections > 1) {
          native_control_websocket_reconnects_total.fetch_add(
              1,
              std::memory_order_relaxed);
        }
        native_control_transport_consecutive_errors.store(0, std::memory_order_relaxed);
        native_control_websocket_last_connected_at_ms.store(
            signaling.now_ms(),
            std::memory_order_relaxed);
        std::int64_t previous_receive_completed_ms = steady_now_ms();
        std::int64_t next_idle_diagnostic_ms = 0;
        while (!stop_token.stop_requested() && !stop_requested.load()) {
          if (native_control_transport_cloud_capable.load()) {
            Json result;
            std::map<std::string, Json> statuses;
            { std::lock_guard result_lock(control_mutex); result = latest_control_result; statuses.swap(pending_control_status); }
            std::vector<Json> ordered_status;
            for (const auto& [event, status] : statuses) { static_cast<void>(event); ordered_status.push_back(status); }
            // Raw VCU status also has a "status" object containing its details.
            std::sort(ordered_status.begin(), ordered_status.end(), [](const Json& left, const Json& right) {
              return (left.value("event", "") == "vehicle_control_status" ? left.at("status") : left).at("control_status_seq").get<std::uint64_t>() <
                  (right.value("event", "") == "vehicle_control_status" ? right.at("status") : right).at("control_status_seq").get<std::uint64_t>(); });
            for (const auto& status : ordered_status) {
              if (status.value("event", "") == "vehicle_control_status") send_native_control_json(websocket, status, "status");
              else send_native_control_json(websocket, {{"event", "vehicle_control_status"}, {"protocol", detail::kControlTransportCapability},
                  {"session_id", signaling.session_id()}, {"vehicle_id", config.vehicle_id}, {"driver_id", signaling.driver_id()},
                  {"status", status}}, "status");
            }
            if (result.is_object() && result.value("result_seq", std::uint64_t{0}) > last_result_sent) {
              send_native_control_json(websocket, result, "result");
              last_result_sent = result.at("result_seq").get<std::uint64_t>();
            }
          }
          const auto receive_started_ms = steady_now_ms();
          const auto received = websocket.receive_json(
              kNativeControlWebSocketReceiveTimeout, native_control_feedback_wakeup.get());
          const auto receive_completed_ms = steady_now_ms();
          if (received.status == WebSocketReceiveStatus::Notified)
            native_control_feedback_wakeups_total.fetch_add(1, std::memory_order_relaxed);
          if (stop_token.stop_requested() || stop_requested.load()) break;
          if (config.runtime.control_log_commands &&
              (received.status == WebSocketReceiveStatus::Message || receive_completed_ms >= next_idle_diagnostic_ms ||
               receive_started_ms - previous_receive_completed_ms >= 100)) {
            try {
            Json trace = {{"stage", "websocket_receive_loop"}, {"session_id", signaling.session_id()},
                                   {"vehicle_id", config.vehicle_id},
                                   {"connection_number", connections},
                                   {"websocket_request_id", websocket.response_header("x-request-id").substr(0, 128)},
                                   {"receive_started_monotonic_ms", receive_started_ms},
                                   {"receive_completed_monotonic_ms", receive_completed_ms},
                                   {"between_receive_calls_ms", std::max<std::int64_t>(0, receive_started_ms - previous_receive_completed_ms)},
                                   {"receive_wait_ms", receive_completed_ms - receive_started_ms},
                                   {"json_parse_ms", received.json_parse_ms},
                                   {"read_diagnostics", received.read_diagnostics},
                                   {"local_notification", received.status == WebSocketReceiveStatus::Notified},
                                   {"message_received", received.status == WebSocketReceiveStatus::Message}};
            try {
              const auto& envelope = received.message;
              if (envelope.is_object() && envelope.contains("delivery_cursor") && envelope.at("delivery_cursor").is_number_unsigned())
                trace["delivery_cursor"] = envelope.at("delivery_cursor");
              if (envelope.is_object() && envelope.contains("messages") && envelope.at("messages").is_array() &&
                  !envelope.at("messages").empty()) {
                const auto& message = envelope.at("messages").front();
                trace["envelope_message_count"] = envelope.at("messages").size();
                if (message.is_object() && message.contains("payload") && message.at("payload").is_object()) {
                  const auto& payload = message.at("payload");
                  if (payload.contains("seq") && payload.at("seq").is_number_unsigned()) trace["first_message_seq"] = payload.at("seq");
                }
              }
              auto transport = websocket.transport_diagnostics(std::chrono::seconds(1));
              if (!transport.is_null()) {
                transport["peer_is_loopback"] = transport.contains("peer_address")
                    ? Json(is_loopback_bind_address(transport.at("peer_address").get<std::string>())) : Json(nullptr);
                transport.erase("peer_address");
                trace["transport"] = std::move(transport);
              }
            } catch (...) { trace["transport_sample_unavailable"] = true; }
            enqueue_control_trace(std::move(trace));
            next_idle_diagnostic_ms = receive_completed_ms + 250;
            } catch (...) { note_control_trace_drop(); }
          }
          previous_receive_completed_ms = receive_completed_ms;
          if (received.status == WebSocketReceiveStatus::Timeout ||
              received.status == WebSocketReceiveStatus::Notified) continue;
          if (received.status == WebSocketReceiveStatus::Closed) {
            throw std::runtime_error("native control WebSocket closed");
          }
          handle_native_control_websocket_envelope(websocket, received.message);
          // A successful upgrade alone is not evidence of a healthy control
          // path: a peer or proxy can accept and immediately close repeatedly.
          // Reset backoff only after one valid control delivery was fully
          // processed (including its delivery ACK).
          if (received.message.value("event", "") == "signaling_messages") {
            reconnect_delay = kNativeControlReconnectInitialDelay;
          }
          native_control_transport_consecutive_errors.store(
              0,
              std::memory_order_relaxed);
        }
        native_control_websocket_connected.store(false, std::memory_order_relaxed);
      } catch (const HttpStatusError& error) {
        if (!stop_token.stop_requested() && !stop_requested.load()) {
          if (!detail::transient_cloud_failure(error)) {
            std::lock_guard lock(control_mutex);
            if (direct_authority.observe_authenticated_cloud_denial({{"event", "signaling_authority_lost"}}, native_control_websocket_authority_scope)) {
              brake_direct_authority_locked();
            }
          }
          note_native_control_transport_error(error.what(), false);
        }
      } catch (const std::invalid_argument& error) {
        if (!stop_token.stop_requested() && !stop_requested.load()) {
          note_native_control_transport_error(error.what(), true);
        }
      } catch (const std::exception& error) {
        if (!stop_token.stop_requested() && !stop_requested.load()) {
          note_native_control_transport_error(error.what(), false);
        }
      } catch (...) {
        if (!stop_token.stop_requested() && !stop_requested.load()) {
          note_native_control_transport_error(
              "unknown native control WebSocket failure",
              false);
        }
      }
      native_control_websocket_connected.store(false, std::memory_order_relaxed);
      if (!wait_for_native_control_reconnect(stop_token, reconnect_delay)) break;
      reconnect_delay = std::min(
          reconnect_delay * 2,
          kNativeControlReconnectMaximumDelay);
    }
    native_control_websocket_connected.store(false, std::memory_order_relaxed);
  }

void VehicleMediaRuntime::Impl::native_control_watchdog_loop(std::stop_token stop_token) noexcept {
    auto next_tick = std::chrono::steady_clock::now();
    while (!stop_token.stop_requested() && !stop_requested.load()) {
      const auto before_wait = std::chrono::steady_clock::now();
      if (before_wait < next_tick) std::this_thread::sleep_until(next_tick);
      if (stop_token.stop_requested() || stop_requested.load()) break;
      next_tick += kNativeControlWatchdogInterval;
      native_control_watchdog_ticks_total.fetch_add(1, std::memory_order_relaxed);
      try {
        enforce_control_recovery();
        tick_control_service();
      } catch (...) {
        // tick_control_service owns its fail-safe shutdown and diagnostics.
      }
      const auto completed = std::chrono::steady_clock::now();
      if (completed > next_tick) {
        const auto overdue_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(completed - next_tick)
                .count();
        const auto skipped =
            overdue_ms / kNativeControlWatchdogInterval.count() + 1;
        native_control_watchdog_skipped_intervals_total.fetch_add(
            static_cast<std::uint64_t>(skipped),
            std::memory_order_relaxed);
        next_tick += kNativeControlWatchdogInterval * skipped;
      }
    }
  }

void VehicleMediaRuntime::Impl::time_sync_loop(std::stop_token stop_token) noexcept {
    while (!stop_token.stop_requested() && !stop_requested.load()) {
      const auto poll_ms = signaling.time_sync_status().acceptable(config.field_safety.max_time_sync_uncertainty_ms) ? 500 : 100;
      if (!wait_for_native_control_reconnect(stop_token, std::chrono::milliseconds(poll_ms))) break;
      if (!signaling.time_sync_refresh_due(config.field_safety.time_sync_interval_ms)) continue;
      const auto started = steady_now_ms();
      std::string error;
      Json http_failure;
      Json sample_failure;
      try {
        static_cast<void>(signaling.synchronize_time(config.field_safety.time_sync_samples,
                                                    config.field_safety.max_time_sync_uncertainty_ms));
      } catch (const std::exception& failure) {
        signaling.mark_time_sync_failed();
        error = std::string(failure.what()).substr(0, 512);
        if (const auto* transport = dynamic_cast<const HttpTransportError*>(&failure)) http_failure = transport->timing();
        if (const auto* sample = dynamic_cast<const TimeSyncSampleError*>(&failure)) { sample_failure = sample->diagnostics(); http_failure = sample_failure.value("http_failure", Json(nullptr)); }
      }
      try {
        enforce_control_recovery();
        enqueue_control_trace({{"stage", "time_sync_refresh"}, {"session_id", signaling.session_id()},
            {"duration_ms", steady_now_ms() - started}, {"time_sync", signaling.time_sync_status().to_json(true)},
            {"error", error}, {"http_failure", std::move(http_failure)}, {"sample_failure", std::move(sample_failure)}, {"safety_action", "recovery_guard_owns_control"}});
      } catch (const std::exception& failure) {
        set_pipeline_error(failure.what(), "control_recovery_brake_failed", "control_recovery",
                           "Keep the vehicle stopped and inspect the adapter/CAN failure.", false);
      }
    }
  }

void VehicleMediaRuntime::Impl::start_native_control_transport() {
    if (stop_requested.load()) return;
    if (native_control_websocket_thread.joinable() ||
        native_control_watchdog_thread.joinable() || time_sync_worker.joinable()) {
      throw std::logic_error("native control transport threads are already running");
    }
    // Media-only deployments still refresh their capture timestamp clock.
    time_sync_worker = std::jthread([this](std::stop_token token) { time_sync_loop(token); });
    if (!config.runtime.control_enabled) return;
    if (config.runtime.experimental_direct_authority_max_ms > 0 && !signaling.direct_authority_configuration().is_null()) {
      const auto& authority = signaling.direct_authority_configuration();
      if (!authority.is_object() || authority.value("protocol", "") != detail::kDirectAuthorityCapability ||
          authority.at("maximum_duration_ms").get<int>() > config.runtime.experimental_direct_authority_max_ms ||
          config.runtime.experimental_direct_authority_max_ms > detail::kMaxDirectAuthorityLeaseMs)
        throw std::invalid_argument("direct authority capability/budget mismatch");
      signaling.bound_direct_session_requests(authority.at("maximum_duration_ms").get<int>());
      direct_authority.configure(authority.at("issuer").get<std::string>(), config.vehicle_id, signaling.driver_id(), signaling.session_id(),
          authority.at("connection_generation").get<std::uint64_t>(), authority.at("maximum_duration_ms").get<int>());
      direct_authority_stop_failed = false;
      direct_authority_worker = std::jthread([this](std::stop_token token) { direct_authority_loop(token); });
    }
    {
      std::lock_guard lock(control_mutex);
      native_control_last_accepted_fresh_gear.reset();
      native_control_estop_frozen_gear.reset();
      native_control_last_accepted_monotonic_ms = 0;
    }
    native_control_transport_consecutive_errors.store(0, std::memory_order_relaxed);
    native_control_command_freshness_cutoff_at_ms.store(
        signaling.now_ms(),
        std::memory_order_relaxed);
    native_control_watchdog_thread = std::jthread(
        [this](std::stop_token stop_token) {
          native_control_watchdog_loop(stop_token);
        });
    try {
      native_control_websocket_thread = std::jthread(
          [this](std::stop_token stop_token) {
            native_control_websocket_loop(stop_token);
          });
    } catch (...) {
      stop_native_control_transport_threads();
      throw;
    }
  }

void VehicleMediaRuntime::Impl::stop_native_control_transport_threads() {
    if (direct_authority_worker.joinable()) direct_authority_worker.request_stop();
    if (time_sync_worker.joinable()) time_sync_worker.request_stop();
    if (native_control_websocket_thread.joinable()) {
      native_control_websocket_thread.request_stop();
    }
    if (native_control_watchdog_thread.joinable()) {
      native_control_watchdog_thread.request_stop();
    }
    if (native_control_websocket_thread.joinable()) {
      native_control_websocket_thread.join();
    }
    if (native_control_watchdog_thread.joinable()) {
      native_control_watchdog_thread.join();
    }
    if (time_sync_worker.joinable()) time_sync_worker.join();
    if (direct_authority_worker.joinable()) direct_authority_worker.join();
  }

// Caller owns control_mutex. A failed physical stop never escapes a worker
// catch or becomes a claimed success; the existing tick fault path closes it.
void VehicleMediaRuntime::Impl::brake_direct_authority_locked() noexcept {
    try {
      invalidate_native_control_trusted_gear_locked();
      if (control_service_started && control_service)
        control_service->set_control_braking_wait(true, signaling.now_ms(), ControlRecoveryCause::ControlLink);
    } catch (...) {
      direct_authority.revoke(); direct_authority_stop_failed = true;
    }
  }

void VehicleMediaRuntime::Impl::mark_direct_authority_worker_failed() noexcept {
    try {
      std::lock_guard lock(control_mutex);
      direct_authority.revoke(); direct_authority_stop_failed = true;
      invalidate_native_control_trusted_gear_locked();
    } catch (...) { control_inhibited.store(true); }
  }

void VehicleMediaRuntime::Impl::direct_authority_loop(std::stop_token token) noexcept {
    try {
    const auto duration = signaling.direct_authority_configuration().at("maximum_duration_ms").get<int>();
    std::int64_t next_attempt_ms = 0;
    while (!token.stop_requested() && !stop_requested.load()) {
      bool due;
      { std::lock_guard lock(control_mutex); due = direct_authority.renewal_due(steady_now_ms()) && steady_now_ms() >= next_attempt_ms; }
      if (due) {
        const auto nonce = random_token(12);
        try {
          std::uint64_t retired_epoch = 0;
          { std::lock_guard lock(control_mutex);
            if (!direct_authority.valid(steady_now_ms()) && direct_authority.reference().is_object()) retired_epoch = direct_authority.reference().value("authority_epoch", std::uint64_t{0});
            direct_authority.begin_request(nonce, steady_now_ms()); }
          next_attempt_ms = steady_now_ms() + duration / 3;
          const auto response = signaling.renew_direct_authority(nonce, config.runtime.experimental_direct_authority_max_ms, retired_epoch);
          const auto control_lease_expiry = detail::direct_authority_control_lease_expiry(response);
          std::lock_guard lock(control_mutex);
          const auto revision = direct_authority.rearm_revision();
          const bool accepted = direct_authority.accept_authenticated_cloud(response, steady_now_ms());
          if (accepted) { signaling.observe_lease(control_lease_expiry); next_attempt_ms = 0; }
          // A delayed or conservatively expired response grants nothing. The
          // next authenticated request retires the observed expired epoch;
          // only a new epoch can recover the vehicle after that boundary.
          if (accepted && revision != direct_authority.rearm_revision() && control_service_started && control_service) {
            brake_direct_authority_locked();
          }
        } catch (const HttpStatusError& error) {
          // An authenticated denial is a revocation, never a network grace.
          if (error.status() == 401 || error.status() == 403 || error.status() == 404 || error.status() == 409) {
            std::lock_guard lock(control_mutex); direct_authority.revoke();
            brake_direct_authority_locked();
          }
        } catch (const HttpTransportError&) {
          // No refresh. The independent watchdog enforces the old deadline.
        } catch (const std::exception&) {
          std::lock_guard lock(control_mutex); direct_authority.revoke();
          brake_direct_authority_locked();
        }
      }
      // Existing watchdog cadence, not a cloud liveness heartbeat/deadline.
      std::this_thread::sleep_for(kNativeControlWatchdogInterval);
    }
    } catch (...) { mark_direct_authority_worker_failed(); }
  }

std::uint64_t VehicleMediaRuntime::Impl::send_control_command_rejected_locked(
    std::uint64_t command_seq,
    std::uint64_t intent_seq,
    std::string_view issue_code) {
    const std::string stable_issue_code =
        issue_code == "vcu_drive_gear_change_moving_or_stale"
        ? "vcu_drive_gear_change_moving_or_stale"
        : issue_code == "control_input_rearm_required"
        ? "control_input_rearm_required"
        : "vcu_control_apply_rejected";
    const auto timestamp_ms = signaling.now_ms();
    if (stable_issue_code == last_control_rejection_status_issue_code &&
        last_control_rejection_status_ms &&
        timestamp_ms - *last_control_rejection_status_ms < 500) {
      return last_control_rejection_status_seq;
    }
    last_control_rejection_status_issue_code = stable_issue_code;
    last_control_rejection_status_ms = timestamp_ms;
    const auto payload = Json({
        {"event", "control_command_rejected"},
        {"protocol_version", kProtocolVersion},
        {"vehicle_id", config.vehicle_id},
        {"driver_id", signaling.driver_id()},
        {"session_id", signaling.session_id()},
        {"control_status_seq", last_control_rejection_status_seq = ++control_status_seq},
        {"command_seq", command_seq},
        {"intent_seq", intent_seq},
        {"accepted", false},
        {"issue_code", stable_issue_code},
    });
    send_control_status_locked(payload);
    return last_control_rejection_status_seq;
  }

void VehicleMediaRuntime::Impl::send_vcu_handshake_status(std::string_view result) {
    std::lock_guard lock(control_mutex);
    send_vcu_handshake_status_locked(result);
  }

void VehicleMediaRuntime::Impl::send_control_status_locked(Json message) {
    if (config.runtime.experimental_direct_authority_max_ms > 0) {
      const auto kind = message.value("event", "");
      if (kind != "vehicle_telemetry" && kind != "vcu_handshake_status" && kind != "session_control_profile_status" && kind != "control_command_rejected") return;
      if ((message.contains("session_id") && message.at("session_id") != signaling.session_id()) ||
          (message.contains("vehicle_id") && message.at("vehicle_id") != config.vehicle_id) ||
          (message.contains("driver_id") && message.at("driver_id") != signaling.driver_id())) return;
      message["session_id"] = signaling.session_id(); message["vehicle_id"] = config.vehicle_id; message["driver_id"] = signaling.driver_id();
      latest_feedback_status[kind] = message;
      if (feedback_transport_fence.negotiated()) {
        Json wrapper = {{"event", "vehicle_control_status"}, {"protocol", detail::kControlTransportCapability},
            {"session_id", signaling.session_id()}, {"vehicle_id", config.vehicle_id}, {"driver_id", signaling.driver_id()},
            {"feedback_transport", feedback_transport_fence.state()}, {"status", std::move(message)}};
        wrapper["vehicle_mac"] = detail::transport_message_mac(wrapper, signaling.transport_mac_key(), true);
        if (feedback_transport_fence.path() == detail::ControlPath::DataChannel && control_channel && control_link_open)
          gst_webrtc_data_channel_send_string(control_channel, wrapper.dump().c_str());
        else if (feedback_transport_fence.path() == detail::ControlPath::Wss) {
          pending_control_status[kind] = std::move(wrapper);
          wake_native_control_feedback();
        }
        return;
      }
    }
    if (control_channel != nullptr && control_link_open &&
        (!control_transport_fence.negotiated() || control_transport_fence.path() == detail::ControlPath::DataChannel)) {
      gst_webrtc_data_channel_send_string(control_channel, message.dump().c_str());
    } else if (control_transport_fence.negotiated() || cloud_control_authority_live_locked()) {
      if ((message.contains("session_id") && message.at("session_id") != signaling.session_id()) ||
          (message.contains("vehicle_id") && message.at("vehicle_id") != config.vehicle_id) ||
          (message.contains("driver_id") && message.at("driver_id") != signaling.driver_id())) return;
      const auto event = message.value("event", "unknown");
      pending_control_status[event] = std::move(message);
      wake_native_control_feedback();
    }
  }

void VehicleMediaRuntime::Impl::send_latest_vehicle_telemetry_locked() {
    if ((!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked()) ||
        !control_service_started || !control_service) {
      return;
    }
    const auto& history = control_service->telemetry_history();
    if (history.empty()) return;
    const auto& telemetry = history.back();
    const auto sequence = telemetry.value("seq", std::uint64_t{0});
    if (sequence == last_vehicle_telemetry_seq) return;
    auto payload_value = telemetry;
    payload_value["control_status_seq"] = ++control_status_seq;
    // Bench-only metadata: distinguish a stopped telemetry producer from a
    // status lost after publication. Never log the telemetry payload itself.
    const auto trace_now = steady_now_ms();
    if (isolated_mock_trace() && trace_now - last_mock_telemetry_trace_ms >= 1000) {
      guint64 buffered_bytes = 0;
      if (control_channel) g_object_get(control_channel, "buffered-amount", &buffered_bytes, nullptr);
      enqueue_control_trace({{"stage", "mock_telemetry_publish"}, {"seq", sequence},
          {"event_monotonic_ms", trace_now}, {"bytes", payload_value.dump().size()},
          {"channel_buffered_bytes", buffered_bytes},
          {"channel_open", control_link_open.load()},
          {"feedback_path", feedback_transport_fence.negotiated() ?
              Json(std::string(detail::control_path_name(feedback_transport_fence.path()))) : Json(nullptr)},
          {"feedback_epoch", feedback_transport_fence.negotiated() ?
              feedback_transport_fence.state().at("epoch") : Json(nullptr)},
          {"control_path", std::string(detail::control_path_name(control_transport_fence.path()))}});
      last_mock_telemetry_trace_ms = trace_now;
    }
    send_control_status_locked(std::move(payload_value));
    last_vehicle_telemetry_seq = sequence;
  }

void VehicleMediaRuntime::Impl::send_session_control_profile_status_locked(
    const SessionControlProfileResult& result) {
    if (!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked()) return;
    auto message = result.to_json();
    message["event"] = "session_control_profile_status";
    message["control_status_seq"] = ++control_status_seq;
    if (control_service_started && control_service) {
      message["hard_limits"] = control_service->control_limits();
      message["session_control_profile"] =
          control_service->session_control_profile();
    }
    send_control_status_locked(std::move(message));
  }

[[nodiscard]] Json VehicleMediaRuntime::Impl::configured_control_limits() const {
    return vehicle_control_limits(config);
  }

void VehicleMediaRuntime::Impl::send_vcu_handshake_status_locked(std::string_view result) {
    if (!control_link_open && !control_transport_fence.negotiated() && !cloud_control_authority_live_locked()) return;
    try {
      VcuHandshakeStatus status;
      Json hard_limits = configured_control_limits();
      if (control_service_started && control_service) {
        status = control_service->vcu_handshake_status();
        hard_limits = control_service->control_limits();
      } else {
        // A failed or unavailable adapter must never be reported as
        // "unsupported": the controller intentionally treats that state as
        // not requiring a VCU handshake.  "fault" keeps every driving command
        // fail-closed while the independent video tracks remain available.
        status.supported = true;
        status.state = "fault";
      }
      bool handshake_admission_ready = status.ready;
      if (control_service_started && control_service &&
          config.field_safety.commissioning_mode == "bench" &&
          control_service->adapter_status().adapter_type == "mock") {
        handshake_admission_ready = true;
      }
      if (!handshake_admission_ready) {
        invalidate_native_control_trusted_gear_locked();
      }
      Json message = {
          {"event", "vcu_handshake_status"},
          {"protocol_version", kProtocolVersion},
          {"vehicle_id", config.vehicle_id},
          {"driver_id", signaling.driver_id()},
          {"session_id", signaling.session_id()},
          {"control_status_seq", ++control_status_seq},
          {"sent_at_utc_ms", signaling.now_ms()},
          {"driver_connected", true},
          {"result", result},
          {"adapter_ready", control_service_started && control_service != nullptr},
          {"status", status.to_json()},
          {"hard_limits", std::move(hard_limits)},
      };
      if (!control_service_issue_code.empty()) {
        message["issue_code"] = control_service_issue_code;
      }
      if (control_service_issue_code == "control_recovery_braking_wait" ||
          control_service_issue_code == "control_recovery_timeout" || control_service_issue_code == "critical_camera_failed") {
        message["control_recovery"] = control_recovery_latch->recovery_status_for(signaling.session_id());
      }
      send_control_status_locked(std::move(message));
      if (status.state != last_vcu_handshake_state) {
        emit_diagnostic(
            "vehicle_vcu_handshake_state_changed",
            "vcu_handshake_state_changed",
            "vcu_handshake",
            "",
            status.ready
                ? "No action is required; VCU control authority is ready."
                : "Use the status fields and VCU JSONL gate events to determine the next handshake prerequisite.",
            true,
            {{"from", last_vcu_handshake_state},
             {"to", status.state},
             {"status", status.to_json()}});
        last_vcu_handshake_state = status.state;
      }
    } catch (const std::exception& error) {
      invalidate_native_control_trusted_gear_locked();
      std::cout << Json({
                       {"event", "vehicle_vcu_handshake_status_failed"},
                       {"event_at_utc_ms", signaling.now_ms()},
                       {"vehicle_id", config.vehicle_id},
                       {"session_id", signaling.session_id()},
                       {"error", error.what()},
                   }).dump()
                << '\n';
    }
  }

}  // namespace mine_teleop

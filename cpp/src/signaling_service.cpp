#include "server_internal.hpp"

namespace mine_teleop {
using namespace server_internal;

SignalingServerConfig load_signaling_identity_config(const std::filesystem::path& path) {
  if (path.empty()) throw std::invalid_argument("signaling identity configuration path is required");
  YAML::Node root;
  try {
    root = YAML::LoadFile(path.string());
  } catch (const YAML::Exception& error) {
    throw std::invalid_argument("cannot load signaling identity configuration: " + std::string(error.what()));
  }
  if (!root || !root.IsMap()) throw std::invalid_argument("signaling identity configuration must be a mapping");
  const auto auth = root["auth"];
  if (!auth || !auth.IsMap()) throw std::invalid_argument("auth mapping is required");
  const auto drivers = auth["drivers"];
  const auto vehicles = auth["vehicles"];
  if (!drivers || !drivers.IsSequence() || drivers.size() == 0) {
    throw std::invalid_argument("auth.drivers must be a non-empty sequence");
  }
  if (!vehicles || !vehicles.IsSequence() || vehicles.size() == 0) {
    throw std::invalid_argument("auth.vehicles must be a non-empty sequence");
  }

  SignalingServerConfig config;
  config.driver_passwords.clear();
  config.device_tokens.clear();
  config.driver_vehicle_permissions.clear();
  const auto base_path = std::filesystem::absolute(path).parent_path();
  for (std::size_t index = 0; index < drivers.size(); ++index) {
    const auto entry = drivers[index];
    const auto context = "auth.drivers[" + std::to_string(index) + "]";
    const auto driver_id = required_yaml_string(entry, "id", context);
    const auto password = load_identity_secret(
        entry, "password_file", "password_env", base_path, context);
    if (!config.driver_passwords.emplace(driver_id, password).second) {
      throw std::invalid_argument("duplicate driver id: " + driver_id);
    }
    if (entry["mock_test_login_ttl_ms"]) {
      try {
        config.mock_test_login_ttl_ms.emplace(driver_id, entry["mock_test_login_ttl_ms"].as<std::int64_t>());
      } catch (const YAML::Exception&) {
        throw std::invalid_argument(context + ".mock_test_login_ttl_ms must be an integer");
      }
    }
    const auto allowed = entry["vehicles"];
    if (!allowed || !allowed.IsSequence() || allowed.size() == 0) {
      throw std::invalid_argument(context + ".vehicles must be a non-empty sequence");
    }
    auto& permissions = config.driver_vehicle_permissions[driver_id];
    for (std::size_t permission_index = 0; permission_index < allowed.size(); ++permission_index) {
      std::string vehicle_id;
      try {
        vehicle_id = allowed[permission_index].as<std::string>();
      } catch (const YAML::Exception& error) {
        throw std::invalid_argument(context + ".vehicles entries must be strings: " + error.what());
      }
      if (vehicle_id.empty()) throw std::invalid_argument(context + ".vehicles entries must not be empty");
      if (!permissions.insert(vehicle_id).second) {
        throw std::invalid_argument("duplicate vehicle permission for driver " + driver_id + ": " + vehicle_id);
      }
    }
  }
  for (std::size_t index = 0; index < vehicles.size(); ++index) {
    const auto entry = vehicles[index];
    const auto context = "auth.vehicles[" + std::to_string(index) + "]";
    const auto vehicle_id = required_yaml_string(entry, "id", context);
    const auto token = load_identity_secret(
        entry, "device_token_file", "device_token_env", base_path, context);
    if (entry["mobile_approval_required"]) {
      try {
        if (entry["mobile_approval_required"].as<bool>()) config.mobile_approval_vehicles.insert(vehicle_id);
      } catch (const YAML::Exception&) {
        throw std::invalid_argument(context + ".mobile_approval_required must be a boolean");
      }
    }
    if (!config.device_tokens.emplace(vehicle_id, token).second) {
      throw std::invalid_argument("duplicate vehicle id: " + vehicle_id);
    }
  }
  if (auth["mobile_approval_timeout_ms"]) {
    try {
      config.mobile_approval_timeout_ms = auth["mobile_approval_timeout_ms"].as<std::int64_t>();
    } catch (const YAML::Exception&) {
      throw std::invalid_argument("auth.mobile_approval_timeout_ms must be an integer");
    }
  }
  if (auth["approver_token_ttl_ms"]) {
    try {
      config.approver_token_ttl_ms = auth["approver_token_ttl_ms"].as<std::int64_t>();
    } catch (const YAML::Exception&) {
      throw std::invalid_argument("auth.approver_token_ttl_ms must be an integer");
    }
  }
  const auto app_password_file = optional_yaml_string(auth, "mobile_app_password_file", "auth");
  const auto default_app_password_file = base_path / "secrets/app-token";
  if (!config.mobile_approval_vehicles.empty() || app_password_file.has_value() ||
      std::filesystem::exists(default_app_password_file)) {
    YAML::Node app_secret;
    app_secret["password_file"] = app_password_file.value_or("secrets/app-token");
    config.mobile_app_password = load_identity_secret(
        app_secret, "password_file", "password_env", base_path, "mobile app");
  }
  for (const auto& [driver_id, permissions] : config.driver_vehicle_permissions) {
    for (const auto& vehicle_id : permissions) {
      if (!config.device_tokens.contains(vehicle_id)) {
        throw std::invalid_argument(
            "driver " + driver_id + " references an unknown vehicle: " + vehicle_id);
      }
    }
  }
  return config;
}


Json SignalingService::Session::to_json(bool include_control_token) const {
  Json value = {
      {"session_id", session_id},
      {"vehicle_id", vehicle_id},
      {"driver_id", driver_id},
      {"state", to_string(state)},
      {"turn_usage",
       {{"bytes_sent", relay_bytes_sent},
        {"bytes_received", relay_bytes_received},
        {"relay_bytes_total", relay_bytes_sent + relay_bytes_received},
        {"duration_ms", relay_duration_ms},
        {"sample_count", relay_usage_samples},
        {"last_bitrate_kbps", last_relay_bitrate_kbps}}},
  };
  if (include_control_token && !control_token.empty()) {
    value["control_token"] = control_token;
    value["control_token_expires_at_utc_ms"] = control_token_expires_at_ms;
  }
  return value;
}

Json SignalingService::Message::to_json() const {
  auto value = metadata.to_json();
  value["sender"] = sender;
  value["recipient"] = recipient;
  value["type"] = type;
  value["payload"] = payload;
  value["queued_at_utc_ms"] = queued_at_utc_ms;
  value["delivery_cursor"] = delivery_cursor;
  return value;
}

SignalingService::SignalingService(
    SignalingServerConfig config,
    std::function<std::int64_t()> audit_clock)
    : config_(std::move(config)),
      service_instance_id_("service-" + random_token(12)),
      diagnostic_fingerprint_key_(random_token()),
      audit_clock_(std::move(audit_clock)) {
  if (config_.experimental_direct_authority_lease_ms < 0 ||
      config_.experimental_direct_authority_lease_ms > detail::kMaxDirectAuthorityLeaseMs)
    throw std::invalid_argument("direct authority lease must be between 0 and 60000 ms");
  if (config_.mobile_approval_timeout_ms <= 0 || config_.mobile_approval_timeout_ms > 600000) {
    throw std::invalid_argument("mobile approval timeout must be between 1 and 600000 ms");
  }
  if (!config_.mobile_approval_vehicles.empty() && config_.mobile_app_password.empty()) {
    throw std::invalid_argument("mobile approval requires a non-empty mobile app password");
  }
  for (const auto& vehicle : config_.mobile_approval_vehicles) {
    if (!config_.device_tokens.contains(vehicle)) throw std::invalid_argument("unknown mobile approval vehicle");
  }
  if (config_.approver_token_ttl_ms <= 0 || config_.approver_token_ttl_ms > 7LL * 24 * 60 * 60 * 1000) {
    throw std::invalid_argument("approver token TTL must be between 1ms and 7 days");
  }
  if (config_.token_ttl_ms <= 0) throw std::invalid_argument("driver token TTL must be positive");
  if (config_.control_token_ttl_ms <= 0) throw std::invalid_argument("control token TTL must be positive");
  if (config_.vehicle_heartbeat_timeout_ms <= 0 || config_.driver_heartbeat_timeout_ms <= 0 ||
      config_.connection_reaper_interval_ms <= 0) {
    throw std::invalid_argument("connection heartbeat and reaper intervals must be positive");
  }
  if (config_.login_max_failures <= 0 || config_.login_failure_window_ms <= 0 ||
      config_.login_lockout_ms <= 0) {
    throw std::invalid_argument("login failure limit, window, and lockout must be positive");
  }
  if (config_.api_rate_limit_requests <= 0 || config_.api_rate_limit_window_ms <= 0 ||
      config_.api_rate_limit_max_sources <= 0) {
    throw std::invalid_argument("API rate limit, window, and source capacity must be positive");
  }
  if (static_cast<std::uint64_t>(config_.api_rate_limit_max_sources) >
      std::numeric_limits<std::size_t>::max()) {
    throw std::invalid_argument("API rate-limit source capacity is too large");
  }
  if (config_.audit_log_max_bytes < 1024 || config_.audit_log_files < 1 || config_.audit_log_files > 20) {
    throw std::invalid_argument("audit log max bytes must be at least 1024 and files must be between 1 and 20");
  }
  if (config_.audit_log_rotation_interval_ms <= 0 ||
      config_.audit_log_rotation_interval_ms > 24 * 60 * 60 * std::int64_t{1000}) {
    throw std::invalid_argument("audit log rotation interval must be between 1ms and 24 hours");
  }
  if (config_.audit_log_retention_days < 1 || config_.audit_log_retention_days > 365) {
    throw std::invalid_argument("audit log retention must be between 1 and 365 days");
  }
  for (const auto& address : config_.trusted_proxy_addresses) {
    const auto canonical = canonical_ip_address(address);
    if (!canonical.has_value()) throw std::invalid_argument("trusted proxy address must be an IP address");
    trusted_proxy_addresses_.insert(*canonical);
  }
  if (config_.turn_credential_ttl_seconds <= 0) {
    throw std::invalid_argument("TURN credential TTL must be positive");
  }
  if (config_.max_signaling_payload_bytes == 0 || config_.max_sdp_bytes == 0 ||
      config_.max_ice_candidate_bytes == 0 || config_.signaling_message_ttl_ms <= 0 ||
      config_.native_control_message_ttl_ms <= 0 ||
      config_.native_control_message_ttl_ms > 1000) {
    throw std::invalid_argument("signaling limits and message TTL must be positive");
  }
  if (config_.stun_urls.empty() && config_.turn_urls.empty()) {
    throw std::invalid_argument("at least one STUN or TURN URL is required");
  }
  for (const auto& url : config_.stun_urls) {
    if (!valid_ice_url(url, false)) throw std::invalid_argument("invalid STUN URL");
  }
  for (const auto& url : config_.turn_urls) {
    if (!valid_ice_url(url, true)) throw std::invalid_argument("invalid TURN URL");
  }
  if (!config_.turn_urls.empty() &&
      (config_.turn_realm.empty() || config_.turn_static_auth_secret.empty())) {
    throw std::invalid_argument("TURN URLs require a realm and static auth secret");
  }
  if (config_.driver_passwords.empty()) throw std::invalid_argument("at least one driver credential is required");
  if (config_.device_tokens.empty()) throw std::invalid_argument("at least one device credential is required");
  for (const auto& [id, password] : config_.driver_passwords) {
    if (id.empty() || password.empty()) throw std::invalid_argument("driver credentials must not be empty");
  }
  for (const auto& [id, token] : config_.device_tokens) {
    if (id.empty() || token.empty()) throw std::invalid_argument("device credentials must not be empty");
  }
  for (const auto& [driver_id, vehicles] : config_.driver_vehicle_permissions) {
    if (!config_.driver_passwords.contains(driver_id)) {
      throw std::invalid_argument("vehicle permission references an unknown driver");
    }
    for (const auto& vehicle_id : vehicles) {
      if (!config_.device_tokens.contains(vehicle_id)) {
        throw std::invalid_argument("vehicle permission references an unknown vehicle");
      }
    }
  }
  for (const auto& [driver_id, ttl_ms] : config_.mock_test_login_ttl_ms) {
    const auto permissions = config_.driver_vehicle_permissions.find(driver_id);
    if (!config_.driver_passwords.contains(driver_id) ||
        permissions == config_.driver_vehicle_permissions.end() ||
        permissions->second != std::unordered_set<std::string>{"test_bench_001"}) {
      throw std::invalid_argument("mock login TTL requires an existing driver authorized only for test_bench_001");
    }
    if (ttl_ms <= 0 || ttl_ms > 4LL * 60 * 60 * 1000) {
      throw std::invalid_argument("mock login TTL must be between 1ms and 4 hours");
    }
  }
  if (config_.native_control_trace_commands && !config_.audit_log_path.empty()) {
    control_connection_observers_ = std::make_shared<ControlConnectionObserverRegistry>();
    native_control_trace_ = std::make_unique<AsyncControlTrace>(
        [this](Json details) {
          audit("cloud_native_control_trace_batch", std::move(details));
        }, [registry = control_connection_observers_] { return registry->sample(); });
  }
  audit(
      "signaling_service_started",
      {{"runtime", "cpp"},
       {"native_control_capabilities", kNativeControlCapabilities},
       {"native_control_trace_commands", config_.native_control_trace_commands},
       {"audit_log_max_bytes", config_.audit_log_max_bytes},
       {"audit_log_files", config_.audit_log_files},
       {"audit_log_rotation_interval_ms", config_.audit_log_rotation_interval_ms},
       {"audit_log_retention_days", config_.audit_log_retention_days}});
  session_logs_ = std::make_unique<SessionLogBroker>(config_.audit_log_path);
  connection_reaper_ = std::jthread([this](std::stop_token stop_token) {
    while (!stop_token.stop_requested()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(config_.connection_reaper_interval_ms));
      if (stop_token.stop_requested()) break;
      std::lock_guard lock(mutex_);
      cleanup_expired_connections(now_ms());
    }
  });
}

SignalingService::~SignalingService() {
  connection_reaper_.request_stop();
  if (connection_reaper_.joinable()) connection_reaper_.join();
  if (native_control_trace_) native_control_trace_->stop();
}

Json SignalingService::health() const {
  std::lock_guard lock(mutex_);
  const auto timestamp_ms = now_ms();
  const auto active_sessions = std::count_if(sessions_.begin(), sessions_.end(), [](const auto& item) {
    return item.second.state == SessionState::Active || item.second.state == SessionState::Degraded;
  });
  std::uint64_t turn_relay_bytes_total = 0;
  std::size_t turn_usage_sessions = 0;
  for (const auto& [id, session] : sessions_) {
    static_cast<void>(id);
    if (session.relay_usage_samples == 0) continue;
    ++turn_usage_sessions;
    const auto session_total = session.relay_bytes_sent + session.relay_bytes_received;
    turn_relay_bytes_total = session_total > std::numeric_limits<std::uint64_t>::max() - turn_relay_bytes_total
        ? std::numeric_limits<std::uint64_t>::max()
        : turn_relay_bytes_total + session_total;
  }
  const auto login_locked_buckets = std::count_if(login_failures_.begin(), login_failures_.end(), [&](const auto& item) {
    return item.second.blocked_until_ms > timestamp_ms;
  });
  const bool api_rate_limit_overflow_active =
      api_rate_limit_overflow_.window_started_at_ms > 0 &&
      timestamp_ms - api_rate_limit_overflow_.window_started_at_ms < config_.api_rate_limit_window_ms;
  Json alerts = Json::array();
  if (login_locked_buckets > 0) {
    alerts.push_back({
        {"code", "login_lockout_active"},
        {"severity", "warning"},
        {"count", login_locked_buckets},
    });
  }
  if (api_rate_limit_overflow_active) {
    alerts.push_back({
        {"code", "api_rate_limit_source_capacity"},
        {"severity", "warning"},
        {"count", 1},
    });
  }
  const auto alert_count = alerts.size();
  return {
      {"status", alerts.empty() ? "ok" : "degraded"},
      {"runtime", "cpp"},
      {"service_instance_id", service_instance_id_},
      {"native_control_capabilities", kNativeControlCapabilities},
      {"alerts", std::move(alerts)},
      {"alert_count", alert_count},
      {"online_vehicles", online_vehicles_.size()},
      {"online_drivers", online_drivers_.size()},
      {"active_sessions", active_sessions},
      {"sessions", sessions_.size()},
      {"revoked_vehicles", revoked_vehicles_.size()},
      {"revoked_drivers", revoked_drivers_.size()},
      {"login_locked_buckets", login_locked_buckets},
      {"api_rate_limit_tracked_sources", api_rate_limits_.size()},
      {"api_rate_limit_overflow_active", api_rate_limit_overflow_active},
      {"api_rate_limited_requests", api_rate_limited_requests_},
      {"turn_usage_sessions", turn_usage_sessions},
      {"turn_relay_bytes_total", turn_relay_bytes_total},
  };
}

const SignalingService::Session& SignalingService::require_active_session(std::string_view session_id) const {
  const auto found = sessions_.find(std::string(session_id));
  if (found == sessions_.end()) throw NotFound("unknown session");
  if (found->second.state != SessionState::Active) {
    throw Conflict("session is not active", "session_not_active");
  }
  return found->second;
}

const SignalingService::Session& SignalingService::require_participant(
    std::string_view session_id, std::string_view participant) const {
  const auto& session = require_active_session(session_id);
  if (participant != session.driver_id && participant != session.vehicle_id) {
    throw Unauthorized("actor is not current session participant");
  }
  return session;
}

void SignalingService::validate_driver_token(std::string_view driver_id, std::string_view token) {
  if (revoked_drivers_.contains(std::string(driver_id))) throw Unauthorized("driver is revoked");
  const auto found = driver_tokens_.find(std::string(token));
  if (token.empty() || found == driver_tokens_.end() || found->second.driver_id != driver_id) {
    throw Unauthorized("invalid driver token");
  }
  if (now_ms() >= found->second.expires_at_ms) throw Unauthorized("driver token expired");
  const auto presence = online_drivers_.find(std::string(driver_id));
  if (presence == online_drivers_.end() || presence->second.generation != found->second.connection_generation) {
    throw Unauthorized("driver connection is no longer current");
  }
  presence->second.last_seen_at_ms = now_ms();
}

void SignalingService::validate_device_token(std::string_view vehicle_id, std::string_view token) const {
  if (revoked_vehicles_.contains(std::string(vehicle_id))) throw Unauthorized("vehicle is revoked");
  const auto found = config_.device_tokens.find(std::string(vehicle_id));
  if (token.empty() || found == config_.device_tokens.end() || found->second != token) {
    throw Unauthorized("invalid device token");
  }
}

void SignalingService::validate_vehicle_connection(
    std::string_view vehicle_id,
    std::string_view token,
    std::uint64_t connection_generation) {
  validate_device_token(vehicle_id, token);
  const auto found = online_vehicles_.find(std::string(vehicle_id));
  if (found == online_vehicles_.end()) throw Conflict("vehicle is offline", "vehicle_offline");
  if (connection_generation == 0 || found->second.generation != connection_generation) {
    throw Conflict(
        "vehicle connection generation is stale",
        "vehicle_connection_generation_stale");
  }
  found->second.last_seen_at_ms = now_ms();
}

void SignalingService::validate_actor_credential(const Session& session, std::string_view actor, const Json& value) {
  if (actor == session.driver_id) {
    validate_driver_token(actor, optional_string(value, "token"));
  } else if (actor == session.vehicle_id) {
    validate_vehicle_connection(
        actor,
        optional_string(value, "device_token"),
        required_uint64(value, "connection_generation"));
  } else {
    throw Unauthorized("actor is not current session participant");
  }
}

void SignalingService::close_sessions_for_vehicle(std::string_view vehicle_id, std::string_view reason) {
  for (auto& [id, session] : sessions_) {
    static_cast<void>(id);
    if (session.vehicle_id == vehicle_id && session.state != SessionState::Closed) close_session(session, reason);
  }
}

void SignalingService::close_sessions_for_driver(std::string_view driver_id, std::string_view reason) {
  for (auto& [id, session] : sessions_) {
    static_cast<void>(id);
    if (session.driver_id == driver_id && session.state != SessionState::Closed) close_session(session, reason);
  }
}

void SignalingService::cleanup_expired_connections(std::int64_t timestamp_ms) {
  for (auto token = driver_tokens_.begin(); token != driver_tokens_.end();) {
    if (timestamp_ms < token->second.expires_at_ms) {
      ++token;
      continue;
    }
    const auto driver_id = token->second.driver_id;
    const auto generation = token->second.connection_generation;
    token = driver_tokens_.erase(token);
    const auto presence = online_drivers_.find(driver_id);
    if (presence == online_drivers_.end() || presence->second.generation != generation) continue;
    online_drivers_.erase(presence);
    close_sessions_for_driver(driver_id, "driver_token_expired");
    audit(
        "driver_offline",
        {{"driver_id", driver_id},
         {"connection_generation", generation},
         {"reason", "token_expired"}});
  }

  for (auto& [id, session] : sessions_) {
    static_cast<void>(id);
    if (session.state != SessionState::Closed && session.control_token_expires_at_ms > 0 &&
        timestamp_ms >= session.control_token_expires_at_ms) {
      close_session(session, "control_token_expired");
      audit("control_authority_expired", session.to_json());
    }
  }

  for (auto iterator = online_vehicles_.begin(); iterator != online_vehicles_.end();) {
    if (timestamp_ms - iterator->second.last_seen_at_ms < config_.vehicle_heartbeat_timeout_ms) {
      ++iterator;
      continue;
    }
    const auto vehicle_id = iterator->first;
    const auto generation = iterator->second.generation;
    iterator = online_vehicles_.erase(iterator);
    close_sessions_for_vehicle(vehicle_id, "vehicle_heartbeat_timeout");
    audit(
        "vehicle_offline",
        {{"vehicle_id", vehicle_id},
         {"connection_generation", generation},
         {"reason", "heartbeat_timeout"}});
  }

  for (auto iterator = online_drivers_.begin(); iterator != online_drivers_.end();) {
    if (timestamp_ms - iterator->second.last_seen_at_ms < config_.driver_heartbeat_timeout_ms) {
      ++iterator;
      continue;
    }
    const auto driver_id = iterator->first;
    const auto generation = iterator->second.generation;
    iterator = online_drivers_.erase(iterator);
    for (auto token = driver_tokens_.begin(); token != driver_tokens_.end();) {
      if (token->second.driver_id == driver_id && token->second.connection_generation == generation) {
        token = driver_tokens_.erase(token);
      } else {
        ++token;
      }
    }
    close_sessions_for_driver(driver_id, "driver_heartbeat_timeout");
    audit(
        "driver_offline",
        {{"driver_id", driver_id},
         {"connection_generation", generation},
         {"reason", "heartbeat_timeout"}});
  }
  cleanup_mobile_approvals();
}

void SignalingService::validate_message_metadata(
    const Session& session,
    const ProtocolMetadata& metadata) {
  metadata.validate();
  if (metadata.vehicle_id != session.vehicle_id || metadata.driver_id != session.driver_id ||
      metadata.session_id != session.session_id) {
    throw Unauthorized("protocol metadata does not match current session");
  }
}

void SignalingService::transition_session(Session& session, SessionState next, std::string_view reason) {
  const auto previous = session.state;
  if (previous == next) return;
  const bool allowed =
      (previous == SessionState::Online && next == SessionState::Reserved) ||
      (previous == SessionState::Reserved &&
       (next == SessionState::Connecting || next == SessionState::Stopping || next == SessionState::Closed)) ||
      (previous == SessionState::Connecting &&
       (next == SessionState::Active || next == SessionState::Degraded || next == SessionState::Stopping ||
        next == SessionState::Closed)) ||
      (previous == SessionState::Active &&
       (next == SessionState::Degraded || next == SessionState::Stopping || next == SessionState::Closed)) ||
      (previous == SessionState::Degraded &&
       (next == SessionState::Active || next == SessionState::Stopping || next == SessionState::Closed)) ||
      (previous == SessionState::Stopping && next == SessionState::Closed);
  if (!allowed) {
    throw std::logic_error(
        "invalid session transition " + std::string(to_string(previous)) + " -> " + std::string(to_string(next)));
  }
  session.state = next;
  audit(
      "session_state_changed",
      {{"session_id", session.session_id},
       {"vehicle_id", session.vehicle_id},
       {"driver_id", session.driver_id},
       {"from", to_string(previous)},
       {"to", to_string(next)},
       {"reason", reason}});
}

void SignalingService::close_session(Session& session, std::string_view reason) {
  if (session.state == SessionState::Closed) return;
  session.control_token.clear();
  session.transport_mac_key.clear();
  session.control_token_expires_at_ms = 0;
  messages_.erase(message_key(session.session_id, session.driver_id));
  messages_.erase(message_key(session.session_id, session.vehicle_id));
  latest_vehicle_control_feedback_.erase(session.session_id);
  latest_vehicle_transport_results_.erase(session.session_id);
  latest_vehicle_transport_status_.erase(session.session_id);
  latest_control_messages_.erase(message_key(session.session_id, session.driver_id));
  latest_control_messages_.erase(message_key(session.session_id, session.vehicle_id));
  last_accepted_messages_.erase(message_key(session.session_id, session.driver_id));
  last_accepted_messages_.erase(message_key(session.session_id, session.vehicle_id));
  last_accepted_messages_.erase(message_key(session.session_id, session.driver_id) + ":native_control");
  next_delivery_cursors_.erase(message_key(session.session_id, session.driver_id));
  next_delivery_cursors_.erase(message_key(session.session_id, session.vehicle_id));
  if (session.state != SessionState::Stopping) transition_session(session, SessionState::Stopping, reason);
  transition_session(session, SessionState::Closed, reason);
  for (const auto& participant : {session.driver_id, session.vehicle_id}) {
    notify_signaling_recipient(session.session_id, participant);
    signaling_wakeups_.erase(message_key(session.session_id, participant));
  }
  remember_log_session(session, now_ms());
}

bool SignalingService::direct_authority_vehicle_reserved(std::string_view vehicle) const {
  const auto found = direct_authority_reservations_.find(std::string(vehicle));
  return found != direct_authority_reservations_.end() && monotonic_now_ms() < found->second;
}



void SignalingService::remember_log_session(const Session& session, std::int64_t ended_at) {
  session_logs_->remember({{"key", service_instance_id_ + "_" + session.session_id},
      {"service_instance_id", service_instance_id_}, {"session_id", session.session_id},
      {"driver_id", session.driver_id}, {"vehicle_id", session.vehicle_id},
      {"started_at_utc_ms", session.started_at_utc_ms}, {"ended_at_utc_ms", ended_at}});
}

ServerResponse SignalingService::handle_diagnostics(const HttpRequest& request) {
  if (request.method != "POST") return ServerResponse::json(405, {{"error", "POST required"}});
  const auto value = request.json_body();
  const auto operation = required_string(value, "operation");
  if (request.path == "/sessions/logs/vehicle") {
    const auto vehicle = required_string(value, "vehicle_id");
    bool idle = true;
    {
      std::lock_guard lock(mutex_);
      validate_device_token(vehicle, optional_string(value, "device_token"));
      for (const auto& [id, session] : sessions_) {
        (void)id;
        if (session.vehicle_id == vehicle && session.state != SessionState::Closed) idle = false;
      }
    }
    return ServerResponse::json(200, session_logs_->vehicle(vehicle, value, idle));
  }
  if (request.path != "/sessions/logs/driver") return ServerResponse::json(404, {{"error", "not found"}});
  const auto driver = required_string(value, "driver_id");
  std::unordered_set<std::string> allowed;
  {
    std::lock_guard lock(mutex_);
    validate_driver_token(driver, optional_string(value, "token"));
    const auto permissions = config_.driver_vehicle_permissions.find(driver);
    if (permissions != config_.driver_vehicle_permissions.end()) allowed = permissions->second;
  }
  if (operation == "list") {
    auto records = session_logs_->sessions(driver);
    std::erase_if(records.get_ref<Json::array_t&>(), [&](const Json& r) {
      return !allowed.contains(r.at("vehicle_id").get<std::string>());
    });
    return ServerResponse::json(200, {{"sessions", records}});
  }
  if (operation == "start") {
    const auto record = session_logs_->session(required_string(value, "key"), driver);
    const auto vehicle = record.at("vehicle_id").get<std::string>();
    if (!allowed.contains(vehicle)) throw Unauthorized("vehicle permission was revoked");
    bool online;
    {
      std::lock_guard lock(mutex_);
      cleanup_expired_connections(now_ms());
      online = online_vehicles_.contains(vehicle);
      for (const auto& [id, session] : sessions_) {
        (void)id;
        if ((session.vehicle_id == vehicle || session.driver_id == driver) && session.state != SessionState::Closed)
          throw Conflict("end the active control session before collecting logs");
      }
    }
    return ServerResponse::json(200, session_logs_->start(record, online));
  }
  const auto id = required_string(value, "export_id");
  // Check ownership and current permissions on every download, not only at creation.
  const auto state = session_logs_->status(id, driver);
  if (!allowed.contains(state.at("session").at("vehicle_id").get<std::string>()))
    throw Unauthorized("vehicle permission was revoked");
  if (operation == "status") return ServerResponse::json(200, session_logs_->status(id, driver, value.value("finish_partial", false)));
  if (operation == "chunk") return ServerResponse::json(200, session_logs_->chunk(id, driver, value));
  if (operation == "release") {
    session_logs_->release(id, driver);
    return ServerResponse::json(200, {{"released", true}});
  }
  throw std::invalid_argument("unknown log export operation");
}


void SignalingService::enforce_login_rate_limit(std::string_view driver_id, std::int64_t timestamp_ms, bool approver) {
  const bool known_driver = !approver && config_.driver_passwords.contains(std::string(driver_id));
  const std::string bucket = approver ? "approver:" + std::string(driver_id) : (known_driver ? "driver:" + std::string(driver_id) : "unknown");
  const auto found = login_failures_.find(bucket);
  if (found == login_failures_.end()) return;

  auto& state = found->second;
  if (state.blocked_until_ms > timestamp_ms) {
    throw TooManyRequests("too many login attempts", state.blocked_until_ms - timestamp_ms);
  }
  if (state.blocked_until_ms > 0 || timestamp_ms - state.window_started_at_ms >= config_.login_failure_window_ms) {
    login_failures_.erase(found);
  }
}

void SignalingService::record_login_failure(std::string_view driver_id, std::int64_t timestamp_ms, bool approver) {
  const bool known_driver = !approver && config_.driver_passwords.contains(std::string(driver_id));
  const std::string bucket = approver ? "approver:" + std::string(driver_id) : (known_driver ? "driver:" + std::string(driver_id) : "unknown");
  auto& state = login_failures_[bucket];
  if (state.window_started_at_ms == 0 ||
      timestamp_ms - state.window_started_at_ms >= config_.login_failure_window_ms) {
    state = LoginFailureState{0, timestamp_ms, 0};
  }
  ++state.failures;
  const bool lock_login = state.failures >= config_.login_max_failures;
  if (lock_login) {
    state.blocked_until_ms = config_.login_lockout_ms > std::numeric_limits<std::int64_t>::max() - timestamp_ms
        ? std::numeric_limits<std::int64_t>::max()
        : timestamp_ms + config_.login_lockout_ms;
  }
  const Json identity = {
      {approver ? "approver_id" : "driver_id", known_driver ? std::string(driver_id) : "<unknown>"},
      {approver ? "recognized_approver" : "recognized_driver", known_driver}};
  auto failed_details = identity;
  if (approver) failed_details["source_address"] = std::string(driver_id);
  failed_details["failure_count"] = state.failures;
  failed_details["failure_limit"] = config_.login_max_failures;
  audit(approver ? "approver_login_failed" : "driver_login_failed", failed_details);
  if (!lock_login) return;

  auto limited_details = identity;
  if (approver) limited_details["source_address"] = std::string(driver_id);
  limited_details["failure_count"] = state.failures;
  limited_details["blocked_until_utc_ms"] = state.blocked_until_ms;
  audit(approver ? "approver_login_rate_limited" : "driver_login_rate_limited", limited_details);
  throw TooManyRequests("too many login attempts", config_.login_lockout_ms);
}

void SignalingService::clear_login_failures(std::string_view driver_id, bool approver) {
  login_failures_.erase((approver ? "approver:" : "driver:") + std::string(driver_id));
}

std::string SignalingService::request_source(const HttpRequest& request) const {
  const auto canonical_peer = canonical_ip_address(request.peer_address);
  const std::string peer = canonical_peer.value_or("unknown");
  if (!trusted_proxy_addresses_.contains(peer)) return peer;

  const auto forwarded = request.headers.find("x-forwarded-for");
  if (forwarded == request.headers.end()) return peer;
  const auto separator = forwarded->second.rfind(',');
  const auto candidate = separator == std::string::npos
      ? forwarded->second
      : forwarded->second.substr(separator + 1);
  return canonical_ip_address(candidate).value_or(peer);
}

void SignalingService::cleanup_api_rate_limits(std::int64_t timestamp_ms) {
  const auto expired = [&](const ApiRateState& state) {
    return state.window_started_at_ms == 0 || timestamp_ms < state.window_started_at_ms ||
        timestamp_ms - state.window_started_at_ms >= config_.api_rate_limit_window_ms;
  };
  std::erase_if(api_rate_limits_, [&](const auto& item) { return expired(item.second); });
  if (expired(api_rate_limit_overflow_)) api_rate_limit_overflow_ = {};
  api_rate_limit_last_cleanup_ms_ = timestamp_ms;
}

void SignalingService::enforce_api_rate_limit(const HttpRequest& request, std::int64_t timestamp_ms) {
  if (api_rate_limit_last_cleanup_ms_ == 0 || timestamp_ms < api_rate_limit_last_cleanup_ms_ ||
      timestamp_ms - api_rate_limit_last_cleanup_ms_ >= config_.api_rate_limit_window_ms) {
    cleanup_api_rate_limits(timestamp_ms);
  }

  const auto source = request_source(request);
  auto found = api_rate_limits_.find(source);
  const bool overflow = found == api_rate_limits_.end() &&
      api_rate_limits_.size() >= static_cast<std::size_t>(config_.api_rate_limit_max_sources);
  ApiRateState* state = nullptr;
  if (overflow) {
    state = &api_rate_limit_overflow_;
  } else if (found != api_rate_limits_.end()) {
    state = &found->second;
  } else {
    state = &api_rate_limits_.try_emplace(source).first->second;
  }

  if (state->window_started_at_ms == 0 || timestamp_ms < state->window_started_at_ms ||
      timestamp_ms - state->window_started_at_ms >= config_.api_rate_limit_window_ms) {
    *state = ApiRateState{0, timestamp_ms, false};
  }
  if (state->requests < std::numeric_limits<std::int64_t>::max()) ++state->requests;
  if (state->requests <= config_.api_rate_limit_requests) return;

  if (api_rate_limited_requests_ < std::numeric_limits<std::uint64_t>::max()) ++api_rate_limited_requests_;
  const auto elapsed = std::max<std::int64_t>(0, timestamp_ms - state->window_started_at_ms);
  const auto retry_after_ms = std::max<std::int64_t>(1, config_.api_rate_limit_window_ms - elapsed);
  if (!state->limit_audited) {
    state->limit_audited = true;
    audit(
        "api_rate_limited",
        {{"source_address", overflow ? "<overflow>" : source},
         {"request_limit", config_.api_rate_limit_requests},
         {"window_ms", config_.api_rate_limit_window_ms},
         {"overflow_bucket", overflow}});
  }
  throw TooManyRequests("API request rate limit exceeded", retry_after_ms);
}

void SignalingService::audit(std::string_view event, const Json& details) const {
  if (config_.audit_log_path.empty()) return;
  const auto timestamp_ms = audit_clock_ ? audit_clock_() : now_ms();
  const auto max_bytes = static_cast<std::uint64_t>(config_.audit_log_max_bytes);
  Json record = {
      {"event", event},
      {"sent_at_utc_ms", timestamp_ms},
      {"service_instance_id", service_instance_id_},
      {"details", sanitize_log_value(details)}};
  if (!active_request_id.empty()) record["request_id"] = active_request_id;
  const auto line = record.dump();
  if (static_cast<std::uint64_t>(line.size()) >= max_bytes) {
    throw std::runtime_error("signaling audit record exceeds configured maximum size");
  }
  std::lock_guard log_lock(audit_log_mutex_);
  const auto current_period =
      log_period_start(timestamp_ms, config_.audit_log_rotation_interval_ms);
  if (audit_log_period_start_ms_ < 0) {
    audit_log_period_start_ms_ = existing_log_period(
        config_.audit_log_path,
        config_.audit_log_rotation_interval_ms,
        current_period);
  }
  if (audit_log_period_start_ms_ != current_period) {
    archive_jsonl_period(
        config_.audit_log_path,
        audit_log_period_start_ms_,
        static_cast<int>(config_.audit_log_files));
    audit_log_period_start_ms_ = current_period;
  }
  if (audit_log_last_retention_period_ms_ != current_period) {
    prune_jsonl_periods(
        config_.audit_log_path,
        current_period,
        config_.audit_log_retention_days);
    audit_log_last_retention_period_ms_ = current_period;
  }
  rotate_jsonl_log(
      config_.audit_log_path,
      max_bytes,
      static_cast<int>(config_.audit_log_files),
      line.size() + 1);
  std::ofstream output(config_.audit_log_path, std::ios::app);
  if (!output) throw std::runtime_error("cannot append signaling audit log");
  output << line << '\n';
  output.flush();
  if (!output) throw std::runtime_error("cannot append signaling audit log");
}

bool SignalingService::try_audit(std::string_view event, const Json& details) const noexcept {
  try {
    audit(event, details);
    return true;
  } catch (...) {
    return false;
  }
}


ServerResponse SignalingService::handle(const HttpRequest& request) {
  RequestIdScope request_id("request-" + random_token(12));
  ServerResponse response;
  const auto entered_at_utc_ms = now_ms();
  const auto entered_at_monotonic_ms = monotonic_now_ms();
  std::int64_t api_gate_wait_ms = 0;
  try {
    {
      const auto started = monotonic_now_ms();
      std::lock_guard lock(mutex_);
      api_gate_wait_ms = monotonic_now_ms() - started;
      enforce_api_rate_limit(request, now_ms());
    }
    if (request.path.starts_with("/sessions/logs/")) {
      response = handle_diagnostics(request);
      response.headers.emplace_back("Cache-Control", "no-store");
    } else if (request.path.starts_with("/mobile/api/")) {
      std::lock_guard lock(mutex_);
      cleanup_expired_connections(now_ms());
      response = handle_mobile_api(request);
    } else if (request.method == "POST" && request.path.starts_with("/vehicles/") && request.path.ends_with("/direct-authority")) {
      response = handle_direct_authority_post(request);
    } else if (request.method == "GET") {
      response = handle_get(request);
      if (request.path == "/time" && response.status == 200) {
        auto body = Json::parse(response.body);
        body["server_receive_ms"] = request.received_at_utc_ms.value_or(entered_at_utc_ms);
        body["server_send_ms"] = now_ms();
        body["timestamp_scope"] = "http_request_received_to_response_ready";
        body["server_before_handler_ms"] = request.received_at_monotonic_ms
            ? Json(std::max<std::int64_t>(0, entered_at_monotonic_ms - *request.received_at_monotonic_ms)) : Json(nullptr);
        body["server_parse_ms"] = request.received_at_monotonic_ms && request.parsed_at_monotonic_ms
            ? Json(std::max<std::int64_t>(0, *request.parsed_at_monotonic_ms - *request.received_at_monotonic_ms)) : Json(nullptr);
        body["server_processing_monotonic_ms"] = monotonic_now_ms() - request.received_at_monotonic_ms.value_or(entered_at_monotonic_ms);
        body["server_api_gate_wait_ms"] = api_gate_wait_ms;
        response.body = body.dump();
      }
    } else if (request.method == "POST") {
      response = handle_post(request);
    } else {
      response = ServerResponse::json(405, {{"error", "method not allowed"}});
    }
  } catch (const Unauthorized& error) {
    response = ServerResponse::json(401, {{"error", error.what()}});
  } catch (const TooManyRequests& error) {
    response = too_many_requests_response(error);
  } catch (const ServiceUnavailable& error) {
    response = ServerResponse::json(503, {{"error", error.what()}});
  } catch (const NotFound& error) {
    response = ServerResponse::json(404, {{"error", error.what()}});
  } catch (const Conflict& error) {
    Json body = {{"error", error.what()}, {"issue_code", error.issue_code()}};
    body.update(error.details());
    response = ServerResponse::json(409, std::move(body));
  } catch (const std::invalid_argument& error) {
    response = ServerResponse::json(400, {{"error", error.what()}});
  } catch (const Json::exception& error) {
    response = ServerResponse::json(400, {{"error", error.what()}});
  }
  if ((request.path == "/auth/driver_login" || request.path.starts_with("/mobile/api/")) &&
      std::none_of(response.headers.begin(), response.headers.end(), [](const auto& header) {
        return lower(header.first) == "cache-control";
      })) {
    response.headers.emplace_back("Cache-Control", "no-store");
  }
  if (request.path.starts_with("/mobile/api/")) {
    response.headers.emplace_back("X-Content-Type-Options", "nosniff");
  }
  add_request_id_header(response, request_id.value());
  return response;
}

bool SignalingService::handle_websocket(SocketHandle socket, const HttpRequest& request) {
  const auto parts = path_parts(request.path);
  if (parts.size() != 3 || parts[0] != "signaling" || parts[2] != "ws") return false;
  RequestIdScope request_id("request-" + random_token(12));
  auto reject = [&](int status, std::string message) {
    try {
      auto response = ServerResponse::json(status, {{"error", std::move(message)}});
      add_request_id_header(response, request_id.value());
      send_http_response(socket, response);
    } catch (const std::exception&) {
    }
    return true;
  };
  try {
    std::lock_guard lock(mutex_);
    enforce_api_rate_limit(request, now_ms());
  } catch (const TooManyRequests& error) {
    try {
      auto response = too_many_requests_response(error);
      add_request_id_header(response, request_id.value());
      send_http_response(socket, response);
    } catch (const std::exception&) {
    }
    return true;
  }
  if (request.method != "GET") return reject(405, "WebSocket endpoint requires GET");
  const auto participant = query_value(request, "participant");
  if (participant.empty()) return reject(400, "participant is required");
  const auto send_only_value = query_value(request, "send_only");
  if (!send_only_value.empty() && send_only_value != "1") {
    return reject(400, "send_only must be 1 when provided");
  }
  const bool send_only = send_only_value == "1";
  const auto requested_types = query_value(request, "types");
  const bool control_receive_only = !requested_types.empty();
  if (control_receive_only && requested_types != "control_command") {
    return reject(400, "WebSocket types must be control_command when provided");
  }
  if (control_receive_only && send_only) {
    return reject(400, "control-command receive WebSocket cannot be send-only");
  }

  Json credentials = {
      {"token", credential_value(request, "token", "x-mine-teleop-driver-token")},
      {"device_token", credential_value(request, "device_token", "x-mine-teleop-device-token")},
      {"connection_generation", query_value(request, "connection_generation")}};
  Json authenticated_authority_scope;
  auto authenticate = [&] {
    std::lock_guard lock(mutex_);
    cleanup_expired_connections(now_ms());
    const auto& session = require_participant(parts[1], participant);
    validate_actor_credential(session, participant, credentials);
    if (session.direct_authority_enabled) authenticated_authority_scope = {
        {"protocol", detail::kDirectAuthorityCapability}, {"issuer", service_instance_id_},
        {"vehicle_id", session.vehicle_id}, {"driver_id", session.driver_id}, {"session_id", session.session_id},
        {"connection_generation", online_vehicles_.at(session.vehicle_id).generation}, {"authority_epoch", 0}};
    if (send_only && participant != session.driver_id) {
      throw Unauthorized("send-only signaling is restricted to the session driver");
    }
    if (control_receive_only && participant != session.vehicle_id) {
      throw Unauthorized("control-command receive signaling is restricted to the session vehicle");
    }
  };
  try {
    authenticate();
  } catch (const Unauthorized& error) {
    return reject(401, error.what());
  } catch (const NotFound& error) {
    return reject(404, error.what());
  } catch (const Conflict& error) {
    return reject(409, error.what());
  } catch (const std::exception& error) {
    return reject(400, error.what());
  }

  const auto upgrade = request.headers.find("upgrade");
  if (upgrade == request.headers.end() || lower(trim(upgrade->second)) != "websocket") {
    return reject(400, "WebSocket Upgrade header is required");
  }
  const auto connection = request.headers.find("connection");
  bool connection_upgrade = false;
  if (connection != request.headers.end()) {
    std::size_t start = 0;
    while (start <= connection->second.size()) {
      const auto end = connection->second.find(',', start);
      const auto token = lower(trim(connection->second.substr(
          start,
          end == std::string::npos ? std::string::npos : end - start)));
      if (token == "upgrade") connection_upgrade = true;
      if (end == std::string::npos) break;
      start = end + 1;
    }
  }
  if (!connection_upgrade) return reject(400, "Connection: Upgrade header is required");
  const auto version = request.headers.find("sec-websocket-version");
  if (version == request.headers.end() || trim(version->second) != "13") {
    return reject(400, "Sec-WebSocket-Version must be 13");
  }
  const auto key = request.headers.find("sec-websocket-key");
  if (key == request.headers.end() || trim(key->second).empty()) {
    return reject(400, "Sec-WebSocket-Key is required");
  }
  std::string accept;
  try {
    accept = websocket_accept_key(trim(key->second));
  } catch (const std::exception& error) {
    return reject(400, error.what());
  }

  try {
    send_all(
        socket,
        "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        "Sec-WebSocket-Accept: " +
            accept + "\r\nX-Request-ID: " + request_id.value() +
            "\r\nX-Mine-Teleop-Control-Capabilities: " + std::string(kNativeControlCapabilities) + "\r\nX-Mine-Teleop-Transport-Capabilities: " + std::string(detail::kControlTransportCapability) + "\r\n\r\n");
    ServerWebSocketConnection connection(socket, config_.max_signaling_payload_bytes);
    ScopedControlConnectionObservation observation{control_connection_observers_ && (send_only || control_receive_only)
        ? control_connection_observers_->observe(socket, parts[1], participant,
            send_only ? "cloud_control_ingress" : "cloud_control_delivery") : nullptr};
    const auto observe_phase = [&](ControlObservationPhase phase, std::uint64_t seq = 0) {
      if (observation.state) observation.state->begin(phase, seq);
    };
    const bool transport_protocol = query_value(request, "transport_protocol") == detail::kControlTransportCapability;
    std::shared_ptr<detail::SocketWakeup> wakeup;
    if (!send_only || transport_protocol) {
      wakeup = std::make_shared<detail::SocketWakeup>();
      std::lock_guard lock(mutex_);
      static_cast<void>(require_participant(parts[1], participant));
      auto& subscribers = signaling_wakeups_[message_key(parts[1], participant)];
      std::erase_if(subscribers, [](const auto& item) { return item.expired(); });
      subscribers.push_back(wakeup);
    }
    std::uint64_t last_vehicle_result_sent = 0, last_control_status_sent = 0;
    std::uint64_t last_vehicle_result_epoch_sent = 0, last_control_status_epoch_sent = 0;
    std::int64_t last_lease_expiry_sent = 0;
    std::uint64_t last_delivery_cursor_sent = 0;
    std::uint64_t last_control_seq_sent = 0;
    auto last_delivery_sent_at = std::chrono::steady_clock::time_point{};
    std::int64_t last_transport_sample_monotonic_ms = 0;
    std::int64_t last_receive_completed_monotonic_ms = 0;
    const auto socket_connection_started_monotonic_ms = observation.state ? observation.state->started() : monotonic_now_ms();
    while (true) {
      Json pending = Json::array();
      Json vehicle_transport_result;
      Json vehicle_transport_status = Json::array();
      std::int64_t authority_expiry = 0;
      const auto loop_mutex_wait_started = monotonic_now_ms();
      std::int64_t loop_mutex_acquired = 0;
      try {
        observe_phase(ControlObservationPhase::LoopMutex);
        std::lock_guard lock(mutex_);
        observe_phase(ControlObservationPhase::LoopCheck);
        loop_mutex_acquired = monotonic_now_ms();
        cleanup_expired_connections(now_ms());
        const auto& session = require_participant(parts[1], participant);
        validate_actor_credential(session, participant, credentials);
        if (transport_protocol && control_receive_only) authority_expiry = session.control_token_expires_at_ms;
        if (transport_protocol && send_only) {
          const auto latest = latest_vehicle_transport_results_.find(session.session_id);
          if (latest != latest_vehicle_transport_results_.end()) vehicle_transport_result = latest->second;
          const auto statuses = latest_vehicle_transport_status_.find(session.session_id);
          if (statuses != latest_vehicle_transport_status_.end())
            for (const auto& status : statuses->second) vehicle_transport_status.push_back(status);
        }
        if (!send_only) {
          pending = take_signaling_messages(
              parts[1],
              participant,
              control_receive_only ? std::string_view("control_command") : std::string_view{},
              false);
        }
      } catch (const std::exception& error) {
        Json denial = {{"error", error.what()}, {"event", "signaling_authority_lost"}};
        if (authenticated_authority_scope.is_object()) {
          auto scope = authenticated_authority_scope;
          { std::lock_guard lock(mutex_);
            const auto grant = direct_authority_journal_.find(scope.at("vehicle_id").get<std::string>());
            if (grant != direct_authority_journal_.end() && grant->value("issuer", "") == scope.at("issuer").get<std::string>() &&
                grant->value("session_id", "") == scope.at("session_id").get<std::string>() &&
                grant->value("connection_generation", std::uint64_t{0}) == scope.at("connection_generation").get<std::uint64_t>())
              scope["authority_epoch"] = grant->at("authority_epoch"); }
          denial["authority_scope"] = std::move(scope);
        }
        connection.send_json(denial);
        connection.send_close(1008, "signaling authority lost");
        return true;
      }
      if (authority_expiry > 0 && authority_expiry != last_lease_expiry_sent) {
        connection.send_json({{"event", "control_authority_lease"}, {"expires_at_utc_ms", authority_expiry}});
        last_lease_expiry_sent = authority_expiry;
      }
      if (vehicle_transport_result.is_object() &&
          (detail::feedback_transport_epoch(vehicle_transport_result) > last_vehicle_result_epoch_sent ||
           (detail::feedback_transport_epoch(vehicle_transport_result) == last_vehicle_result_epoch_sent &&
            vehicle_transport_result.value("result_seq", std::uint64_t{0}) > last_vehicle_result_sent))) {
        connection.send_json(vehicle_transport_result);
        last_vehicle_result_sent = vehicle_transport_result.at("result_seq").get<std::uint64_t>();
        last_vehicle_result_epoch_sent = detail::feedback_transport_epoch(vehicle_transport_result);
      }
      std::sort(vehicle_transport_status.begin(), vehicle_transport_status.end(), [](const Json& left, const Json& right) {
        return left.at("status").at("control_status_seq").get<std::uint64_t>() < right.at("status").at("control_status_seq").get<std::uint64_t>(); });
      for (const auto& status : vehicle_transport_status) {
        const auto sequence = status.at("status").at("control_status_seq").get<std::uint64_t>();
        const auto feedback_epoch = detail::feedback_transport_epoch(status);
        if (feedback_epoch > last_control_status_epoch_sent || (feedback_epoch == last_control_status_epoch_sent && sequence > last_control_status_sent)) {
          connection.send_json(status); last_control_status_sent = sequence; last_control_status_epoch_sent = feedback_epoch;
        }
      }
      const auto loop_check_completed = monotonic_now_ms();
      if (!send_only && !pending.empty()) {
        const auto delivery_cursor = pending.back().value("delivery_cursor", std::uint64_t{0});
        const auto timestamp = std::chrono::steady_clock::now();
        if (delivery_cursor > last_delivery_cursor_sent ||
            timestamp - last_delivery_sent_at >= std::chrono::milliseconds(500)) {
          Json delivery_trace;
          const bool trace_delivery = control_receive_only && native_control_trace_;
          if (trace_delivery) {
            const auto& message = pending.back();
            const auto& payload = message.value("payload", Json::object());
            delivery_trace = {
                {"stage", "delivery_send_completed"},
                {"trace_session_id", message.value("session_id", std::string(parts[1]))},
                {"vehicle_id", message.value("vehicle_id", "")},
                {"driver_id", message.value("driver_id", "")},
                {"seq", message.value("seq", std::uint64_t{0})},
                {"intent_seq", payload.value("intent_seq", std::uint64_t{0})},
                {"command_sent_at_utc_ms", message.value("sent_at_utc_ms", std::int64_t{0})},
                {"cloud_queued_at_utc_ms", message.value("queued_at_utc_ms", std::int64_t{0})},
                {"delivery_cursor", delivery_cursor},
                {"redelivery", delivery_cursor <= last_delivery_cursor_sent},
            };
          }
          for (const auto& delivered : pending) {
            if (delivered.value("type", "") == "control_command")
              last_control_seq_sent = std::max(last_control_seq_sent, delivered.value("seq", std::uint64_t{0}));
          }
          const auto diagnostic_transport = [&] {
            auto sample = connection.transport_diagnostics();
            sample["peer_is_loopback"] = sample.contains("peer_address")
                ? Json(is_loopback_bind_address(sample.at("peer_address").get<std::string>())) : Json(nullptr);
            sample.erase("peer_address");
            return sample;
          };
          if (trace_delivery) {
            observe_phase(ControlObservationPhase::TransportSample, last_control_seq_sent);
            const auto sample_started_ms = monotonic_now_ms();
            try { delivery_trace["transport_before_send"] = diagnostic_transport(); }
            catch (...) { delivery_trace["transport_before_send_unavailable"] = true; }
            delivery_trace["transport_before_send_sample_ms"] = monotonic_now_ms() - sample_started_ms;
          }
          const auto send_started_at_utc_ms = now_ms();
          const auto send_started_monotonic_ms = monotonic_now_ms();
          try {
            observe_phase(ControlObservationPhase::DeliverySend, last_control_seq_sent);
            connection.send_json(
                {{"event", "signaling_messages"},
                 {"delivery_cursor", delivery_cursor},
                 {"messages", std::move(pending)}});
          } catch (const std::exception& error) {
            if (trace_delivery) {
              delivery_trace["stage"] = "delivery_send_failed";
              delivery_trace["cloud_delivery_send_started_at_utc_ms"] =
                  send_started_at_utc_ms;
              delivery_trace["cloud_delivery_send_started_monotonic_ms"] =
                  send_started_monotonic_ms;
              delivery_trace["cloud_delivery_send_failed_at_utc_ms"] = now_ms();
              delivery_trace["cloud_delivery_send_failed_monotonic_ms"] =
                  monotonic_now_ms();
              delivery_trace["error"] = error.what();
              native_control_trace_->enqueue(std::move(delivery_trace));
            }
            throw;
          }
          const auto send_completed_at_utc_ms = now_ms();
          const auto send_completed_monotonic_ms = monotonic_now_ms();
          if (trace_delivery) {
            const auto queued_at_utc_ms =
                delivery_trace.value("cloud_queued_at_utc_ms", std::int64_t{0});
            delivery_trace["cloud_delivery_send_started_at_utc_ms"] =
                send_started_at_utc_ms;
            delivery_trace["cloud_delivery_send_started_monotonic_ms"] =
                send_started_monotonic_ms;
            delivery_trace["cloud_delivery_send_completed_at_utc_ms"] =
                send_completed_at_utc_ms;
            delivery_trace["cloud_delivery_send_completed_monotonic_ms"] =
                send_completed_monotonic_ms;
            delivery_trace["cloud_mailbox_to_send_ms"] = queued_at_utc_ms > 0
                ? std::max<std::int64_t>(0, send_started_at_utc_ms - queued_at_utc_ms)
                : 0;
            delivery_trace["cloud_delivery_send_call_ms"] =
                std::max<std::int64_t>(
                    0,
                    send_completed_monotonic_ms - send_started_monotonic_ms);
            observe_phase(ControlObservationPhase::TransportSample, last_control_seq_sent);
            const auto sample_started_ms = monotonic_now_ms();
            try { delivery_trace["transport_after_send"] = diagnostic_transport(); }
            catch (...) { delivery_trace["transport_after_send_unavailable"] = true; }
            delivery_trace["transport_after_send_sample_ms"] = monotonic_now_ms() - sample_started_ms;
            native_control_trace_->enqueue(std::move(delivery_trace));
          }
          last_delivery_cursor_sent = std::max(last_delivery_cursor_sent, delivery_cursor);
          last_delivery_sent_at = timestamp;
        }
      }

      WebSocketReceiveResult received;
      const auto receive_started_monotonic_ms = monotonic_now_ms();
      try {
        observe_phase(ControlObservationPhase::Receive);
        received = connection.receive_json(
            std::chrono::milliseconds(send_only || control_receive_only ? 10 : 50), wakeup.get());
      } catch (const std::exception& error) {
        if (send_only && native_control_trace_) {
          Json failure = {{"stage", "ingress_receive_failed"}, {"trace_session_id", parts[1]},
              {"driver_id", participant}, {"error", error.what()},
              {"cloud_receive_started_monotonic_ms", receive_started_monotonic_ms},
              {"cloud_receive_failed_monotonic_ms", monotonic_now_ms()},
              {"cloud_receive_failed_at_utc_ms", now_ms()}};
          try {
            failure["transport"] = connection.transport_diagnostics();
            failure["transport"]["connection_started_monotonic_ms"] = socket_connection_started_monotonic_ms;
          } catch (const std::exception&) {
            failure["transport_sample_failed"] = true;
          }
          native_control_trace_->enqueue(std::move(failure));
        }
        connection.send_json({{"error", error.what()}, {"event", "websocket_protocol_error"}});
        connection.send_close(1002, "websocket protocol error");
        return true;
      }
      const auto frame_received_monotonic_ms = monotonic_now_ms();
      const auto receive_loop_gap_ms = last_receive_completed_monotonic_ms > 0
          ? std::max<std::int64_t>(0, receive_started_monotonic_ms - last_receive_completed_monotonic_ms) : 0;
      last_receive_completed_monotonic_ms = frame_received_monotonic_ms;
      if (received.status == WebSocketReceiveStatus::Timeout ||
          received.status == WebSocketReceiveStatus::Notified) continue;
      if (received.status == WebSocketReceiveStatus::Closed) return true;
      const auto frame_received_at_utc_ms = now_ms();
      try {
        if (transport_protocol && control_receive_only && received.message.value("event", "") == "vehicle_control_status") {
          std::lock_guard status_lock(mutex_);
          cleanup_expired_connections(now_ms());
          const auto& session = require_participant(parts[1], participant);
          validate_actor_credential(session, participant, credentials);
          if (received.message.contains("feedback_transport") && !detail::verify_transport_message(received.message, session.transport_mac_key, true))
            throw std::invalid_argument("feedback status authentication failed");
          auto status = detail::bounded_vehicle_control_status(received.message, session.session_id, session.vehicle_id, session.driver_id);
          const auto event = status.at("status").at("event").get<std::string>();
          auto& statuses = latest_vehicle_transport_status_[session.session_id];
          if (!statuses.is_object()) statuses = Json::object();
          const auto epoch_of = [](const Json& item) { return item.contains("feedback_transport") ?
              detail::ControlTransportStamp::uint(item.at("feedback_transport"), "epoch") : std::uint64_t{0}; };
          if (!statuses.contains(event) || epoch_of(status) > epoch_of(statuses.at(event)) ||
              (epoch_of(status) == epoch_of(statuses.at(event)) && status.at("status").at("control_status_seq").get<std::uint64_t>() >
              statuses.at(event).at("status").at("control_status_seq").get<std::uint64_t>())) {
            statuses[event] = std::move(status);
            notify_signaling_recipient(session.session_id, session.driver_id);
          }
          continue;
        }
        if (transport_protocol && control_receive_only && received.message.value("event", "") == "vehicle_control_result") {
          std::lock_guard result_lock(mutex_);
          cleanup_expired_connections(now_ms());
          const auto& session = require_participant(parts[1], participant);
          validate_actor_credential(session, participant, credentials);
          if (!detail::verify_transport_message(received.message, session.transport_mac_key, true))
            throw std::invalid_argument("vehicle result authentication failed");
          auto result = detail::bounded_vehicle_control_result(received.message, session.session_id, session.vehicle_id, session.driver_id);
          auto& latest = latest_vehicle_transport_results_[session.session_id];
          if (!latest.is_object() || detail::feedback_transport_epoch(result) > detail::feedback_transport_epoch(latest) ||
              (detail::feedback_transport_epoch(result) == detail::feedback_transport_epoch(latest) &&
               result.at("result_seq").get<std::uint64_t>() > latest.value("result_seq", std::uint64_t{0}))) {
            latest = std::move(result);
            notify_signaling_recipient(session.session_id, session.driver_id);
          }
          continue;
        }
        if (!send_only && received.message.value("event", "") == "signaling_delivery_ack") {
          const auto delivery_cursor = required_uint64(received.message, "delivery_cursor");
          const auto reported_trace_session_id =
              received.message.value("trace_session_id", "");
          if (!reported_trace_session_id.empty() &&
              reported_trace_session_id != parts[1]) {
            throw std::invalid_argument(
                "delivery acknowledgement trace session does not match WebSocket session");
          }
          const auto reported_seq =
              received.message.value("seq", std::uint64_t{0});
          const auto reported_intent_seq =
              received.message.value("intent_seq", std::uint64_t{0});
          if (delivery_cursor > last_delivery_cursor_sent) {
            throw std::invalid_argument("delivery acknowledgement exceeds the last delivered cursor");
          }
          const auto ack_received_at_utc_ms = now_ms();
          const auto ack_received_monotonic_ms = monotonic_now_ms();
          std::size_t acknowledged = 0;
          Json acknowledgement_trace;
          {
            std::lock_guard lock(mutex_);
            cleanup_expired_connections(now_ms());
            const auto& session = require_participant(parts[1], participant);
            validate_actor_credential(session, participant, credentials);
            if (control_receive_only && native_control_trace_) {
              acknowledgement_trace = {
                  {"stage", "delivery_ack_received"},
                  {"trace_session_id", std::string(parts[1])},
                  {"vehicle_id", session.vehicle_id},
                  {"driver_id", session.driver_id},
                  {"seq", reported_seq},
                  {"intent_seq", reported_intent_seq},
                  {"delivery_cursor", delivery_cursor},
                  {"vehicle_reported_seq", reported_seq},
                  {"vehicle_reported_intent_seq", reported_intent_seq},
                  {"cloud_delivery_ack_received_at_utc_ms", ack_received_at_utc_ms},
                  {"cloud_delivery_ack_received_monotonic_ms", ack_received_monotonic_ms},
              };
              const auto queued = latest_control_messages_.find(
                  message_key(parts[1], participant));
              if (queued != latest_control_messages_.end() &&
                  queued->second.delivery_cursor <= delivery_cursor) {
                acknowledgement_trace["seq"] = queued->second.metadata.seq;
                acknowledgement_trace["intent_seq"] =
                    queued->second.payload.value("intent_seq", std::uint64_t{0});
                acknowledgement_trace["command_sent_at_utc_ms"] =
                    queued->second.metadata.sent_at_utc_ms;
                acknowledgement_trace["cloud_queued_at_utc_ms"] =
                    queued->second.queued_at_utc_ms;
                acknowledgement_trace["cloud_queue_to_vehicle_ack_ms"] =
                    std::max<std::int64_t>(
                        0,
                        ack_received_at_utc_ms - queued->second.queued_at_utc_ms);
              }
            }
            acknowledgement_trace["vehicle_feedback_present"] = received.message.contains("control_feedback");
            if (control_receive_only && received.message.contains("control_feedback")) {
              const auto& feedback = received.message.at("control_feedback");
              const auto feedback_seq = required_uint64(feedback, "command_seq");
              if (!feedback.is_object() || participant != session.vehicle_id ||
                  feedback.value("session_id", "") != session.session_id ||
                  feedback.value("vehicle_id", "") != session.vehicle_id ||
                  feedback.value("driver_id", "") != session.driver_id ||
                  feedback_seq == 0 || feedback_seq != reported_seq || feedback_seq > last_control_seq_sent ||
                  required_uint64(feedback, "intent_seq") != reported_intent_seq ||
                  !feedback.at("accepted").is_boolean() || !feedback.at("rearm_required").is_boolean() ||
                  (feedback.at("rearm_required").get<bool>() &&
                   (feedback.at("accepted").get<bool>() || required_uint64(feedback, "control_status_seq") == 0))) {
                throw std::invalid_argument("vehicle control feedback does not match the delivered command/session");
              }
              auto& latest = latest_vehicle_control_feedback_[session.session_id];
              acknowledgement_trace["vehicle_feedback_rearm_required"] = feedback.at("rearm_required");
              acknowledgement_trace["vehicle_feedback_command_seq"] = feedback_seq;
              if (!latest.is_object() || feedback_seq > latest.value("command_seq", std::uint64_t{0})) {
                // Store only bounded fields from the authenticated vehicle. An
                // ingress ACK retains its meaning; this is a separate result.
                latest = {{"session_id", session.session_id}, {"vehicle_id", session.vehicle_id},
                          {"driver_id", session.driver_id}, {"command_seq", feedback_seq},
                          {"intent_seq", reported_intent_seq}, {"accepted", feedback.at("accepted")},
                          {"rearm_required", feedback.at("rearm_required")},
                          {"control_status_seq", required_uint64(feedback, "control_status_seq")}};
              }
            }
            acknowledged = acknowledge_signaling_messages(
                parts[1],
                participant,
                delivery_cursor,
                control_receive_only);
          }
          if (control_receive_only && native_control_trace_) {
            acknowledgement_trace["acknowledged"] = acknowledged;
            native_control_trace_->enqueue(std::move(acknowledgement_trace));
          }
          observe_phase(ControlObservationPhase::DeliveryAck, reported_seq);
          connection.send_json(
              {{"event", "signaling_delivery_acknowledged"},
               {"delivery_cursor", delivery_cursor},
               {"acknowledged", acknowledged}});
          continue;
        }
        if (control_receive_only) {
          throw std::invalid_argument(
              "control-command receive WebSocket accepts delivery acknowledgements only");
        }
        Json acknowledgement;
        const auto ingress_mutex_wait_started = monotonic_now_ms();
        std::int64_t ingress_mutex_acquired = 0;
        std::int64_t authority_check_completed = 0;
        {
          observe_phase(ControlObservationPhase::IngressMutex, received.message.value("seq", std::uint64_t{0}));
          std::lock_guard lock(mutex_);
          observe_phase(ControlObservationPhase::IngressCheck);
          ingress_mutex_acquired = monotonic_now_ms();
          cleanup_expired_connections(now_ms());
          const auto& session = require_participant(parts[1], participant);
          validate_actor_credential(session, participant, credentials);
          if (send_only && received.message.value("type", "") != "control_command") {
            throw std::invalid_argument(
                "send-only control WebSocket accepts control_command messages only");
          }
          authority_check_completed = monotonic_now_ms();
          acknowledgement = enqueue_signaling_message(parts[1], received.message, participant);
          if (send_only) {
            const auto feedback = latest_vehicle_control_feedback_.find(session.session_id);
            if (feedback != latest_vehicle_control_feedback_.end())
              acknowledgement["vehicle_control_feedback"] = feedback->second;
          }
        }
        Json acknowledgement_trace;
        if (native_control_trace_ && received.message.value("type", "") == "control_command") {
          acknowledgement_trace = {
              {"trace_session_id", parts[1]},
              {"vehicle_id", received.message.value("vehicle_id", "")},
              {"driver_id", received.message.value("driver_id", "")},
              {"seq", acknowledgement.value("seq", std::uint64_t{0})},
              {"intent_seq", received.message.at("payload").value("intent_seq", std::uint64_t{0})},
              {"delivery_cursor", acknowledgement.value("delivery_cursor", std::uint64_t{0})},
              {"cloud_received_at_utc_ms", acknowledgement.value("cloud_received_at_utc_ms", std::int64_t{0})},
              {"cloud_queued_at_utc_ms", acknowledgement.value("cloud_queued_at_utc_ms", std::int64_t{0})},
              {"ack_send_started_at_utc_ms", now_ms()},
              {"ack_send_started_monotonic_ms", monotonic_now_ms()},
              {"cloud_frame_received_at_utc_ms", frame_received_at_utc_ms},
              {"cloud_frame_received_monotonic_ms", frame_received_monotonic_ms},
              {"cloud_receive_started_monotonic_ms", receive_started_monotonic_ms},
              {"cloud_receive_call_ms", std::max<std::int64_t>(0, frame_received_monotonic_ms - receive_started_monotonic_ms)},
              {"cloud_receive_wait_ms", received.receive_wait_ms},
              {"cloud_frame_assembly_ms", received.frame_assembly_ms},
              {"cloud_json_parse_ms", received.json_parse_ms},
              {"cloud_receive_loop_gap_ms", receive_loop_gap_ms},
              {"cloud_loop_mutex_wait_ms", std::max<std::int64_t>(0, loop_mutex_acquired - loop_mutex_wait_started)},
              {"cloud_loop_authority_check_ms", std::max<std::int64_t>(0, loop_check_completed - loop_mutex_acquired)},
              {"cloud_ingress_mutex_wait_ms", std::max<std::int64_t>(0, ingress_mutex_acquired - ingress_mutex_wait_started)},
              {"cloud_ingress_authority_check_ms", std::max<std::int64_t>(0, authority_check_completed - ingress_mutex_acquired)},
          };
          if (frame_received_monotonic_ms - last_transport_sample_monotonic_ms >= 1000) {
            try {
              acknowledgement_trace["transport"] = connection.transport_diagnostics();
              acknowledgement_trace["transport"]["connection_started_monotonic_ms"] = socket_connection_started_monotonic_ms;
              last_transport_sample_monotonic_ms = frame_received_monotonic_ms;
            } catch (const std::exception&) {
              acknowledgement_trace["transport_sample_failed"] = true;
            }
          }
        }
        const auto finish_ack_trace = [&](bool sent, const char* error = nullptr) {
          if (acknowledgement_trace.is_null()) return;
          const auto completed_monotonic_ms = monotonic_now_ms();
          acknowledgement_trace["stage"] = sent
              ? "ingress_ack_send_completed" : "ingress_ack_send_failed";
          acknowledgement_trace["ack_send_completed_at_utc_ms"] = now_ms();
          acknowledgement_trace["ack_send_completed_monotonic_ms"] = completed_monotonic_ms;
          acknowledgement_trace["ack_send_call_ms"] = std::max<std::int64_t>(
              0, completed_monotonic_ms - acknowledgement_trace.at(
                  "ack_send_started_monotonic_ms").get<std::int64_t>());
          if (error) acknowledgement_trace["error"] = error;
          native_control_trace_->enqueue(std::move(acknowledgement_trace));
        };
        try {
          observe_phase(ControlObservationPhase::IngressAck);
          connection.send_json(acknowledgement);
        } catch (const std::exception& error) {
          finish_ack_trace(false, error.what());
          throw;
        }
        finish_ack_trace(true);
      } catch (const std::exception& error) {
        connection.send_json({{"error", error.what()}, {"event", "signaling_message_rejected"}});
      }
    }
  } catch (const std::exception&) {
    return true;
  }
}

Json SignalingService::take_signaling_messages(
    std::string_view session_id,
    std::string_view recipient,
    std::string_view requested_types,
    bool consume) {
  Json values = Json::array();
  std::vector<std::string> types;
  std::size_t start = 0;
  while (start <= requested_types.size()) {
    const auto end = requested_types.find(',', start);
    const auto value = trim(std::string(requested_types.substr(
        start,
        end == std::string_view::npos ? requested_types.size() - start : end - start)));
    if (!value.empty()) types.push_back(value);
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  const auto requested = [&](std::string_view type) {
    return requested_types.empty() ||
        std::find(types.begin(), types.end(), type) != types.end();
  };
  const auto recipient_key = message_key(session_id, recipient);
  const auto timestamp_monotonic_ms = monotonic_now_ms();

  auto latest_control = latest_control_messages_.find(recipient_key);
  if (latest_control != latest_control_messages_.end() &&
      timestamp_monotonic_ms - latest_control->second.queued_at_monotonic_ms >=
          config_.native_control_message_ttl_ms) {
    if (native_control_trace_) {
      const auto& expired = latest_control->second;
      native_control_trace_->enqueue({
          {"stage", "mailbox_expired"},
          {"trace_session_id", expired.metadata.session_id},
          {"vehicle_id", expired.metadata.vehicle_id},
          {"driver_id", expired.metadata.driver_id},
          {"seq", expired.metadata.seq},
          {"intent_seq", expired.payload.value("intent_seq", std::uint64_t{0})},
          {"command_sent_at_utc_ms", expired.metadata.sent_at_utc_ms},
          {"cloud_queued_at_utc_ms", expired.queued_at_utc_ms},
          {"cloud_queued_monotonic_ms", expired.queued_at_monotonic_ms},
          {"cloud_expired_at_utc_ms", now_ms()},
          {"cloud_expired_monotonic_ms", timestamp_monotonic_ms},
          {"cloud_mailbox_age_ms", std::max<std::int64_t>(
                                           0,
                                           timestamp_monotonic_ms -
                                               expired.queued_at_monotonic_ms)},
          {"delivery_cursor", expired.delivery_cursor},
      });
    }
    latest_control_messages_.erase(latest_control);
    latest_control = latest_control_messages_.end();
  }
  if (latest_control != latest_control_messages_.end() && requested("control_command")) {
    values.push_back(latest_control->second.to_json());
    if (consume) latest_control_messages_.erase(latest_control);
  }

  auto found = messages_.find(recipient_key);
  if (found != messages_.end()) {
    std::erase_if(found->second, [&](const auto& message) {
      return timestamp_monotonic_ms - message.queued_at_monotonic_ms >=
          config_.signaling_message_ttl_ms;
    });
    if (found->second.empty()) {
      messages_.erase(found);
      found = messages_.end();
    }
  }
  if (found != messages_.end()) {
    std::vector<Message> remaining;
    for (const auto& message : found->second) {
      if (requested(message.type)) {
        values.push_back(message.to_json());
      } else if (consume) {
        remaining.push_back(message);
      }
    }
    if (consume) {
      if (remaining.empty()) {
        messages_.erase(found);
      } else {
        found->second = std::move(remaining);
      }
    }
  }
  std::sort(values.begin(), values.end(), [](const Json& left, const Json& right) {
    return left.value("delivery_cursor", std::uint64_t{0}) <
        right.value("delivery_cursor", std::uint64_t{0});
  });
  return values;
}

std::size_t SignalingService::acknowledge_signaling_messages(
    std::string_view session_id,
    std::string_view recipient,
    std::uint64_t delivery_cursor,
    bool control_only) {
  const auto recipient_key = message_key(session_id, recipient);
  std::size_t acknowledged = 0;
  if (!control_only) {
    auto found = messages_.find(recipient_key);
    if (found != messages_.end()) {
      const auto previous_size = found->second.size();
      std::erase_if(found->second, [&](const auto& message) {
        return message.delivery_cursor <= delivery_cursor;
      });
      acknowledged += previous_size - found->second.size();
      if (found->second.empty()) messages_.erase(found);
    }
  }
  const auto latest_control = latest_control_messages_.find(recipient_key);
  if (latest_control != latest_control_messages_.end() &&
      latest_control->second.delivery_cursor <= delivery_cursor) {
    latest_control_messages_.erase(latest_control);
    ++acknowledged;
  }
  return acknowledged;
}

void SignalingService::notify_signaling_recipient(std::string_view session_id, std::string_view recipient) {
  const auto found = signaling_wakeups_.find(message_key(session_id, recipient));
  if (found == signaling_wakeups_.end()) return;
  std::erase_if(found->second, [&](const auto& subscriber) {
    const auto wakeup = subscriber.lock();
    if (!wakeup) return true;
    // The existing bounded receive timeout remains a fallback if a local
    // notification fails; never roll back or replay an already queued command.
    if (!wakeup->notify()) try_audit("signaling_wakeup_failed",
        {{"session_id", session_id}, {"recipient", recipient}});
    return false;
  });
}

Json SignalingService::enqueue_signaling_message(
    std::string_view session_id,
    const Json& value,
    std::optional<std::string_view> authenticated_actor) {
  const auto cloud_ingress_started_at_utc_ms = now_ms();
  const auto cloud_ingress_started_monotonic_ms = monotonic_now_ms();
  const auto sender = required_string(value, "sender");
  const auto recipient = required_string(value, "recipient");
  const auto type = required_string(value, "type");
  static const std::vector<std::string> allowed{
      "webrtc_offer", "webrtc_answer", "ice_candidate", "media_capabilities", "media_fallback",
      "connection_status", "telemetry", "media_status", "session_event", "control_command", "control_management", "control_status"};
  if (std::find(allowed.begin(), allowed.end(), type) == allowed.end()) {
    throw std::invalid_argument("unsupported signaling message type");
  }
  const auto& session = require_participant(session_id, sender);
  if (authenticated_actor.has_value()) {
    if (sender != authenticated_actor.value()) {
      throw Unauthorized("sender is not authenticated websocket participant");
    }
  } else {
    validate_actor_credential(session, sender, value);
  }
  const auto metadata = ProtocolMetadata::from_json(value);
  validate_message_metadata(session, metadata);
  if (recipient != session.driver_id && recipient != session.vehicle_id) {
    throw Unauthorized("recipient is not current session participant");
  }
  if (sender == recipient) throw Unauthorized("signaling messages must target the other session participant");
  const bool driver_to_vehicle = sender == session.driver_id && recipient == session.vehicle_id;
  const bool vehicle_to_driver = sender == session.vehicle_id && recipient == session.driver_id;
  if ((type == "media_capabilities" || type == "media_fallback" || type == "webrtc_answer") &&
      !driver_to_vehicle) {
    throw Unauthorized(type + " route is invalid");
  }
  if (type == "webrtc_offer" && !vehicle_to_driver) throw Unauthorized("webrtc_offer route is invalid");
  if ((type == "control_management" && !driver_to_vehicle) || (type == "control_status" && !vehicle_to_driver))
    throw Unauthorized("control management/status route is invalid");
  if (type == "control_command" && !driver_to_vehicle) {
    throw Unauthorized("control_command route is invalid");
  }
  if (type == "ice_candidate" && !driver_to_vehicle && !vehicle_to_driver) {
    throw Unauthorized("ice_candidate route is invalid");
  }
  const auto payload = value.value("payload", Json::object());
  if (!payload.is_object()) throw std::invalid_argument("payload must be an object");
  if (payload.dump().size() > config_.max_signaling_payload_bytes) {
    throw std::invalid_argument("signaling payload exceeds configured limit");
  }
  if (type == "webrtc_offer" || type == "webrtc_answer") {
    const auto sdp = required_string(payload, "sdp");
    if (sdp.size() > config_.max_sdp_bytes) throw std::invalid_argument("WebRTC SDP exceeds configured limit");
    const auto expected_description = type == "webrtc_offer" ? "offer" : "answer";
    if (payload.value("type", "") != expected_description) {
      throw std::invalid_argument("WebRTC SDP type does not match signaling message type");
    }
  }
  if (type == "ice_candidate") {
    const auto candidate = required_string(payload, "candidate");
    if (candidate.size() > config_.max_ice_candidate_bytes) {
      throw std::invalid_argument("WebRTC ICE candidate exceeds configured limit");
    }
  }
  std::uint64_t control_intent_seq = 0;
  if (type == "control_command") {
    const auto command = ControlCommand::from_json(payload);
    control_intent_seq = required_uint64(payload, "intent_seq");
    if (control_intent_seq == 0) throw std::invalid_argument("intent_seq must be positive");
    if (!payload.contains("intent_fresh") || !payload.at("intent_fresh").is_boolean()) {
      throw std::invalid_argument("intent_fresh must be a boolean");
    }
    if (command.protocol_version != metadata.protocol_version ||
        command.vehicle_id != metadata.vehicle_id ||
        command.driver_id != metadata.driver_id ||
        command.session_id != metadata.session_id ||
        command.seq != metadata.seq ||
        command.sent_at_utc_ms != metadata.sent_at_utc_ms) {
      throw std::invalid_argument("control command payload metadata does not match signaling wrapper");
    }
    if (command.control_token != session.control_token) {
      throw Unauthorized("control command token does not match active session");
    }
  }
  const auto sequence_key = message_key(session_id, sender) +
      (type == "control_command" ? ":native_control" : "");
  const auto fingerprint = recipient + "\n" + type + "\n" + metadata.to_json().dump() + "\n" + payload.dump();
  if (const auto accepted = last_accepted_messages_.find(sequence_key); accepted != last_accepted_messages_.end()) {
    if (metadata.seq < accepted->second.sequence) {
      throw Conflict(
          "signaling message sequence is older than the previous message",
          "signaling_sequence_older",
          {{"received_seq", metadata.seq}, {"last_accepted_seq", accepted->second.sequence}});
    }
    if (metadata.seq == accepted->second.sequence) {
      if (fingerprint != accepted->second.fingerprint) {
        throw Conflict(
            "signaling message sequence was reused with different content",
            "signaling_sequence_reused",
            {{"received_seq", metadata.seq}, {"last_accepted_seq", accepted->second.sequence}});
      }
      auto acknowledgement = accepted->second.acknowledgement;
      acknowledgement["duplicate"] = true;
      if (type == "control_command" && native_control_trace_) {
        native_control_trace_->enqueue({
            {"stage", "ingress_duplicate_acknowledged"},
            {"trace_session_id", std::string(session_id)},
            {"vehicle_id", metadata.vehicle_id},
            {"driver_id", metadata.driver_id},
            {"seq", metadata.seq},
            {"intent_seq", control_intent_seq},
            {"command_sent_at_utc_ms", metadata.sent_at_utc_ms},
            {"cloud_received_at_utc_ms", cloud_ingress_started_at_utc_ms},
            {"cloud_received_monotonic_ms", cloud_ingress_started_monotonic_ms},
            {"delivery_cursor", acknowledgement.value("delivery_cursor", std::uint64_t{0})},
        });
      }
      audit(
          "signaling_retry_acknowledged",
          {{"session_id", session_id},
           {"vehicle_id", metadata.vehicle_id},
           {"driver_id", metadata.driver_id},
           {"seq", metadata.seq},
           {"sender", sender},
           {"recipient", recipient},
           {"message_id", acknowledgement.value("message_id", "")}});
      return acknowledgement;
    }
  }
  const auto recipient_key = message_key(session_id, recipient);
  std::uint64_t replaced_seq = 0;
  std::uint64_t replaced_delivery_cursor = 0;
  std::int64_t replaced_queued_at_utc_ms = 0;
  if (type == "control_command") {
    const auto previous = latest_control_messages_.find(recipient_key);
    if (previous != latest_control_messages_.end()) {
      replaced_seq = previous->second.metadata.seq;
      replaced_delivery_cursor = previous->second.delivery_cursor;
      replaced_queued_at_utc_ms = previous->second.queued_at_utc_ms;
    }
  }
  const auto delivery_cursor = ++next_delivery_cursors_[recipient_key];
  const auto cloud_queued_at_utc_ms = now_ms();
  const auto cloud_queued_monotonic_ms = monotonic_now_ms();
  const Message queued_message{
      metadata,
      sender,
      recipient,
      type,
      payload,
      cloud_queued_at_utc_ms,
      cloud_queued_monotonic_ms,
      delivery_cursor};
  std::size_t queued = 1;
  if (type == "control_command") {
    latest_control_messages_.insert_or_assign(recipient_key, queued_message);
  } else {
    auto& queue = messages_[recipient_key];
    queue.push_back(queued_message);
    queued = queue.size();
  }
  Json acknowledgement = {
      {"queued", queued},
      {"event", "signaling_ack"},
      {"type", type},
      {"seq", metadata.seq},
      {"message_id", std::string(session_id) + ":" + sender + ":" + std::to_string(metadata.seq)},
      {"delivery_cursor", delivery_cursor},
      {"duplicate", false}};
  if (type == "control_command") {
    acknowledgement["cloud_received_at_utc_ms"] = cloud_ingress_started_at_utc_ms;
    acknowledgement["cloud_queued_at_utc_ms"] = cloud_queued_at_utc_ms;
    acknowledgement["cloud_ingress_processing_ms"] = std::max<std::int64_t>(
        0,
        cloud_queued_monotonic_ms - cloud_ingress_started_monotonic_ms);
  }
  last_accepted_messages_[sequence_key] = AcceptedMessage{metadata.seq, fingerprint, acknowledgement};
  notify_signaling_recipient(session_id, recipient);
  if (type == "control_command" && native_control_trace_) {
    native_control_trace_->enqueue({
        {"stage", "ingress_queued"},
        {"trace_session_id", std::string(session_id)},
        {"vehicle_id", metadata.vehicle_id},
        {"driver_id", metadata.driver_id},
        {"seq", metadata.seq},
        {"intent_seq", control_intent_seq},
        {"command_sent_at_utc_ms", metadata.sent_at_utc_ms},
        {"cloud_received_at_utc_ms", cloud_ingress_started_at_utc_ms},
        {"cloud_received_monotonic_ms", cloud_ingress_started_monotonic_ms},
        {"cloud_queued_at_utc_ms", cloud_queued_at_utc_ms},
        {"cloud_queued_monotonic_ms", cloud_queued_monotonic_ms},
        {"driver_to_cloud_utc_delta_ms",
         cloud_ingress_started_at_utc_ms - metadata.sent_at_utc_ms},
        {"cloud_ingress_processing_ms", std::max<std::int64_t>(
                                             0,
                                             cloud_queued_monotonic_ms -
                                                 cloud_ingress_started_monotonic_ms)},
        {"delivery_cursor", delivery_cursor},
        {"mailbox_replaced_seq", replaced_seq},
        {"mailbox_replaced_delivery_cursor", replaced_delivery_cursor},
        {"mailbox_replaced_age_ms",
         replaced_queued_at_utc_ms > 0
             ? std::max<std::int64_t>(0, cloud_queued_at_utc_ms - replaced_queued_at_utc_ms)
             : 0},
        {"transport", authenticated_actor.has_value() ? "websocket" : "http"},
    });
  }
  if (type != "control_command") {
    audit(
        type,
        {{"session_id", session_id},
         {"vehicle_id", metadata.vehicle_id},
         {"driver_id", metadata.driver_id},
         {"seq", metadata.seq},
         {"sender", sender},
         {"recipient", recipient},
         {"transport", authenticated_actor.has_value() ? "websocket" : "http"}});
  }
  return acknowledgement;
}

ServerResponse SignalingService::handle_get(const HttpRequest& request) {
  if (request.path == "/health") return ServerResponse::json(200, health());
  if (request.path == "/time") {
    const auto server_receive_ms = now_ms();
    const auto encoded_client_send_ms = query_value(request, "client_send_ms");
    if (encoded_client_send_ms.empty()) throw std::invalid_argument("client_send_ms is required");
    std::size_t consumed = 0;
    std::int64_t client_send_ms = 0;
    try {
      client_send_ms = std::stoll(encoded_client_send_ms, &consumed);
    } catch (const std::exception&) {
      throw std::invalid_argument("client_send_ms must be an integer");
    }
    if (consumed != encoded_client_send_ms.size()) {
      throw std::invalid_argument("client_send_ms must be an integer");
    }
    return ServerResponse::json(
        200,
        {{"time_domain", "signaling_server"},
         {"client_send_ms", client_send_ms},
         {"server_receive_ms", server_receive_ms},
         {"server_send_ms", now_ms()}});
  }
  const auto parts = path_parts(request.path);
  std::lock_guard lock(mutex_);
  cleanup_expired_connections(now_ms());
  if (parts.size() == 3 && parts[0] == "drivers" && parts[2] == "vehicles") {
    const auto& driver_id = parts[1];
    validate_driver_token(
        driver_id,
        credential_value(request, "token", "x-mine-teleop-driver-token"));
    const auto permission = config_.driver_vehicle_permissions.find(driver_id);
    Json vehicles = Json::array();
    if (permission != config_.driver_vehicle_permissions.end()) {
      std::vector<std::string> vehicle_ids(permission->second.begin(), permission->second.end());
      std::sort(vehicle_ids.begin(), vehicle_ids.end());
      for (const auto& vehicle_id : vehicle_ids) {
        const bool revoked = revoked_vehicles_.contains(vehicle_id);
        const bool online = !revoked && online_vehicles_.contains(vehicle_id);
        const Session* active = nullptr;
        for (const auto& [session_id, session] : sessions_) {
          static_cast<void>(session_id);
          if (session.vehicle_id == vehicle_id && session.state != SessionState::Closed) {
            active = &session;
            break;
          }
        }
        vehicles.push_back(
            {{"vehicle_id", vehicle_id},
             {"state", revoked ? "revoked" : (active == nullptr ? (online ? "online" : "offline") : to_string(active->state))},
             {"online", online},
             {"controllable", online && active == nullptr},
             {"native_control_capabilities", online ? online_vehicles_.at(vehicle_id).native_control_capabilities : ""},
             {"mobile_approval_required", config_.mobile_approval_vehicles.contains(vehicle_id)},
             {"controlled_by", active == nullptr ? "" : active->driver_id},
             {"session_id", active == nullptr ? "" : active->session_id}});
      }
    }
    audit("authorized_vehicles_listed", {{"driver_id", driver_id}, {"vehicle_count", vehicles.size()}});
    return ServerResponse::json(200, {{"driver_id", driver_id}, {"vehicles", std::move(vehicles)},
        {"native_control_capabilities", kNativeControlCapabilities}});
  }
  if (parts.size() == 3 && parts[0] == "signaling" && parts[2] == "messages") {
    const auto recipient = query_value(request, "recipient");
    if (recipient.empty()) throw std::invalid_argument("recipient is required");
    const auto& session = require_participant(parts[1], recipient);
    if (recipient == session.driver_id) {
      validate_driver_token(
          recipient,
          credential_value(request, "token", "x-mine-teleop-driver-token"));
    } else {
      validate_vehicle_connection(
          recipient,
          credential_value(request, "device_token", "x-mine-teleop-device-token"),
          required_uint64(Json{{"connection_generation", query_value(request, "connection_generation")}}, "connection_generation"));
    }
    return ServerResponse::json(
        200,
        {{"messages", take_signaling_messages(parts[1], recipient, query_value(request, "types"))}});
  }
  if (parts.size() == 3 && parts[0] == "vehicles" && parts[2] == "session") {
    const auto& vehicle_id = parts[1];
    validate_vehicle_connection(
        vehicle_id,
        credential_value(request, "device_token", "x-mine-teleop-device-token"),
        required_uint64(Json{{"connection_generation", query_value(request, "connection_generation")}}, "connection_generation"));
    for (const auto& [id, session] : sessions_) {
      static_cast<void>(id);
      if (session.vehicle_id == vehicle_id && session.state == SessionState::Active) {
        return ServerResponse::json(
            200,
            {{"vehicle_id", vehicle_id},
             {"session_id", session.session_id},
             {"driver_id", session.driver_id},
             {"state", to_string(session.state)},
             {"control_token", session.control_token},
             {"transport_mac_key", session.transport_mac_key},
             {"direct_authority_configuration", session.direct_authority_enabled ? Json{
                 {"protocol", detail::kDirectAuthorityCapability}, {"issuer", service_instance_id_},
                 {"maximum_duration_ms", config_.experimental_direct_authority_lease_ms},
                 {"connection_generation", online_vehicles_.at(vehicle_id).generation}} : Json(nullptr)},
             {"control_token_expires_at_utc_ms", session.control_token_expires_at_ms},
             {"connection_generation", online_vehicles_.at(vehicle_id).generation}});
      }
    }
    return ServerResponse::json(
        200,
        {{"vehicle_id", vehicle_id},
         {"session_id", ""},
         {"state", "online"},
         {"connection_generation", online_vehicles_.at(vehicle_id).generation}});
  }
  if (parts.size() == 2 && parts[0] == "sessions") {
    const auto actor = query_value(request, "actor");
    const auto& session = require_participant(parts[1], actor);
    Json credentials = {
        {"token", credential_value(request, "token", "x-mine-teleop-driver-token")},
        {"device_token", credential_value(request, "device_token", "x-mine-teleop-device-token")},
        {"connection_generation", query_value(request, "connection_generation")}};
    validate_actor_credential(session, actor, credentials);
    return ServerResponse::json(200, session.to_json());
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "ice_servers") {
    const auto actor = query_value(request, "actor");
    const auto& session = require_participant(parts[1], actor);
    Json credentials = {
        {"token", credential_value(request, "token", "x-mine-teleop-driver-token")},
        {"device_token", credential_value(request, "device_token", "x-mine-teleop-device-token")},
        {"connection_generation", query_value(request, "connection_generation")}};
    validate_actor_credential(session, actor, credentials);
    Json servers = Json::array();
    if (!config_.stun_urls.empty()) servers.push_back({{"urls", config_.stun_urls}});
    std::int64_t expires_at_utc_ms = 0;
    if (!config_.turn_urls.empty()) {
      const auto expires_at_seconds = now_ms() / 1000 + config_.turn_credential_ttl_seconds;
      const auto username = std::to_string(expires_at_seconds) + ":" + config_.turn_realm + ":" +
          session.session_id + ":" + std::string(actor);
      servers.push_back(
          {{"urls", config_.turn_urls},
           {"username", username},
           {"credential", turn_rest_credential(config_.turn_static_auth_secret, username)},
           {"credentialType", "password"}});
      expires_at_utc_ms = expires_at_seconds * 1000;
    }
    audit(
        "ice_servers_issued",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"actor", actor},
         {"ice_server_count", servers.size()},
         {"turn_server_count", config_.turn_urls.size()},
         {"expires_at_utc_ms", expires_at_utc_ms}});
    return ServerResponse::json(
        200,
        {{"session_id", session.session_id},
         {"ice_servers", std::move(servers)},
         {"expires_at_utc_ms", expires_at_utc_ms}});
  }
  return ServerResponse::json(404, {{"error", "not found"}});
}

ServerResponse SignalingService::handle_direct_authority_post(const HttpRequest& request) {
  const auto value = request.json_body();
  const auto parts = path_parts(request.path);
  std::lock_guard state_lock(mutex_);
  cleanup_expired_connections(now_ms());
  if (parts.size() == 3 && parts[0] == "vehicles" && parts[2] == "direct-authority") {
    const auto vehicle = parts[1];
    const auto generation = required_uint64(value, "connection_generation");
    validate_vehicle_connection(vehicle, optional_string(value, "device_token"), generation);
    if (config_.experimental_direct_authority_lease_ms <= 0) throw Conflict("direct authority is disabled", "direct_authority_disabled");
    const auto session_id = required_string(value, "session_id");
    const auto nonce = required_string(value, "nonce");
    if (nonce.size() > 128) throw std::invalid_argument("authority nonce too long");
    auto& session = require_participant(session_id, vehicle);
    if (session.vehicle_id != vehicle || session.state != SessionState::Active || !session.direct_authority_enabled)
      throw Unauthorized("direct authority session is not active");
    const auto budget = required_int64(value, "maximum_duration_ms");
    const auto configured = config_.experimental_direct_authority_lease_ms;
    if (configured > budget) throw Conflict("direct authority duration exceeds vehicle cap", "direct_authority_budget_mismatch");
    const auto now = now_ms(), monotonic = monotonic_now_ms();
    const auto remaining_token = session.control_token_expires_at_ms - now;
    if (remaining_token <= 0) throw Unauthorized("session token requires renewal before short authority");
    const auto duration = std::min(configured, remaining_token);
    auto previous = direct_authority_journal_.value(vehicle, Json::object());
    const bool same = previous.value("issuer", "") == service_instance_id_ && previous.value("session_id", "") == session_id &&
        previous.value("connection_generation", std::uint64_t{0}) == generation;
    const bool live = direct_authority_vehicle_reserved(vehicle);
    if (!same && live) throw Conflict("previous direct authority is still reserved", "direct_authority_reserved");
    if (same && previous.value("nonce", "") == nonce) {
      return ServerResponse::json(200, previous);
    }
    const auto retired_epoch = value.value("retired_authority_epoch", std::uint64_t{0});
    std::uint64_t epoch = same && live && retired_epoch != previous.value("authority_epoch", std::uint64_t{0})
        ? previous.at("authority_epoch").get<std::uint64_t>() : 0;
    if (!epoch) {
      if (direct_authority_next_epoch_ == std::numeric_limits<std::uint64_t>::max()) throw ServiceUnavailable("authority epoch exhausted");
      epoch = ++direct_authority_next_epoch_;
    }
    const auto old_sequence = same ? previous.value("lease_seq", std::uint64_t{0}) : 0;
    if (old_sequence == std::numeric_limits<std::uint64_t>::max() || now > std::numeric_limits<std::int64_t>::max() - duration ||
        monotonic > std::numeric_limits<std::int64_t>::max() - duration) throw ServiceUnavailable("authority sequence exhausted");
    detail::DirectAuthorityGrant grant{service_instance_id_, vehicle, session.driver_id, session_id, nonce,
        generation, epoch, old_sequence + 1, now, now + duration, duration};
    auto issued = grant.json();
    issued["control_token_expires_at_utc_ms"] = session.control_token_expires_at_ms;
    direct_authority_journal_[vehicle] = issued;
    direct_authority_reservations_[vehicle] = monotonic + duration;
    return ServerResponse::json(200, issued);
  }
  return ServerResponse::json(404, {{"error", "not found"}});
}

ServerResponse SignalingService::handle_post(const HttpRequest& request) {
  const auto value = request.json_body();
  const auto parts = path_parts(request.path);
  std::lock_guard lock(mutex_);
  cleanup_expired_connections(now_ms());

  if (request.path.starts_with("/admin/")) {
    if (config_.admin_token.empty()) throw Unauthorized("admin API is disabled");
    if (optional_string(value, "admin_token") != config_.admin_token) throw Unauthorized("invalid admin token");
    const auto object_id = required_string(value, "id");
    if (request.path == "/admin/revoke/driver") {
      if (!config_.driver_passwords.contains(object_id)) throw NotFound("unknown driver");
      revoked_drivers_.insert(object_id);
      close_sessions_for_driver(object_id, "driver_revoked");
      online_drivers_.erase(object_id);
      for (auto token = driver_tokens_.begin(); token != driver_tokens_.end();) {
        if (token->second.driver_id == object_id) {
          token = driver_tokens_.erase(token);
        } else {
          ++token;
        }
      }
      audit("driver_revoked", {{"driver_id", object_id}});
      return ServerResponse::json(200, {{"driver_id", object_id}, {"state", "revoked"}});
    }
    if (request.path == "/admin/restore/driver") {
      if (!config_.driver_passwords.contains(object_id)) throw NotFound("unknown driver");
      revoked_drivers_.erase(object_id);
      audit("driver_restored", {{"driver_id", object_id}});
      return ServerResponse::json(200, {{"driver_id", object_id}, {"state", "offline"}});
    }
    if (request.path == "/admin/revoke/vehicle") {
      if (!config_.device_tokens.contains(object_id)) throw NotFound("unknown vehicle");
      revoked_vehicles_.insert(object_id);
      close_sessions_for_vehicle(object_id, "vehicle_revoked");
      online_vehicles_.erase(object_id);
      audit("vehicle_revoked", {{"vehicle_id", object_id}});
      return ServerResponse::json(200, {{"vehicle_id", object_id}, {"state", "revoked"}});
    }
    if (request.path == "/admin/restore/vehicle") {
      if (!config_.device_tokens.contains(object_id)) throw NotFound("unknown vehicle");
      revoked_vehicles_.erase(object_id);
      audit("vehicle_restored", {{"vehicle_id", object_id}});
      return ServerResponse::json(200, {{"vehicle_id", object_id}, {"state", "offline"}});
    }
    return ServerResponse::json(404, {{"error", "not found"}});
  }
  if (request.path == "/auth/driver_login") {
    const auto driver_id = required_string(value, "driver_id");
    const auto password = optional_string(value, "password");
    const auto timestamp_ms = now_ms();
    enforce_login_rate_limit(driver_id, timestamp_ms);
    const auto found = config_.driver_passwords.find(driver_id);
    if (found == config_.driver_passwords.end() || found->second != password) {
      record_login_failure(driver_id, timestamp_ms);
      throw Unauthorized("invalid driver credentials");
    }
    clear_login_failures(driver_id);
    if (revoked_drivers_.contains(driver_id)) {
      audit("driver_login_rejected", {{"driver_id", driver_id}, {"reason", "driver_revoked"}});
      throw Unauthorized("driver is revoked");
    }
    if (online_drivers_.contains(driver_id)) {
      audit("driver_login_rejected", {{"driver_id", driver_id}, {"reason", "driver_already_online"}});
      throw Conflict("driver is already online");
    }
    const auto generation = ++connection_generation_;
    const std::string token = "driver-token-" + random_token();
    const auto mock_ttl = config_.mock_test_login_ttl_ms.find(driver_id);
    const auto login_ttl_ms = mock_ttl == config_.mock_test_login_ttl_ms.end()
        ? config_.token_ttl_ms : mock_ttl->second;
    driver_tokens_[token] = DriverToken{driver_id, timestamp_ms + login_ttl_ms, generation};
    online_drivers_[driver_id] = ConnectionPresence{"", generation, timestamp_ms, timestamp_ms};
    audit("driver_login", {{"driver_id", driver_id}, {"connection_generation", generation}});
    return ServerResponse::json(
        200,
        {{"token_type", "bearer"},
         {"token", token},
         {"expires_at_ms", driver_tokens_.at(token).expires_at_ms},
         {"connection_generation", generation},
         {"service_instance_id", service_instance_id_}});
  }
  if (request.path == "/auth/driver_heartbeat") {
    const auto driver_id = required_string(value, "driver_id");
    validate_driver_token(driver_id, optional_string(value, "token"));
    const auto& presence = online_drivers_.at(driver_id);
    return ServerResponse::json(
        200,
        {{"driver_id", driver_id},
         {"state", "online"},
         {"connection_generation", presence.generation},
         {"last_seen_at_utc_ms", presence.last_seen_at_ms}});
  }
  if (request.path == "/auth/driver_logout") {
    const auto driver_id = required_string(value, "driver_id");
    const auto token = optional_string(value, "token");
    validate_driver_token(driver_id, token);
    const auto generation = online_drivers_.at(driver_id).generation;
    close_sessions_for_driver(driver_id, "driver_logout");
    driver_tokens_.erase(token);
    online_drivers_.erase(driver_id);
    audit(
        "driver_logout",
        {{"driver_id", driver_id},
         {"connection_generation", generation},
         {"reason", optional_string(value, "reason")}});
    return ServerResponse::json(200, {{"driver_id", driver_id}, {"state", "offline"}});
  }
  if (request.path == "/vehicles/online") {
    const auto vehicle_id = required_string(value, "vehicle_id");
    validate_device_token(vehicle_id, optional_string(value, "device_token"));
    const auto connection_id = required_string(value, "connection_id");
    const auto capabilities = optional_string(value, "native_control_capabilities");
    if (capabilities.size() > 128) throw std::invalid_argument("vehicle control capability declaration is too long");
    const auto timestamp_ms = now_ms();
    const auto registration_started_monotonic_ms = monotonic_now_ms();
    const auto current = online_vehicles_.find(vehicle_id);
    if (direct_authority_vehicle_reserved(vehicle_id) &&
        (current == online_vehicles_.end() || current->second.connection_id != connection_id || current->second.native_control_capabilities != capabilities))
      throw Conflict("previous vehicle direct authority is still reserved", "direct_authority_reserved");
    std::string connection_fingerprint, previous_fingerprint, source_fingerprint;
    try {
      connection_fingerprint = diagnostic_fingerprint("connection:" + connection_id, diagnostic_fingerprint_key_);
      if (current != online_vehicles_.end())
        previous_fingerprint = diagnostic_fingerprint("connection:" + current->second.connection_id, diagnostic_fingerprint_key_);
      source_fingerprint = diagnostic_fingerprint("source:" + request_source(request), diagnostic_fingerprint_key_);
    } catch (...) { /* Diagnostic allocation/crypto failure cannot reject registration. */ }
    const auto previous_generation = current == online_vehicles_.end() ? std::uint64_t{0} : current->second.generation;
    const auto registration_diagnostic = [&](std::uint64_t generation, std::string_view policy) {
      try {
        if (!native_control_trace_) return;
        // The service mutex is held: use the existing bounded, nonblocking
        // trace queue. Diagnostic disk failures must not change admission.
        native_control_trace_->enqueue({{"stage", "vehicle_registration_observed"}, {"vehicle_id", vehicle_id},
          {"registration_request_id", active_request_id},
          {"connection_fingerprint", connection_fingerprint}, {"previous_connection_fingerprint", previous_fingerprint},
          {"source_fingerprint", source_fingerprint}, {"previous_connection_generation", previous_generation},
          {"connection_generation", generation}, {"duplicate_policy", policy},
          {"registration_observed_monotonic_ms", registration_started_monotonic_ms},
          {"registration_completed_monotonic_ms", monotonic_now_ms()},
          {"native_control_capabilities", capabilities}});
      } catch (...) { /* Diagnostics are best effort. */ }
    };
    if (current != online_vehicles_.end() && current->second.connection_id == connection_id) {
      const bool capabilities_changed = current->second.native_control_capabilities != capabilities;
      if (capabilities_changed) {
        // Reusing an ID cannot retain authority across an implementation
        // downgrade or silently promote a previously unknown vehicle.
        close_sessions_for_vehicle(vehicle_id, "vehicle_control_capabilities_changed");
        current->second.native_control_capabilities = capabilities;
        current->second.generation = ++connection_generation_;
        current->second.connected_at_ms = timestamp_ms;
        audit("vehicle_control_capabilities_changed", {{"vehicle_id", vehicle_id},
            {"connection_generation", current->second.generation}, {"native_control_capabilities", capabilities}});
      }
      current->second.last_seen_at_ms = timestamp_ms;
      registration_diagnostic(current->second.generation,
          capabilities_changed ? "capabilities_changed_new_generation" : "same_connection_refresh");
      return ServerResponse::json(
          200,
          {{"vehicle_id", vehicle_id},
           {"state", "online"},
           {"connection_generation", current->second.generation},
           {"registration_request_id", active_request_id},
           {"connection_fingerprint", connection_fingerprint},
           {"native_control_capabilities", current->second.native_control_capabilities},
           {"duplicate_policy", capabilities_changed ? "capabilities_changed_new_generation" : "same_connection_refresh"}});
    }
    const bool replacing = current != online_vehicles_.end();
    if (replacing) {
      close_sessions_for_vehicle(vehicle_id, "vehicle_connection_replaced");
      audit(
          "vehicle_connection_replaced",
          {{"vehicle_id", vehicle_id}, {"previous_connection_generation", current->second.generation}});
    }
    const auto generation = ++connection_generation_;
    online_vehicles_[vehicle_id] = ConnectionPresence{connection_id, generation, timestamp_ms, timestamp_ms, capabilities};
    audit("vehicle_online", {{"vehicle_id", vehicle_id}, {"connection_generation", generation}});
    registration_diagnostic(generation, replacing ? "replace_previous_connection" : "new_connection");
    return ServerResponse::json(
        200,
        {{"vehicle_id", vehicle_id},
         {"state", "online"},
         {"connection_generation", generation},
         {"registration_request_id", active_request_id},
         {"connection_fingerprint", connection_fingerprint},
         {"native_control_capabilities", capabilities},
         {"duplicate_policy", replacing ? "replace_previous_connection" : "new_connection"}});
  }
  if (request.path == "/vehicles/heartbeat") {
    const auto vehicle_id = required_string(value, "vehicle_id");
    const auto generation = required_uint64(value, "connection_generation");
    validate_vehicle_connection(vehicle_id, optional_string(value, "device_token"), generation);
    return ServerResponse::json(
        200,
        {{"vehicle_id", vehicle_id},
         {"state", "online"},
         {"connection_generation", generation},
         {"last_seen_at_utc_ms", online_vehicles_.at(vehicle_id).last_seen_at_ms}});
  }
  if (request.path == "/vehicles/offline") {
    const auto vehicle_id = required_string(value, "vehicle_id");
    const auto generation = required_uint64(value, "connection_generation");
    validate_vehicle_connection(vehicle_id, optional_string(value, "device_token"), generation);
    online_vehicles_.erase(vehicle_id);
    close_sessions_for_vehicle(vehicle_id, "vehicle_offline");
    audit(
        "vehicle_offline",
        {{"vehicle_id", vehicle_id},
         {"connection_generation", generation},
         {"reason", optional_string(value, "reason")}});
    return ServerResponse::json(200, {{"vehicle_id", vehicle_id}, {"state", "offline"}});
  }
  if (request.path == "/sessions/approval/cancel") {
    const auto driver_id = required_string(value, "driver_id");
    const auto vehicle_id = required_string(value, "vehicle_id");
    validate_driver_token(driver_id, optional_string(value, "token"));
    const auto request_id = required_string(value, "approval_request_id");
    const auto found = mobile_approvals_.find(vehicle_id);
    if (found == mobile_approvals_.end() || found->second.request_id != request_id ||
        found->second.driver_id != driver_id ||
        found->second.driver_generation != online_drivers_.at(driver_id).generation) {
      throw Conflict("连接申请已失效", "mobile_approval_stale");
    }
    auto& approval = found->second;
    if (!approval.session_id.empty()) {
      const auto session = sessions_.find(approval.session_id);
      if (session != sessions_.end() && session->second.state != SessionState::Closed) {
        close_session(session->second, "mobile_approval_cancelled");
      }
    }
    if (approval.state == "pending" || approval.state == "approved" || approval.state == "consumed") {
      approval.state = "cancelled";
      audit("mobile_approval_cancelled", approval.to_json());
    }
    return ServerResponse::json(200, approval.to_json());
  }
  if (request.path == "/sessions") {
    const auto driver_id = required_string(value, "driver_id");
    const auto vehicle_id = required_string(value, "vehicle_id");
    validate_driver_token(driver_id, optional_string(value, "token"));
    const auto permissions = config_.driver_vehicle_permissions.find(driver_id);
    if (permissions == config_.driver_vehicle_permissions.end() || !permissions->second.contains(vehicle_id)) {
      audit(
          "session_rejected",
          {{"vehicle_id", vehicle_id}, {"driver_id", driver_id}, {"reason", "vehicle_not_permitted"}});
      throw Unauthorized("driver is not permitted to control this vehicle");
    }
    if (!online_vehicles_.contains(vehicle_id)) throw Conflict("vehicle is not online");
    if (direct_authority_vehicle_reserved(vehicle_id))
      throw Conflict("previous vehicle direct authority is still reserved", "direct_authority_reserved");
    const bool direct_requested = value.value("required_direct_authority_capability", "") == detail::kDirectAuthorityCapability;
    if (direct_requested && (config_.experimental_direct_authority_lease_ms <= 0 ||
        value.value("required_control_transport_capability", "") != detail::kControlTransportCapability))
      throw Conflict("direct authority capability unavailable", "direct_authority_disabled");
    const auto required_capabilities = value.contains("required_native_control_capabilities")
        ? required_string(value, "required_native_control_capabilities") : std::string{};
    if (!required_capabilities.empty() &&
        (required_capabilities != kNativeControlCapabilities ||
         online_vehicles_.at(vehicle_id).native_control_capabilities != required_capabilities)) {
      audit("session_rejected", {{"vehicle_id", vehicle_id}, {"driver_id", driver_id},
          {"reason", "vehicle_control_capability_mismatch"},
          {"required_native_control_capabilities", required_capabilities},
          {"vehicle_native_control_capabilities", online_vehicles_.at(vehicle_id).native_control_capabilities}});
      throw Conflict("车辆原生控制能力不匹配或未知，请更新并重新注册车端包", "vehicle_control_capability_mismatch");
    }
    for (const auto& [id, session] : sessions_) {
      static_cast<void>(id);
      if (session.vehicle_id == vehicle_id && session.state != SessionState::Closed) {
        audit(
            "session_rejected",
            {{"vehicle_id", vehicle_id},
             {"driver_id", driver_id},
             {"reason", "control_authority_already_granted"},
             {"active_session_id", session.session_id}});
        throw Conflict("control authority already granted");
      }
    }
    require_mobile_approval(driver_id, vehicle_id, optional_string(value, "approval_request_id"));
    if (!try_audit(
            "control_authority_grant_preflight",
            {{"vehicle_id", vehicle_id}, {"driver_id", driver_id}})) {
      throw ServiceUnavailable("audit log unavailable; new control authority is disabled");
    }
    if (config_.mobile_approval_vehicles.contains(vehicle_id)) {
      if (!try_audit("mobile_approval_consume_preflight", mobile_approvals_.at(vehicle_id).to_json())) {
        throw ServiceUnavailable("audit log unavailable; approval cannot be consumed");
      }
      // Synchronous audit I/O may span the approval deadline. Check again before issuing authority.
      require_mobile_approval(driver_id, vehicle_id, optional_string(value, "approval_request_id"));
      mobile_approvals_.at(vehicle_id).state = "consumed";
    }
    ++session_counter_;
    std::ostringstream id;
    id << "session-" << std::setw(6) << std::setfill('0') << session_counter_;
    Session session{
        .session_id = id.str(),
        .vehicle_id = vehicle_id,
        .driver_id = driver_id,
        .started_at_utc_ms = now_ms(),
        .state = SessionState::Online,
        .control_token = "control-token-" + random_token(),
        .transport_mac_key = value.value("required_control_transport_capability", "") == detail::kControlTransportCapability ? random_token(32) : std::string{},
        .direct_authority_enabled = direct_requested,
        .control_token_expires_at_ms = now_ms() + config_.control_token_ttl_ms};
    sessions_[session.session_id] = session;
    auto& stored = sessions_.at(session.session_id);
    remember_log_session(stored);
    if (config_.mobile_approval_vehicles.contains(vehicle_id)) {
      mobile_approvals_.at(vehicle_id).session_id = stored.session_id;
    }
    try {
      audit(
          "session_created",
          {{"session_id", stored.session_id}, {"vehicle_id", stored.vehicle_id}, {"driver_id", stored.driver_id}});
      transition_session(stored, SessionState::Reserved, "control_requested");
      transition_session(stored, SessionState::Connecting, "participants_authenticated");
      transition_session(stored, SessionState::Active, "control_authority_granted");
      if (!try_audit(
              "control_authority_granted",
              {{"session_id", stored.session_id},
               {"vehicle_id", stored.vehicle_id},
               {"driver_id", stored.driver_id},
               {"approval_request_id", config_.mobile_approval_vehicles.contains(vehicle_id)
                   ? mobile_approvals_.at(vehicle_id).request_id : ""}})) {
        close_session(stored, "audit_log_unavailable");
        throw ServiceUnavailable("audit log unavailable; control authority was not granted");
      }
    } catch (...) {
      stored.state = SessionState::Closed;
      throw ServiceUnavailable("audit log unavailable; control authority was not granted");
    }
    auto response = stored.to_json(true);
    if (value.value("required_control_transport_capability", "") == detail::kControlTransportCapability)
      response["transport_mac_key"] = stored.transport_mac_key;
    if (stored.direct_authority_enabled) response["direct_authority_configuration"] = {
        {"protocol", detail::kDirectAuthorityCapability}, {"issuer", service_instance_id_},
        {"maximum_duration_ms", config_.experimental_direct_authority_lease_ms},
        {"connection_generation", online_vehicles_.at(vehicle_id).generation}};
    return ServerResponse::json(200, std::move(response));
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "renew") {
    const auto actor = required_string(value, "actor");
    auto& session = const_cast<Session&>(require_participant(parts[1], actor));
    if (actor != session.driver_id) throw Unauthorized("only the current driver can renew control authority");
    validate_actor_credential(session, actor, value);
    const auto renewed_at_ms = now_ms();
    const auto previous_expiry_ms = session.control_token_expires_at_ms;
    session.control_token_expires_at_ms =
        config_.control_token_ttl_ms > std::numeric_limits<std::int64_t>::max() - renewed_at_ms
        ? std::numeric_limits<std::int64_t>::max()
        : renewed_at_ms + config_.control_token_ttl_ms;
    notify_signaling_recipient(session.session_id, session.vehicle_id);
    audit(
        "control_authority_renewed",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"previous_expires_at_utc_ms", previous_expiry_ms},
         {"expires_at_utc_ms", session.control_token_expires_at_ms}});
    return ServerResponse::json(200, session.to_json(true));
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "end") {
    const auto actor = required_string(value, "actor");
    auto& session = const_cast<Session&>(require_participant(parts[1], actor));
    validate_actor_credential(session, actor, value);
    close_session(session, optional_string(value, "reason").empty() ? "session_end" : optional_string(value, "reason"));
    audit("session_ended", session.to_json());
    return ServerResponse::json(200, session.to_json());
  }
  if (parts.size() == 4 && parts[0] == "sessions" && parts[2] == "control_authority" && parts[3] == "revoke") {
    const auto actor = required_string(value, "actor");
    auto& session = const_cast<Session&>(require_participant(parts[1], actor));
    validate_actor_credential(session, actor, value);
    close_session(
        session,
        optional_string(value, "reason").empty() ? "control_authority_revoked" : optional_string(value, "reason"));
    audit("control_authority_revoked", {{"session_id", session.session_id}, {"reason", optional_string(value, "reason")}});
    return ServerResponse::json(200, session.to_json());
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "webrtc_connection") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    const auto connection_state = required_string(value, "connection_state");
    const auto connection_method = required_string(value, "connection_method");
    static const std::unordered_set<std::string> allowed_states{
        "new", "connecting", "connected", "disconnected", "failed", "closed"};
    static const std::unordered_set<std::string> allowed_methods{"unknown", "direct", "STUN", "TURN"};
    if (!allowed_states.contains(connection_state)) throw std::invalid_argument("invalid WebRTC connection state");
    if (!allowed_methods.contains(connection_method)) throw std::invalid_argument("invalid WebRTC connection method");
    const auto required_boolean = [&](std::string_view key) {
      const std::string name(key);
      if (!value.contains(name) || !value.at(name).is_boolean()) {
        throw std::invalid_argument(name + " must be a boolean");
      }
      return value.at(name).get<bool>();
    };
    const auto turn_in_use = required_boolean("turn_in_use");
    const auto time_sync_synchronized = required_boolean("time_sync_synchronized");
    const auto time_sync_acceptable = required_boolean("time_sync_acceptable");
    const auto uncertainty_ms = required_int64(value, "time_sync_uncertainty_ms");
    const auto sampled_at_utc_ms = required_int64(value, "sampled_at_utc_ms");
    if (uncertainty_ms < 0) throw std::invalid_argument("time_sync_uncertainty_ms must be non-negative");
    if (sampled_at_utc_ms <= 0) throw std::invalid_argument("sampled_at_utc_ms must be positive");
    if (turn_in_use != (connection_method == "TURN")) {
      throw std::invalid_argument("TURN usage does not match the WebRTC connection method");
    }
    const Json details = {
        {"session_id", session.session_id},
        {"vehicle_id", session.vehicle_id},
        {"driver_id", session.driver_id},
        {"actor", actor},
        {"connection_state", connection_state},
        {"connection_method", connection_method},
        {"turn_in_use", turn_in_use},
        {"time_sync_synchronized", time_sync_synchronized},
        {"time_sync_acceptable", time_sync_acceptable},
        {"time_sync_uncertainty_ms", uncertainty_ms},
        {"sampled_at_utc_ms", sampled_at_utc_ms}};
    const auto event = connection_state == "connected"
        ? "webrtc_connection_succeeded"
        : (connection_state == "failed" ? "webrtc_connection_failed" : "webrtc_connection_state");
    audit(event, details);
    if (!time_sync_acceptable) audit("time_sync_anomaly", details);
    return ServerResponse::json(200, {{"event", event}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "abnormal_disconnect") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    const auto reason = required_string(value, "reason");
    const auto detected_by = required_string(value, "detected_by");
    audit(
        "abnormal_disconnect",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"actor", actor},
         {"reason", reason},
         {"detected_by", detected_by}});
    return ServerResponse::json(200, {{"event", "abnormal_disconnect"}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "diagnostics") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    const auto component = required_string(value, "component");
    const auto rtt_ms = required_nonnegative_uint64(value, "rtt_ms");
    const auto packet_loss_percent = required_nonnegative_number(value, "packet_loss_percent");
    const auto jitter_ms = required_nonnegative_uint64(value, "jitter_ms");
    const auto video_latency_ms = required_nonnegative_uint64(value, "video_latency_ms");
    const auto control_rate_hz = required_nonnegative_number(value, "control_rate_hz");
    if (packet_loss_percent > 100.0) throw std::invalid_argument("packet_loss_percent must not exceed 100");
    const Json details = {
        {"session_id", session.session_id},
        {"vehicle_id", session.vehicle_id},
        {"driver_id", session.driver_id},
        {"actor", actor},
        {"component", component},
        {"rtt_ms", rtt_ms},
        {"packet_loss_percent", packet_loss_percent},
        {"jitter_ms", jitter_ms},
        {"video_latency_ms", video_latency_ms},
        {"control_rate_hz", control_rate_hz}};
    audit("realtime_diagnostics", details);
    return ServerResponse::json(200, {{"event", "realtime_diagnostics"}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "control_timeout") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    if (actor != session.vehicle_id) throw Unauthorized("only the vehicle may report a control timeout");
    const auto last_valid_control_at_utc_ms = required_nonnegative_uint64(value, "last_valid_control_at_utc_ms");
    const auto braking_at_utc_ms = required_nonnegative_uint64(value, "braking_at_utc_ms");
    const auto control_timeout_ms = required_nonnegative_uint64(value, "control_timeout_ms");
    if (control_timeout_ms == 0) throw std::invalid_argument("control_timeout_ms must be positive");
    if (braking_at_utc_ms < last_valid_control_at_utc_ms) {
      throw std::invalid_argument("braking_at_utc_ms must not precede the last valid control time");
    }
    audit(
        "control_timeout",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"actor", actor},
         {"last_valid_control_at_utc_ms", last_valid_control_at_utc_ms},
         {"braking_at_utc_ms", braking_at_utc_ms},
         {"control_timeout_ms", control_timeout_ms}});
    return ServerResponse::json(200, {{"event", "control_timeout"}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "estop") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    const auto reason = required_string(value, "reason");
    const auto control_seq = required_nonnegative_uint64(value, "control_seq");
    audit(
        "estop",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"actor", actor},
         {"reason", reason},
         {"control_seq", control_seq}});
    return ServerResponse::json(200, {{"event", "estop"}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "turn_relay") {
    const auto actor = required_string(value, "actor");
    const auto& session = require_participant(parts[1], actor);
    validate_actor_credential(session, actor, value);
    const auto turn_url = required_string(value, "turn_url");
    const auto relay_candidate = required_string(value, "relay_candidate");
    const auto selected_pair = required_string(value, "selected_pair");
    audit(
        "turn_relay_enabled",
        {{"session_id", session.session_id},
         {"vehicle_id", session.vehicle_id},
         {"driver_id", session.driver_id},
         {"actor", actor},
         {"turn_url", turn_url},
         {"relay_candidate", relay_candidate},
         {"selected_pair", selected_pair}});
    return ServerResponse::json(200, {{"event", "turn_relay_enabled"}, {"session_id", session.session_id}});
  }
  if (parts.size() == 3 && parts[0] == "sessions" && parts[2] == "turn_usage") {
    const auto actor = required_string(value, "actor");
    auto& session = const_cast<Session&>(require_participant(parts[1], actor));
    validate_actor_credential(session, actor, value);
    const auto sample_sequence = required_nonnegative_uint64(value, "sample_seq");
    if (sample_sequence == 0) throw std::invalid_argument("sample_seq must be positive");
    const auto bytes_sent = required_nonnegative_uint64(value, "bytes_sent");
    const auto bytes_received = required_nonnegative_uint64(value, "bytes_received");
    const auto duration_ms = required_nonnegative_uint64(value, "duration_ms");
    if (duration_ms == 0) throw std::invalid_argument("duration_ms must be positive");
    const RelayUsageSample sample{sample_sequence, bytes_sent, bytes_received, duration_ms};
    if (const auto previous = session.last_relay_usage_by_actor.find(actor);
        previous != session.last_relay_usage_by_actor.end()) {
      if (sample_sequence < previous->second.sequence) {
        throw Conflict("stale TURN usage sample sequence");
      }
      if (sample_sequence == previous->second.sequence) {
        if (bytes_sent != previous->second.bytes_sent || bytes_received != previous->second.bytes_received ||
            duration_ms != previous->second.duration_ms) {
          throw Conflict("TURN usage sample sequence was reused with different content");
        }
        return ServerResponse::json(
            200,
            {{"event", "turn_relay_usage"},
             {"duplicate", true},
             {"sample_seq", sample_sequence},
             {"turn_usage", session.to_json().at("turn_usage")}});
      }
    }
    const auto maximum = std::numeric_limits<std::uint64_t>::max();
    if (bytes_sent > maximum - bytes_received) throw std::invalid_argument("TURN usage sample bytes overflow");
    const auto sample_bytes = bytes_sent + bytes_received;
    if (session.relay_bytes_sent > maximum - session.relay_bytes_received ||
        session.relay_bytes_sent + session.relay_bytes_received > maximum - sample_bytes ||
        session.relay_duration_ms > maximum - duration_ms || session.relay_usage_samples == maximum) {
      throw std::invalid_argument("TURN usage total overflow");
    }
    const auto relay_bytes_sent = session.relay_bytes_sent + bytes_sent;
    const auto relay_bytes_received = session.relay_bytes_received + bytes_received;
    const auto relay_duration_ms = session.relay_duration_ms + duration_ms;
    const auto relay_usage_samples = session.relay_usage_samples + 1;
    const auto last_relay_bitrate_kbps =
        static_cast<double>(sample_bytes) * 8.0 / static_cast<double>(duration_ms);
    const auto relay_bytes_total = relay_bytes_sent + relay_bytes_received;
    const Json details = {
        {"session_id", session.session_id},
        {"vehicle_id", session.vehicle_id},
        {"driver_id", session.driver_id},
        {"actor", actor},
        {"sample_seq", sample_sequence},
        {"bytes_sent", bytes_sent},
        {"bytes_received", bytes_received},
        {"duration_ms", duration_ms},
        {"relay_bytes_total", relay_bytes_total},
        {"sample_count", relay_usage_samples},
        {"last_bitrate_kbps", last_relay_bitrate_kbps}};
    audit("turn_relay_usage", details);
    session.relay_bytes_sent = relay_bytes_sent;
    session.relay_bytes_received = relay_bytes_received;
    session.relay_duration_ms = relay_duration_ms;
    session.relay_usage_samples = relay_usage_samples;
    session.last_relay_bitrate_kbps = last_relay_bitrate_kbps;
    session.last_relay_usage_by_actor[actor] = sample;
    return ServerResponse::json(
        200,
        {{"event", "turn_relay_usage"},
         {"duplicate", false},
         {"sample_seq", sample_sequence},
         {"turn_usage", session.to_json().at("turn_usage")}});
  }
  if (parts.size() == 3 && parts[0] == "signaling" && parts[2] == "messages") {
    return ServerResponse::json(200, enqueue_signaling_message(parts[1], value));
  }
  return ServerResponse::json(404, {{"error", "not found"}});
}


}  // namespace mine_teleop

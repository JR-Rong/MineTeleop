#include "server_internal.hpp"

namespace mine_teleop {
using namespace server_internal;

std::string SignalingService::approver_login_bucket(const HttpRequest& request, std::int64_t timestamp_ms) {
  if (approver_login_last_cleanup_ms_ == 0 || timestamp_ms < approver_login_last_cleanup_ms_ ||
      timestamp_ms - approver_login_last_cleanup_ms_ >= config_.login_failure_window_ms) {
    std::erase_if(login_failures_, [&](const auto& entry) {
      if (!entry.first.starts_with("approver:")) return false;
      const auto& state = entry.second;
      return state.blocked_until_ms > 0 ? timestamp_ms >= state.blocked_until_ms
          : timestamp_ms - state.window_started_at_ms >= config_.login_failure_window_ms;
    });
    approver_login_last_cleanup_ms_ = timestamp_ms;
  }
  const auto source = request_source(request);
  if (login_failures_.contains("approver:" + source)) return source;
  const auto count = std::count_if(login_failures_.begin(), login_failures_.end(), [](const auto& entry) {
    return entry.first.starts_with("approver:") && entry.first != "approver:<overflow>";
  });
  // Same bounded overflow policy as API rate limiting; existing sources retain their own buckets.
  return count < config_.api_rate_limit_max_sources ? source : "<overflow>";
}


Json SignalingService::MobileApproval::to_json() const {
  return {{"request_id", request_id}, {"vehicle_id", vehicle_id}, {"driver_id", driver_id},
          {"state", state}, {"decided_by", decided_by}, {"expires_at_utc_ms", expires_at_ms},
          {"remaining_ms", std::max<std::int64_t>(0, std::chrono::duration_cast<std::chrono::milliseconds>(
              deadline - std::chrono::steady_clock::now()).count())}};
}

void SignalingService::cleanup_mobile_approvals() {
  for (auto& [vehicle_id, approval] : mobile_approvals_) {
    if (approval.state != "pending" && approval.state != "approved" && approval.state != "rejected") continue;
    const auto driver = online_drivers_.find(approval.driver_id);
    const auto vehicle = online_vehicles_.find(vehicle_id);
    std::string next;
    if (driver == online_drivers_.end() || vehicle == online_vehicles_.end() ||
        driver->second.generation != approval.driver_generation ||
        vehicle->second.generation != approval.vehicle_generation ||
        revoked_drivers_.contains(approval.driver_id) || revoked_vehicles_.contains(vehicle_id)) {
      next = "cancelled";
    } else if (std::chrono::steady_clock::now() >= approval.deadline) {
      next = "expired";
    }
    if (!next.empty()) {
      approval.state = next;
      // Revocation must survive an unavailable audit sink, including on the
      // reaper thread. New approvals/grants still require successful auditing.
      try_audit("mobile_approval_" + next, approval.to_json());
    }
  }
  const auto timestamp = now_ms();
  for (auto it = approver_tokens_.begin(); it != approver_tokens_.end();) {
    if (timestamp >= it->second.expires_at_ms) it = approver_tokens_.erase(it);
    else ++it;
  }
}

void SignalingService::require_mobile_approval(
    const std::string& driver_id, const std::string& vehicle_id, std::string_view request_id) {
  if (!config_.mobile_approval_vehicles.contains(vehicle_id)) {
    if (!request_id.empty()) throw Conflict("车辆审批策略已变化，请重新申请连接", "mobile_approval_stale");
    return;
  }
  cleanup_mobile_approvals();
  auto found = mobile_approvals_.find(vehicle_id);
  if (!request_id.empty()) {
    if (found == mobile_approvals_.end() || found->second.request_id != request_id ||
        found->second.driver_id != driver_id) {
      throw Conflict("连接申请已失效，请重新申请", "mobile_approval_stale");
    }
    const auto& approval = found->second;
    if (approval.state != "pending" && approval.state != "approved" && approval.state != "rejected") {
      throw Conflict("手机审批已过期或申请已结束，请重新申请连接", "mobile_approval_ended", approval.to_json());
    }
  }
  if (found != mobile_approvals_.end()) {
    const auto& approval = found->second;
    const bool live = approval.state == "pending" || approval.state == "approved" || approval.state == "rejected";
    if (live && approval.driver_id != driver_id) {
      throw Conflict("该车辆已有手机审批申请，请稍后重试", "mobile_approval_busy");
    }
    if (live && approval.state == "approved") return;
    if (live && approval.state == "rejected") {
      throw Conflict("手机已拒绝本次申请，请在申请过期后重试", "mobile_approval_rejected", approval.to_json());
    }
    if (live) {
      throw Conflict("等待手机审批，同意后将自动连接", "mobile_approval_pending", approval.to_json());
    }
  }
  MobileApproval approval;
  approval.request_id = "approval-" + random_token();
  approval.vehicle_id = vehicle_id;
  approval.driver_id = driver_id;
  approval.driver_generation = online_drivers_.at(driver_id).generation;
  approval.vehicle_generation = online_vehicles_.at(vehicle_id).generation;
  approval.expires_at_ms = now_ms() + config_.mobile_approval_timeout_ms;
  approval.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config_.mobile_approval_timeout_ms);
  if (!try_audit("mobile_approval_requested", approval.to_json())) {
    throw ServiceUnavailable("audit log unavailable; approval request is disabled");
  }
  mobile_approvals_[vehicle_id] = approval;
  throw Conflict("已发送手机审批申请，同意后将自动连接", "mobile_approval_pending", approval.to_json());
}

ServerResponse SignalingService::handle_mobile_api(const HttpRequest& request) {
  cleanup_mobile_approvals();
  if (request.path == "/mobile/api/login" && request.method == "POST") {
    const auto value = request.json_body();
    const auto timestamp_ms = now_ms();
    const auto source = approver_login_bucket(request, timestamp_ms);
    enforce_login_rate_limit(source, timestamp_ms, true);
    if (config_.mobile_app_password.empty() || config_.mobile_app_password != optional_string(value, "password")) {
      record_login_failure(source, timestamp_ms, true);
      throw Unauthorized("App 密码错误");
    }
    clear_login_failures(source, true);
    // A random login-session label distinguishes concurrent phones in audit, without usernames.
    const auto id = "app-" + random_token(12);
    const auto token = "approver-token-" + random_token();
    const auto expiry = now_ms() + config_.approver_token_ttl_ms;
    approver_tokens_[token] = DriverToken{id, expiry, 0};
    audit("approver_login", {{"approver_id", id}});
    return ServerResponse::json(200, {{"token", token}, {"expires_at_utc_ms", expiry}, {"remaining_ms", std::max<std::int64_t>(0, expiry - now_ms())}});
  }
  // Mobile credentials are header-only, never URL parameters or driver/device tokens.
  const auto header = request.headers.find("x-mine-teleop-approver-token");
  const auto token = header == request.headers.end() ? std::string{} : header->second;
  const auto authenticated = approver_tokens_.find(token);
  if (authenticated == approver_tokens_.end()) throw Unauthorized("审批登录已失效，请重新登录");
  const auto id = authenticated->second.driver_id;
  const auto& permissions = config_.mobile_approval_vehicles;
  if (request.path == "/mobile/api/logout" && request.method == "POST") {
    approver_tokens_.erase(token);
    audit("approver_logout", {{"approver_id", id}});
    return ServerResponse::json(200, {{"state", "logged_out"}});
  }
  if (request.path == "/mobile/api/requests" && request.method == "GET") {
    Json requests = Json::array();
    std::vector<std::string> vehicles(permissions.begin(), permissions.end());
    std::sort(vehicles.begin(), vehicles.end());
    for (const auto& vehicle : vehicles) {
      if (const auto found = mobile_approvals_.find(vehicle); found != mobile_approvals_.end()) {
        requests.push_back(found->second.to_json());
      }
    }
    return ServerResponse::json(200, {{"requests", requests}});
  }
  const auto parts = path_parts(request.path);
  if (parts.size() == 5 && parts[0] == "mobile" && parts[1] == "api" &&
      parts[2] == "requests" && parts[4] == "decision" && request.method == "POST") {
    const auto value = request.json_body();
    const auto decision = required_string(value, "decision");
    if (decision != "approve" && decision != "reject") throw std::invalid_argument("decision must be approve or reject");
    auto found = std::find_if(mobile_approvals_.begin(), mobile_approvals_.end(), [&](const auto& entry) {
      return entry.second.request_id == parts[3] && permissions.contains(entry.first);
    });
    if (found == mobile_approvals_.end()) throw NotFound("审批申请不存在或无权访问");
    auto& approval = found->second;
    const std::string next = decision == "approve" ? "approved" : "rejected";
    // Same actor retry after an uncertain network response is idempotent. Other decisions conflict.
    if (approval.state == next && approval.decided_by == id) return ServerResponse::json(200, approval.to_json());
    if (approval.state != "pending") throw Conflict("申请已处理或失效，请刷新", "mobile_approval_not_pending", approval.to_json());
    auto decided = approval;
    decided.state = next;
    decided.decided_by = id;
    if (!try_audit("mobile_approval_decided", decided.to_json())) {
      throw ServiceUnavailable("audit log unavailable; approval decision was not saved");
    }
    approval = std::move(decided);
    return ServerResponse::json(200, approval.to_json());
  }
  return ServerResponse::json(404, {{"error", "not found"}});
}


}  // namespace mine_teleop

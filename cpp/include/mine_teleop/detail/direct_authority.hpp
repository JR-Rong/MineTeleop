#pragma once

#include "mine_teleop/detail/control_transport.hpp"
#include "mine_teleop/http.hpp"

#include <algorithm>
#include <limits>

namespace mine_teleop::detail {
inline constexpr std::string_view kDirectAuthorityCapability = "native-direct-authority-v1";
inline constexpr std::int64_t kMaxDirectAuthorityLeaseMs = 60 * 1000;

inline bool transient_cloud_failure(const std::exception& error) {
  if (dynamic_cast<const HttpTransportError*>(&error)) return true;
  if (const auto* response = dynamic_cast<const HttpStatusError*>(&error))
    return response->status() == 408 || response->status() == 429 || response->status() >= 500;
  return false;
}

// Public, non-secret grant. Accepted ONLY from authenticated cloud RPC bound
// to the vehicle pending nonce (or vehicle-MACed result on the driver side).
struct DirectAuthorityGrant {
  std::string issuer, vehicle, driver, session, nonce;
  std::uint64_t connection_generation{}, epoch{}, lease_seq{};
  std::int64_t issued_utc_ms{}, expires_utc_ms{}, duration_ms{};
  static DirectAuthorityGrant parse(const Json& value) {
    if (value.value("protocol", "") != kDirectAuthorityCapability) throw std::invalid_argument("unsupported direct authority");
    DirectAuthorityGrant grant;
    for (auto field : {"issuer", "vehicle_id", "driver_id", "session_id", "nonce"})
      if (!value.at(field).is_string() || value.at(field).get_ref<const std::string&>().empty() || value.at(field).get_ref<const std::string&>().size() > 128)
        throw std::invalid_argument("invalid direct authority identity");
    grant.issuer = value.at("issuer"); grant.vehicle = value.at("vehicle_id"); grant.driver = value.at("driver_id");
    grant.session = value.at("session_id"); grant.nonce = value.at("nonce");
    grant.connection_generation = ControlTransportStamp::uint(value, "connection_generation");
    grant.epoch = ControlTransportStamp::uint(value, "authority_epoch"); grant.lease_seq = ControlTransportStamp::uint(value, "lease_seq");
    for (auto field : {"issued_at_utc_ms", "expires_at_utc_ms", "duration_ms"})
      if (!value.at(field).is_number_integer() || (value.at(field).is_number_unsigned() &&
          value.at(field).get<std::uint64_t>() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
        throw std::invalid_argument("direct authority times must be bounded integers");
    grant.issued_utc_ms = value.at("issued_at_utc_ms").get<std::int64_t>();
    grant.expires_utc_ms = value.at("expires_at_utc_ms").get<std::int64_t>();
    grant.duration_ms = value.at("duration_ms").get<std::int64_t>();
    if (!grant.connection_generation || !grant.epoch || !grant.lease_seq || grant.issued_utc_ms < 0 ||
        grant.duration_ms <= 0 || grant.duration_ms > kMaxDirectAuthorityLeaseMs ||
        grant.issued_utc_ms > std::numeric_limits<std::int64_t>::max() - grant.duration_ms ||
        grant.expires_utc_ms != grant.issued_utc_ms + grant.duration_ms)
      throw std::invalid_argument("invalid direct authority lifetime");
    return grant;
  }
  Json json() const {
    return {{"protocol", kDirectAuthorityCapability}, {"issuer", issuer}, {"vehicle_id", vehicle}, {"driver_id", driver},
        {"session_id", session}, {"nonce", nonce}, {"connection_generation", connection_generation},
        {"authority_epoch", epoch}, {"lease_seq", lease_seq}, {"issued_at_utc_ms", issued_utc_ms},
        {"expires_at_utc_ms", expires_utc_ms}, {"duration_ms", duration_ms}};
  }
};

inline std::int64_t direct_authority_control_lease_expiry(const Json& response) {
  const auto grant = DirectAuthorityGrant::parse(response);
  const auto& field = response.at("control_token_expires_at_utc_ms");
  if (!field.is_number_integer() || (field.is_number_unsigned() && field.get<std::uint64_t>() >
      static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())))
    throw std::invalid_argument("authority response session deadline is not a bounded integer");
  const auto expiry = field.get<std::int64_t>();
  if (expiry < grant.expires_utc_ms) throw std::invalid_argument("short authority exceeds authenticated session deadline");
  return expiry;
}

class DirectAuthorityLease {
 public:
  void configure(std::string issuer, std::string vehicle, std::string driver, std::string session,
      std::uint64_t connection_generation, std::int64_t maximum_duration_ms) {
    *this = {}; issuer_ = std::move(issuer); vehicle_ = std::move(vehicle); driver_ = std::move(driver);
    session_ = std::move(session); connection_generation_ = connection_generation;
    maximum_duration_ms_ = std::min(maximum_duration_ms, kMaxDirectAuthorityLeaseMs);
  }
  bool configured() const { return maximum_duration_ms_ > 0 && !issuer_.empty() && !session_.empty() && connection_generation_ > 0; }
  Json scope() const {
    return configured() ? Json{{"protocol", kDirectAuthorityCapability}, {"issuer", issuer_},
        {"vehicle_id", vehicle_}, {"driver_id", driver_}, {"session_id", session_},
        {"connection_generation", connection_generation_}, {"authority_epoch", grant_ ? grant_->epoch : 0}} : Json(nullptr);
  }
  bool observe_authenticated_cloud_denial(const Json& envelope, const Json& connection_scope) {
    if (!configured() || revoked_ || !matches_scope(connection_scope) ||
        envelope.value("event", "") != "signaling_authority_lost") return false;
    if (envelope.contains("authority_scope")) {
      const auto& stated = envelope.at("authority_scope");
      try {
        bool malformed = !stated.is_object();
        for (const auto* field : {"issuer", "vehicle_id", "driver_id", "session_id"}) if (stated.is_object() && stated.contains(field)) {
          if (!stated.at(field).is_string()) malformed = true;
          else if (stated.at(field) != connection_scope.at(field)) return false;
        }
        if (stated.is_object() && stated.contains("connection_generation")) {
          try { if (ControlTransportStamp::uint(stated, "connection_generation") != connection_generation_) return false; }
          catch (const std::exception&) { malformed = true; }
        }
        if (malformed || !matches_scope(stated)) throw std::invalid_argument("malformed cloud denial scope");
        const auto epoch = ControlTransportStamp::uint(stated, "authority_epoch");
        if (grant_ && epoch && epoch != grant_->epoch) return false;
      } catch (const std::exception&) {}
    }
    revoke(); return true;
  }
  void begin_request(std::string nonce, std::int64_t started) {
    if (!configured() || revoked_ || nonce.empty() || nonce.size() > 128 || started < 0 || started < last_observed_ms_)
      throw std::invalid_argument("direct authority request is invalid");
    pending_nonce_ = std::move(nonce); pending_started_ms_ = started; last_observed_ms_ = started;
  }
  // Pure steady_clock TTL anchored at request start so delayed RPCs never grant a fresh full TTL.
  bool accept_authenticated_cloud(const Json& input, std::int64_t now, bool require_new_epoch_after_expiry = true) {
    const auto grant = DirectAuthorityGrant::parse(input);
    if (!configured() || revoked_ || pending_nonce_.empty() || grant.nonce != pending_nonce_ ||
        grant.issuer != issuer_ || grant.vehicle != vehicle_ || grant.driver != driver_ || grant.session != session_ ||
        grant.connection_generation != connection_generation_ || grant.duration_ms > maximum_duration_ms_ ||
        now < last_observed_ms_) return false;
    if (grant_ && (grant.epoch < grant_->epoch || (grant.epoch == grant_->epoch && grant.lease_seq <= grant_->lease_seq))) return false;
    if (require_new_epoch_after_expiry && grant_ && now >= deadline_ms_ && grant.epoch <= grant_->epoch) return false;
    if (pending_started_ms_ > std::numeric_limits<std::int64_t>::max() - grant.duration_ms) return false;
    const auto deadline = pending_started_ms_ + grant.duration_ms;
    if (deadline <= now) return false;
    const bool boundary = !grant_ || grant.epoch != grant_->epoch || expired_observed_ || now >= deadline_ms_;
    if (boundary) ++rearm_revision_;
    grant_ = grant; deadline_ms_ = deadline; renew_at_ms_ = pending_started_ms_ + grant.duration_ms / 3;
    pending_nonce_.clear(); last_observed_ms_ = now; expired_observed_ = false; return true;
  }
  bool observe_vehicle_accepted(const Json& input, std::int64_t now) {
    const auto incoming = DirectAuthorityGrant::parse(input);
    if (grant_ && incoming.epoch == grant_->epoch && incoming.lease_seq == grant_->lease_seq) return false;
    pending_nonce_ = incoming.nonce; pending_started_ms_ = now;
    return accept_authenticated_cloud(input, now, false);
  }
  bool valid(std::int64_t now) const { return configured() && grant_ && !revoked_ && now >= last_observed_ms_ && now < deadline_ms_; }
  bool observe_expiry(std::int64_t now) {
    if (!configured() || !grant_ || revoked_ || expired_observed_ || (now >= last_observed_ms_ && now < deadline_ms_)) return false;
    expired_observed_ = true; ++rearm_revision_; return true;
  }
  bool allows(const Json& reference, std::int64_t now) const {
    return valid(now) && reference.is_object() && reference.value("issuer", "") == issuer_ &&
         reference.value("authority_epoch", std::uint64_t{0}) == grant_->epoch &&
         reference.value("lease_seq", std::uint64_t{0}) > 0 && reference.value("lease_seq", std::uint64_t{0}) <= grant_->lease_seq;
  }
  Json reference() const { return grant_ ? Json{{"issuer", issuer_}, {"authority_epoch", grant_->epoch}, {"lease_seq", grant_->lease_seq}} : Json(nullptr); }
  Json status(std::int64_t now) const {
    return {{"protocol", kDirectAuthorityCapability}, {"configured", configured()}, {"valid", valid(now)},
        {"revoked", revoked_}, {"rearm_revision", rearm_revision_}, {"grant", grant_ ? grant_->json() : Json(nullptr)},
        {"remaining_ms", valid(now) ? deadline_ms_ - now : 0}};
  }
  void revoke() { if (!revoked_) { revoked_ = true; ++rearm_revision_; } }
  std::uint64_t rearm_revision() const { return rearm_revision_; }
  bool renewal_due(std::int64_t now) const { return configured() && !revoked_ && (!grant_ || now >= renew_at_ms_); }
 private:
  bool matches_scope(const Json& value) const {
    try {
      return value.is_object() && value.value("protocol", "") == kDirectAuthorityCapability &&
          value.at("issuer") == issuer_ && value.at("vehicle_id") == vehicle_ && value.at("driver_id") == driver_ &&
          value.at("session_id") == session_ && ControlTransportStamp::uint(value, "connection_generation") == connection_generation_;
    } catch (const std::exception&) { return false; }
  }
  std::string issuer_, vehicle_, driver_, session_, pending_nonce_;
  std::uint64_t connection_generation_{}, rearm_revision_{};
  std::int64_t maximum_duration_ms_{}, pending_started_ms_{}, deadline_ms_{}, renew_at_ms_{}, last_observed_ms_{};
  std::optional<DirectAuthorityGrant> grant_;
  bool revoked_{}, expired_observed_{};
};
}  // namespace mine_teleop::detail

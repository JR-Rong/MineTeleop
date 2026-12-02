#pragma once
#include "mine_teleop/server.hpp"
#include "mine_teleop/session_logs.hpp"
#include "mine_teleop/control_logic_js.hpp"
#include "mine_teleop/detail/console_assets.hpp"
#include "mine_teleop/detail/diagnostic_queue.hpp"
#include "mine_teleop/detail/native_control_dispatch.hpp"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <timeapi.h>
#include <io.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <CommonCrypto/CommonHMAC.h>
#include <Security/Security.h>
#include <pthread/qos.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#endif

#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

#include <yaml-cpp/yaml.h>

namespace mine_teleop {

enum class ControlObservationPhase { Idle, Sample, Connect, AckDrain, Send, Failure,
  LoopMutex, LoopCheck, DeliverySend, Receive, IngressMutex, IngressCheck, IngressAck, DeliveryAck, TransportSample };

class ControlConnectionObservation {
 public:
  ControlConnectionObservation(SocketHandle socket = kInvalidSocket, std::string session = {},
      std::string actor = {}, std::string role = "driver_sender")
      : socket_(socket), session_(std::move(session)), actor_(std::move(actor)), role_(std::move(role)) {
    started_ = steady_ms();
    begin(ControlObservationPhase::Idle);
  }
  static std::int64_t steady_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  }
  void begin(ControlObservationPhase phase, std::uint64_t seq = 0) {
    epoch_.fetch_add(1, std::memory_order_acq_rel);
    phase_started_.store(steady_ms());
    phase_.store(phase);
    if (seq) seq_.store(seq);
    epoch_.fetch_add(1, std::memory_order_release);
  }
  void detach() { std::lock_guard lock(socket_mutex_); socket_ = kInvalidSocket; detached_ = true; }
  [[nodiscard]] std::int64_t started() const { return started_; }
  Json sample(bool include_socket = true) {
    const auto epoch = epoch_.load(std::memory_order_acquire);
    static constexpr std::array names{"idle", "sample", "connect", "ack_drain", "send", "failure_handling",
        "loop_mutex_wait", "loop_authority_check", "vehicle_delivery_send", "receive_frame",
        "ingress_mutex_wait", "ingress_authority_check", "ingress_ack_send", "vehicle_ack_send", "transport_sample"};
    const auto phase = phase_.load();
    const auto phase_started = phase_started_.load();
    const auto seq = seq_.load();
    const bool stable = (epoch % 2 == 0 && epoch == epoch_.load(std::memory_order_acquire));
    Json result = {{"stage", "connection_observer_sample"}, {"role", role_}, {"trace_session_id", session_},
        {"actor", actor_}, {"seq", seq}, {"phase", names.at(static_cast<std::size_t>(phase))},
        {"phase_snapshot_stable", stable}, {"sample_monotonic_ms", steady_ms()},
        {"native_control_capabilities", kNativeControlCapabilities},
        {"connection_started_monotonic_ms", started_}};
    if (stable) {
      result["phase_started_monotonic_ms"] = phase_started;
      result["phase_elapsed_ms"] = std::max<std::int64_t>(0, steady_ms() - phase_started);
    }
    if (include_socket) {
      // Socket lifetime is guarded separately from service/control locks. The
      // handler detaches before the HTTP server can close/reuse this descriptor.
      std::unique_lock lock(socket_mutex_, std::try_to_lock);
      if (lock.owns_lock() && !detached_) result["transport"] = websocket_transport_diagnostics(socket_);
      else result["socket_sample_skipped"] = true;
    }
    return result;
  }
 private:
  std::mutex socket_mutex_;
  SocketHandle socket_;
  bool detached_{false};
  const std::string session_, actor_, role_;
  std::int64_t started_{0};
  std::atomic<std::uint64_t> epoch_{0}, seq_{0};
  std::atomic<ControlObservationPhase> phase_{ControlObservationPhase::Idle};
  std::atomic<std::int64_t> phase_started_{0};
};

class ControlConnectionObserverRegistry {
 public:
  std::shared_ptr<ControlConnectionObservation> observe(SocketHandle socket, std::string session,
      std::string actor, std::string role) {
    std::lock_guard lock(mutex_);
    std::erase_if(states_, [](const auto& state) { return state.expired(); });
    if (states_.size() >= 256) return {};
    auto state = std::make_shared<ControlConnectionObservation>(socket, std::move(session), std::move(actor), std::move(role));
    states_.push_back(state);
    return state;
  }
  Json sample() {
    std::vector<std::shared_ptr<ControlConnectionObservation>> active;
    {
      std::unique_lock lock(mutex_, std::try_to_lock);
      if (!lock.owns_lock()) return Json::array();
      for (const auto& weak : states_) if (auto state = weak.lock()) active.push_back(std::move(state));
    }
    Json result = Json::array();
    for (const auto& state : active) result.push_back(state->sample());
    return result;
  }
 private:
  std::mutex mutex_;
  std::vector<std::weak_ptr<ControlConnectionObservation>> states_;
};

struct ScopedControlConnectionObservation {
  std::shared_ptr<ControlConnectionObservation> state;
  ~ScopedControlConnectionObservation() { if (state) state->detach(); }
};

class AsyncControlTrace {
 public:
  using Emitter = std::function<void(Json)>;
  using Observer = std::function<Json()>;

  explicit AsyncControlTrace(Emitter emitter, Observer observer = {})
      : emitter_(std::move(emitter)), observer_(std::move(observer)) {
    if (!emitter_) throw std::invalid_argument("control trace emitter is required");
    accepting_.store(true, std::memory_order_release);
    try {
      worker_ = std::thread([this] { worker_loop(); });
    } catch (...) {
      accepting_.store(false, std::memory_order_release);
      throw;
    }
  }

  ~AsyncControlTrace() { stop(); }

  AsyncControlTrace(const AsyncControlTrace&) = delete;
  AsyncControlTrace& operator=(const AsyncControlTrace&) = delete;

  void enqueue(Json record) noexcept {
    if (!accepting_.load(std::memory_order_acquire)) {
      dropped_total_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    try {
      if (!queue_.try_push(std::move(record))) {
        dropped_total_.fetch_add(1, std::memory_order_relaxed);
        cv_.notify_one();
        return;
      }
      const bool full_batch = queue_.pending() >= kBatchMaxRecords;
      if (full_batch) cv_.notify_one();
    } catch (...) {
      dropped_total_.fetch_add(1, std::memory_order_relaxed);
      cv_.notify_one();
    }
  }

  void stop() noexcept {
    accepting_.store(false, std::memory_order_release);
    bool notify = false;
    {
      std::lock_guard lock(mutex_);
      if (!stop_requested_) {
        stop_requested_ = true;
        queue_.close();
        notify = true;
      }
    }
    if (notify) cv_.notify_all();
    if (worker_.joinable()) worker_.join();
  }

 private:
  static constexpr std::size_t kQueueCapacity = 512;
  static constexpr std::size_t kBatchMaxRecords = 32;

  void worker_loop() noexcept {
    std::uint64_t batch_seq = 0;
    std::uint64_t emitted_total = 0;
    std::uint64_t reported_dropped_total = 0;
    std::uint64_t output_error_total = 0;
    auto last_observed = std::chrono::steady_clock::time_point{};
    try {
      for (;;) {
        Json commands = Json::array();
        bool final = false;
        {
          std::unique_lock lock(mutex_);
          cv_.wait_for(
              lock,
              std::chrono::seconds(1),
              [this] {
                return stop_requested_ || queue_.pending() >= kBatchMaxRecords;
              });
          Json record;
          for (std::size_t index = 0; index < kBatchMaxRecords && queue_.try_pop(record); ++index) {
            commands.push_back(std::move(record));
          }
          final = stop_requested_ && queue_.drained();
        }

        const auto command_count = commands.size();
        Json observations = Json::array();
        const auto observer_now = std::chrono::steady_clock::now();
        if (!final && observer_ && observer_now - last_observed >= std::chrono::seconds(1)) {
          try {
            observations = observer_();
            for (auto& observation : observations) {
              observation["observer_heartbeat_gap_ms"] = last_observed == std::chrono::steady_clock::time_point{}
                  ? Json(nullptr) : Json(std::chrono::duration_cast<std::chrono::milliseconds>(observer_now - last_observed).count());
            }
          } catch (...) { observations = Json::array(); }
          last_observed = observer_now;
        }
        const auto dropped_total = dropped_total_.load(std::memory_order_relaxed);
        if (command_count > 0 || !observations.empty() || dropped_total != reported_dropped_total || final) {
          try {
            const auto next_emitted_total = emitted_total + command_count;
            emitter_({
                {"batch_seq", ++batch_seq},
                {"final", final},
                {"queue_capacity", kQueueCapacity},
                {"commands", std::move(commands)},
                {"observations", std::move(observations)},
                {"enqueued_total", queue_.accepted_total()},
                {"emitted_total", next_emitted_total},
                {"dropped_since_last", dropped_total - reported_dropped_total},
                {"dropped_total", dropped_total},
                {"output_error_total", output_error_total},
            });
            emitted_total = next_emitted_total;
            reported_dropped_total = dropped_total;
          } catch (...) {
            ++output_error_total;
            dropped_total_.fetch_add(command_count, std::memory_order_relaxed);
          }
        }
        if (final) return;
      }
    } catch (...) {
      // Diagnostic tracing must never terminate or alter control transport.
    }
  }

  Emitter emitter_;
  Observer observer_;
  std::mutex mutex_;
  std::condition_variable cv_;
  detail::DiagnosticQueue<Json, kQueueCapacity> queue_;
  std::thread worker_;
  bool stop_requested_{false};
  std::atomic<bool> accepting_{false};
  std::atomic<std::uint64_t> dropped_total_{0};
};


namespace server_internal {
#if defined(_WIN32)
using NativeSocket = SOCKET;
using SocketLength = int;
constexpr int kSendFlags = 0;
constexpr int kShutdownBoth = SD_BOTH;

inline int last_socket_error() { return WSAGetLastError(); }
inline bool socket_error_interrupted(int error) { return error == WSAEINTR; }
inline bool socket_error_closed(int error) {
  return error == WSAENOTSOCK || error == WSAEINVAL;
}
inline std::string socket_error_message(int error) {
  return "Windows socket error " + std::to_string(error);
}
inline std::string address_error_message(int error) {
  return "Windows address resolution error " + std::to_string(error);
}
#else
using NativeSocket = int;
using SocketLength = socklen_t;
constexpr int kSendFlags = MSG_NOSIGNAL;
constexpr int kShutdownBoth = SHUT_RDWR;

inline int last_socket_error() { return errno; }
inline bool socket_error_interrupted(int error) { return error == EINTR; }
inline bool socket_error_closed(int error) { return error == EBADF || error == EINVAL; }
inline std::string socket_error_message(int error) { return std::strerror(error); }
inline std::string address_error_message(int error) { return ::gai_strerror(error); }
#endif

inline NativeSocket native_socket(SocketHandle socket) {
  return static_cast<NativeSocket>(socket);
}

inline int socket_buffer_size(std::size_t size) {
  return static_cast<int>(std::min<std::size_t>(
      size,
      static_cast<std::size_t>(std::numeric_limits<int>::max())));
}

inline void close_socket(SocketHandle socket) {
  if (socket == kInvalidSocket) return;
#if defined(_WIN32)
  ::closesocket(native_socket(socket));
#else
  ::close(native_socket(socket));
#endif
}

inline void shutdown_socket(SocketHandle socket) {
  if (socket != kInvalidSocket) {
    ::shutdown(native_socket(socket), kShutdownBoth);
  }
}

inline int socket_inet_pton(int family, const char* source, void* destination) {
#if defined(_WIN32)
  return ::InetPtonA(family, source, destination);
#else
  return ::inet_pton(family, source, destination);
#endif
}

inline const char* socket_inet_ntop(
    int family,
    const void* source,
    char* destination,
    std::size_t destination_size) {
#if defined(_WIN32)
  return ::InetNtopA(
      family,
      const_cast<void*>(source),
      destination,
      static_cast<DWORD>(destination_size));
#else
  return ::inet_ntop(family, source, destination, destination_size);
#endif
}

inline void configure_listener_socket(SocketHandle socket) {
  int enabled = 1;
#if defined(_WIN32)
  ::setsockopt(
      native_socket(socket),
      SOL_SOCKET,
      SO_EXCLUSIVEADDRUSE,
      reinterpret_cast<const char*>(&enabled),
      sizeof(enabled));
#else
  ::setsockopt(native_socket(socket), SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled));
#endif
}

class Unauthorized final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class ServiceUnavailable final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class Conflict final : public std::runtime_error {
 public:
  explicit Conflict(std::string message, std::string issue_code = "conflict", Json details = Json::object())
      : std::runtime_error(std::move(message)),
        issue_code_(std::move(issue_code)),
        details_(std::move(details)) {}

  [[nodiscard]] const std::string& issue_code() const noexcept { return issue_code_; }
  [[nodiscard]] const Json& details() const noexcept { return details_; }

 private:
  std::string issue_code_;
  Json details_;
};

class NotFound final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

class TooManyRequests final : public std::runtime_error {
 public:
  TooManyRequests(std::string message, std::int64_t retry_after_ms)
      : std::runtime_error(std::move(message)), retry_after_ms_(retry_after_ms) {}

  [[nodiscard]] std::int64_t retry_after_ms() const { return retry_after_ms_; }

 private:
  std::int64_t retry_after_ms_;
};

class SignalingRejected final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

inline thread_local std::string active_request_id;

class RequestIdScope final {
 public:
  explicit RequestIdScope(std::string request_id)
      : previous_(std::move(active_request_id)) {
    active_request_id = std::move(request_id);
  }

  ~RequestIdScope() { active_request_id = std::move(previous_); }

  RequestIdScope(const RequestIdScope&) = delete;
  RequestIdScope& operator=(const RequestIdScope&) = delete;

  [[nodiscard]] const std::string& value() const { return active_request_id; }

 private:
  std::string previous_;
};

inline std::string lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char value) {
    return static_cast<char>(std::tolower(value));
  });
  return value;
}

inline std::string trim(std::string value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) return {};
  const auto last = value.find_last_not_of(" \t\r\n");
  return value.substr(first, last - first + 1);
}

inline std::optional<std::string> canonical_ip_address(std::string value) {
  value = trim(std::move(value));
  if (value.empty()) return std::nullopt;

  std::array<unsigned char, sizeof(in6_addr)> binary{};
  std::array<char, INET6_ADDRSTRLEN> text{};
  if (socket_inet_pton(AF_INET, value.c_str(), binary.data()) == 1) {
    if (socket_inet_ntop(AF_INET, binary.data(), text.data(), text.size()) == nullptr) return std::nullopt;
    return std::string(text.data());
  }
  if (socket_inet_pton(AF_INET6, value.c_str(), binary.data()) == 1) {
    if (socket_inet_ntop(AF_INET6, binary.data(), text.data(), text.size()) == nullptr) return std::nullopt;
    return std::string(text.data());
  }
  return std::nullopt;
}

inline std::string socket_peer_address(SocketHandle socket) {
  sockaddr_storage peer{};
  SocketLength peer_size = sizeof(peer);
  if (::getpeername(native_socket(socket), reinterpret_cast<sockaddr*>(&peer), &peer_size) != 0) {
    return "unknown";
  }

  std::array<char, INET6_ADDRSTRLEN> text{};
  const void* address = nullptr;
  if (peer.ss_family == AF_INET) {
    address = &reinterpret_cast<const sockaddr_in*>(&peer)->sin_addr;
  } else if (peer.ss_family == AF_INET6) {
    address = &reinterpret_cast<const sockaddr_in6*>(&peer)->sin6_addr;
  } else {
    return "unknown";
  }
  if (socket_inet_ntop(peer.ss_family, address, text.data(), text.size()) == nullptr) return "unknown";
  return std::string(text.data());
}

inline bool signaling_url_is_secure_or_loopback(std::string value) {
  value = lower(trim(std::move(value)));
  const auto scheme_end = value.find("://");
  if (scheme_end == std::string::npos) return false;
  const auto scheme = value.substr(0, scheme_end);
  if (scheme != "http" && scheme != "ws" && scheme != "https" && scheme != "wss") return false;
  const auto authority_start = scheme_end + 3;
  const auto authority_end = value.find_first_of("/?#", authority_start);
  auto authority = value.substr(
      authority_start,
      authority_end == std::string::npos ? std::string::npos : authority_end - authority_start);
  if (authority.empty() || authority.find('@') != std::string::npos) return false;
  std::string host;
  if (authority.front() == '[') {
    const auto close = authority.find(']');
    if (close == std::string::npos) return false;
    if (close + 1 < authority.size() && authority[close + 1] != ':') return false;
    host = authority.substr(1, close - 1);
  } else {
    const auto colon = authority.find(':');
    host = authority.substr(0, colon);
  }
  if (host.empty()) return false;
  if (scheme == "https" || scheme == "wss") return true;
  return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

inline int hex_digit(char value) {
  if (value >= '0' && value <= '9') return value - '0';
  if (value >= 'a' && value <= 'f') return value - 'a' + 10;
  if (value >= 'A' && value <= 'F') return value - 'A' + 10;
  return -1;
}

inline std::string url_decode(std::string_view value) {
  std::string result;
  result.reserve(value.size());
  for (std::size_t index = 0; index < value.size(); ++index) {
    if (value[index] == '+') {
      result.push_back(' ');
    } else if (value[index] == '%' && index + 2 < value.size()) {
      const int high = hex_digit(value[index + 1]);
      const int low = hex_digit(value[index + 2]);
      if (high < 0 || low < 0) throw std::invalid_argument("invalid URL encoding");
      result.push_back(static_cast<char>((high << 4) | low));
      index += 2;
    } else {
      result.push_back(value[index]);
    }
  }
  return result;
}

inline std::vector<std::string> path_parts(std::string_view path) {
  std::vector<std::string> result;
  std::size_t start = 0;
  while (start < path.size()) {
    while (start < path.size() && path[start] == '/') ++start;
    if (start >= path.size()) break;
    const auto end = path.find('/', start);
    result.push_back(url_decode(path.substr(start, end == std::string_view::npos ? path.size() - start : end - start)));
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  return result;
}

inline std::string query_value(const HttpRequest& request, std::string_view key) {
  const auto found = request.query.find(std::string(key));
  return found == request.query.end() ? "" : found->second;
}

inline std::string credential_value(
    const HttpRequest& request,
    std::string_view query_key,
    std::string_view header_name) {
  const auto header = request.headers.find(std::string(header_name));
  if (header != request.headers.end() && !header->second.empty()) return header->second;
  return query_value(request, query_key);
}

inline std::string required_string(const Json& value, std::string_view key) {
  const std::string name(key);
  if (!value.contains(name) || !value.at(name).is_string() || value.at(name).get_ref<const std::string&>().empty()) {
    throw std::invalid_argument(std::string(key) + " must be a non-empty string");
  }
  return value.at(name).get<std::string>();
}

inline std::string optional_string(const Json& value, std::string_view key) {
  const std::string name(key);
  if (!value.contains(name) || value.at(name).is_null()) return {};
  if (!value.at(name).is_string()) throw std::invalid_argument(std::string(key) + " must be a string");
  return value.at(name).get<std::string>();
}

inline std::string required_yaml_string(const YAML::Node& node, std::string_view key, std::string_view context) {
  const std::string name(key);
  if (!node || !node.IsMap() || !node[name]) {
    throw std::invalid_argument(std::string(context) + "." + name + " is required");
  }
  try {
    auto value = node[name].as<std::string>();
    if (value.empty()) throw std::invalid_argument(std::string(context) + "." + name + " must not be empty");
    return value;
  } catch (const YAML::Exception& error) {
    throw std::invalid_argument(std::string(context) + "." + name + " must be a string: " + error.what());
  }
}

inline std::optional<std::string> optional_yaml_string(
    const YAML::Node& node,
    std::string_view key,
    std::string_view context) {
  const std::string name(key);
  if (!node || !node.IsMap() || !node[name]) return std::nullopt;
  try {
    auto value = node[name].as<std::string>();
    if (value.empty()) throw std::invalid_argument(std::string(context) + "." + name + " must not be empty");
    return value;
  } catch (const YAML::Exception& error) {
    throw std::invalid_argument(std::string(context) + "." + name + " must be a string: " + error.what());
  }
}

inline std::string read_identity_secret_file(const std::filesystem::path& path, std::string_view context) {
  std::ifstream input(path, std::ios::binary);
  if (!input) throw std::runtime_error("cannot read " + std::string(context) + " secret file: " + path.string());
  std::string value((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.pop_back();
  if (value.empty()) throw std::invalid_argument(std::string(context) + " secret must not be empty");
  return value;
}

inline std::string load_identity_secret(
    const YAML::Node& node,
    std::string_view file_key,
    std::string_view environment_key,
    const std::filesystem::path& base_path,
    std::string_view context) {
  const auto configured_file = optional_yaml_string(node, file_key, context);
  const auto configured_environment = optional_yaml_string(node, environment_key, context);
  if (configured_file.has_value() == configured_environment.has_value()) {
    throw std::invalid_argument(
        std::string(context) + " must configure exactly one of " + std::string(file_key) + " or " +
        std::string(environment_key));
  }
  if (configured_file.has_value()) {
    auto path = std::filesystem::path(*configured_file);
    if (path.is_relative()) path = base_path / path;
    return read_identity_secret_file(path.lexically_normal(), context);
  }
  const auto* value = std::getenv(configured_environment->c_str());
  if (value == nullptr || std::string_view(value).empty()) {
    throw std::runtime_error(
        std::string(context) + " environment variable is unset or empty: " + *configured_environment);
  }
  return value;
}

inline std::uint64_t required_uint64(const Json& value, std::string_view key) {
  const std::string name(key);
  if (!value.contains(name)) throw std::invalid_argument(name + " is required");
  if (value.at(name).is_number_unsigned()) return value.at(name).get<std::uint64_t>();
  if (value.at(name).is_number_integer()) {
    const auto parsed = value.at(name).get<std::int64_t>();
    if (parsed > 0) return static_cast<std::uint64_t>(parsed);
  }
  if (value.at(name).is_string()) {
    const auto text = value.at(name).get<std::string>();
    std::size_t consumed = 0;
    try {
      const auto parsed = std::stoull(text, &consumed);
      if (parsed > 0 && consumed == text.size()) return parsed;
    } catch (const std::exception&) {
    }
  }
  throw std::invalid_argument(name + " must be a positive integer");
}

inline std::int64_t required_int64(const Json& value, std::string_view key) {
  if (!value.contains(std::string(key)) || !value.at(std::string(key)).is_number_integer()) {
    throw std::invalid_argument(std::string(key) + " must be an integer");
  }
  return value.at(std::string(key)).get<std::int64_t>();
}

inline std::uint64_t required_nonnegative_uint64(const Json& value, std::string_view key) {
  const std::string name(key);
  if (!value.contains(name) || !value.at(name).is_number_integer()) {
    throw std::invalid_argument(name + " must be a non-negative integer");
  }
  if (value.at(name).is_number_unsigned()) return value.at(name).get<std::uint64_t>();
  const auto parsed = value.at(name).get<std::int64_t>();
  if (parsed < 0) throw std::invalid_argument(name + " must be a non-negative integer");
  return static_cast<std::uint64_t>(parsed);
}

inline double required_nonnegative_number(const Json& value, std::string_view key) {
  const std::string name(key);
  if (!value.contains(name) || !value.at(name).is_number()) {
    throw std::invalid_argument(name + " must be a non-negative number");
  }
  const auto parsed = value.at(name).get<double>();
  if (!std::isfinite(parsed) || parsed < 0.0) {
    throw std::invalid_argument(name + " must be a non-negative number");
  }
  return parsed;
}

inline std::int64_t control_lease_renew_at(std::int64_t now_ms, std::int64_t expires_at_ms) {
  if (expires_at_ms <= now_ms) return now_ms;
  return now_ms + (expires_at_ms - now_ms) / 3;
}

inline std::int64_t monotonic_now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

inline std::string base64_encode(const unsigned char* data, std::size_t size) {
  static constexpr std::string_view alphabet =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string encoded;
  encoded.reserve(4 * ((size + 2) / 3));
  for (std::size_t index = 0; index < size; index += 3) {
    const auto remaining = size - index;
    const std::uint32_t block =
        (static_cast<std::uint32_t>(data[index]) << 16U) |
        (remaining > 1 ? static_cast<std::uint32_t>(data[index + 1]) << 8U : 0U) |
        (remaining > 2 ? static_cast<std::uint32_t>(data[index + 2]) : 0U);
    encoded.push_back(alphabet[(block >> 18U) & 0x3fU]);
    encoded.push_back(alphabet[(block >> 12U) & 0x3fU]);
    encoded.push_back(remaining > 1 ? alphabet[(block >> 6U) & 0x3fU] : '=');
    encoded.push_back(remaining > 2 ? alphabet[block & 0x3fU] : '=');
  }
  return encoded;
}

inline bool sensitive_log_key(std::string key) {
  key = lower(std::move(key));
  return key.find("password") != std::string::npos || key.find("token") != std::string::npos ||
      key.find("secret") != std::string::npos || key.find("credential") != std::string::npos ||
      key.find("authorization") != std::string::npos || key.find("cookie") != std::string::npos ||
      key.find("private_key") != std::string::npos || key.find("api_key") != std::string::npos;
}

inline Json sanitize_log_value(const Json& value, int depth = 0) {
  if (depth > 6) return "[depth-limited]";
  if (value.is_object()) {
    Json sanitized = Json::object();
    std::size_t count = 0;
    for (auto iterator = value.begin(); iterator != value.end() && count < 64; ++iterator, ++count) {
      sanitized[iterator.key()] = sensitive_log_key(iterator.key())
          ? Json("[redacted]")
          : sanitize_log_value(iterator.value(), depth + 1);
    }
    return sanitized;
  }
  if (value.is_array()) {
    Json sanitized = Json::array();
    for (std::size_t index = 0; index < value.size() && index < 64; ++index) {
      sanitized.push_back(sanitize_log_value(value.at(index), depth + 1));
    }
    return sanitized;
  }
  if (value.is_string()) {
    auto text = value.get<std::string>();
    if (text.size() > 1024) text.resize(1024);
    return text;
  }
  return value;
}

inline void rotate_jsonl_log(const std::filesystem::path& path, std::uint64_t max_bytes, int file_count, std::size_t incoming_bytes) {
  std::error_code error;
  const auto current_size = std::filesystem::file_size(path, error);
  if (error || (current_size <= max_bytes && incoming_bytes <= max_bytes - current_size)) return;
  if (file_count <= 1) {
    std::filesystem::remove(path, error);
    if (error) throw std::runtime_error("cannot rotate JSONL log: " + error.message());
    return;
  }
  for (int index = file_count - 1; index >= 1; --index) {
    const auto source = index == 1 ? path : std::filesystem::path(path.string() + "." + std::to_string(index - 1));
    const auto destination = std::filesystem::path(path.string() + "." + std::to_string(index));
    std::filesystem::remove(destination, error);
    if (error) throw std::runtime_error("cannot remove expired JSONL log: " + error.message());
    if (!std::filesystem::exists(source, error)) {
      if (error) throw std::runtime_error("cannot inspect JSONL log: " + error.message());
      continue;
    }
    std::filesystem::rename(source, destination, error);
    if (error) throw std::runtime_error("cannot rotate JSONL log: " + error.message());
  }
}

inline std::int64_t log_period_start(std::int64_t timestamp_ms, std::int64_t interval_ms) {
  if (timestamp_ms < 0 || interval_ms <= 0) {
    throw std::invalid_argument("audit log timestamp and rotation interval must be positive");
  }
  return timestamp_ms - timestamp_ms % interval_ms;
}

inline std::string utc_log_period_key(std::int64_t period_start_ms) {
  const auto seconds = static_cast<std::time_t>(period_start_ms / 1000);
  std::tm value{};
#if defined(_WIN32)
  gmtime_s(&value, &seconds);
#else
  gmtime_r(&seconds, &value);
#endif
  std::ostringstream output;
  output << std::put_time(&value, "%Y%m%dT%H%M%SZ");
  return output.str();
}

inline std::filesystem::path audit_archive_path(
    const std::filesystem::path& active_path,
    std::string_view period_key,
    int part) {
  const auto stem = active_path.stem().string();
  const auto extension = active_path.extension().string();
  std::ostringstream filename;
  filename << stem << '.' << period_key << ".part" << std::setw(2) << std::setfill('0') << part
           << extension;
  return active_path.parent_path() / filename.str();
}

inline std::int64_t existing_log_period(
    const std::filesystem::path& path,
    std::int64_t interval_ms,
    std::int64_t fallback_period_ms) {
  std::error_code error;
  if (!std::filesystem::is_regular_file(path, error)) {
    if (error == std::errc::no_such_file_or_directory) return fallback_period_ms;
    if (error) throw std::runtime_error("cannot inspect signaling audit log: " + error.message());
    return fallback_period_ms;
  }
  const auto modified = std::filesystem::last_write_time(path, error);
  if (error) throw std::runtime_error("cannot inspect signaling audit log time: " + error.message());
  const auto system_modified =
      std::chrono::system_clock::now() +
      std::chrono::duration_cast<std::chrono::system_clock::duration>(
          modified - std::filesystem::file_time_type::clock::now());
  const auto modified_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               system_modified.time_since_epoch())
                               .count();
  return log_period_start(std::max<std::int64_t>(0, modified_ms), interval_ms);
}

inline void archive_jsonl_period(
    const std::filesystem::path& active_path,
    std::int64_t period_start_ms,
    int file_count) {
  const auto period_key = utc_log_period_key(period_start_ms);
  int archive_part = 0;
  for (int index = file_count - 1; index >= 0; --index) {
    const auto source = index == 0
        ? active_path
        : std::filesystem::path(active_path.string() + "." + std::to_string(index));
    std::error_code error;
    if (!std::filesystem::exists(source, error)) {
      if (error) throw std::runtime_error("cannot inspect signaling audit slice: " + error.message());
      continue;
    }
    auto destination = audit_archive_path(active_path, period_key, archive_part++);
    while (std::filesystem::exists(destination, error)) {
      if (error) throw std::runtime_error("cannot inspect signaling audit archive: " + error.message());
      destination = audit_archive_path(active_path, period_key, archive_part++);
    }
    std::filesystem::rename(source, destination, error);
    if (error) throw std::runtime_error("cannot archive signaling audit slice: " + error.message());
  }
}

inline void prune_jsonl_periods(
    const std::filesystem::path& active_path,
    std::int64_t current_period_start_ms,
    std::int64_t retention_days) {
  const auto retention_ms = retention_days * 24 * 60 * 60 * std::int64_t{1000};
  const auto cutoff_ms = std::max<std::int64_t>(0, current_period_start_ms - retention_ms);
  const auto cutoff_key = utc_log_period_key(cutoff_ms);
  const auto prefix = active_path.stem().string() + ".";
  const auto extension = active_path.extension().string();
  const auto parent = active_path.parent_path().empty()
      ? std::filesystem::path(".")
      : active_path.parent_path();
  std::error_code error;
  std::filesystem::directory_iterator entries(parent, error);
  if (error) throw std::runtime_error("cannot inspect signaling audit retention: " + error.message());
  for (const auto& entry : entries) {
    if (!entry.is_regular_file(error)) {
      if (error) throw std::runtime_error("cannot inspect signaling audit archive: " + error.message());
      continue;
    }
    const auto filename = entry.path().filename().string();
    if (!filename.starts_with(prefix) || !filename.ends_with(extension)) continue;
    const auto period = filename.substr(prefix.size(), 16);
    if (period.size() != 16 || period[8] != 'T' || period[15] != 'Z') continue;
    if (period >= cutoff_key) continue;
    std::filesystem::remove(entry.path(), error);
    if (error) throw std::runtime_error("cannot remove expired signaling audit slice: " + error.message());
  }
}

inline std::string turn_rest_credential(std::string_view secret, std::string_view username) {
#if defined(__APPLE__)
  std::array<unsigned char, CC_SHA1_DIGEST_LENGTH> digest{};
  CCHmac(
      kCCHmacAlgSHA1,
      secret.data(),
      secret.size(),
      username.data(),
      username.size(),
      digest.data());
  return base64_encode(digest.data(), digest.size());
#else
  std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
  unsigned int digest_size = 0;
  if (HMAC(
          EVP_sha1(),
          secret.data(),
          static_cast<int>(secret.size()),
          reinterpret_cast<const unsigned char*>(username.data()),
          username.size(),
          digest.data(),
          &digest_size) == nullptr) {
    throw std::runtime_error("TURN REST HMAC-SHA1 failed");
  }
  return base64_encode(digest.data(), digest_size);
#endif
}

inline bool valid_ice_url(std::string_view value, bool turn) {
  if (turn) return value.starts_with("turn:") || value.starts_with("turns:");
  return value.starts_with("stun:") || value.starts_with("stuns:");
}

inline std::string message_key(std::string_view session_id, std::string_view recipient) {
  return std::string(session_id) + "\x1f" + std::string(recipient);
}

inline std::string status_reason(int status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 413: return "Payload Too Large";
    case 429: return "Too Many Requests";
    case 500: return "Internal Server Error";
    default: return "Response";
  }
}

inline void send_all(SocketHandle socket, std::string_view value) {
  std::size_t sent = 0;
  while (sent < value.size()) {
    const auto result = ::send(
        native_socket(socket),
        value.data() + sent,
        socket_buffer_size(value.size() - sent),
        kSendFlags);
    if (result < 0) {
      const int error = last_socket_error();
      if (socket_error_interrupted(error)) continue;
      throw std::runtime_error("send failed: " + socket_error_message(error));
    }
    if (result == 0) throw std::runtime_error("connection closed while sending response");
    sent += static_cast<std::size_t>(result);
  }
}

inline void send_http_response(SocketHandle socket, const ServerResponse& response, bool keep_alive = false) {
  std::ostringstream header;
  header << "HTTP/1.1 " << response.status << ' ' << status_reason(response.status) << "\r\n"
         << "Content-Type: " << response.content_type << "\r\n"
         << "Content-Length: " << response.body.size() << "\r\n"
         << "Connection: " << (keep_alive ? "keep-alive" : "close") << "\r\n";
  for (const auto& [name, value] : response.headers) header << name << ": " << value << "\r\n";
  header << "\r\n";
  auto bytes = header.str();
  if (keep_alive && response.body.size() <= 64 * 1024) {
    // Emit small responses in one write so persistent requests do not wait for
    // a delayed ACK between the headers and body.
    bytes += response.body;
    send_all(socket, bytes);
  } else {
    send_all(socket, bytes);
    send_all(socket, response.body);
  }
}

// A persistent control connection must not queue the next request behind a
// slow handler: doing so would timestamp old input only after that handler
// finishes. Treat pending bytes or a socket error as a reason to close.
inline bool http_input_pending(SocketHandle socket) {
  const auto fd = native_socket(socket);
#if !defined(_WIN32)
  if (fd < 0 || fd >= FD_SETSIZE) return true;
#endif
  fd_set readable;
  FD_ZERO(&readable);
  FD_SET(fd, &readable);
  timeval timeout{0, 0};
#if defined(_WIN32)
  const int result = ::select(0, &readable, nullptr, nullptr, &timeout);
#else
  const int result = ::select(fd + 1, &readable, nullptr, nullptr, &timeout);
#endif
  return result != 0;
}

inline ServerResponse too_many_requests_response(const TooManyRequests& error) {
  auto response = ServerResponse::json(
      429,
      {{"error", error.what()}, {"retry_after_ms", error.retry_after_ms()}});
  const auto retry_after_seconds = error.retry_after_ms() / 1000 +
      (error.retry_after_ms() % 1000 == 0 ? 0 : 1);
  response.headers.emplace_back(
      "Retry-After",
      std::to_string(std::max<std::int64_t>(1, retry_after_seconds)));
  response.headers.emplace_back("Cache-Control", "no-store");
  return response;
}

inline void add_request_id_header(ServerResponse& response, std::string_view request_id) {
  response.headers.emplace_back("X-Request-ID", request_id);
}

class HttpPeerDisconnected final : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

inline HttpRequest parse_request(SocketHandle socket, std::size_t max_body_bytes,
                          std::string& wire, bool strict_framing) {
  constexpr std::size_t max_headers = 64 * 1024;
  std::array<char, 16 * 1024> buffer{};
  std::size_t header_end = std::string::npos;
  while ((header_end = wire.find("\r\n\r\n")) == std::string::npos) {
    const auto received = ::recv(
        native_socket(socket), buffer.data(), socket_buffer_size(buffer.size()), 0);
    if (received < 0) {
      const int error = last_socket_error();
      if (socket_error_interrupted(error)) continue;
      throw std::runtime_error("recv failed: " + socket_error_message(error));
    }
    if (received == 0) throw HttpPeerDisconnected("client closed before sending HTTP headers");
    wire.append(buffer.data(), static_cast<std::size_t>(received));
    const auto end = wire.find("\r\n\r\n");
    if ((end == std::string::npos && wire.size() > max_headers) ||
        (end != std::string::npos && end > max_headers))
      throw std::invalid_argument("HTTP headers too large");
  }
  if (header_end > max_headers) throw std::invalid_argument("HTTP headers too large");

  const auto headers_received_at_utc_ms = now_ms();
  const auto headers_received_at_monotonic_ms = monotonic_now_ms();
  std::istringstream headers(wire.substr(0, header_end));
  HttpRequest request;
  request.received_at_utc_ms = headers_received_at_utc_ms;
  request.received_at_monotonic_ms = headers_received_at_monotonic_ms;
  std::string request_line;
  if (!std::getline(headers, request_line)) throw std::invalid_argument("missing HTTP request line");
  request_line = trim(std::move(request_line));
  std::istringstream line(request_line);
  std::string version;
  if (!(line >> request.method >> request.target >> version) || !version.starts_with("HTTP/1.")) {
    throw std::invalid_argument("invalid HTTP request line");
  }
  request.http_version = version;
  std::string header;
  while (std::getline(headers, header)) {
    header = trim(std::move(header));
    if (header.empty()) continue;
    const auto separator = header.find(':');
    if (separator == std::string::npos) throw std::invalid_argument("invalid HTTP header");
    const auto name = lower(trim(header.substr(0, separator)));
    if ((name == "host" || name == "origin" || name == "content-type" || name == "sec-fetch-site" ||
         (strict_framing && (name == "content-length" || name == "transfer-encoding" || name == "connection"))) &&
        request.headers.contains(name))
      throw std::invalid_argument("duplicate HTTP security header");
    request.headers[name] = trim(header.substr(separator + 1));
  }
  if (strict_framing && request.headers.contains("transfer-encoding"))
    throw std::invalid_argument("HTTP transfer encoding is not supported");

  std::size_t content_length = 0;
  if (const auto found = request.headers.find("content-length"); found != request.headers.end()) {
    if (strict_framing && (found->second.empty() || !std::all_of(found->second.begin(), found->second.end(),
          [](unsigned char ch) { return ch >= '0' && ch <= '9'; })))
      throw std::invalid_argument("invalid Content-Length header");
    std::size_t consumed = 0;
    try {
      content_length = std::stoull(found->second, &consumed);
    } catch (const std::exception&) {
      throw std::invalid_argument("invalid Content-Length header");
    }
    if (consumed != found->second.size()) throw std::invalid_argument("invalid Content-Length header");
  }
  if (content_length > max_body_bytes) throw std::length_error("request body too large");
  const auto body_start = header_end + 4;
  while (wire.size() - body_start < content_length) {
    const auto received = ::recv(
        native_socket(socket), buffer.data(), socket_buffer_size(buffer.size()), 0);
    if (received < 0) {
      const int error = last_socket_error();
      if (socket_error_interrupted(error)) continue;
      throw std::runtime_error("recv failed: " + socket_error_message(error));
    }
    if (received == 0) throw HttpPeerDisconnected("client closed before sending HTTP body");
    wire.append(buffer.data(), static_cast<std::size_t>(received));
    request.received_at_utc_ms = now_ms();
    request.received_at_monotonic_ms = monotonic_now_ms();
  }
  request.body = wire.substr(body_start, content_length);
  wire.erase(0, body_start + content_length);

  const auto question = request.target.find('?');
  request.path = url_decode(request.target.substr(0, question));
  if (question != std::string::npos) {
    const std::string_view query(request.target.data() + question + 1, request.target.size() - question - 1);
    std::size_t start = 0;
    while (start <= query.size()) {
      const auto end = query.find('&', start);
      const auto item = query.substr(start, end == std::string_view::npos ? query.size() - start : end - start);
      if (!item.empty()) {
        const auto equal = item.find('=');
        request.query[url_decode(item.substr(0, equal))] = equal == std::string_view::npos ? "" : url_decode(item.substr(equal + 1));
      }
      if (end == std::string_view::npos) break;
      start = end + 1;
    }
  }
  request.parsed_at_monotonic_ms = monotonic_now_ms();
  return request;
}


inline std::string console_html(const DriverConfig& config) {
  const Json page_config = {
      {"diagnostics_revision", "traction-diagnostics-v1"},
      {"console_source_sha256", web::kConsoleSourceSha256},
      {"rate_hz", config.rate_hz},
      {"intent_lease_ms", config.intent_lease_ms},
      {"mock_control_diagnostic", config.mock_control_diagnostic},
      {"estop_hold_ms", config.estop_hold_ms},
      {"max_time_sync_uncertainty_ms", config.max_time_sync_uncertainty_ms},
      {"ice_transport_policy", config.ice_transport_policy},
      {"control_trace_commands", config.control_trace_commands},
      {"control_limits",
       {
           {"initial_target_speed_kph", config.control_limits.initial_target_speed_kph},
           {"initial_max_motor_torque_nm", config.control_limits.initial_max_motor_torque_nm},
           {"initial_max_brake_pressure_bar", config.control_limits.initial_max_brake_pressure_bar},
           {"initial_service_brake_pressure_bar", config.control_limits.initial_service_brake_pressure_bar},
           {"initial_hard_brake_pressure_bar", config.control_limits.initial_hard_brake_pressure_bar},
           {"initial_max_steering_angle_deg",
            config.control_limits.initial_max_steering_angle_deg},
           {"steering_full_scale_deg", 30.0},
       }},
      {"gamepad",
       {
           {"enabled", config.gamepad.enabled},
           {"steering_axis", config.gamepad.steering_axis},
           {"throttle_axis", config.gamepad.throttle_axis},
           {"brake_axis", config.gamepad.brake_axis},
           {"axis_deadzone", config.gamepad.axis_deadzone},
           {"steering_inverted", config.gamepad.steering_inverted},
           {"throttle_inverted", config.gamepad.throttle_inverted},
           {"brake_inverted", config.gamepad.brake_inverted},
           {"steering_center", config.gamepad.steering_center},
           {"steering_range", config.gamepad.steering_range},
           {"throttle_rest", config.gamepad.throttle_rest},
           {"throttle_range", config.gamepad.throttle_range},
           {"brake_rest", config.gamepad.brake_rest},
           {"brake_range", config.gamepad.brake_range},
           {"estop_button", config.gamepad.estop_button},
       }},
  };
  std::string page(web::kConsolePageHtmlTemplate);
  if (!page.empty() && page.back() == '\n') page.pop_back();
  constexpr std::string_view js_marker = "__MINE_TELEOP_CONTROL_LOGIC_JS__";
  if (const auto js_pos = page.find(js_marker); js_pos != std::string::npos) {
    page.replace(js_pos, js_marker.size(), web::kControlLogicJavaScript);
  }
  constexpr std::string_view marker = "__MINE_TELEOP_PAGE_CONFIG_JSON__";
  const auto pos = page.find(marker);
  if (pos != std::string::npos) page.replace(pos, marker.size(), page_config.dump());
  return page;
}
}  // namespace server_internal
}  // namespace mine_teleop

#include "server_internal.hpp"

namespace mine_teleop {
using namespace server_internal;

Json HttpRequest::json_body() const {
  if (body.empty()) return Json::object();
  try {
    auto value = Json::parse(body);
    if (!value.is_object()) throw std::invalid_argument("JSON body must be an object");
    return value;
  } catch (const Json::exception& error) {
    throw std::invalid_argument(std::string("invalid JSON body: ") + error.what());
  }
}

ServerResponse ServerResponse::json(int status, const Json& value) {
  return ServerResponse{status, "application/json; charset=utf-8", value.dump(), {}};
}

ServerResponse ServerResponse::text(int status, std::string body, std::string content_type) {
  return ServerResponse{status, std::move(content_type), std::move(body), {}};
}

SimpleHttpServer::SimpleHttpServer(
    std::string host,
    std::uint16_t port,
    Handler handler,
    std::size_t max_body_bytes,
    WebSocketHandler websocket_handler,
    HttpConnectionPolicy connection_policy)
    : host_(std::move(host)),
      requested_port_(port),
      handler_(std::move(handler)),
      max_body_bytes_(max_body_bytes),
      websocket_handler_(std::move(websocket_handler)),
      connection_policy_(connection_policy) {
  if (host_.empty()) throw std::invalid_argument("HTTP host must not be empty");
  if (!handler_) throw std::invalid_argument("HTTP handler is required");
  if (max_body_bytes_ == 0) throw std::invalid_argument("HTTP max body size must be positive");
  if (websocket_handler_ && (connection_policy_ == HttpConnectionPolicy::BoundedKeepAlive ||
                             connection_policy_ == HttpConnectionPolicy::BoundedNativeDesktop))
    throw std::invalid_argument("persistent HTTP cannot share a websocket listener");
}

SimpleHttpServer::~SimpleHttpServer() { stop(); }

void SimpleHttpServer::open_listener() {
  if (listener_fd_ != kInvalidSocket) return;
  initialize_network_process();
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE;
  addrinfo* addresses = nullptr;
  const auto service = std::to_string(requested_port_);
  const int resolve = ::getaddrinfo(host_.c_str(), service.c_str(), &hints, &addresses);
  if (resolve != 0) {
    throw std::runtime_error("cannot resolve HTTP bind address: " + address_error_message(resolve));
  }
  int saved_error = 0;
  for (auto* address = addresses; address != nullptr; address = address->ai_next) {
    const auto candidate = ::socket(address->ai_family, address->ai_socktype, address->ai_protocol);
#if defined(_WIN32)
    if (candidate == INVALID_SOCKET) {
#else
    if (candidate < 0) {
#endif
      saved_error = last_socket_error();
      continue;
    }
    listener_fd_ = static_cast<SocketHandle>(candidate);
    configure_listener_socket(listener_fd_);
    if (::bind(native_socket(listener_fd_), address->ai_addr, address->ai_addrlen) == 0 &&
        ::listen(native_socket(listener_fd_), 64) == 0) {
      break;
    }
    saved_error = last_socket_error();
    close_socket(listener_fd_);
    listener_fd_ = kInvalidSocket;
  }
  ::freeaddrinfo(addresses);
  if (listener_fd_ == kInvalidSocket) {
    throw std::runtime_error(
        "cannot bind HTTP listener: " + socket_error_message(saved_error));
  }

  sockaddr_storage bound{};
  SocketLength length = sizeof(bound);
  if (::getsockname(native_socket(listener_fd_), reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
    throw std::runtime_error(
        "getsockname failed: " + socket_error_message(last_socket_error()));
  }
  if (bound.ss_family == AF_INET) bound_port_ = ntohs(reinterpret_cast<sockaddr_in*>(&bound)->sin_port);
  if (bound.ss_family == AF_INET6) bound_port_ = ntohs(reinterpret_cast<sockaddr_in6*>(&bound)->sin6_port);
}

void SimpleHttpServer::serve_client(SocketHandle client_fd) const {
  const bool native_desktop = connection_policy_ == HttpConnectionPolicy::BoundedNativeDesktop;
  bool persistence = native_desktop || connection_policy_ == HttpConnectionPolicy::BoundedKeepAlive;
  bool final_snapshot = false;
  const bool time_probes = connection_policy_ == HttpConnectionPolicy::BoundedTimeProbes;
  const auto enable_idle_timeout = [&] {
#if defined(_WIN32)
    const DWORD timeout = 3000;
    return ::setsockopt(native_socket(client_fd), SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&timeout), sizeof(timeout)) == 0;
#else
    const timeval timeout{3, 0};
    return ::setsockopt(native_socket(client_fd), SOL_SOCKET, SO_RCVTIMEO,
                       &timeout, sizeof(timeout)) == 0;
#endif
  };
  if (persistence) persistence = enable_idle_timeout();
  std::string wire;
  const std::size_t max_requests = time_probes ? 32 : 512;
  for (std::size_t count = 0; count < max_requests && !stopping_; ++count) {
    ServerResponse response;
    bool keep_alive = false;
    bool request_parsed = false;
    try {
      auto request = parse_request(client_fd, final_snapshot ? 0 : max_body_bytes_, wire, persistence || time_probes);
      request_parsed = true;
      request.peer_address = socket_peer_address(client_fd);
      if (time_probes) {
        const bool time_request = request.method == "GET" && request.path == "/time" &&
            request.body.empty() && !request.headers.contains("upgrade");
        // A time-only connection cannot later dispatch input or upgrade to a
        // websocket. First-request websocket sockets retain their old timeout.
        if (count && !time_request) throw std::invalid_argument("persistent connection is reserved for time probes");
        if (!count && time_request) persistence = enable_idle_timeout();
      }
      if (websocket_handler_ && websocket_handler_(client_fd, request)) return;
      const auto connection = request.headers.find("connection");
      const auto connection_value = connection == request.headers.end() ? std::string{} : lower(connection->second);
      if (final_snapshot && (request.method != "GET" || request.path != "/api/desktop/native-state" ||
          request.http_version != "HTTP/1.1" || request.headers.contains("upgrade") ||
          (!connection_value.empty() && connection_value != "keep-alive" && connection_value != "close") ||
          !wire.empty() || http_input_pending(client_fd))) return;
      bool close_requested = false;
      std::istringstream tokens(connection_value);
      for (std::string token; std::getline(tokens, token, ',');)
        if (trim(std::move(token)) == "close") close_requested = true;
      response = handler_(request);
      keep_alive = persistence && !final_snapshot && request.http_version == "HTTP/1.1" && !close_requested &&
          count + 1 < max_requests && wire.empty() && !http_input_pending(client_fd);
    } catch (const HttpPeerDisconnected& error) {
      if (persistence) return;
      response = ServerResponse::json(400, {{"error", error.what()}});
      keep_alive = false;
    } catch (const std::length_error& error) {
      response = ServerResponse::json(413, {{"error", error.what()}});
      keep_alive = false;
    } catch (const std::invalid_argument& error) {
      response = ServerResponse::json(400, {{"error", error.what()}});
      keep_alive = false;
    } catch (const std::exception& error) {
      if (persistence && !request_parsed && wire.empty()) return;
      response = ServerResponse::json(500, {{"error", error.what()}});
      keep_alive = false;
    }
    if (final_snapshot && !request_parsed) return;
    try { send_http_response(client_fd, response, keep_alive); }
    catch (const std::exception&) { return; }
    if (!keep_alive) return;
    // A fast reader can reuse the connection before send() returns. Pending
    // bytes have no trusted input time. Only a final, bodyless desktop state
    // read may proceed, with the same strict framing and no further reuse.
    if (http_input_pending(client_fd)) {
      if (!native_desktop) return;
      final_snapshot = true;
    }
  }
}

void SimpleHttpServer::serve_forever() {
  open_listener();
  while (!stopping_) {
    const auto accepted = ::accept(native_socket(listener_fd_), nullptr, nullptr);
#if defined(_WIN32)
    if (accepted == INVALID_SOCKET) {
#else
    if (accepted < 0) {
#endif
      const int error = last_socket_error();
      if (socket_error_interrupted(error)) continue;
      if (stopping_ || socket_error_closed(error)) break;
      continue;
    }
    const auto client = static_cast<SocketHandle>(accepted);
    {
      std::lock_guard lock(clients_mutex_);
      client_sockets_.insert(client);
    }
    try {
      std::thread([this, client] {
        serve_client(client);
        shutdown_socket(client);
        close_socket(client);
        {
          std::lock_guard lock(clients_mutex_);
          client_sockets_.erase(client);
        }
        clients_stopped_.notify_all();
      }).detach();
    } catch (...) {
      {
        std::lock_guard lock(clients_mutex_);
        client_sockets_.erase(client);
      }
      shutdown_socket(client);
      close_socket(client);
      throw;
    }
  }
}

void SimpleHttpServer::start() {
  if (thread_.joinable()) throw std::runtime_error("HTTP server is already running");
  stopping_ = false;
  open_listener();
  thread_ = std::thread([this] { serve_forever(); });
}

void SimpleHttpServer::stop() {
  stopping_ = true;
  if (listener_fd_ != kInvalidSocket) {
    shutdown_socket(listener_fd_);
    close_socket(listener_fd_);
    listener_fd_ = kInvalidSocket;
  }
  if (thread_.joinable() && thread_.get_id() != std::this_thread::get_id()) thread_.join();
  {
    std::lock_guard lock(clients_mutex_);
    for (const auto client : client_sockets_) shutdown_socket(client);
  }
  std::unique_lock lock(clients_mutex_);
  clients_stopped_.wait(lock, [this] { return client_sockets_.empty(); });
}

std::string random_token(std::size_t bytes) {
  if (bytes == 0 || bytes > 1024) throw std::invalid_argument("random token byte count is invalid");
  std::vector<unsigned char> value(bytes);
#if defined(__APPLE__)
  if (SecRandomCopyBytes(kSecRandomDefault, value.size(), value.data()) != errSecSuccess) {
    throw std::runtime_error("Security SecRandomCopyBytes failed");
  }
#else
  if (RAND_bytes(value.data(), static_cast<int>(value.size())) != 1) {
    throw std::runtime_error("OpenSSL RAND_bytes failed");
  }
#endif
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (const auto byte : value) output << std::setw(2) << static_cast<int>(byte);
  return output.str();
}

std::string diagnostic_fingerprint(std::string_view value, std::string_view key) {
  if (key.empty() || key.size() > 4096) throw std::invalid_argument("diagnostic fingerprint key is invalid");
  std::array<unsigned char, 32> digest{};
#if defined(__APPLE__)
  CCHmac(kCCHmacAlgSHA256, key.data(), key.size(), value.data(), value.size(), digest.data());
#else
  unsigned int length = 0;
  if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
          reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data(), &length) || length != digest.size())
    throw std::runtime_error("diagnostic fingerprint failed");
#endif
  std::ostringstream output;
  output << std::hex << std::setfill('0');
  for (std::size_t index = 0; index < 16; ++index) output << std::setw(2) << static_cast<int>(digest[index]);
  return output.str();
}

std::string detail::control_transport_mac(std::string_view value, std::string_view key) {
  if (key.size() < 32 || key.size() > 4096) throw std::invalid_argument("control transport signing key unavailable");
  std::array<unsigned char, 32> digest{};
#if defined(__APPLE__)
  CCHmac(kCCHmacAlgSHA256, key.data(), key.size(), value.data(), value.size(), digest.data());
#else
  unsigned int length = 0;
  if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
          reinterpret_cast<const unsigned char*>(value.data()), value.size(), digest.data(), &length) || length != digest.size())
    throw std::runtime_error("control transport signing failed");
#endif
  std::ostringstream output; output << std::hex << std::setfill('0');
  for (auto byte : digest) output << std::setw(2) << static_cast<int>(byte);
  return output.str();
}


}  // namespace mine_teleop

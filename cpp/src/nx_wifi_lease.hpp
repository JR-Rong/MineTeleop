#pragma once

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace mine_teleop::detail {

// The optional local helper owns the radio setting. This object owns only the
// session's socket. Never wait for the helper or pass a driver-supplied command.
class NxWifiLease {
 public:
  explicit NxWifiLease(std::string_view vehicle, std::string_view directory = "/run/mine-teleop-nx-wifi") noexcept {
    constexpr std::string_view allowed = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    if (vehicle.empty() || vehicle.size() > 64 || vehicle.find_first_not_of(allowed) != vehicle.npos ||
        directory.empty() || directory.size() + vehicle.size() + 7 > sizeof(address_.sun_path)) return;
    address_.sun_family = AF_UNIX;
    std::snprintf(address_.sun_path, sizeof(address_.sun_path), "%.*s/%.*s.sock",
        static_cast<int>(directory.size()), directory.data(), static_cast<int>(vehicle.size()), vehicle.data());
  }
  NxWifiLease(const NxWifiLease&) = delete;
  NxWifiLease& operator=(const NxWifiLease&) = delete;
  ~NxWifiLease() { release(); }

  void update(bool authorized, std::int64_t now_ms) noexcept {
    if (!authorized) {
      release();
      next_ = 0;
      return;
    }
    if (!address_.sun_family || now_ms < next_) return;
    next_ = now_ms + 10000;
    // A quick reconnect can race the previous helper's restoration lock.
    // Drain its one-time reply or detect a rejected connection before renewal.
    if (fd_ >= 0) {
      char reply[6];
      const auto n = ::recv(fd_, reply, sizeof(reply), MSG_DONTWAIT);
      if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) release();
    }
    if (fd_ < 0) {
      if (::access(address_.sun_path, F_OK) != 0) return;
      next_ = now_ms + 1000;
      fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (fd_ < 0) return;
      if (::connect(fd_, reinterpret_cast<const sockaddr*>(&address_), sizeof(address_)) != 0) {
        release();
        return;
      }
    }
    if (::send(fd_, "hold\n", 5, MSG_NOSIGNAL) != 5) {
      release();
      next_ = now_ms + 1000;
    }
  }

 private:
  void release() noexcept {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }

  sockaddr_un address_{};
  int fd_{-1};
  std::int64_t next_{};
};

}  // namespace mine_teleop::detail

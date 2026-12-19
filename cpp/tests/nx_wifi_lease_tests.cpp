#include "../src/nx_wifi_lease.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
using mine_teleop::detail::NxWifiLease;
void expect(bool ok, const char* message) { if (!ok) throw std::runtime_error(message); }

void expect_hold(int peer) {
  char data[16];
  expect(::recv(peer, data, sizeof(data), MSG_DONTWAIT) == 5 && std::string_view(data, 5) == "hold\n",
      "expected exactly one hold line");
}

void exercise(const char* directory, const std::string& path) {
  const int listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  expect(listener >= 0, "socket failed");
  int peer;
  char byte;
  {
    NxWifiLease lease("nx", directory);
    lease.update(true, 1000);  // No daemon yet. A later update must still work.
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    expect(path.size() < sizeof(address.sun_path), "test socket path too long");
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    expect(::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
        ::listen(listener, 0) == 0, "could not listen on test socket");
    lease.update(false, 11000);
    // Both invalid names would reach the live socket without validation.
    NxWifiLease("./nx", directory).update(true, 11000);
    NxWifiLease(std::string_view("nx\0x", 4), directory).update(true, 11000);
    expect(::accept(listener, nullptr, nullptr) == -1 && errno == EAGAIN, "invalid or unauthorized client connected");

    lease.update(true, 12000);
    // On Linux, backlog zero leaves a single pending connection. Another
    // lease must return immediately even when that queue is full.
    NxWifiLease("nx", directory).update(true, 12000);
    peer = ::accept(listener, nullptr, nullptr);
    expect_hold(peer);
    ::close(peer);  // The previous helper still held the lock. Retry within one second.
    lease.update(true, 13000);
    peer = ::accept(listener, nullptr, nullptr);
    expect_hold(peer);
    expect(::send(peer, "ready\n", 6, MSG_NOSIGNAL) == 6, "helper reply failed");
    lease.update(true, 14000);
    expect_hold(peer);
    lease.update(true, 23999);
    expect(::recv(peer, &byte, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN, "early renewal or premature EOF");
    lease.update(true, 24000);
    expect_hold(peer);
    lease.update(false, 24001);
    expect(::recv(peer, &byte, 1, MSG_DONTWAIT) == 0, "revocation did not close the lease immediately");
    ::close(peer);

    lease.update(true, 24002);
    peer = ::accept(listener, nullptr, nullptr);
    expect_hold(peer);
    ::close(peer);  // Broken pipe must not kill the vehicle process.
    lease.update(true, 25002);
    peer = ::accept(listener, nullptr, nullptr);
    expect_hold(peer);
  }
  expect(::recv(peer, &byte, 1, MSG_DONTWAIT) == 0, "destruction did not close the lease immediately");
  ::close(peer);
  ::close(listener);
}
}  // namespace

int main() {
  char directory[] = "/tmp/nx-wifi-lease-XXXXXX";
  if (!::mkdtemp(directory)) return 1;
  const std::string path = std::string(directory) + "/nx.sock";
  int status = 0;
  try { exercise(directory, path); }
  catch (const std::exception& error) { std::cerr << error.what() << '\n'; status = 1; }
  ::unlink(path.c_str());
  ::rmdir(directory);
  return status;
}

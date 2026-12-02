#pragma once

#include "mine_teleop/platform.hpp"
#include "mine_teleop/server.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace mine_teleop::desktop {

enum class DesktopVideoBackend {
  Auto,
  NativeSublayer,
  WebRtcElement,
};

[[nodiscard]] std::string_view to_string(DesktopVideoBackend backend) noexcept;
[[nodiscard]] DesktopVideoBackend parse_desktop_video_backend(std::string_view value);

struct DesktopClientOptions {
  std::string config_path;
  std::string vehicle_id{"vehicle-001"};
  std::string driver_password;
  std::string signaling_url;
  std::string ice_transport_policy;
  std::string control_transport_mode;
  std::string browser_event_log_path;
  std::string visual_assets_root;
  std::uint16_t port{0};
  int window_width{1600};
  int window_height{1000};
  DesktopVideoBackend video_backend{DesktopVideoBackend::Auto};
  bool native_receiver_compiled{false};
  bool smoke_test{false};
  int smoke_timeout_ms{6000};
  bool show_help{false};
  bool show_version{false};
};

[[nodiscard]] std::filesystem::path default_desktop_config_path(const char* executable);
[[nodiscard]] DesktopClientOptions parse_desktop_arguments(
    int argc,
    const char* const* argv,
    const char* executable);
[[nodiscard]] std::string desktop_help_text();

struct DesktopVideoViewport {
  std::string camera_id;
  double x{0.0};
  double y{0.0};
  double width{0.0};
  double height{0.0};
  bool visible{false};

  [[nodiscard]] Json to_json() const;
  [[nodiscard]] static DesktopVideoViewport from_json(const Json& value);
};

class DesktopClientHost {
 public:
  using VideoLayoutCallback = std::function<void(
      const std::vector<DesktopVideoViewport>& viewports,
      bool native_sublayer_active)>;

  explicit DesktopClientHost(
      DesktopClientOptions options,
      VideoLayoutCallback layout_callback = {});
  ~DesktopClientHost();

  DesktopClientHost(const DesktopClientHost&) = delete;
  DesktopClientHost& operator=(const DesktopClientHost&) = delete;

  void start();
  void stop() noexcept;

  [[nodiscard]] bool running() const noexcept { return running_; }
  [[nodiscard]] std::uint16_t port() const noexcept { return bound_port_; }
  [[nodiscard]] std::string origin() const;
  [[nodiscard]] std::string url() const;
  [[nodiscard]] DesktopVideoBackend effective_video_backend() const noexcept {
    return effective_video_backend_;
  }
  [[nodiscard]] bool scene_3d_available() const noexcept { return scene_3d_available_; }
  [[nodiscard]] Json capabilities_json() const;
  [[nodiscard]] Json video_layout_json() const;
  [[nodiscard]] const DesktopClientOptions& options() const noexcept { return options_; }

  void set_video_layout_callback(VideoLayoutCallback callback);
  void update_video_layout(std::vector<DesktopVideoViewport> viewports);

 private:
  [[nodiscard]] ServerResponse handle_http(const HttpRequest& request);

  DesktopClientOptions options_;
  DesktopVideoBackend effective_video_backend_{DesktopVideoBackend::WebRtcElement};
  bool scene_3d_available_{false};
  ScopedWifiStreaming wifi_streaming_;
  std::shared_ptr<DriverConsoleRuntime> runtime_;
  std::shared_ptr<DriverConsoleHttpApp> http_app_;
  std::unique_ptr<SimpleHttpServer> server_;
  std::uint16_t bound_port_{0};
  bool running_{false};

  mutable std::mutex layout_mutex_;
  std::vector<DesktopVideoViewport> viewports_;
  std::uint64_t layout_revision_{0};
  VideoLayoutCallback layout_callback_;
};

}  // namespace mine_teleop::desktop

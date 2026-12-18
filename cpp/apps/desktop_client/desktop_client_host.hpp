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
  std::string executable_path;
  std::string config_path;
  std::string vehicle_id{"vehicle-001"};
  std::string driver_password;
  std::string signaling_url;
  std::string ice_transport_policy;
  std::string control_transport_mode;
  std::string browser_event_log_path;
  std::string visual_assets_root;
  std::string decoder{"auto"};
  std::uint16_t port{0};
  int window_width{1600};
  int window_height{1000};
  DesktopVideoBackend video_backend{DesktopVideoBackend::Auto};
#if defined(MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER)
  bool native_receiver_compiled{true};
#else
  bool native_receiver_compiled{false};
#endif
  bool headless_video{false};
  bool background_window{false};
  bool enable_test_automation{false};
  bool load_user_settings{false};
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
  using AutomationEvalHandler =
      std::function<Json(const std::string& script, bool await_promise)>;

  explicit DesktopClientHost(
      DesktopClientOptions options,
      VideoLayoutCallback layout_callback = {});
  ~DesktopClientHost();

  DesktopClientHost(const DesktopClientHost&) = delete;
  DesktopClientHost& operator=(const DesktopClientHost&) = delete;

  void start();
  void stop() noexcept;
  void request_native_session_stop() noexcept;
  [[nodiscard]] bool native_session_active() const noexcept;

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
  [[nodiscard]] Json native_state_json(
      std::uint64_t since_seq = 0,
      std::uint64_t since_state_seq = 0,
      int wait_ms = 0) const;
  [[nodiscard]] const DesktopClientOptions& options() const noexcept { return options_; }

  void set_video_layout_callback(VideoLayoutCallback callback);
  void update_video_layout(
      std::vector<DesktopVideoViewport> viewports,
      double viewport_css_width = 0.0,
      double viewport_css_height = 0.0);
  [[nodiscard]] std::pair<double, double> viewport_css_size() const noexcept;
  void set_native_video_handles(std::vector<std::uintptr_t> handles);
  [[nodiscard]] std::vector<std::uintptr_t> native_video_handles() const;
  void set_automation_eval_handler(AutomationEvalHandler handler);

 private:
  struct NativeSessionManager;

  [[nodiscard]] ServerResponse handle_http(const HttpRequest& request);

  DesktopClientOptions options_;
  DriverConfig base_config_;
  DesktopVideoBackend effective_video_backend_{DesktopVideoBackend::WebRtcElement};
  bool scene_3d_available_{false};
  ScopedWifiStreaming wifi_streaming_;
  mutable std::mutex runtime_swap_mutex_;
  std::shared_ptr<DriverConsoleRuntime> runtime_;
  std::shared_ptr<DriverConsoleHttpApp> http_app_;
  std::unique_ptr<NativeSessionManager> native_manager_;
  std::unique_ptr<SimpleHttpServer> server_;
  std::uint16_t bound_port_{0};
  bool running_{false};

  mutable std::mutex layout_mutex_;
  std::vector<DesktopVideoViewport> viewports_;
  double viewport_css_width_{0.0};
  double viewport_css_height_{0.0};
  std::vector<std::uintptr_t> native_video_handles_;
  std::uint64_t layout_revision_{0};
  VideoLayoutCallback layout_callback_;

  mutable std::mutex automation_mutex_;
  AutomationEvalHandler automation_eval_handler_;
};

}  // namespace mine_teleop::desktop

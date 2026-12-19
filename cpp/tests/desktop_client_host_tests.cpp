#include "../apps/desktop_client/desktop_client_host.hpp"
#include "mine_teleop/http.hpp"

#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using mine_teleop::HttpClient;
using mine_teleop::Json;
using mine_teleop::desktop::DesktopClientHost;
using mine_teleop::desktop::DesktopClientOptions;
using mine_teleop::desktop::DesktopVideoBackend;
using mine_teleop::desktop::DesktopVideoViewport;
using mine_teleop::desktop::parse_desktop_arguments;

void expect(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

void test_argument_parsing() {
  const char* argv[] = {
      "mine-teleop-desktop",
      "--config",
      "configs/driver-console.dev.yaml",
      "--port=0",
      "--vehicle-id",
      "vehicle-007",
      "--video-backend=native",
      "--decoder=vtdec_hw",
      "--headless-video",
      "--background-window",
      "--enable-test-automation",
      "--width=1440",
      "--height=900",
      "--smoke-test",
  };
  const auto opts = parse_desktop_arguments(
      static_cast<int>(std::size(argv)), argv, argv[0]);
  expect(opts.vehicle_id == "vehicle-007", "vehicle-id parse failed");
  expect(opts.port == 0, "port parse failed");
  expect(opts.video_backend == DesktopVideoBackend::NativeSublayer, "video-backend parse failed");
  expect(opts.decoder == "vtdec_hw", "decoder parse failed");
  expect(opts.headless_video, "headless-video flag parse failed");
  expect(opts.background_window, "background-window flag parse failed");
  expect(opts.enable_test_automation, "enable-test-automation flag parse failed");
  expect(opts.window_width == 1440 && opts.window_height == 900, "window size parse failed");
  expect(opts.smoke_test, "smoke-test flag parse failed");

  const char* finder_argv[] = {
      "/Applications/MineTeleop.app/Contents/MacOS/MineTeleop",
      "-psn_0_123456",
      "-NSDocumentRevisionsDebugMode",
      "YES",
  };
  const auto finder_opts = parse_desktop_arguments(
      static_cast<int>(std::size(finder_argv)), finder_argv, finder_argv[0]);
  expect(finder_opts.load_user_settings, "Finder bundle launch should enable user settings");

  bool rejected_unknown = false;
  try {
    const char* bad[] = {"mine-teleop-desktop", "--unknown-flag"};
    static_cast<void>(parse_desktop_arguments(2, bad, bad[0]));
  } catch (const std::invalid_argument&) {
    rejected_unknown = true;
  }
  expect(rejected_unknown, "unknown desktop argument was not rejected");
}

void test_host_console_3d_assets_and_native_bridge_sync() {
  DesktopClientOptions opts;
  opts.config_path = "configs/driver-console.dev.yaml";
  opts.port = 0;
  opts.video_backend = DesktopVideoBackend::NativeSublayer;
  opts.browser_event_log_path.clear();

  std::vector<DesktopVideoViewport> observed_viewports;
  bool observed_native_active = false;
  int callback_invocations = 0;

  DesktopClientHost host(
      opts,
      [&](const std::vector<DesktopVideoViewport>& viewports, bool native_active) {
        observed_viewports = viewports;
        observed_native_active = native_active;
        ++callback_invocations;
      });
  host.set_native_video_handles({0x1001U, 0x1002U});
  host.start();
  expect(host.running() && host.port() > 0, "desktop host did not bind loopback port");
  expect(host.scene_3d_available(), "3D haul-truck assets were not discovered");

  HttpClient http(std::chrono::milliseconds(2000));
  const auto root = http.get(host.url());
  expect(root.status == 200, "root console page did not return HTTP 200");
  const auto prebridge_pos = root.body.find("/api/desktop/prebridge.js");
  const auto actor_pos = root.body.find("MineTeleopControlWorker.create");
  expect(
      root.body.find("/api/desktop/bridge.js") != std::string::npos &&
          prebridge_pos != std::string::npos &&
          actor_pos != std::string::npos &&
          prebridge_pos < actor_pos &&
          root.body.find("__MINE_TELEOP_DESKTOP_CAPS__") != std::string::npos,
      "desktop prebridge/bridge script or boot capabilities were not injected in order");
  const auto prebridge_js = http.get(host.origin() + "/api/desktop/prebridge.js");
  expect(
      prebridge_js.status == 200 &&
          prebridge_js.body.find("createTickScheduler") != std::string::npos &&
          prebridge_js.body.find("__mineTeleopNativeTransportState") != std::string::npos,
      "prebridge.js did not expose native courier/scheduler overrides");

  const auto bridge_js = http.get(host.origin() + "/api/desktop/bridge.js");
  expect(bridge_js.status == 200, "bridge.js endpoint did not return HTTP 200");
  expect(
      bridge_js.body.find("window.RTCPeerConnection") != std::string::npos &&
          bridge_js.body.find("/api/desktop/native-state") != std::string::npos,
      "bridge.js is missing native WebRTC replacement hooks");

  const auto ep0 = http.get_json(host.origin() + "/api/desktop/endpoint");
  expect(ep0.value("signaling_url", "") == "ws://127.0.0.1:8765/signaling", "initial endpoint mismatch");
  const auto ep_bad = http.post_json(
      host.origin() + "/api/desktop/endpoint",
      Json{{"signaling_url", "ws://192.168.1.231:8765/signaling"}});
  expect(ep_bad.status == 400, "insecure public ws:// endpoint should be rejected");
  const auto ep_ok = http.post_json_response(
      host.origin() + "/api/desktop/endpoint",
      Json{{"signaling_url", "ws://127.0.0.1:18765/signaling"}});
  expect(ep_ok.value("ok", false) && ep_ok.value("signaling_url", "") == "ws://127.0.0.1:18765/signaling",
      "loopback signaling endpoint update failed");

  const auto caps = http.get_json(host.origin() + "/api/desktop/capabilities");
  expect(caps.value("desktop_native_shell", false), "desktop_native_shell capability missing");
  const auto& wlan = caps.at("wifi_streaming_mode");
  expect(wlan.at("api_available").is_boolean() && wlan.at("error_code").is_number_unsigned() &&
             wlan.at("connected_interfaces").is_number_unsigned() &&
             wlan.at("enabled_interfaces").is_number_unsigned() &&
             wlan.at("background_scan_disabled_interfaces").is_number_unsigned() &&
             wlan.at("enabled_interfaces") <= wlan.at("connected_interfaces") &&
             wlan.at("background_scan_disabled_interfaces") <= wlan.at("connected_interfaces"),
      "desktop WLAN status did not match the connected adapter counts");
  expect(caps.value("video_backend", "") == "native", "effective video_backend mismatch");
  expect(caps.value("scene_3d_available", false), "scene_3d_available capability false");

  const auto native_state = http.get_json(host.origin() + "/api/desktop/native-state?since_seq=0");
  expect(!native_state.value("active", true), "idle native-state should report active=false");

  if (caps.value("native_receiver_compiled", false)) {
    // In native receiver mode, loopback HTTP /api/control-transport/bridge and /api/emergency-stop/bridge
    // must be fenced so the WebView JS courier never clobbers the in-process C++ NativeControlCourier.
    const auto fenced_bridge = http.post_json_response(
        host.origin() + "/api/control-transport/bridge",
        Json{{"dc_ready", false}});
    expect(
        fenced_bridge.value("protocol", "") == "native-control-transport-v1" &&
            fenced_bridge.at("frame").is_null() &&
            fenced_bridge.value("valid_for_ms", -1) == 0,
        "native-mode HTTP /api/control-transport/bridge was not fenced cleanly");
    const auto fenced_estop = http.post_json_response(
        host.origin() + "/api/emergency-stop/bridge",
        Json{{"dc_ready", false}});
    expect(
        fenced_estop.value("protocol", "") == "native-emergency-stop-v1" &&
            fenced_estop.at("frame").is_null(),
        "native-mode HTTP /api/emergency-stop/bridge was not fenced cleanly");
  } else {
    // Fallback WebRtcElement build without GStreamer must forward bridge requests to DriverConsoleRuntime.
    const auto passthrough = http.post_json(
        host.origin() + "/api/control-transport/bridge",
        Json{{"dc_ready", false}});
    expect(
        passthrough.status == 400 || passthrough.status == 409,
        "non-native fallback build unexpectedly fenced /api/control-transport/bridge");
  }

  // Automation eval endpoint must be strictly forbidden unless --enable-test-automation is passed.
  const auto eval_denied = http.post_json(
      host.origin() + "/api/desktop/automation/eval",
      Json{{"script", "1+1"}});
  expect(eval_denied.status == 403, "automation eval must return 403 when disabled");

  const auto scene_js = http.get(host.origin() + "/assets/scene.js");
  expect(scene_js.status == 200 && scene_js.body.size() > 1000, "scene.js asset missing");

  const auto truck_glb = http.get(host.origin() + "/assets/models/haul-truck/haul-truck.glb");
  expect(
      truck_glb.status == 200 && truck_glb.body.size() > 1000,
      "haul-truck.glb 3D model asset missing");

  const auto layout_res = http.post_json_response(
      host.origin() + "/api/desktop/video-layout",
      Json{{"viewports", Json::array({
          {{"camera_id", "front"}, {"x", 12.5}, {"y", 80.0}, {"width", 640.0}, {"height", 360.0}, {"visible", true}},
          {{"camera_id", "rear"}, {"x", 660.0}, {"y", 80.0}, {"width", 640.0}, {"height", 360.0}, {"visible", true}}
      })}});
  expect(layout_res.value("revision", std::uint64_t{0}) == 1, "layout revision did not increment");
  expect(layout_res.value("native_sublayer_active", false), "native_sublayer_active should be true");
  expect(layout_res.value("registered_native_handles", 0) == 2, "registered_native_handles mismatch");
  expect(callback_invocations == 1 && observed_native_active, "layout callback was not invoked");
  expect(observed_viewports.size() == 2 && observed_viewports[0].camera_id == "front", "viewport payload mismatch");

  const auto bad_res = http.post_json(
      host.origin() + "/api/desktop/video-layout",
      Json{{"viewports", Json::array({
          {{"camera_id", "bad"}, {"x", 0}, {"y", 0}, {"width", -5}, {"height", 100}, {"visible", true}}
      })}});
  expect(bad_res.status == 400, "negative viewport width was not rejected with HTTP 400");
  const auto current = http.get_json(host.origin() + "/api/desktop/video-layout");
  expect(
      current.value("revision", std::uint64_t{0}) == 1 &&
          current.at("viewports").size() == 2,
      "rejected viewport update mutated active layout state");

  host.stop();
  expect(!host.running(), "desktop host remained marked running after stop()");
}

}  // namespace

int main() {
  try {
    test_argument_parsing();
    test_host_console_3d_assets_and_native_bridge_sync();
    std::cout << "[PASS] desktop_client_host_tests\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "[FAIL] desktop_client_host_tests: " << error.what() << '\n';
    return 1;
  }
}

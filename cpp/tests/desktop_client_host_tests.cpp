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
      "--width=1440",
      "--height=900",
      "--smoke-test",
  };
  const auto opts = parse_desktop_arguments(
      static_cast<int>(std::size(argv)), argv, argv[0]);
  expect(opts.vehicle_id == "vehicle-007", "vehicle-id parse failed");
  expect(opts.port == 0, "port parse failed");
  expect(opts.video_backend == DesktopVideoBackend::NativeSublayer, "video-backend parse failed");
  expect(opts.window_width == 1440 && opts.window_height == 900, "window size parse failed");
  expect(opts.smoke_test, "smoke-test flag parse failed");

  bool rejected_unknown = false;
  try {
    const char* bad[] = {"mine-teleop-desktop", "--unknown-flag"};
    static_cast<void>(parse_desktop_arguments(2, bad, bad[0]));
  } catch (const std::invalid_argument&) {
    rejected_unknown = true;
  }
  expect(rejected_unknown, "unknown desktop argument was not rejected");
}

void test_host_console_3d_assets_and_video_layout_sync() {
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
  host.start();
  expect(host.running() && host.port() > 0, "desktop host did not bind ephemeral loopback port");
  expect(host.scene_3d_available(), "3D haul-truck scene assets were not detected");

  HttpClient http(std::chrono::milliseconds(3000));
  const auto root = http.get(host.url());
  expect(root.status == 200, "desktop root page returned non-200");
  expect(
      root.body.find("Mine Teleop 控制台") != std::string::npos &&
          root.body.find("function createControlLogic()") != std::string::npos &&
          root.body.find("/api/desktop/bridge.js") != std::string::npos,
      "desktop root page is missing console UI or injected desktop bridge");

  const auto bridge_js = http.get(host.origin() + "/api/desktop/bridge.js");
  expect(
      bridge_js.status == 200 &&
          bridge_js.body.find("/api/desktop/video-layout") != std::string::npos,
      "desktop bridge JS was not served");

  const auto caps = http.get_json(host.origin() + "/api/desktop/capabilities");
  expect(
      caps.value("desktop_native_shell", false) &&
          caps.value("scene_3d_available", false) &&
          caps.value("video_backend", "") == "native" &&
          caps.value("loopback_origin", "") == host.origin(),
      "desktop capabilities JSON mismatch");

  // Verify 3D haul-truck view assets are served intact over the loopback desktop host.
  const auto scene_js = http.get(host.origin() + "/assets/scene.js");
  const auto model_json = http.get(host.origin() + "/assets/models/haul-truck/model.json");
  const auto glb = http.get(host.origin() + "/assets/models/haul-truck/haul-truck.glb");
  expect(scene_js.status == 200 && scene_js.body.size() > 1000, "scene.js asset missing");
  expect(model_json.status == 200 && model_json.body.find("haul-truck.glb") != std::string::npos,
      "haul-truck model.json manifest missing");
  expect(glb.status == 200 && glb.body.size() > 1000 && glb.body.substr(0, 4) == "glTF",
      "haul-truck.glb binary glTF header check failed");

  // Synchronize camera viewports and verify native sublayer callback receives exact geometry.
  const auto updated = http.post_json_response(
      host.origin() + "/api/desktop/video-layout",
      Json{{"viewports", Json::array({
          {{"camera_id", "front_left"}, {"x", 16.5}, {"y", 72.0}, {"width", 640.0}, {"height", 360.0}, {"visible", true}},
          {{"camera_id", "rear_main"}, {"x", 664.5}, {"y", 72.0}, {"width", 640.0}, {"height", 360.0}, {"visible", false}},
      })}});
  expect(
      updated.value("revision", std::uint64_t{0}) == 1 &&
          updated.value("native_sublayer_active", false) &&
          callback_invocations == 1 &&
          observed_native_active &&
          observed_viewports.size() == 2 &&
          observed_viewports[0].camera_id == "front_left" &&
          observed_viewports[0].width == 640.0 &&
          observed_viewports[0].visible &&
          observed_viewports[1].camera_id == "rear_main" &&
          !observed_viewports[1].visible,
      "desktop video layout synchronization mismatch");

  // Invalid viewport geometry must fail with HTTP 400 without corrupting stored layout.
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
    test_host_console_3d_assets_and_video_layout_sync();
    std::cout << "[PASS] desktop_client_host_tests\n";
    return 0;
  } catch (const std::exception& error) {
    std::cerr << "[FAIL] desktop_client_host_tests: " << error.what() << '\n';
    return 1;
  }
}

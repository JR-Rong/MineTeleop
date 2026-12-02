#include "desktop_client_host.hpp"

#include <cmath>
#include <cstdlib>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mine_teleop::desktop {
namespace {

constexpr std::size_t kMaxDesktopVideoViewports = 16;
constexpr double kMaxViewportCoordinate = 20000.0;

constexpr std::string_view kDesktopBridgeJavaScript = R"JS(
(() => {
  if (window.__mineTeleopDesktopBridgeInstalled) return;
  window.__mineTeleopDesktopBridgeInstalled = true;
  const root = document.documentElement;
  root.dataset.desktopShell = 'native';

  let lastSignature = '';
  let scheduled = false;

  function collectViewports() {
    const tiles = document.querySelectorAll('#cameras .camera, .visual-stage .camera');
    const viewports = [];
    let index = 0;
    for (const tile of tiles) {
      if (viewports.length >= 16) break;
      const rect = tile.getBoundingClientRect();
      const style = window.getComputedStyle(tile);
      const visible = style.display !== 'none' && style.visibility !== 'hidden' &&
          rect.width > 1 && rect.height > 1;
      const id = tile.dataset.cameraId || tile.id || ('camera-' + index);
      viewports.push({
        camera_id: String(id).slice(0, 64),
        x: Math.round(rect.left * 100) / 100,
        y: Math.round(rect.top * 100) / 100,
        width: Math.max(0, Math.round(rect.width * 100) / 100),
        height: Math.max(0, Math.round(rect.height * 100) / 100),
        visible
      });
      index += 1;
    }
    return viewports;
  }

  function publishLayout() {
    scheduled = false;
    const viewports = collectViewports();
    const payload = JSON.stringify({ viewports });
    if (payload === lastSignature) return;
    lastSignature = payload;

    if (window.webkit && window.webkit.messageHandlers &&
        window.webkit.messageHandlers.mineTeleopDesktop) {
      try {
        window.webkit.messageHandlers.mineTeleopDesktop.postMessage({
          type: 'video_layout',
          viewports
        });
      } catch (_) {}
    } else if (window.chrome && window.chrome.webview &&
               typeof window.chrome.webview.postMessage === 'function') {
      try {
        window.chrome.webview.postMessage({
          type: 'video_layout',
          viewports
        });
      } catch (_) {}
    }

    fetch('/api/desktop/video-layout', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: payload
    }).catch(() => {});
  }

  function schedulePublish() {
    if (scheduled) return;
    scheduled = true;
    window.requestAnimationFrame(publishLayout);
  }

  fetch('/api/desktop/capabilities')
    .then(r => (r.ok ? r.json() : null))
    .then(caps => {
      if (caps && caps.video_backend) {
        root.dataset.desktopVideoBackend = String(caps.video_backend);
      }
      schedulePublish();
    })
    .catch(() => schedulePublish());

  window.addEventListener('resize', schedulePublish, { passive: true });
  window.addEventListener('scroll', schedulePublish, { passive: true, capture: true });
  if (typeof ResizeObserver === 'function') {
    const ro = new ResizeObserver(schedulePublish);
    if (document.body) ro.observe(document.body);
    const cameras = document.getElementById('cameras');
    if (cameras) ro.observe(cameras);
  }
  if (typeof MutationObserver === 'function' && document.body) {
    const mo = new MutationObserver(schedulePublish);
    mo.observe(document.body, { childList: true, subtree: true, attributes: true, attributeFilter: ['class', 'style', 'hidden'] });
  }
  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', schedulePublish, { once: true });
  } else {
    schedulePublish();
  }
  window.__mineTeleopDesktopSyncLayout = publishLayout;
})();
)JS";

std::string env_value(const char* key) {
  const char* raw = std::getenv(key);
  return raw == nullptr ? std::string{} : std::string(raw);
}

std::filesystem::path resolve_visual_assets_fallback(
    const std::filesystem::path& configured,
    const char* executable) {
  std::error_code ec;
  if (!configured.empty() && std::filesystem::is_directory(configured, ec)) {
    return configured;
  }
  if (executable != nullptr && executable[0] != '\0') {
    const auto exe_dir = std::filesystem::absolute(executable, ec).parent_path();
    for (const auto& candidate : {
             exe_dir / "../Resources/assets",
             exe_dir / "../assets",
             exe_dir / "../share/mine-teleop/assets",
             exe_dir / "cpp/web/assets",
         }) {
      if (std::filesystem::is_directory(candidate, ec)) {
        return candidate.lexically_normal();
      }
    }
  }
  if (std::filesystem::is_directory("cpp/web/assets", ec)) {
    return std::filesystem::path("cpp/web/assets").lexically_normal();
  }
  return configured;
}

bool check_scene_3d_assets(const DriverConfig& config) {
  if (!config.scene_enabled || config.visual_assets_root.empty()) return false;
  std::error_code ec;
  const auto manifest = config.visual_assets_root / config.scene_manifest;
  const auto glb = config.visual_assets_root / "models/haul-truck/haul-truck.glb";
  const auto scene_js = config.visual_assets_root / "scene.js";
  return std::filesystem::is_regular_file(manifest, ec) &&
      std::filesystem::is_regular_file(glb, ec) &&
      std::filesystem::is_regular_file(scene_js, ec);
}

}  // namespace

std::string_view to_string(DesktopVideoBackend backend) noexcept {
  switch (backend) {
    case DesktopVideoBackend::Auto:
      return "auto";
    case DesktopVideoBackend::NativeSublayer:
      return "native";
    case DesktopVideoBackend::WebRtcElement:
      return "web";
  }
  return "web";
}

DesktopVideoBackend parse_desktop_video_backend(std::string_view value) {
  if (value == "auto") return DesktopVideoBackend::Auto;
  if (value == "native") return DesktopVideoBackend::NativeSublayer;
  if (value == "web") return DesktopVideoBackend::WebRtcElement;
  throw std::invalid_argument("--video-backend must be auto, native, or web");
}

std::filesystem::path default_desktop_config_path(const char* executable) {
  const auto explicit_path = env_value("MINE_TELEOP_CONFIG");
  if (!explicit_path.empty()) return explicit_path;
  std::error_code ec;
  if (executable != nullptr && executable[0] != '\0') {
    const auto exe_dir = std::filesystem::absolute(executable, ec).parent_path();
    for (const auto& candidate : {
             exe_dir / "../Resources/config/driver-console.yaml",
             exe_dir / "../config/driver-console.yaml",
             exe_dir / "../share/mine-teleop/configs/driver-console.dev.yaml",
         }) {
      if (std::filesystem::is_regular_file(candidate, ec)) return candidate.lexically_normal();
    }
  }
  if (std::filesystem::is_regular_file("config/driver-console.yaml", ec)) {
    return "config/driver-console.yaml";
  }
  return "configs/driver-console.dev.yaml";
}

std::string desktop_help_text() {
  return R"HELP(Mine Teleop unified native desktop client (Windows + macOS)

Usage:
  mine-teleop-desktop [options]

Options:
  --config PATH                shared driver YAML (or MINE_TELEOP_CONFIG)
  --port N                     loopback HTTP port (default 0 = ephemeral loopback port)
  --vehicle-id ID              initial vehicle ID before UI selection (default vehicle-001)
  --driver-password VALUE      development override (prefer MINE_TELEOP_DRIVER_PASSWORD)
  --signaling-url URL          override cloud signaling URL
  --ice-transport-policy MODE  all or relay
  --control-transport MODE     p2p_preferred or cloud_only
  --browser-event-log PATH     write browser/UI events to PATH
  --visual-assets-root PATH    override visual assets directory (3D haul-truck scene)
  --video-backend MODE         auto | native | web (default auto)
  --width N                    initial window width (default 1600)
  --height N                   initial window height (default 1000)
  --smoke-test                 launch, verify UI + 3D assets + sublayer sync, and exit
  --smoke-timeout-ms N         smoke test timeout in ms (default 6000)
  --help                       show this help
  --version                    show version and platform
)HELP";
}

DesktopClientOptions parse_desktop_arguments(
    int argc,
    const char* const* argv,
    const char* executable) {
  static const std::unordered_set<std::string> known_options{
      "--config",
      "--port",
      "--vehicle-id",
      "--driver-password",
      "--signaling-url",
      "--ice-transport-policy",
      "--control-transport",
      "--browser-event-log",
      "--visual-assets-root",
      "--video-backend",
      "--width",
      "--height",
      "--smoke-test",
      "--smoke-timeout-ms",
      "--help",
      "--version",
  };
  static const std::unordered_set<std::string> boolean_flags{
      "--smoke-test",
      "--help",
      "--version",
  };

  std::unordered_map<std::string, std::string> values;
  std::unordered_set<std::string> flags;
  for (int i = 1; i < argc; ++i) {
    std::string token(argv[i] == nullptr ? "" : argv[i]);
    if (!token.starts_with("--")) {
      throw std::invalid_argument("unexpected argument: " + token);
    }
    const auto eq = token.find('=');
    if (eq != std::string::npos) {
      const auto key = token.substr(0, eq);
      if (!known_options.contains(key)) {
        throw std::invalid_argument("unknown option: " + key);
      }
      if (boolean_flags.contains(key)) {
        const auto v = token.substr(eq + 1);
        if (v == "1" || v == "true") flags.insert(key);
        else if (v != "0" && v != "false") {
          throw std::invalid_argument("invalid boolean flag value for " + key);
        }
      } else {
        values[key] = token.substr(eq + 1);
      }
    } else if (boolean_flags.contains(token)) {
      flags.insert(token);
    } else {
      if (!known_options.contains(token)) {
        throw std::invalid_argument("unknown option: " + token);
      }
      if (i + 1 >= argc || std::string_view(argv[i + 1]).starts_with("--")) {
        throw std::invalid_argument("missing value for option: " + token);
      }
      values[token] = argv[++i];
    }
  }

  auto parse_int = [&](const std::string& key, int fallback, int min_v, int max_v) {
    const auto it = values.find(key);
    if (it == values.end() || it->second.empty()) return fallback;
    std::size_t consumed = 0;
    const int parsed = std::stoi(it->second, &consumed);
    if (consumed != it->second.size() || parsed < min_v || parsed > max_v) {
      throw std::invalid_argument(
          key + " must be an integer in [" + std::to_string(min_v) + ", " +
          std::to_string(max_v) + "]");
    }
    return parsed;
  };

  DesktopClientOptions opts;
  opts.show_help = flags.contains("--help");
  opts.show_version = flags.contains("--version");
  opts.smoke_test = flags.contains("--smoke-test");
  opts.config_path = values.contains("--config")
      ? values.at("--config")
      : default_desktop_config_path(executable).string();
  if (values.contains("--vehicle-id")) opts.vehicle_id = values.at("--vehicle-id");
  opts.driver_password = values.contains("--driver-password")
      ? values.at("--driver-password")
      : env_value("MINE_TELEOP_DRIVER_PASSWORD");
  if (values.contains("--signaling-url")) opts.signaling_url = values.at("--signaling-url");
  if (values.contains("--ice-transport-policy")) {
    opts.ice_transport_policy = values.at("--ice-transport-policy");
  }
  if (values.contains("--control-transport")) {
    opts.control_transport_mode = values.at("--control-transport");
  }
  if (values.contains("--browser-event-log")) {
    opts.browser_event_log_path = values.at("--browser-event-log");
  }
  if (values.contains("--visual-assets-root")) {
    opts.visual_assets_root = values.at("--visual-assets-root");
  }
  if (values.contains("--video-backend")) {
    opts.video_backend = parse_desktop_video_backend(values.at("--video-backend"));
  }
  opts.port = static_cast<std::uint16_t>(parse_int("--port", 0, 0, 65535));
  opts.window_width = parse_int("--width", 1600, 640, 7680);
  opts.window_height = parse_int("--height", 1000, 480, 4320);
  opts.smoke_timeout_ms = parse_int("--smoke-timeout-ms", 6000, 500, 60000);
  return opts;
}

Json DesktopVideoViewport::to_json() const {
  return Json{
      {"camera_id", camera_id},
      {"x", x},
      {"y", y},
      {"width", width},
      {"height", height},
      {"visible", visible},
  };
}

DesktopVideoViewport DesktopVideoViewport::from_json(const Json& value) {
  if (!value.is_object()) {
    throw std::invalid_argument("viewport entry must be a JSON object");
  }
  DesktopVideoViewport vp;
  vp.camera_id = value.value("camera_id", "");
  if (vp.camera_id.empty() || vp.camera_id.size() > 64) {
    throw std::invalid_argument("viewport camera_id must be 1..64 bytes");
  }
  vp.x = value.at("x").get<double>();
  vp.y = value.at("y").get<double>();
  vp.width = value.at("width").get<double>();
  vp.height = value.at("height").get<double>();
  vp.visible = value.value("visible", false);
  for (const double coord : {vp.x, vp.y, vp.width, vp.height}) {
    if (!std::isfinite(coord) || std::abs(coord) > kMaxViewportCoordinate) {
      throw std::invalid_argument("viewport coordinate is non-finite or out of bounds");
    }
  }
  if (vp.width < 0.0 || vp.height < 0.0) {
    throw std::invalid_argument("viewport dimensions must be non-negative");
  }
  return vp;
}

DesktopClientHost::DesktopClientHost(
    DesktopClientOptions options,
    VideoLayoutCallback layout_callback)
    : options_(std::move(options)),
      layout_callback_(std::move(layout_callback)) {
  auto config = load_driver_config(options_.config_path);
  if (!options_.browser_event_log_path.empty()) {
    config.browser_event_log_path = options_.browser_event_log_path;
  }
  if (!options_.signaling_url.empty()) {
    config.signaling_url = options_.signaling_url;
  }
  if (!options_.ice_transport_policy.empty()) {
    if (!ice_transport_policy_is_valid(options_.ice_transport_policy)) {
      throw std::invalid_argument("--ice-transport-policy must be all or relay");
    }
    config.ice_transport_policy = options_.ice_transport_policy;
  }
  if (!options_.control_transport_mode.empty()) {
    if (!control_transport_mode_is_valid(options_.control_transport_mode)) {
      throw std::invalid_argument("--control-transport must be p2p_preferred or cloud_only");
    }
    config.control_transport_mode = options_.control_transport_mode;
  }
  if (!options_.visual_assets_root.empty()) {
    config.visual_assets_root = options_.visual_assets_root;
  } else {
    config.visual_assets_root =
        resolve_visual_assets_fallback(config.visual_assets_root, nullptr);
  }
  scene_3d_available_ = check_scene_3d_assets(config);

  if (options_.video_backend == DesktopVideoBackend::Auto) {
    effective_video_backend_ = options_.native_receiver_compiled
        ? DesktopVideoBackend::NativeSublayer
        : DesktopVideoBackend::WebRtcElement;
  } else {
    effective_video_backend_ = options_.video_backend;
  }

  runtime_ = std::make_shared<DriverConsoleRuntime>(
      std::move(config), options_.vehicle_id, options_.driver_password);
  http_app_ = std::make_shared<DriverConsoleHttpApp>(runtime_);
  server_ = std::make_unique<SimpleHttpServer>(
      "127.0.0.1",
      options_.port,
      [this](const HttpRequest& request) { return handle_http(request); },
      8 * 1024 * 1024,
      SimpleHttpServer::WebSocketHandler{},
      HttpConnectionPolicy::BoundedKeepAlive);
}

DesktopClientHost::~DesktopClientHost() {
  stop();
}

void DesktopClientHost::start() {
  if (running_) return;
  server_->start();
  bound_port_ = server_->port();
  running_ = true;
}

void DesktopClientHost::stop() noexcept {
  if (!running_) return;
  running_ = false;
  try {
    runtime_->prepare_shutdown();
  } catch (...) {
  }
  try {
    server_->stop();
  } catch (...) {
  }
  try {
    static_cast<void>(runtime_->disconnect("desktop_client_shutdown"));
  } catch (...) {
  }
}

std::string DesktopClientHost::origin() const {
  return "http://127.0.0.1:" + std::to_string(bound_port_);
}

std::string DesktopClientHost::url() const {
  return origin() + "/";
}

Json DesktopClientHost::capabilities_json() const {
  return Json{
      {"desktop_native_shell", true},
      {"platform", platform_name()},
      {"video_backend", std::string(to_string(effective_video_backend_))},
      {"requested_video_backend", std::string(to_string(options_.video_backend))},
      {"native_sublayer_supported", true},
      {"scene_3d_available", scene_3d_available_},
      {"scene_3d_model", "models/haul-truck/haul-truck.glb"},
      {"loopback_origin", origin()},
  };
}

Json DesktopClientHost::video_layout_json() const {
  std::lock_guard lock(layout_mutex_);
  Json items = Json::array();
  for (const auto& vp : viewports_) {
    items.push_back(vp.to_json());
  }
  return Json{
      {"revision", layout_revision_},
      {"video_backend", std::string(to_string(effective_video_backend_))},
      {"native_sublayer_active",
       effective_video_backend_ == DesktopVideoBackend::NativeSublayer},
      {"viewports", std::move(items)},
  };
}

void DesktopClientHost::set_video_layout_callback(VideoLayoutCallback callback) {
  std::lock_guard lock(layout_mutex_);
  layout_callback_ = std::move(callback);
}

void DesktopClientHost::update_video_layout(std::vector<DesktopVideoViewport> viewports) {
  if (viewports.size() > kMaxDesktopVideoViewports) {
    throw std::invalid_argument("too many video viewports");
  }
  VideoLayoutCallback callback_copy;
  const bool native_active =
      effective_video_backend_ == DesktopVideoBackend::NativeSublayer;
  {
    std::lock_guard lock(layout_mutex_);
    viewports_ = std::move(viewports);
    ++layout_revision_;
    callback_copy = layout_callback_;
  }
  if (callback_copy) {
    callback_copy(viewports_, native_active);
  }
}

ServerResponse DesktopClientHost::handle_http(const HttpRequest& request) {
  if (request.method == "GET" && request.path == "/api/desktop/bridge.js") {
    auto response = ServerResponse::text(
        200, std::string(kDesktopBridgeJavaScript), "text/javascript; charset=utf-8");
    response.headers.emplace_back("Cache-Control", "no-store");
    return response;
  }
  if (request.method == "GET" && request.path == "/api/desktop/capabilities") {
    return ServerResponse::json(200, capabilities_json());
  }
  if (request.method == "GET" && request.path == "/api/desktop/video-layout") {
    return ServerResponse::json(200, video_layout_json());
  }
  if (request.method == "POST" && request.path == "/api/desktop/video-layout") {
    try {
      const auto body = request.json_body();
      if (!body.is_object() || !body.contains("viewports") ||
          !body.at("viewports").is_array()) {
        return ServerResponse::json(400, {{"error", "viewports array is required"}});
      }
      const auto& raw_list = body.at("viewports");
      if (raw_list.size() > kMaxDesktopVideoViewports) {
        return ServerResponse::json(400, {{"error", "viewport count exceeds limit"}});
      }
      std::vector<DesktopVideoViewport> parsed;
      parsed.reserve(raw_list.size());
      for (const auto& item : raw_list) {
        parsed.push_back(DesktopVideoViewport::from_json(item));
      }
      update_video_layout(std::move(parsed));
      return ServerResponse::json(200, video_layout_json());
    } catch (const std::exception& error) {
      return ServerResponse::json(400, {{"error", error.what()}});
    }
  }

  auto response = http_app_->handle(request);
  if (request.method == "GET" && request.path == "/" && response.status == 200) {
    constexpr std::string_view closing_body = "</body>";
    constexpr std::string_view bridge_tag =
        R"(<script src="/api/desktop/bridge.js"></script></body>)";
    if (const auto pos = response.body.rfind(closing_body); pos != std::string::npos) {
      response.body.replace(pos, closing_body.size(), bridge_tag);
    } else {
      response.body.append(R"(<script src="/api/desktop/bridge.js"></script>)");
    }
  }
  return response;
}

}  // namespace mine_teleop::desktop

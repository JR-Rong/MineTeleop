#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "desktop_client_host.hpp"
#include "mine_teleop/http.hpp"

#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {

using mine_teleop::HttpClient;
using mine_teleop::Json;
using mine_teleop::desktop::DesktopClientHost;
using mine_teleop::desktop::DesktopClientOptions;
using mine_teleop::desktop::DesktopVideoViewport;

constexpr UINT kWmApplyVideoLayout = WM_APP + 41;

std::wstring to_wide(std::string_view utf8) {
  if (utf8.empty()) return {};
  const int count = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  if (count <= 0) return L"MineTeleop";
  std::wstring out(static_cast<std::size_t>(count), L'\0');
  MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), static_cast<int>(utf8.size()), out.data(), count);
  return out;
}

struct Win32DesktopWindowState {
  DesktopClientHost* host{nullptr};
  HWND main_hwnd{nullptr};
  std::vector<HWND> video_subviews;
  PROCESS_INFORMATION edge_app_process{};
  bool edge_process_started{false};

  std::mutex pending_mutex;
  std::vector<DesktopVideoViewport> pending_viewports;
  bool pending_native_active{false};

  void ensure_video_subviews(std::size_t needed) {
    while (video_subviews.size() < needed) {
      HWND child = CreateWindowExW(
          WS_EX_TRANSPARENT,
          L"STATIC",
          L"",
          WS_CHILD | WS_CLIPSIBLINGS,
          0,
          0,
          1,
          1,
          main_hwnd,
          nullptr,
          GetModuleHandleW(nullptr),
          nullptr);
      video_subviews.push_back(child);
    }
  }

  void apply_pending_layout() {
    std::vector<DesktopVideoViewport> viewports;
    bool native_active = false;
    {
      std::lock_guard lock(pending_mutex);
      viewports = pending_viewports;
      native_active = pending_native_active;
    }
    ensure_video_subviews(viewports.size());
    RECT client{};
    GetClientRect(main_hwnd, &client);
    const int max_w = std::max<int>(0, client.right - client.left);
    const int max_h = std::max<int>(0, client.bottom - client.top);

    for (std::size_t i = 0; i < video_subviews.size(); ++i) {
      HWND hwnd = video_subviews[i];
      if (!hwnd) continue;
      if (i >= viewports.size()) {
        ShowWindow(hwnd, SW_HIDE);
        continue;
      }
      const auto& vp = viewports[i];
      const int x = std::clamp(static_cast<int>(std::lround(vp.x)), 0, max_w);
      const int y = std::clamp(static_cast<int>(std::lround(vp.y)), 0, max_h);
      const int w = std::clamp(static_cast<int>(std::lround(vp.width)), 0, max_w - x);
      const int h = std::clamp(static_cast<int>(std::lround(vp.height)), 0, max_h - y);
      SetWindowPos(hwnd, HWND_TOP, x, y, std::max(1, w), std::max(1, h), SWP_NOACTIVATE);
      ShowWindow(hwnd, (native_active && vp.visible && w > 0 && h > 0) ? SW_SHOWNA : SW_HIDE);
    }
  }

  bool launch_edge_app_shell(const std::string& url) {
    // Prefer Microsoft Edge app-mode host (WebView2/Chromium engine built into Windows 10/11)
    // bound strictly to our in-process loopback origin when standalone WebView2Loader.dll is absent.
    const std::wstring args = L"msedge.exe --app=" + to_wide(url) +
        L" --window-size=" + std::to_wstring(host->options().window_width) + L"," +
        std::to_wstring(host->options().window_height);
    std::vector<wchar_t> cmd(args.begin(), args.end());
    cmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (CreateProcessW(
            nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &edge_app_process)) {
      edge_process_started = true;
      return true;
    }
    std::string fallback_err;
    return mine_teleop::open_default_browser(url, fallback_err);
  }

  void shutdown() noexcept {
    if (host != nullptr) {
      host->set_video_layout_callback({});
    }
    for (HWND child : video_subviews) {
      if (child != nullptr) DestroyWindow(child);
    }
    video_subviews.clear();
    if (edge_process_started) {
      if (edge_app_process.hProcess != nullptr) {
        TerminateProcess(edge_app_process.hProcess, 0);
        CloseHandle(edge_app_process.hProcess);
      }
      if (edge_app_process.hThread != nullptr) {
        CloseHandle(edge_app_process.hThread);
      }
      edge_process_started = false;
    }
    if (host != nullptr) {
      host->stop();
    }
  }
};

LRESULT CALLBACK desktop_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Win32DesktopWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return TRUE;
    }
    case kWmApplyVideoLayout:
      if (state != nullptr) state->apply_pending_layout();
      return 0;
    case WM_CLOSE:
      if (state != nullptr) state->shutdown();
      DestroyWindow(hwnd);
      return 0;
    case WM_DESTROY:
      PostQuitMessage(0);
      return 0;
    default:
      return DefWindowProcW(hwnd, msg, wparam, lparam);
  }
}

int run_smoke_test(DesktopClientHost& host, Win32DesktopWindowState& state) {
  HttpClient http(std::chrono::milliseconds(2000));
  const auto page = http.get(host.url());
  if (page.status != 200 || page.body.find("/api/desktop/bridge.js") == std::string::npos) {
    throw std::runtime_error("desktop root page failed smoke check");
  }
  const auto caps = http.get_json(host.origin() + "/api/desktop/capabilities");
  if (!caps.value("desktop_native_shell", false) || !caps.value("scene_3d_available", false)) {
    throw std::runtime_error("desktop capabilities or 3D scene assets unavailable");
  }
  const auto glb = http.get(host.origin() + "/assets/models/haul-truck/haul-truck.glb");
  if (glb.status != 200 || glb.body.size() < 1000) {
    throw std::runtime_error("haul-truck.glb asset failed smoke check");
  }
  const auto layout_res = http.post_json_response(
      host.origin() + "/api/desktop/video-layout",
      Json{{"viewports", Json::array({
          {{"camera_id", "front_main"}, {"x", 12}, {"y", 64}, {"width", 640}, {"height", 360}, {"visible", true}}
      })}});
  MSG msg{};
  while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (layout_res.value("revision", std::uint64_t{0}) == 0 || state.video_subviews.empty()) {
    throw std::runtime_error("Win32 native sublayer failed to synchronize viewport");
  }
  std::cout << Json{
      {"event", "desktop_smoke_passed"},
      {"platform", "windows"},
      {"url", host.url()},
      {"haul_truck_glb_bytes", glb.body.size()},
      {"sublayer_views", state.video_subviews.size()},
      {"layout_revision", layout_res.at("revision")}}.dump() << std::endl;
  state.shutdown();
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const char* executable = (argc > 0 && argv[0] != nullptr) ? argv[0] : "mine-teleop-desktop.exe";
    auto options = mine_teleop::desktop::parse_desktop_arguments(argc, argv, executable);
    if (options.show_help) {
      std::cout << mine_teleop::desktop::desktop_help_text();
      return 0;
    }
    if (options.show_version) {
      std::cout << "mine-teleop-desktop 0.2.0 " << mine_teleop::platform_name() << '\n';
      return 0;
    }

    DesktopClientHost host(std::move(options));
    host.start();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = desktop_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(8, 16, 29));
    wc.lpszClassName = L"MineTeleopDesktopWindowClass";
    RegisterClassExW(&wc);

    Win32DesktopWindowState state;
    state.host = &host;
    state.main_hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"MineTeleop 控制台",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        host.options().window_width,
        host.options().window_height,
        nullptr,
        nullptr,
        wc.hInstance,
        &state);
    if (state.main_hwnd == nullptr) {
      throw std::runtime_error("failed to create Win32 desktop host window");
    }

    host.set_video_layout_callback(
        [&state](const std::vector<DesktopVideoViewport>& viewports, bool native_active) {
          {
            std::lock_guard lock(state.pending_mutex);
            state.pending_viewports = viewports;
            state.pending_native_active = native_active;
          }
          if (state.main_hwnd != nullptr) {
            PostMessageW(state.main_hwnd, kWmApplyVideoLayout, 0, 0);
          }
        });

    if (host.options().smoke_test) {
      const int rc = run_smoke_test(host, state);
      DestroyWindow(state.main_hwnd);
      return rc;
    }

    ShowWindow(state.main_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(state.main_hwnd);
    static_cast<void>(state.launch_edge_app_shell(host.url()));

    std::cout << Json{
        {"event", "desktop_client_started"},
        {"platform", "windows"},
        {"url", host.url()},
        {"video_backend", std::string(to_string(host.effective_video_backend()))},
        {"scene_3d_available", host.scene_3d_available()}}.dump() << std::endl;

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    state.shutdown();
    return 0;
  } catch (const std::exception& error) {
    std::cerr << Json{
        {"event", "desktop_client_error"},
        {"platform", mine_teleop::platform_name()},
        {"error", error.what()}}.dump() << std::endl;
    return 2;
  }
}

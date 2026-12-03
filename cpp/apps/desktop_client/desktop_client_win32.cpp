#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

#include "desktop_client_host.hpp"
#include "mine_teleop/http.hpp"

#include <algorithm>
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
using mine_teleop::desktop::DesktopVideoBackend;
using mine_teleop::desktop::DesktopVideoViewport;

constexpr UINT kWmApplyVideoLayout = WM_APP + 41;
constexpr std::size_t kPreallocatedNativeVideoViews = 8;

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
      // Dedicated child HWNDs without WS_EX_TRANSPARENT so GStreamer glimagesink / D3D11
      // can bind pixel formats and swapchains cleanly per camera stream.
      HWND child = CreateWindowExW(
          0,
          L"STATIC",
          L"",
          WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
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
    ensure_video_subviews(std::max<std::size_t>(kPreallocatedNativeVideoViews, viewports.size()));
    RECT client{};
    GetClientRect(main_hwnd, &client);
    const int max_w = std::max<int>(1, client.right - client.left);
    const int max_h = std::max<int>(1, client.bottom - client.top);

    // When the HUD runs in a companion Edge app window, automatically tile active native
    // video streams across main_hwnd so the operator gets a crisp full-window GStreamer wall.
    if (edge_process_started && native_active && !viewports.empty()) {
      const std::size_t n = viewports.size();
      const std::size_t cols = (n <= 1) ? 1 : 2;
      const std::size_t rows = (n + cols - 1) / cols;
      const int cell_w = std::max<int>(1, max_w / static_cast<int>(cols));
      const int cell_h = std::max<int>(1, max_h / static_cast<int>(rows));
      for (std::size_t i = 0; i < video_subviews.size(); ++i) {
        HWND hwnd = video_subviews[i];
        if (!hwnd) continue;
        if (i >= n) {
          ShowWindow(hwnd, SW_HIDE);
          continue;
        }
        const int col = static_cast<int>(i % cols);
        const int row = static_cast<int>(i / cols);
        SetWindowPos(hwnd, HWND_TOP, col * cell_w, row * cell_h, cell_w, cell_h, SWP_NOACTIVATE);
        ShowWindow(hwnd, SW_SHOWNA);
      }
      return;
    }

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
    const std::wstring args = L"msedge.exe --app=" + to_wide(url) +
        L" --window-size=" + std::to_wstring(host->options().window_width) + L"," +
        L"" + std::to_wstring(host->options().window_height);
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
      host->request_native_session_stop();
      const auto stop_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
      while (host->native_session_active() && std::chrono::steady_clock::now() < stop_deadline) {
        MSG pending{};
        while (PeekMessageW(&pending, nullptr, 0, 0, PM_REMOVE)) {
          TranslateMessage(&pending);
          DispatchMessageW(&pending);
        }
        Sleep(10);
      }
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
    case WM_SIZE:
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
          {{"camera_id", "front_main"}, {"x", 16}, {"y", 64}, {"width", 640}, {"height", 360}, {"visible", true}}
      })}});
  state.apply_pending_layout();
  if (layout_res.value("revision", std::uint64_t{0}) == 0 || state.video_subviews.empty()) {
    throw std::runtime_error("Win32 video sublayer layout synchronization failed");
  }
  std::cout << Json{
      {"event", "desktop_smoke_passed"},
      {"platform", "windows"},
      {"url", host.url()},
      {"video_backend", std::string(to_string(host.effective_video_backend()))},
      {"native_receiver_compiled", host.options().native_receiver_compiled},
      {"registered_native_handles", layout_res.value("registered_native_handles", 0)},
      {"haul_truck_glb_bytes", glb.body.size()},
      {"sublayer_views", state.video_subviews.size()}}.dump() << std::endl;
  state.shutdown();
  DestroyWindow(state.main_hwnd);
  return 0;
}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int show_cmd) {
  try {
    int argc = 0;
    LPWSTR* wide_argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::string> utf8_storage;
    std::vector<const char*> argv_ptrs;
    if (wide_argv != nullptr) {
      utf8_storage.reserve(static_cast<std::size_t>(argc));
      argv_ptrs.reserve(static_cast<std::size_t>(argc));
      for (int i = 0; i < argc; ++i) {
        const int needed = WideCharToMultiByte(
            CP_UTF8, 0, wide_argv[i], -1, nullptr, 0, nullptr, nullptr);
        std::string arg(needed > 1 ? static_cast<std::size_t>(needed - 1) : 0, '\0');
        if (needed > 1) {
          WideCharToMultiByte(
              CP_UTF8, 0, wide_argv[i], -1, arg.data(), needed, nullptr, nullptr);
        }
        utf8_storage.push_back(std::move(arg));
      }
      LocalFree(wide_argv);
      for (const auto& s : utf8_storage) argv_ptrs.push_back(s.c_str());
    }

    const char* exe = !argv_ptrs.empty() ? argv_ptrs[0] : "mine-teleop-desktop.exe";
    auto options = mine_teleop::desktop::parse_desktop_arguments(
        static_cast<int>(argv_ptrs.size()), argv_ptrs.data(), exe);
    if (options.show_help) {
      std::cout << mine_teleop::desktop::desktop_help_text();
      return 0;
    }
    if (options.show_version) {
      std::cout << "mine-teleop-desktop 0.2.0 windows\n";
      return 0;
    }

    // Prevent Windows 10/11 EcoQoS and background window timer coalescing from
    // stalling the C++ 20 Hz control loop when another window is focused.
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
#if defined(PROCESS_POWER_THROTTLING_CURRENT_VERSION)
    PROCESS_POWER_THROTTLING_STATE throttling{};
    throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED
#if defined(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
        | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#endif
        ;
    throttling.StateMask = 0;
    SetProcessInformation(
        GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
#endif

    DesktopClientHost host(std::move(options));
    host.start();

    HICON app_icon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (app_icon == nullptr) {
      app_icon = LoadIconW(nullptr, IDI_APPLICATION);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = desktop_wnd_proc;
    wc.hInstance = instance;
    wc.hIcon = app_icon;
    wc.hIconSm = app_icon;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(8, 16, 29));
    wc.lpszClassName = L"MineTeleopDesktopWindowClass";
    RegisterClassExW(&wc);

    Win32DesktopWindowState state;
    state.host = &host;
    state.main_hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"MineTeleop 原生视频视窗 (GStreamer)",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        host.options().window_width,
        host.options().window_height,
        nullptr,
        nullptr,
        instance,
        &state);
    if (state.main_hwnd == nullptr) {
      throw std::runtime_error("failed to create Win32 desktop window");
    }

    state.ensure_video_subviews(kPreallocatedNativeVideoViews);
    std::vector<std::uintptr_t> handles;
    handles.reserve(state.video_subviews.size());
    for (HWND child : state.video_subviews) {
      handles.push_back(reinterpret_cast<std::uintptr_t>(child));
    }
    host.set_native_video_handles(std::move(handles));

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
      return run_smoke_test(host, state);
    }

    if (host.effective_video_backend() == DesktopVideoBackend::NativeSublayer &&
        !host.options().headless_video) {
      ShowWindow(
          state.main_hwnd,
          host.options().background_window ? SW_SHOWNOACTIVATE : show_cmd);
      UpdateWindow(state.main_hwnd);
    }
    static_cast<void>(state.launch_edge_app_shell(host.url()));

    std::cout << Json{
        {"event", "desktop_client_started"},
        {"platform", "windows"},
        {"url", host.url()},
        {"port", host.port()},
        {"video_backend", std::string(to_string(host.effective_video_backend()))},
        {"native_receiver_compiled", host.options().native_receiver_compiled},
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

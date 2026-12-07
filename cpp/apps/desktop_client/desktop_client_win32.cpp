#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <WebView2.h>

#include "desktop_client_host.hpp"
#include "mine_teleop/http.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using mine_teleop::HttpClient;
using mine_teleop::Json;
using mine_teleop::desktop::DesktopClientHost;
using mine_teleop::desktop::DesktopClientOptions;
using mine_teleop::desktop::DesktopVideoBackend;
using mine_teleop::desktop::DesktopVideoViewport;

constexpr UINT kWmApplyVideoLayout = WM_APP + 41;
constexpr UINT kWmRunAutomationEval = WM_APP + 42;
constexpr UINT_PTR kTimerMonitorFallbackShell = 1;
constexpr std::size_t kPreallocatedNativeVideoViews = 8;

template <typename Interface, typename... Args>
class ComCallbackImpl final : public Interface {
 public:
  template <typename Fn>
  explicit ComCallbackImpl(Fn&& fn) : fn_(std::forward<Fn>(fn)) {}
  ~ComCallbackImpl() = default;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (ppv == nullptr) return E_POINTER;
    if (riid == IID_IUnknown || riid == __uuidof(Interface)) {
      *ppv = static_cast<Interface*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override {
    return static_cast<ULONG>(++ref_count_);
  }

  ULONG STDMETHODCALLTYPE Release() override {
    const ULONG remaining = static_cast<ULONG>(--ref_count_);
    if (remaining == 0) delete this;
    return remaining;
  }

  HRESULT STDMETHODCALLTYPE Invoke(Args... args) override {
    return fn_(args...);
  }

 private:
  std::atomic<ULONG> ref_count_{1};
  std::function<HRESULT(Args...)> fn_;
};

template <typename Interface, typename... Args, typename Fn>
ComPtr<Interface> make_com_callback(Fn&& fn) {
  ComPtr<Interface> ptr;
  ptr.Attach(new ComCallbackImpl<Interface, Args...>(std::forward<Fn>(fn)));
  return ptr;
}

struct ScopedComApartment {
  bool initialized{false};
  ScopedComApartment() noexcept {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    initialized = SUCCEEDED(hr);
  }
  ~ScopedComApartment() {
    if (initialized) CoUninitialize();
  }
};

// Keeps the operator display awake and enables Windows WLAN Media Streaming Mode
// for the lifetime of the console so Wi-Fi adapters (e.g. MediaTek MT7921) do not
// perform multi-second off-channel background scans during active teleoperation.
struct ScopedRealtimeSystemGuard {
  bool active{false};
  HMODULE wlan_dll{nullptr};
  HANDLE wlan_handle{nullptr};
  using WlanCloseHandleFn = DWORD(WINAPI*)(HANDLE, PVOID);
  WlanCloseHandleFn close_fn{nullptr};

  explicit ScopedRealtimeSystemGuard(bool enable) noexcept : active(enable) {
    if (!active) return;
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);

    wlan_dll = LoadLibraryExW(L"wlanapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (wlan_dll == nullptr) return;

    struct WlanInterfaceInfo {
      GUID guid;
      WCHAR description[256];
      int state;
    };
    struct WlanInterfaceInfoList {
      DWORD count;
      DWORD index;
      WlanInterfaceInfo items[1];
    };
    using WlanOpenHandleFn = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using WlanEnumInterfacesFn = DWORD(WINAPI*)(HANDLE, PVOID, WlanInterfaceInfoList**);
    using WlanSetInterfaceFn = DWORD(WINAPI*)(HANDLE, const GUID*, int, DWORD, const void*, PVOID);
    using WlanFreeMemoryFn = VOID(WINAPI*)(PVOID);

    auto open_fn = reinterpret_cast<WlanOpenHandleFn>(GetProcAddress(wlan_dll, "WlanOpenHandle"));
    auto enum_fn = reinterpret_cast<WlanEnumInterfacesFn>(GetProcAddress(wlan_dll, "WlanEnumInterfaces"));
    auto set_fn = reinterpret_cast<WlanSetInterfaceFn>(GetProcAddress(wlan_dll, "WlanSetInterface"));
    auto free_fn = reinterpret_cast<WlanFreeMemoryFn>(GetProcAddress(wlan_dll, "WlanFreeMemory"));
    close_fn = reinterpret_cast<WlanCloseHandleFn>(GetProcAddress(wlan_dll, "WlanCloseHandle"));
    if (!open_fn || !enum_fn || !set_fn || !free_fn || !close_fn) return;

    DWORD negotiated = 0;
    if (open_fn(2, nullptr, &negotiated, &wlan_handle) != ERROR_SUCCESS || wlan_handle == nullptr) {
      wlan_handle = nullptr;
      return;
    }
    WlanInterfaceInfoList* list = nullptr;
    if (enum_fn(wlan_handle, nullptr, &list) == ERROR_SUCCESS && list != nullptr) {
      constexpr int kWlanIntfOpcodeMediaStreamingMode = 3;
      const BOOL streaming = TRUE;
      for (DWORD i = 0; i < list->count; ++i) {
        static_cast<void>(set_fn(
            wlan_handle,
            &list->items[i].guid,
            kWlanIntfOpcodeMediaStreamingMode,
            sizeof(streaming),
            &streaming,
            nullptr));
      }
      free_fn(list);
    }
  }

  ~ScopedRealtimeSystemGuard() {
    if (!active) return;
    if (wlan_handle != nullptr && close_fn != nullptr) {
      static_cast<void>(close_fn(wlan_handle, nullptr));
    }
    if (wlan_dll != nullptr) {
      FreeLibrary(wlan_dll);
    }
    SetThreadExecutionState(ES_CONTINUOUS);
  }
};

void enable_per_monitor_dpi_v2() noexcept {
  if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
    using SetProcessDpiAwarenessContextFn = BOOL(WINAPI*)(HANDLE);
    if (auto fn = reinterpret_cast<SetProcessDpiAwarenessContextFn>(
            GetProcAddress(user32, "SetProcessDpiAwarenessContext"))) {
      fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));
    }
  }
}

double window_dpi_scale(HWND hwnd) noexcept {
  if (hwnd != nullptr) {
    if (HMODULE user32 = GetModuleHandleW(L"user32.dll")) {
      using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
      if (auto fn = reinterpret_cast<GetDpiForWindowFn>(
              GetProcAddress(user32, "GetDpiForWindow"))) {
        const UINT dpi = fn(hwnd);
        if (dpi >= 48 && dpi <= 960) {
          return static_cast<double>(dpi) / 96.0;
        }
      }
    }
  }
  return 1.0;
}

void enable_immersive_dark_titlebar(HWND hwnd) noexcept {
  if (hwnd == nullptr) return;
  const BOOL dark = TRUE;
  if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark)))) {
    static_cast<void>(DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark)));
  }
}

std::wstring env_wide(const wchar_t* name) {
  const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
  if (needed <= 1) return {};
  std::wstring value(static_cast<std::size_t>(needed - 1), L'\0');
  GetEnvironmentVariableW(name, value.data(), needed);
  return value;
}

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

std::string from_wide(const wchar_t* wide) {
  if (wide == nullptr || wide[0] == L'\0') return {};
  const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
  if (needed <= 1) return {};
  std::string out(static_cast<std::size_t>(needed - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
  return out;
}

std::filesystem::path find_chromium_app_browser() {
  std::error_code ec;
  std::vector<std::filesystem::path> candidates;
  for (const wchar_t* env_name : {L"ProgramFiles(x86)", L"ProgramFiles", L"LOCALAPPDATA"}) {
    const auto base = env_wide(env_name);
    if (!base.empty()) {
      candidates.push_back(std::filesystem::path(base) / L"Microsoft" / L"Edge" / L"Application" / L"msedge.exe");
    }
  }
  candidates.emplace_back(L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe");
  candidates.emplace_back(L"C:\\Program Files\\Microsoft\\Edge\\Application\\msedge.exe");
  for (const wchar_t* env_name : {L"ProgramFiles", L"ProgramFiles(x86)", L"LOCALAPPDATA"}) {
    const auto base = env_wide(env_name);
    if (!base.empty()) {
      candidates.push_back(std::filesystem::path(base) / L"Google" / L"Chrome" / L"Application" / L"chrome.exe");
    }
  }
  for (const auto& candidate : candidates) {
    if (std::filesystem::is_regular_file(candidate, ec)) return candidate;
  }
  return {};
}

struct AutomationEvalRequest {
  std::string script;
  bool await_promise{false};
  std::mutex mutex;
  std::condition_variable cv;
  bool finished{false};
  Json payload;
};

struct Win32DesktopWindowState {
  DesktopClientHost* host{nullptr};
  HWND main_hwnd{nullptr};
  HWND webview_container_hwnd{nullptr};
  HBRUSH video_bg_brush{nullptr};
  std::vector<HWND> video_subviews;

  ComPtr<ICoreWebView2Environment> webview_env;
  ComPtr<ICoreWebView2Controller> webview_controller;
  ComPtr<ICoreWebView2> webview;
  bool webview_ready{false};
  bool shutting_down{false};

  // Fallback companion browser process only when WebView2 runtime is absent on stripped OS images.
  PROCESS_INFORMATION fallback_browser_process{};
  bool fallback_browser_started{false};
  std::chrono::steady_clock::time_point fallback_launch_steady{};

  std::mutex pending_mutex;
  std::vector<DesktopVideoViewport> pending_viewports;
  bool pending_native_active{false};
  double pending_css_width{0.0};
  double pending_css_height{0.0};
  std::vector<RECT> applied_cutout_rects;
  int applied_cutout_w{0};
  int applied_cutout_h{0};

  std::mutex eval_mutex;
  std::deque<std::shared_ptr<AutomationEvalRequest>> eval_queue;

  void focus_webview() noexcept {
    if (!shutting_down && webview_controller) {
      static_cast<void>(
          webview_controller->MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC));
    }
  }

  void resize_webview_to_client() noexcept {
    if (main_hwnd == nullptr || webview_container_hwnd == nullptr) return;
    RECT client{};
    GetClientRect(main_hwnd, &client);
    const int w = std::max<int>(1, client.right - client.left);
    const int h = std::max<int>(1, client.bottom - client.top);
    SetWindowPos(
        webview_container_hwnd,
        HWND_BOTTOM,
        0,
        0,
        w,
        h,
        SWP_NOACTIVATE);
    if (webview_controller) {
      const RECT bounds{0, 0, w, h};
      static_cast<void>(webview_controller->put_Bounds(bounds));
    }
  }

  void ensure_video_subviews(std::size_t needed) {
    while (video_subviews.size() < needed) {
      HWND child = CreateWindowExW(
          0,
          L"MineTeleopVideoSublayerClass",
          L"",
          WS_CHILD | WS_CLIPCHILDREN | WS_CLIPSIBLINGS,
          0,
          0,
          1,
          1,
          main_hwnd,
          nullptr,
          GetModuleHandleW(nullptr),
          this);
      video_subviews.push_back(child);
    }
  }

  void apply_pending_layout() {
    if (shutting_down || main_hwnd == nullptr) return;
    std::vector<DesktopVideoViewport> viewports;
    bool native_active = false;
    double css_w = 0.0;
    double css_h = 0.0;
    {
      std::lock_guard lock(pending_mutex);
      viewports = pending_viewports;
      native_active = pending_native_active;
      css_w = pending_css_width;
      css_h = pending_css_height;
    }
    if ((css_w <= 1.0 || css_h <= 1.0) && host != nullptr) {
      const auto [host_css_w, host_css_h] = host->viewport_css_size();
      if (host_css_w > 1.0 && host_css_h > 1.0) {
        css_w = host_css_w;
        css_h = host_css_h;
      }
    }

    ensure_video_subviews(std::max<std::size_t>(kPreallocatedNativeVideoViews, viewports.size()));
    RECT client{};
    GetClientRect(main_hwnd, &client);
    const int max_w = std::max<int>(1, client.right - client.left);
    const int max_h = std::max<int>(1, client.bottom - client.top);

    const double fallback_scale = window_dpi_scale(main_hwnd);
    const double scale_x = (css_w > 1.0) ? (static_cast<double>(max_w) / css_w) : fallback_scale;
    const double scale_y = (css_h > 1.0) ? (static_cast<double>(max_h) / css_h) : fallback_scale;
    const bool allow_visible =
        native_active && (host == nullptr || !host->options().headless_video);

    bool hid_any = false;
    std::vector<RECT> visible_rects;
    visible_rects.reserve(viewports.size());
    for (std::size_t i = 0; i < video_subviews.size(); ++i) {
      HWND hwnd = video_subviews[i];
      if (hwnd == nullptr) continue;
      if (!allow_visible || i >= viewports.size()) {
        if (IsWindowVisible(hwnd)) {
          ShowWindow(hwnd, SW_HIDE);
          hid_any = true;
        }
        continue;
      }
      const auto& vp = viewports[i];
      if (!vp.visible || vp.width <= 1.0 || vp.height <= 1.0) {
        if (IsWindowVisible(hwnd)) {
          ShowWindow(hwnd, SW_HIDE);
          hid_any = true;
        }
        continue;
      }

      const int x = std::clamp(static_cast<int>(std::lround(vp.x * scale_x)), 0, max_w);
      const int y = std::clamp(static_cast<int>(std::lround(vp.y * scale_y)), 0, max_h);
      const int right =
          std::clamp(static_cast<int>(std::lround((vp.x + vp.width) * scale_x)), x, max_w);
      const int bottom =
          std::clamp(static_cast<int>(std::lround((vp.y + vp.height) * scale_y)), y, max_h);
      const int w = right - x;
      const int h = bottom - y;
      if (w <= 1 || h <= 1) {
        if (IsWindowVisible(hwnd)) {
          ShowWindow(hwnd, SW_HIDE);
          hid_any = true;
        }
        continue;
      }

      visible_rects.push_back(RECT{x, y, right, bottom});
      SetWindowPos(
          hwnd,
          HWND_TOP,
          x,
          y,
          w,
          h,
          SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }

    if (webview_container_hwnd != nullptr) {
      const auto rects_equal = [](const std::vector<RECT>& a, const std::vector<RECT>& b) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); ++i) {
          if (a[i].left != b[i].left || a[i].top != b[i].top ||
              a[i].right != b[i].right || a[i].bottom != b[i].bottom) {
            return false;
          }
        }
        return true;
      };
      if (applied_cutout_w != max_w || applied_cutout_h != max_h ||
          !rects_equal(applied_cutout_rects, visible_rects)) {
        applied_cutout_w = max_w;
        applied_cutout_h = max_h;
        applied_cutout_rects = visible_rects;
        if (visible_rects.empty()) {
          SetWindowRgn(webview_container_hwnd, nullptr, TRUE);
        } else {
          HRGN region = CreateRectRgn(0, 0, max_w, max_h);
          if (region != nullptr) {
            for (const auto& r : visible_rects) {
              HRGN sub = CreateRectRgn(r.left, r.top, r.right, r.bottom);
              if (sub != nullptr) {
                CombineRgn(region, region, sub, RGN_DIFF);
                DeleteObject(sub);
              }
            }
            if (SetWindowRgn(webview_container_hwnd, region, TRUE) == 0) {
              DeleteObject(region);
            }
          }
        }
      }
      SetWindowPos(
          webview_container_hwnd,
          HWND_BOTTOM,
          0,
          0,
          max_w,
          max_h,
          SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE);
      if (hid_any) {
        RedrawWindow(
            webview_container_hwnd,
            nullptr,
            nullptr,
            RDW_INVALIDATE | RDW_ALLCHILDREN);
      }
    }
  }

  bool launch_fallback_browser_shell(const std::string& url) {
    if (host != nullptr &&
        (host->options().headless_video || host->options().background_window)) {
      return false;
    }
    const auto browser = find_chromium_app_browser();
    if (!browser.empty()) {
      std::error_code ec;
      std::filesystem::path profile_dir;
      const auto local_app_data = env_wide(L"LOCALAPPDATA");
      if (!local_app_data.empty()) {
        profile_dir = std::filesystem::path(local_app_data) / L"MineTeleop" / L"edge-fallback";
      } else {
        profile_dir = std::filesystem::temp_directory_path(ec) / L"MineTeleop-edge-fallback";
      }
      std::filesystem::create_directories(profile_dir, ec);

      std::wstring args = L"\"" + browser.wstring() + L"\" --app=" + to_wide(url) +
          L" --user-data-dir=\"" + profile_dir.wstring() + L"\"" +
          L" --no-first-run --no-default-browser-check --disable-features=Translate";
      std::vector<wchar_t> cmd(args.begin(), args.end());
      cmd.push_back(L'\0');
      STARTUPINFOW si{};
      si.cb = sizeof(si);
      if (CreateProcessW(
              browser.c_str(),
              cmd.data(),
              nullptr,
              nullptr,
              FALSE,
              0,
              nullptr,
              nullptr,
              &si,
              &fallback_browser_process)) {
        fallback_browser_started = true;
        fallback_launch_steady = std::chrono::steady_clock::now();
        if (main_hwnd != nullptr) {
          SetTimer(main_hwnd, kTimerMonitorFallbackShell, 500, nullptr);
        }
        return true;
      }
    }
    std::string fallback_err;
    return mine_teleop::open_default_browser(url, fallback_err);
  }

  void poll_fallback_shell() {
    if (!fallback_browser_started || fallback_browser_process.hProcess == nullptr) return;
    if (WaitForSingleObject(fallback_browser_process.hProcess, 0) != WAIT_OBJECT_0) return;
    const auto alive_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - fallback_launch_steady).count();
    CloseHandle(fallback_browser_process.hProcess);
    fallback_browser_process.hProcess = nullptr;
    if (fallback_browser_process.hThread != nullptr) {
      CloseHandle(fallback_browser_process.hThread);
      fallback_browser_process.hThread = nullptr;
    }
    fallback_browser_started = false;
    if (main_hwnd != nullptr) {
      KillTimer(main_hwnd, kTimerMonitorFallbackShell);
      if (alive_ms >= 2500) {
        PostMessageW(main_hwnd, WM_CLOSE, 0, 0);
      }
    }
  }

  void init_embedded_webview(const std::string& url) {
    if (webview_container_hwnd == nullptr) return;
    std::error_code ec;
    std::filesystem::path user_data_dir;
    const auto local_app_data = env_wide(L"LOCALAPPDATA");
    if (!local_app_data.empty()) {
      user_data_dir = std::filesystem::path(local_app_data) / L"MineTeleop" / L"webview2";
    } else {
      user_data_dir = std::filesystem::temp_directory_path(ec) / L"MineTeleop-webview2";
    }
    std::filesystem::create_directories(user_data_dir, ec);

    auto env_cb = make_com_callback<
        ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
        HRESULT,
        ICoreWebView2Environment*>(
        [this, url](HRESULT env_hr, ICoreWebView2Environment* env) -> HRESULT {
          if (shutting_down) return S_OK;
          if (FAILED(env_hr) || env == nullptr) {
            static_cast<void>(launch_fallback_browser_shell(url));
            return S_OK;
          }
          webview_env = env;
          auto ctrl_cb = make_com_callback<
              ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
              HRESULT,
              ICoreWebView2Controller*>(
              [this, url](HRESULT ctrl_hr, ICoreWebView2Controller* ctrl) -> HRESULT {
                if (shutting_down) {
                  if (ctrl != nullptr) static_cast<void>(ctrl->Close());
                  return S_OK;
                }
                if (FAILED(ctrl_hr) || ctrl == nullptr) {
                  static_cast<void>(launch_fallback_browser_shell(url));
                  return S_OK;
                }
                webview_controller = ctrl;
                static_cast<void>(ctrl->get_CoreWebView2(webview.ReleaseAndGetAddressOf()));
                if (!webview) {
                  static_cast<void>(launch_fallback_browser_shell(url));
                  return S_OK;
                }

                ComPtr<ICoreWebView2Controller2> ctrl2;
                if (SUCCEEDED(ctrl->QueryInterface(
                        __uuidof(ICoreWebView2Controller2),
                        reinterpret_cast<void**>(ctrl2.ReleaseAndGetAddressOf()))) &&
                    ctrl2) {
                  const COREWEBVIEW2_COLOR dark_bg{255, 8, 16, 29};
                  static_cast<void>(ctrl2->put_DefaultBackgroundColor(dark_bg));
                }

                ComPtr<ICoreWebView2Settings> settings;
                if (SUCCEEDED(webview->get_Settings(settings.ReleaseAndGetAddressOf())) &&
                    settings) {
                  static_cast<void>(settings->put_IsScriptEnabled(TRUE));
                  static_cast<void>(settings->put_IsWebMessageEnabled(TRUE));
                  static_cast<void>(settings->put_IsStatusBarEnabled(FALSE));
                  static_cast<void>(settings->put_IsZoomControlEnabled(FALSE));
                  static_cast<void>(settings->put_AreDefaultContextMenusEnabled(FALSE));
                }

                EventRegistrationToken msg_token{};
                auto msg_cb = make_com_callback<
                    ICoreWebView2WebMessageReceivedEventHandler,
                    ICoreWebView2*,
                    ICoreWebView2WebMessageReceivedEventArgs*>(
                    [this](
                        ICoreWebView2*,
                        ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                      if (shutting_down || args == nullptr || host == nullptr) return S_OK;
                      LPWSTR raw_json = nullptr;
                      if (FAILED(args->get_WebMessageAsJson(&raw_json)) || raw_json == nullptr) {
                        return S_OK;
                      }
                      const std::string utf8 = from_wide(raw_json);
                      CoTaskMemFree(raw_json);
                      const auto body = Json::parse(utf8, nullptr, false);
                      if (!body.is_object() || body.value("type", "") != "video_layout" ||
                          !body.contains("viewports") || !body.at("viewports").is_array()) {
                        return S_OK;
                      }
                      try {
                        const auto& raw_list = body.at("viewports");
                        std::vector<DesktopVideoViewport> parsed;
                        parsed.reserve(raw_list.size());
                        for (const auto& item : raw_list) {
                          parsed.push_back(DesktopVideoViewport::from_json(item));
                        }
                        const double css_w =
                            body.contains("viewport_width") && body.at("viewport_width").is_number()
                            ? body.at("viewport_width").get<double>()
                            : 0.0;
                        const double css_h =
                            body.contains("viewport_height") &&
                                body.at("viewport_height").is_number()
                            ? body.at("viewport_height").get<double>()
                            : 0.0;
                        {
                          std::lock_guard lock(pending_mutex);
                          if (css_w > 1.0) pending_css_width = css_w;
                          if (css_h > 1.0) pending_css_height = css_h;
                        }
                        host->update_video_layout(std::move(parsed), css_w, css_h);
                      } catch (...) {
                      }
                      return S_OK;
                    });
                static_cast<void>(webview->add_WebMessageReceived(msg_cb.Get(), &msg_token));

                EventRegistrationToken nav_token{};
                auto nav_cb = make_com_callback<
                    ICoreWebView2NavigationCompletedEventHandler,
                    ICoreWebView2*,
                    ICoreWebView2NavigationCompletedEventArgs*>(
                    [this](
                        ICoreWebView2*,
                        ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                      if (shutting_down) return S_OK;
                      webview_ready = true;
                      if (host == nullptr || !host->options().background_window) {
                        focus_webview();
                      }
                      return S_OK;
                    });
                static_cast<void>(webview->add_NavigationCompleted(nav_cb.Get(), &nav_token));

                resize_webview_to_client();
                static_cast<void>(ctrl->put_ZoomFactor(1.0));
                static_cast<void>(ctrl->put_IsVisible(TRUE));
                static_cast<void>(webview->Navigate(to_wide(url).c_str()));
                apply_pending_layout();
                return S_OK;
              });
          static_cast<void>(
              env->CreateCoreWebView2Controller(webview_container_hwnd, ctrl_cb.Get()));
          return S_OK;
        });

    const HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, user_data_dir.c_str(), nullptr, env_cb.Get());
    if (FAILED(hr)) {
      static_cast<void>(launch_fallback_browser_shell(url));
    }
  }

  void install_automation_bridge() {
    if (host == nullptr || !host->options().enable_test_automation) return;
    host->set_automation_eval_handler(
        [this](const std::string& script, bool await_promise) -> Json {
          if (shutting_down || main_hwnd == nullptr) {
            return Json{{"ok", false}, {"error", "desktop webview shutting down"}};
          }
          auto req = std::make_shared<AutomationEvalRequest>();
          req->script = script;
          req->await_promise = await_promise;
          {
            std::lock_guard lock(eval_mutex);
            eval_queue.push_back(req);
          }
          PostMessageW(main_hwnd, kWmRunAutomationEval, 0, 0);
          std::unique_lock lock(req->mutex);
          if (!req->cv.wait_for(lock, std::chrono::seconds(10), [&] { return req->finished; })) {
            return Json{{"ok", false}, {"error", "automation eval timed out"}};
          }
          return req->payload;
        });
  }

  void drain_automation_evals() {
    for (;;) {
      std::shared_ptr<AutomationEvalRequest> req;
      {
        std::lock_guard lock(eval_mutex);
        if (eval_queue.empty()) break;
        req = std::move(eval_queue.front());
        eval_queue.pop_front();
      }
      if (!req) continue;
      if (shutting_down || !webview) {
        std::lock_guard lock(req->mutex);
        req->payload = Json{{"ok", false}, {"error", "desktop webview unavailable"}};
        req->finished = true;
        req->cv.notify_all();
        continue;
      }

      const std::string wrapped = req->await_promise
          ? ("(async () => { try { const __v = await (" + req->script +
             "); return { ok: true, value: __v === undefined ? null : __v }; } "
             "catch (__e) { return { ok: false, error: String(__e && __e.message ? __e.message : __e) }; } })()")
          : ("(() => { try { const __v = (" + req->script +
             "); return { ok: true, value: __v === undefined ? null : __v }; } "
             "catch (__e) { return { ok: false, error: String(__e && __e.message ? __e.message : __e) }; } })()");

      const Json cdp_params{
          {"expression", wrapped},
          {"awaitPromise", req->await_promise},
          {"returnByValue", true},
      };

      auto cdp_cb = make_com_callback<
          ICoreWebView2CallDevToolsProtocolMethodCompletedHandler,
          HRESULT,
          LPCWSTR>(
          [req](HRESULT hr, LPCWSTR result_json) -> HRESULT {
            Json out{{"ok", false}, {"error", "cdp Runtime.evaluate failed"}};
            if (SUCCEEDED(hr) && result_json != nullptr) {
              const auto parsed = Json::parse(from_wide(result_json), nullptr, false);
              if (parsed.is_object() && parsed.contains("result") &&
                  parsed.at("result").is_object() && parsed.at("result").contains("value") &&
                  parsed.at("result").at("value").is_object()) {
                out = parsed.at("result").at("value");
              } else if (parsed.is_object()) {
                out = Json{{"ok", false}, {"error", parsed.dump()}};
              }
            }
            std::lock_guard lock(req->mutex);
            req->payload = std::move(out);
            req->finished = true;
            req->cv.notify_all();
            return S_OK;
          });

      const HRESULT call_hr = webview->CallDevToolsProtocolMethod(
          L"Runtime.evaluate", to_wide(cdp_params.dump()).c_str(), cdp_cb.Get());
      if (FAILED(call_hr)) {
        std::lock_guard lock(req->mutex);
        req->payload = Json{{"ok", false}, {"error", "CallDevToolsProtocolMethod failed"}};
        req->finished = true;
        req->cv.notify_all();
      }
    }
  }

  void shutdown() noexcept {
    if (shutting_down) return;
    shutting_down = true;
    if (host != nullptr) {
      host->set_video_layout_callback({});
      host->set_automation_eval_handler({});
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

    if (webview_controller) {
      static_cast<void>(webview_controller->Close());
    }
    webview.Reset();
    webview_controller.Reset();
    webview_env.Reset();
    if (webview_container_hwnd != nullptr) {
      DestroyWindow(webview_container_hwnd);
      webview_container_hwnd = nullptr;
    }

    if (fallback_browser_started) {
      if (fallback_browser_process.hProcess != nullptr) {
        TerminateProcess(fallback_browser_process.hProcess, 0);
        CloseHandle(fallback_browser_process.hProcess);
      }
      if (fallback_browser_process.hThread != nullptr) {
        CloseHandle(fallback_browser_process.hThread);
      }
      fallback_browser_started = false;
    }
    if (host != nullptr) {
      host->stop();
    }
  }
};

LRESULT CALLBACK video_sublayer_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Win32DesktopWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    case WM_MOUSEACTIVATE:
      if (state != nullptr) state->focus_webview();
      return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_MBUTTONDOWN:
      if (state != nullptr) state->focus_webview();
      return 0;
    case WM_SETCURSOR:
      SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32512)));
      return TRUE;
    case WM_ERASEBKGND:
      return 1;
    default:
      return DefWindowProcW(hwnd, msg, wparam, lparam);
  }
}

LRESULT CALLBACK desktop_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  auto* state = reinterpret_cast<Win32DesktopWindowState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (msg) {
    case WM_NCCREATE: {
      const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
      return DefWindowProcW(hwnd, msg, wparam, lparam);
    }
    case WM_SIZE:
      if (state != nullptr) {
        state->resize_webview_to_client();
        state->apply_pending_layout();
      }
      return 0;
    case WM_MOVE:
    case WM_MOVING:
      if (state != nullptr && state->webview_controller) {
        static_cast<void>(state->webview_controller->NotifyParentWindowPositionChanged());
      }
      return 0;
    case WM_DPICHANGED: {
      const auto* suggested = reinterpret_cast<const RECT*>(lparam);
      if (suggested != nullptr) {
        SetWindowPos(
            hwnd,
            nullptr,
            suggested->left,
            suggested->top,
            suggested->right - suggested->left,
            suggested->bottom - suggested->top,
            SWP_NOZORDER | SWP_NOACTIVATE);
      }
      return 0;
    }
    case WM_SETFOCUS:
      if (state != nullptr) state->focus_webview();
      return 0;
    case WM_ACTIVATE:
      if (LOWORD(wparam) != WA_INACTIVE && state != nullptr) {
        state->focus_webview();
      }
      return 0;
    case kWmApplyVideoLayout:
      if (state != nullptr) state->apply_pending_layout();
      return 0;
    case kWmRunAutomationEval:
      if (state != nullptr) state->drain_automation_evals();
      return 0;
    case WM_TIMER:
      if (wparam == kTimerMonitorFallbackShell && state != nullptr) {
        state->poll_fallback_shell();
      }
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
  const auto bridge = http.get(host.origin() + "/api/desktop/bridge.js");
  if (bridge.status != 200 || bridge.body.size() < 15000) {
    throw std::runtime_error("desktop bridge.js failed smoke check");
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
      Json{
          {"viewport_width", 1600},
          {"viewport_height", 1000},
          {"viewports", Json::array({
              {{"camera_id", "front_main"},
               {"x", 16},
               {"y", 64},
               {"width", 640},
               {"height", 360},
               {"visible", true}}
          })}});
  state.apply_pending_layout();
  if (layout_res.value("revision", std::uint64_t{0}) == 0 || state.video_subviews.empty()) {
    throw std::runtime_error("Win32 video sublayer layout synchronization failed");
  }
  std::cout << Json{
      {"event", "desktop_smoke_passed"},
      {"platform", "windows"},
      {"shell_mode", "single_window_webview2"},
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
  enable_per_monitor_dpi_v2();
  ScopedComApartment com_apartment;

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
    if (HMODULE kernel32 = GetModuleHandleW(L"kernel32.dll")) {
      using SetProcessInformationFn = BOOL(WINAPI*)(HANDLE, int, LPVOID, DWORD);
      if (auto set_proc_info = reinterpret_cast<SetProcessInformationFn>(
              GetProcAddress(kernel32, "SetProcessInformation"))) {
        PROCESS_POWER_THROTTLING_STATE throttling{};
        throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
        throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED
#if defined(PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION)
            | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#endif
            ;
        throttling.StateMask = 0;
        constexpr int kProcessPowerThrottling = 4;
        set_proc_info(
            GetCurrentProcess(), kProcessPowerThrottling, &throttling, sizeof(throttling));
      }
    }
#endif

    ScopedRealtimeSystemGuard realtime_guard(!options.smoke_test);
    DesktopClientHost host(std::move(options));
    host.start();

    HICON app_icon = LoadIconW(instance, MAKEINTRESOURCEW(101));
    if (app_icon == nullptr) {
      app_icon = LoadIconW(nullptr, MAKEINTRESOURCEW(32512));
    }

    HBRUSH main_bg_brush = CreateSolidBrush(RGB(8, 16, 29));
    HBRUSH video_bg_brush = CreateSolidBrush(RGB(3, 6, 23));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = desktop_wnd_proc;
    wc.hInstance = instance;
    wc.hIcon = app_icon;
    wc.hIconSm = app_icon;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    wc.hbrBackground = main_bg_brush;
    wc.lpszClassName = L"MineTeleopDesktopWindowClass";
    RegisterClassExW(&wc);

    WNDCLASSEXW web_wc{};
    web_wc.cbSize = sizeof(web_wc);
    web_wc.lpfnWndProc = DefWindowProcW;
    web_wc.hInstance = instance;
    web_wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    web_wc.hbrBackground = main_bg_brush;
    web_wc.lpszClassName = L"MineTeleopWebViewHostClass";
    RegisterClassExW(&web_wc);

    WNDCLASSEXW vid_wc{};
    vid_wc.cbSize = sizeof(vid_wc);
    vid_wc.lpfnWndProc = video_sublayer_wnd_proc;
    vid_wc.hInstance = instance;
    vid_wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    vid_wc.hbrBackground = video_bg_brush;
    vid_wc.lpszClassName = L"MineTeleopVideoSublayerClass";
    RegisterClassExW(&vid_wc);

    Win32DesktopWindowState state;
    state.host = &host;
    state.video_bg_brush = video_bg_brush;

    int win_x = CW_USEDEFAULT;
    int win_y = CW_USEDEFAULT;
    int win_w = host.options().window_width;
    int win_h = host.options().window_height;
    RECT work{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0)) {
      const int work_w = work.right - work.left;
      const int work_h = work.bottom - work.top;
      if (work_w >= 800 && work_h >= 600) {
        const double dpi = window_dpi_scale(GetDesktopWindow());
        const int scaled_w = static_cast<int>(std::lround(static_cast<double>(win_w) * dpi));
        const int scaled_h = static_cast<int>(std::lround(static_cast<double>(win_h) * dpi));
        win_w = std::min(scaled_w, (work_w * 94) / 100);
        win_h = std::min(scaled_h, (work_h * 94) / 100);
        win_x = work.left + (work_w - win_w) / 2;
        win_y = work.top + (work_h - win_h) / 2;
      }
    }

    state.main_hwnd = CreateWindowExW(
        0,
        wc.lpszClassName,
        L"MineTeleop 遥控驾驶台",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        win_x,
        win_y,
        win_w,
        win_h,
        nullptr,
        nullptr,
        instance,
        &state);
    if (state.main_hwnd == nullptr) {
      throw std::runtime_error("failed to create Win32 desktop window");
    }
    enable_immersive_dark_titlebar(state.main_hwnd);

    RECT init_client{};
    GetClientRect(state.main_hwnd, &init_client);
    state.webview_container_hwnd = CreateWindowExW(
        0,
        web_wc.lpszClassName,
        L"",
        WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN,
        0,
        0,
        std::max<int>(1, init_client.right - init_client.left),
        std::max<int>(1, init_client.bottom - init_client.top),
        state.main_hwnd,
        nullptr,
        instance,
        nullptr);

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

    state.install_automation_bridge();

    const bool show_main_window =
        !host.options().headless_video || !host.options().background_window;
    if (show_main_window && !host.options().headless_video) {
      ShowWindow(
          state.main_hwnd,
          host.options().background_window ? SW_SHOWNOACTIVATE : show_cmd);
      UpdateWindow(state.main_hwnd);
    }

    if (!host.options().headless_video || host.options().enable_test_automation) {
      state.init_embedded_webview(host.url());
    }

    std::cout << Json{
        {"event", "desktop_client_started"},
        {"platform", "windows"},
        {"shell_mode", "single_window_webview2"},
        {"url", host.url()},
        {"port", host.port()},
        {"video_backend", std::string(to_string(host.effective_video_backend()))},
        {"native_receiver_compiled", host.options().native_receiver_compiled}}.dump() << std::endl;

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    state.shutdown();
    return static_cast<int>(msg.wParam);
  } catch (const std::exception& error) {
    std::cerr << "mine-teleop-desktop error: " << error.what() << std::endl;
    return 1;
  }
}

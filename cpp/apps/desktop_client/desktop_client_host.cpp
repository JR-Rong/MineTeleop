#include "desktop_client_host.hpp"

#if defined(MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER)
#include "mine_teleop/bench/gstreamer_decoder.hpp"
#include "mine_teleop/bench/native_control_channel.hpp"
#include "mine_teleop/bench/native_control_courier.hpp"
#include "mine_teleop/bench/native_receiver_core.hpp"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace mine_teleop::desktop {
namespace {

using namespace std::chrono_literals;

constexpr std::size_t kMaxDesktopVideoViewports = 16;
constexpr double kMaxViewportCoordinate = 20000.0;

constexpr std::string_view kDesktopBridgeJsParts[] = {
R"JS(
(() => {
  if (window.__mineTeleopDesktopBridgeInstalled) return;
  window.__mineTeleopDesktopBridgeInstalled = true;
  const root = document.documentElement;
  root.dataset.desktopShell = 'native';

  const bootCaps = window.__MINE_TELEOP_DESKTOP_CAPS__ || {};
  if (bootCaps.video_backend) {
    root.dataset.desktopVideoBackend = String(bootCaps.video_backend);
  }

  let lastSignature = '';
  let scheduled = false;
  let nativeCameraStates = new Map();

  function hasOpenDialog() {
    return Boolean(document.querySelector('dialog[open]'));
  }

  function collectViewports() {
    const dialogOpen = hasOpenDialog();
    const tiles = document.querySelectorAll('#cameras .camera, .visual-stage .camera');
    const viewports = [];
    let index = 0;
    for (const tile of tiles) {
      if (viewports.length >= 16) break;
      const rect = tile.getBoundingClientRect();
      const style = window.getComputedStyle(tile);
      const id = String(tile.dataset.cameraId || tile.id || ('camera-' + index)).slice(0, 64);
      const camLive = !nativeCameraStates.size || nativeCameraStates.get(id) === 'live';
      const visible = !dialogOpen && camLive &&
          style.display !== 'none' && style.visibility !== 'hidden' &&
          rect.width > 1 && rect.height > 1;
      viewports.push({
        camera_id: id,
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
    const viewportWidth = Math.max(1, Math.round((window.innerWidth || document.documentElement.clientWidth || 1) * 100) / 100);
    const viewportHeight = Math.max(1, Math.round((window.innerHeight || document.documentElement.clientHeight || 1) * 100) / 100);
    const payload = JSON.stringify({
      viewports,
      viewport_width: viewportWidth,
      viewport_height: viewportHeight
    });
    if (payload === lastSignature) return;
    lastSignature = payload;

    if (window.webkit && window.webkit.messageHandlers &&
        window.webkit.messageHandlers.mineTeleopDesktop) {
      try {
        window.webkit.messageHandlers.mineTeleopDesktop.postMessage({
          type: 'video_layout',
          viewports,
          viewport_width: viewportWidth,
          viewport_height: viewportHeight
        });
      } catch (_) {}
    } else if (window.chrome && window.chrome.webview &&
               typeof window.chrome.webview.postMessage === 'function') {
      try {
        window.chrome.webview.postMessage({
          type: 'video_layout',
          viewports,
          viewport_width: viewportWidth,
          viewport_height: viewportHeight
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

  window.__mineTeleopDesktopSyncLayout = publishLayout;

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
    mo.observe(document.body, {
      childList: true,
      subtree: true,
      attributes: true,
      attributeFilter: ['class', 'style', 'hidden', 'open', 'data-state', 'data-layout-slot', 'data-frame-width', 'data-frame-height']
    });
  }
  function installEndpointSwitcher() {
    const loginPanel = document.getElementById('login-panel');
    const driverId = document.getElementById('driver-id');
    if (!loginPanel || !driverId || document.getElementById('desktop-signaling-url')) return;
    const label = document.createElement('label');
    label.htmlFor = 'desktop-signaling-url';
    label.textContent = '信令地址';
    const input = document.createElement('input');
    input.id = 'desktop-signaling-url';
    input.type = 'text';
    input.spellcheck = false;
    input.placeholder = 'ws://127.0.0.1:8765/signaling';
    input.style.minWidth = '210px';
    const firstLabel = loginPanel.querySelector('label[for="driver-id"]') || driverId;
    loginPanel.insertBefore(label, firstLabel);
    loginPanel.insertBefore(input, firstLabel);

    let loadedEndpoint = '';
    fetch('/api/desktop/endpoint')
      .then(r => (r.ok ? r.json() : null))
      .then(data => {
        if (data && data.signaling_url) {
          loadedEndpoint = String(data.signaling_url);
          if (!input.value) input.value = loadedEndpoint;
        }
      })
      .catch(() => {});

    if (typeof login === 'function' && !login.__desktopEndpointWrapped) {
      const origLogin = login;
      const wrapped = async function() {
        const desired = input.value.trim();
        if (desired && desired !== loadedEndpoint) {
          const res = await fetch('/api/desktop/endpoint', {
            method: 'POST',
            headers: { 'Content-Type': 'application/json' },
            body: JSON.stringify({ signaling_url: desired })
          });
          const body = await res.json().catch(() => ({}));
          if (!res.ok) {
            throw new Error(body.error || ('无效信令地址 (' + res.status + ')'));
          }
          loadedEndpoint = String(body.signaling_url || desired);
          input.value = loadedEndpoint;
        }
        return await origLogin();
      };
      wrapped.__desktopEndpointWrapped = true;
      login = wrapped;
    }
  }
)JS",
R"JS(
  if (document.readyState === 'loading') {
    document.addEventListener('DOMContentLoaded', () => {
      installEndpointSwitcher();
      schedulePublish();
    }, { once: true });
  } else {
    installEndpointSwitcher();
    schedulePublish();
  }

  // Pure C++ GStreamer native receiver + native DataChannel mode:
  // Completely disable browser RTCPeerConnection, <video> WebRTC decoding, and JS Worker DataChannel.
  if (bootCaps.video_backend === 'native' && bootCaps.native_receiver_compiled === true) {
    try {
      Object.defineProperty(window, 'RTCPeerConnection', {
        value: undefined,
        configurable: true,
        writable: true
      });
    } catch (_) {
      window.RTCPeerConnection = undefined;
    }
    window.webkitRTCPeerConnection = undefined;

    let nativeTransportView = window.__mineTeleopNativeTransportState || { negotiated: false, path: 'none', epoch: 0, revision: 0, selecting: false, qualifying: false, feedback: {} };
    window.__mineTeleopNativeTransportState = nativeTransportView;
    let nativeVideoHealth = {
      ready: false,
      sample_healthy: false,
      transient: false,
      reason: 'waiting_for_native_media',
      missing: [],
      cameras: [],
      bad_sample_revision: 0,
      brake_sample_revision: 0
    };
    let nativeEventCursor = 0;
    let nativeStateSeq = 0;
    let nativeTransportRevision = 0;
    let nativeMediaStatusSeq = 0;
    let configuredCameraKey = '';
    let lastNativeIntentHeartbeatMs = 0;

    if (typeof advertisedCodecs === 'function') {
      advertisedCodecs = function() { return ['h264']; };
    }
    if (typeof collectMetrics === 'function') {
      collectMetrics = async function() {};
    }
    if (typeof refreshVehicles === 'function') {
      const origRefreshVehicles = refreshVehicles;
      refreshVehicles = async function() {
        if (polling && nativeTransportView.negotiated) return;
        return origRefreshVehicles();
      };
    }
    if (typeof controlTransportActor !== 'undefined' && controlTransportActor) {
      try { controlTransportActor.retire(); } catch (_) {}
    }
    if (typeof controlTransportScheduler !== 'undefined' && controlTransportScheduler) {
      controlTransportScheduler.tick = function() {};
      controlTransportScheduler.request = function() {};
    }
    if (typeof emergencyStopScheduler !== 'undefined' && emergencyStopScheduler) {
      emergencyStopScheduler.tick = function() {};
      emergencyStopScheduler.request = function() {};
    }
    if (typeof controlTransportCourier !== 'undefined' && controlTransportCourier) {
      controlTransportCourier.negotiated = function() { return Boolean(nativeTransportView.negotiated); };
      controlTransportCourier.activePath = function() { return String(nativeTransportView.path || 'none'); };
      controlTransportCourier.epoch = function() { return Number(nativeTransportView.epoch || 0); };
      controlTransportCourier.feedback = function() { return nativeTransportView.feedback || {}; };
      controlTransportCourier.tick = async function() {};
    }

    if (bootCaps.background_window === true && typeof window.removeEventListener === 'function' &&
        typeof neutralizeInput === 'function') {
      window.removeEventListener('blur', neutralizeInput);
    }

    if (typeof driverCriticalVideoHealth === 'function') {
      driverCriticalVideoHealth = function() {
        if (typeof mockControlDiagnosticReady === 'function' && mockControlDiagnosticReady()) {
          return recordCriticalVideoHealth({
            required: false,
            ready: false,
            sample_healthy: false,
            assessed: false,
            reason: 'mock_control_diagnostic_no_video',
            missing: [],
            cameras: [],
            bad_sample_revision: 0,
            brake_sample_revision: 0
          }, null);
        }
        const profile = controlProfileState.effectiveProfile;
        const staleMs = profile
            ? profile.critical_camera_stale_brake_ms
            : (vehicleHardLimits.default_critical_camera_stale_brake_ms || 500);
        return recordCriticalVideoHealth(nativeVideoHealth, staleMs);
      };
    }

    if (typeof closeRealtimeSession === 'function') {
      const origClose = closeRealtimeSession;
      closeRealtimeSession = function() {
        const gen = origClose();
        nativeTransportView = { negotiated: false, path: 'none', epoch: 0, revision: 0, selecting: false, qualifying: false, feedback: {} };
        window.__mineTeleopNativeTransportState = nativeTransportView;
        nativeVideoHealth = {
          ready: false,
          sample_healthy: false,
          transient: false,
          reason: 'session_closed',
          missing: [],
          cameras: [],
          bad_sample_revision: 0,
          brake_sample_revision: 0
        };
        nativeEventCursor = 0;
        nativeStateSeq = 0;
        nativeTransportRevision = 0;
        nativeMediaStatusSeq = 0;
        configuredCameraKey = '';
        nativeCameraStates.clear();
        lastSignature = '';
        schedulePublish();
        return gen;
      };
    }

    function syncNativeCameraTiles(cameraIds, healthCameras) {
      if (!Array.isArray(cameraIds) || cameraIds.length === 0) return;
      const key = cameraIds.join(',');
      if (key !== configuredCameraKey) {
        configuredCameraKey = key;
        if (typeof emptyStage !== 'undefined' && emptyStage && emptyStage.isConnected) {
          emptyStage.remove();
        }
        cameraView.configure(cameraIds);
      }
      const statusByCam = new Map();
      const dimByCam = new Map();
      if (Array.isArray(healthCameras)) {
        for (const c of healthCameras) {
          if (c && c.camera_id) {
            statusByCam.set(c.camera_id, c.healthy ? 'live' : (c.decoded > 0 ? 'stale' : 'waiting'));
            if (Number(c.frame_width) > 0 && Number(c.frame_height) > 0) {
              dimByCam.set(c.camera_id, [Number(c.frame_width), Number(c.frame_height)]);
            }
          }
        }
      }
      let changed = false;
      for (const id of cameraIds) {
        const st = statusByCam.get(id) || 'waiting';
        if (nativeCameraStates.get(id) !== st) {
          nativeCameraStates.set(id, st);
          changed = true;
        }
        const box = document.getElementById('camera-' + id);
        if (box) {
          const vid = box.querySelector('video');
          if (vid && vid.style.display !== 'none') vid.style.display = 'none';
          const dims = dimByCam.get(id);
          if (dims) {
            const fw = String(dims[0]), fh = String(dims[1]);
            if (box.dataset.frameWidth !== fw || box.dataset.frameHeight !== fh) {
              box.dataset.frameWidth = fw;
              box.dataset.frameHeight = fh;
              changed = true;
            }
          }
          const ph = box.querySelector('.camera-placeholder');
          if (box.dataset.state !== st) {
            box.dataset.state = st;
            if (ph) {
              ph.textContent = st === 'live' ? '' : (st === 'stale' ? '画面短暂中断' : '等待原生视频');
              ph.hidden = st === 'live';
            }
            changed = true;
          }
        }
      }
      if (changed) {
        lastSignature = '';
        schedulePublish();
      }
)JS",
R"JS(
    }

    if (typeof pollSignaling === 'function') {
      pollSignaling = async function(generation) {
        const controller = new AbortController();
        signalingPollAbort = controller;
        nativeEventCursor = 0;
        nativeStateSeq = 0;
        nativeTransportRevision = 0;
        nativeMediaStatusSeq = 0;
        configuredCameraKey = '';
        lastNativeIntentHeartbeatMs = 0;
        nativeCameraStates.clear();

        const proxyPeer = {
          connectionState: 'connecting',
          close() { this.connectionState = 'closed'; }
        };
        const proxyChannel = {
          readyState: 'connecting',
          bufferedAmount: 0,
          send(bytes) {
            fetch('/api/desktop/native-dc-send', {
              method: 'POST',
              headers: { 'Content-Type': 'application/json' },
              body: JSON.stringify({ payload: String(bytes) })
            }).catch(() => {});
          },
          close() { this.readyState = 'closed'; }
        };
        peer = proxyPeer;
        controlChannel = proxyChannel;

        // Immediately establish UI ownership epoch in DriverConsoleRuntime so the C++ courier starts ticking.
        send({}, false).catch(() => {});

        while (polling && generation === signalingGeneration) {
          try {
            const ns = await get(
                '/api/desktop/native-state?since_seq=' + nativeEventCursor,
                controller.signal);
            if (generation !== signalingGeneration) break;
            if (Number.isSafeInteger(ns.state_seq) && ns.state_seq > nativeStateSeq) {
              nativeStateSeq = ns.state_seq;
            }

            if (ns.media_negotiation_id) {
              mediaOfferScope = { id: String(ns.media_negotiation_id), ufrags: [] };
              mediaHasOffer = true;
            }
            proxyPeer.connectionState = String(ns.peer_connection_state || 'connecting');
            proxyChannel.readyState = String(ns.data_channel_ready_state || 'closed');

            if (ns.video_health && typeof ns.video_health === 'object') {
              nativeVideoHealth = ns.video_health;
            }
            syncNativeCameraTiles(ns.camera_ids || [], nativeVideoHealth.cameras || []);

            if (ns.media_status_seq && Number(ns.media_status_seq) > nativeMediaStatusSeq) {
              nativeMediaStatusSeq = Number(ns.media_status_seq);
              if (ns.media_status) applyMediaStatus(ns.media_status);
            }

            let boundaryTriggered = false;
            if (ns.transport && typeof ns.transport === 'object') {
              const nextRev = Number(ns.transport.revision || 0);
              nativeTransportView = {
                negotiated: Boolean(ns.transport.negotiated),
                path: String(ns.transport.active_path || 'none'),
                epoch: Number(ns.transport.epoch || 0),
                revision: nextRev,
                selecting: Boolean(ns.transport.selecting),
                qualifying: Boolean(ns.transport.qualifying),
                feedback: ns.transport.feedback || nativeTransportView.feedback || {}
              };
              window.__mineTeleopNativeTransportState = nativeTransportView;
              if (Number.isSafeInteger(nextRev) && nextRev > nativeTransportRevision) {
                nativeTransportRevision = nextRev;
                boundaryTriggered = true;
                clearControlInput(false, 'control_transport_boundary', true);
                lastNativeIntentSnapshot = '';
              }
            }

            if (Array.isArray(ns.events)) {
              for (const item of ns.events) {
                if (!item || typeof item !== 'object') continue;
                const seq = Number(item.seq || 0);
                if (seq > nativeEventCursor) nativeEventCursor = seq;
                if (item.feedback && typeof item.feedback === 'object') {
                  nativeTransportView = { ...nativeTransportView, feedback: item.feedback };
                  window.__mineTeleopNativeTransportState = nativeTransportView;
                }
                if (item.message && typeof item.message === 'object') {
                  applyVehicleControlMessage(item.message, Boolean(item.feedback_verified));
                }
              }
              if (ns.transport && ns.transport.feedback) {
                nativeTransportView = { ...nativeTransportView, feedback: ns.transport.feedback };
                window.__mineTeleopNativeTransportState = nativeTransportView;
              }
            }

            if (proxyChannel.readyState === 'open') {
              webrtcLabel.textContent = '原生控制链路已连接';
            } else if (nativeTransportView.negotiated && nativeTransportView.path === 'wss') {
              webrtcLabel.textContent = '云端控制备份链路';
            } else if (proxyPeer.connectionState === 'connecting' || proxyPeer.connectionState === 'new') {
              webrtcLabel.textContent = '正在建立原生媒体与控制链路';
            }

            if (ns.metrics && typeof ns.metrics === 'object') {
              latestMetrics = ns.metrics;
              const streamCount = Array.isArray(ns.metrics.streams) ? ns.metrics.streams.length : 0;
              if (!vcuHandshake.issue_code) {
                statusPanel.textContent =
                    (ns.metrics.connection_state || '等待连接') + ' · ' + streamCount +
                    ' 路原生视频 (' + (ns.decoder || 'hw') + ') · 控制 RTT ' +
                    formatMetric(ns.metrics.media_transport_rtt_ms, 1, ' ms') + ' · ' +
                    (ns.metrics.connection_method || 'unknown');
              }
            }
            if (typeof maybeAutoSubmitInitialControlProfile === 'function') {
              maybeAutoSubmitInitialControlProfile();
            }
            if (typeof sendPendingControlProfile === 'function') {
              sendPendingControlProfile();
            }
            renderMonitoring();

            if (!document.hidden && !safeLogoutAttempt && boundaryTriggered) {
              await refreshControlIntent().catch(() => {});
            }
            await new Promise(r => {
              let settled = false;
              const finish = () => {
                if (settled) return;
                settled = true;
                if (window.__mineTeleopNativePollWake === finish) {
                  window.__mineTeleopNativePollWake = null;
                }
                r();
              };
              window.__mineTeleopNativePollWake = finish;
              setTimeout(finish, 20);
            });
          } catch (e) {
            if (generation !== signalingGeneration || e.name === 'AbortError') break;
            const failedScope = pageReleaseScope();
            closeRealtimeSession();
            controlAuthorityLost = true;
            webrtcLabel.textContent = '控制权或原生会话中断';
            statusPanel.textContent = '原生状态同步失败，已停止驾驶命令: ' + e.message;
            post('/api/end-session', safeLogoutReleaseBody(failedScope, 'native_state_poll_failed')).catch(() => {});
            clientLog('native_state_poll_failed', { error: e.message });
            renderMonitoring();
            break;
          }
        }
        if (signalingPollAbort === controller) signalingPollAbort = null;
      };
    }
  }
})();
)JS",
};

constexpr std::string_view kDesktopPrebridgeJs = R"JS(
(() => {
  const bootCaps = window.__MINE_TELEOP_DESKTOP_CAPS__ || {};
  if (bootCaps.video_backend !== 'native' || bootCaps.native_receiver_compiled !== true) return;
  window.__mineTeleopNativeTransportState = {
    negotiated: false,
    path: 'none',
    epoch: 0,
    revision: 0,
    selecting: false,
    qualifying: false,
    feedback: {}
  };
  const noopScheduler = Object.freeze({
    request: function() {},
    tick: function() {}
  });
  if (typeof window.MineTeleopControlTransport === 'object' && window.MineTeleopControlTransport) {
    window.MineTeleopControlTransport = Object.freeze(Object.assign(
      {},
      window.MineTeleopControlTransport,
      { createTickScheduler: function() { return noopScheduler; } }
    ));
  }
  const nativeCourier = Object.freeze({
    tick: async function() {},
    receive: function() { return false; },
    cancelStaleRequest: function() {},
    negotiated: function() { return Boolean(window.__mineTeleopNativeTransportState.negotiated); },
    activePath: function() { return String(window.__mineTeleopNativeTransportState.path || 'none'); },
    epoch: function() { return Number(window.__mineTeleopNativeTransportState.epoch || 0); },
    feedback: function() { return window.__mineTeleopNativeTransportState.feedback || {}; }
  });
  const nativeEmergencyCourier = Object.freeze({
    tick: async function() {},
    receive: function() { return false; },
    cancelStaleRequest: function() {}
  });
  window.MineTeleopControlWorker = Object.freeze({
    create: function() {
      return Object.freeze({
        adopt: function(raw) { return raw; },
        createCourier: function() { return nativeCourier; },
        createEmergencyCourier: function() { return nativeEmergencyCourier; },
        retire: function() {}
      });
    },
    workerMain: function() {}
  });
})();
)JS";

std::string desktop_prebridge_javascript() {
  return std::string(kDesktopPrebridgeJs);
}

std::string desktop_bridge_javascript() {
  std::string out;
  out.reserve(24576);
  for (const auto part : kDesktopBridgeJsParts) {
    out.append(part);
  }
  return out;
}

std::string env_value(const char* name) {
#if defined(_WIN32)
  char* buf = nullptr;
  std::size_t len = 0;
  if (_dupenv_s(&buf, &len, name) != 0 || buf == nullptr) return {};
  std::string out(buf);
  std::free(buf);
  return out;
#else
  const char* raw = std::getenv(name);
  return raw != nullptr ? std::string(raw) : std::string{};
#endif
}

void set_env_var(const char* name, const std::string& value) {
#if defined(_WIN32)
  _putenv_s(name, value.c_str());
#else
  ::setenv(name, value.c_str(), 1);
#endif
}

void unset_env_var(const char* name) {
#if defined(_WIN32)
  _putenv_s(name, "");
#else
  ::unsetenv(name);
#endif
}

std::filesystem::path resolve_current_executable_path(const char* fallback) {
  std::error_code ec;
  if (fallback != nullptr && fallback[0] != '\0') {
    const std::filesystem::path candidate(fallback);
    if (candidate.has_parent_path() && std::filesystem::exists(candidate, ec)) {
      const auto canon = std::filesystem::weakly_canonical(candidate, ec);
      if (!ec && !canon.empty()) return canon;
    }
  }
#if defined(__APPLE__)
  std::uint32_t size = 0;
  _NSGetExecutablePath(nullptr, &size);
  if (size > 0) {
    std::string buf(size, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
      const std::filesystem::path os_path(buf.c_str());
      const auto canon = std::filesystem::weakly_canonical(os_path, ec);
      if (!ec && !canon.empty()) return canon;
      return os_path;
    }
  }
#elif defined(_WIN32)
  std::wstring wbuf(4096, L'\0');
  const DWORD len = GetModuleFileNameW(nullptr, wbuf.data(), static_cast<DWORD>(wbuf.size()));
  if (len > 0 && len < wbuf.size()) {
    wbuf.resize(len);
    const std::filesystem::path os_path(wbuf);
    const auto canon = std::filesystem::weakly_canonical(os_path, ec);
    if (!ec && !canon.empty()) return canon;
    return os_path;
  }
#endif
  if (fallback != nullptr && fallback[0] != '\0') {
    const auto abs = std::filesystem::weakly_canonical(fallback, ec);
    if (!ec && !abs.empty()) return abs;
    return std::filesystem::path(fallback);
  }
  return {};
}

std::filesystem::path user_desktop_data_dir() {
#if defined(__APPLE__)
  const auto home = env_value("HOME");
  if (!home.empty()) {
    return std::filesystem::path(home) / "Library" / "Application Support" / "MineTeleop";
  }
#elif defined(_WIN32)
  const auto local_app_data = env_value("LOCALAPPDATA");
  if (!local_app_data.empty()) {
    return std::filesystem::path(local_app_data) / "MineTeleop";
  }
#endif
  return std::filesystem::temp_directory_path() / "MineTeleop";
}

std::filesystem::path user_desktop_log_dir() {
#if defined(__APPLE__)
  const auto home = env_value("HOME");
  if (!home.empty()) {
    return std::filesystem::path(home) / "Library" / "Logs" / "MineTeleop";
  }
#elif defined(_WIN32)
  const auto local_app_data = env_value("LOCALAPPDATA");
  if (!local_app_data.empty()) {
    return std::filesystem::path(local_app_data) / "MineTeleop" / "logs";
  }
#endif
  return user_desktop_data_dir() / "logs";
}

std::filesystem::path user_desktop_cache_dir() {
#if defined(__APPLE__)
  const auto home = env_value("HOME");
  if (!home.empty()) {
    return std::filesystem::path(home) / "Library" / "Caches" / "MineTeleop";
  }
#endif
  return user_desktop_data_dir() / "cache";
}

std::filesystem::path user_desktop_settings_path() {
  return user_desktop_data_dir() / "desktop-settings.json";
}

bool is_allowed_desktop_signaling_url(std::string_view url) {
  if (url.starts_with("wss://") || url.starts_with("https://")) return true;
  for (std::string_view prefix : {
           "ws://127.0.0.1",
           "ws://localhost",
           "ws://[::1]",
           "http://127.0.0.1",
           "http://localhost",
           "http://[::1]",
       }) {
    if (url.starts_with(prefix)) {
      if (url.size() == prefix.size()) return true;
      const char next = url[prefix.size()];
      if (next == ':' || next == '/') return true;
    }
  }
  return false;
}

std::string load_saved_signaling_url() {
  std::error_code ec;
  const auto path = user_desktop_settings_path();
  if (!std::filesystem::is_regular_file(path, ec)) return {};
  std::ifstream in(path);
  if (!in.is_open()) return {};
  const auto doc = Json::parse(in, nullptr, false);
  if (doc.is_discarded() || !doc.is_object()) return {};
  return doc.value("signaling_url", "");
}

void save_signaling_url_setting(const std::string& signaling_url) {
  std::error_code ec;
  const auto path = user_desktop_settings_path();
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) return;
  std::ofstream out(path, std::ios::trunc);
  if (!out.is_open()) return;
  out << Json{{"signaling_url", signaling_url}}.dump(2) << '\n';
}

std::filesystem::path ensure_writable_log_path(
    const std::filesystem::path& configured,
    const std::filesystem::path& exe_path) {
  if (configured.empty()) return configured;
  std::error_code ec;
  const std::string exe_str = exe_path.string();
  const bool inside_macos_app = exe_str.find(".app/Contents/MacOS") != std::string::npos;
  if (!inside_macos_app) {
    const auto parent =
        configured.has_parent_path() ? configured.parent_path() : std::filesystem::current_path(ec);
    std::filesystem::create_directories(parent, ec);
    if (!ec) {
      const auto probe = parent / ".mine_teleop_write_probe";
      std::ofstream test_out(probe, std::ios::app);
      if (test_out.is_open()) {
        test_out.close();
        std::filesystem::remove(probe, ec);
        return configured;
      }
    }
  }
  const auto fallback_dir = user_desktop_log_dir();
  std::filesystem::create_directories(fallback_dir, ec);
  const auto filename = configured.has_filename()
      ? configured.filename()
      : std::filesystem::path("control-browser-events.jsonl");
  return fallback_dir / filename;
}

void configure_desktop_runtime_environment(const std::filesystem::path& exe_path) {
  constexpr const char* kDefaultNoProxy =
      "127.0.0.1,localhost,::1,192.168.0.0/16,10.0.0.0/8,172.16.0.0/12";
  if (env_value("NO_PROXY").empty()) set_env_var("NO_PROXY", kDefaultNoProxy);
  if (env_value("no_proxy").empty()) set_env_var("no_proxy", kDefaultNoProxy);
  if (env_value("MINE_TELEOP_KEEP_SYSTEM_PROXY") != "1") {
    for (const char* proxy_var :
         {"http_proxy", "https_proxy", "all_proxy", "HTTP_PROXY", "HTTPS_PROXY", "ALL_PROXY"}) {
      unset_env_var(proxy_var);
    }
  }
#if defined(_WIN32)
  if (env_value("WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS").empty()) {
    set_env_var(
        "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS",
        "--disable-background-timer-throttling "
        "--disable-renderer-backgrounding "
        "--disable-backgrounding-occluded-windows "
        "--disable-features=CalculateNativeWinOcclusion");
  }
#endif

  if (!env_value("GST_PLUGIN_PATH_1_0").empty() || !env_value("GST_PLUGIN_PATH").empty()) {
    return;
  }

  std::error_code ec;
  const auto exe_dir = exe_path.empty() ? std::filesystem::current_path(ec) : exe_path.parent_path();

#if defined(__APPLE__)
  const auto bundled_plugins = (exe_dir / "../Resources/gstreamer-plugins").lexically_normal();
  if (std::filesystem::is_directory(bundled_plugins, ec)) {
    set_env_var("GST_PLUGIN_SYSTEM_PATH_1_0", "");
    set_env_var("GST_PLUGIN_PATH_1_0", bundled_plugins.string());
    const auto bundled_scanner = (exe_dir / "gst-plugin-scanner").lexically_normal();
    if (std::filesystem::is_regular_file(bundled_scanner, ec)) {
      set_env_var("GST_PLUGIN_SCANNER", bundled_scanner.string());
    }
    const auto cache_dir = user_desktop_cache_dir();
    std::filesystem::create_directories(cache_dir, ec);
    if (!ec) {
      set_env_var("GST_REGISTRY_1_0", (cache_dir / "gstreamer-registry-arm64.bin").string());
    }
    return;
  }

  const std::string dev_deps = !env_value("MINE_TELEOP_MACOS_GST_DEPS").empty()
      ? env_value("MINE_TELEOP_MACOS_GST_DEPS")
      : "/Volumes/SystemDisk/Workspace/mine-teleop-artifacts/mac-receiver-ab-20261027/deps";
  const std::filesystem::path dev_plugins = std::filesystem::path(dev_deps) / "selected-plugins";
  if (std::filesystem::is_directory(dev_plugins, ec)) {
    set_env_var("GST_PLUGIN_SYSTEM_PATH_1_0", "");
    set_env_var("GST_PLUGIN_PATH_1_0", dev_plugins.string());
    return;
  }

  for (const char* sys_plugins : {
           "/Library/Frameworks/GStreamer.framework/Versions/1.0/lib/gstreamer-1.0",
           "/opt/homebrew/lib/gstreamer-1.0",
       }) {
    if (std::filesystem::is_directory(sys_plugins, ec)) {
      set_env_var("GST_PLUGIN_SYSTEM_PATH_1_0", sys_plugins);
      return;
    }
  }
#elif defined(_WIN32)
  std::vector<std::filesystem::path> gst_roots{
      exe_dir,
      (exe_dir / "..").lexically_normal(),
  };
  for (const char* env_root : {"GSTREAMER_1_0_ROOT_MSVC_X86_64", "GSTREAMER_1_0_ROOT_X86_64"}) {
    const auto val = env_value(env_root);
    if (!val.empty()) gst_roots.emplace_back(val);
  }
  gst_roots.emplace_back("C:\\gstreamer\\1.0\\msvc_x86_64");

  for (const auto& root : gst_roots) {
    const auto plugins = root / "lib" / "gstreamer-1.0";
    if (!std::filesystem::is_directory(plugins, ec)) continue;
    const auto bin_dir = std::filesystem::is_regular_file(root / "gstreamer-1.0-0.dll", ec)
        ? root
        : (std::filesystem::is_directory(root / "bin", ec) ? (root / "bin") : root);
    const std::string cur_path = env_value("PATH");
    set_env_var("PATH", bin_dir.string() + ";" + cur_path);
    set_env_var("GST_PLUGIN_SYSTEM_PATH_1_0", plugins.string());
    set_env_var("GST_PLUGIN_PATH_1_0", plugins.string());
    const auto gio_modules = root / "lib" / "gio" / "modules";
    if (std::filesystem::is_directory(gio_modules, ec) && env_value("GIO_EXTRA_MODULES").empty()) {
      set_env_var("GIO_EXTRA_MODULES", gio_modules.string());
    }
    for (const auto& scanner : {
             root / "gst-plugin-scanner.exe",
             root / "libexec" / "gstreamer-1.0" / "gst-plugin-scanner.exe",
         }) {
      if (std::filesystem::is_regular_file(scanner, ec)) {
        set_env_var("GST_PLUGIN_SCANNER", scanner.string());
        break;
      }
    }
    const auto cache_dir = user_desktop_cache_dir();
    std::filesystem::create_directories(cache_dir, ec);
    if (!ec) {
      set_env_var("GST_REGISTRY_1_0", (cache_dir / "gstreamer-registry-x64.bin").string());
    }
    return;
  }
#endif
}

std::filesystem::path find_repo_or_bundle_config(const std::filesystem::path& exe_dir) {
  const std::vector<std::filesystem::path> candidates{
      exe_dir / "config" / "driver-console.yaml",
      exe_dir / ".." / "config" / "driver-console.yaml",
      exe_dir / ".." / "Resources" / "config" / "driver-console.yaml",
      exe_dir / "configs" / "driver-console.dev.yaml",
      exe_dir / ".." / "configs" / "driver-console.dev.yaml",
      std::filesystem::current_path() / "configs" / "driver-console.dev.yaml",
  };
  for (const auto& candidate : candidates) {
    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec)) {
      return std::filesystem::weakly_canonical(candidate, ec);
    }
  }
  return std::filesystem::path("configs") / "driver-console.dev.yaml";
}

std::filesystem::path resolve_visual_assets_fallback(
    const std::filesystem::path& configured,
    const char* executable) {
  std::error_code ec;
  if (!configured.empty() && std::filesystem::is_directory(configured, ec)) {
    return configured;
  }
  const auto resolved_exe = resolve_current_executable_path(executable);
  if (!resolved_exe.empty()) {
    const auto exe_dir = resolved_exe.parent_path();
    for (const auto& candidate : {
             exe_dir / "assets",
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
  const std::filesystem::path root(config.visual_assets_root);
  const auto manifest = root / config.scene_manifest;
  const auto glb = root / "models/haul-truck/haul-truck.glb";
  const auto scene_js = root / "scene.js";
  return std::filesystem::is_regular_file(manifest, ec) &&
      std::filesystem::is_regular_file(glb, ec) &&
      std::filesystem::is_regular_file(scene_js, ec);
}

#if defined(MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER)
void ensure_gstreamer_initialized() {
  static std::once_flag once;
  std::call_once(once, [] {
#if defined(_WIN32)
    _putenv_s("GST_REGISTRY_FORK", "no");
#else
    ::setenv("GST_REGISTRY_FORK", "no", 1);
#endif
    gst_init(nullptr, nullptr);
  });
}

bool gst_factory_available(const char* name) {
  auto* factory = gst_element_factory_find(name);
  if (!factory) return false;
  gst_object_unref(factory);
  return true;
}

std::string resolve_native_h264_decoder(std::string_view requested) {
  ensure_gstreamer_initialized();
  if (!requested.empty() && requested != "auto") {
    static_cast<void>(detail::low_latency_decoder_stage(requested));
    const std::string name(requested);
    if (!gst_factory_available(name.c_str())) {
      throw std::runtime_error("requested GStreamer decoder is unavailable: " + name);
    }
    return name;
  }
#if defined(__APPLE__)
  constexpr const char* kCandidates[] = {"vtdec_hw", "vtdec", "avdec_h264", "openh264dec"};
#elif defined(_WIN32)
  constexpr const char* kCandidates[] = {"d3d11h264dec", "d3d12h264dec", "avdec_h264", "openh264dec"};
#else
  constexpr const char* kCandidates[] = {"nvv4l2decoder", "vah264dec", "vaapih264dec", "avdec_h264", "openh264dec"};
#endif
  for (const char* candidate : kCandidates) {
    if (gst_factory_available(candidate)) return candidate;
  }
  throw std::runtime_error("no usable GStreamer H.264 decoder plugin found");
}

#if !GST_CHECK_VERSION(1, 28, 0)
bool selected_pair_is_direct_udp(const Json& pair) {
  if (!pair.is_object()) return false;
  return detail::native_direct_udp_candidate(
             pair.value("local_type", ""), pair.value("local_transport", "")) &&
      detail::native_direct_udp_candidate(
          pair.value("remote_type", ""), pair.value("remote_transport", ""));
}
#endif
#endif

}  // namespace

struct DesktopClientHost::NativeSessionManager {
#if defined(MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER)
  struct QueuedStatusEvent {
    std::uint64_t seq{0};
    bool feedback_verified{false};
    Json feedback;
    Json message;
  };

  struct CameraTrackState {
    std::uint64_t last_fps_decoded{0};
    double last_fps_sample_ms{0.0};
    int fps{0};
    bool admitted{false};
    bool prev_healthy{false};
    int consecutive_anomalies{0};
  };

  struct SessionContext {
    std::shared_ptr<DriverConsoleRuntime> runtime;
    std::string session_id;
    std::uint64_t session_generation{0};
    std::string vehicle_id;
    std::string decoder;
    std::string ice_policy;
    std::string control_transport_mode;
    std::vector<std::uintptr_t> window_handles;
    bool display_enabled{false};

    mutable std::mutex mutex;
    mutable std::condition_variable state_cv;
    std::uint64_t state_wake_seq{1};
    std::shared_ptr<bench::Receiver> receiver;
    std::string media_negotiation_id;
    std::vector<std::string> camera_ids;
    Json media_status = Json::object();
    std::uint64_t media_status_seq{0};
    std::string peer_connection_state{"connecting"};
    std::string data_channel_ready_state{"closed"};
    bool direct_udp{false};
    bool vehicle_profile_active{false};
    Json dc_send_stats = Json::object();
    Json transport_view{
        {"negotiated", false},
        {"active_path", "none"},
        {"epoch", 0},
        {"revision", 0},
        {"selecting", false},
        {"qualifying", false},
        {"feedback", Json::object()},
    };
    Json video_health{
        {"ready", false},
        {"sample_healthy", false},
        {"transient", false},
        {"reason", "waiting_for_offer"},
        {"bad_sample_revision", 0},
        {"brake_sample_revision", 0},
        {"missing", Json::array()},
        {"cameras", Json::array()},
    };
    Json latest_metrics{
        {"connection_state", "connecting"},
        {"connection_method", "unknown"},
        {"turn_in_use", false},
        {"streams", Json::array()},
    };
    std::deque<QueuedStatusEvent> events;
    std::uint64_t next_event_seq{1};
    std::string last_error;

    std::atomic<bool> signaling_done{false};
    std::atomic<bool> courier_done{false};
    std::jthread signaling_thread;
    std::jthread courier_thread;

    void notify_state_locked() noexcept {
      ++state_wake_seq;
      state_cv.notify_all();
    }

    void push_event_locked(Json message, bool verified, Json feedback = Json::object()) {
      if (message.is_object()) {
        if (message.contains("session_control_profile") &&
            message.at("session_control_profile").is_object()) {
          vehicle_profile_active =
              message.at("session_control_profile").value("active", false);
        } else if (message.value("event", "") == "session_control_profile_status" &&
                   message.contains("accepted") && message.at("accepted").is_boolean()) {
          vehicle_profile_active = message.at("accepted").get<bool>();
        }
      }
      const std::uint64_t seq = next_event_seq++;
      if (events.size() >= 512) events.pop_front();
      events.push_back(QueuedStatusEvent{
          seq, verified, std::move(feedback), std::move(message)});
      notify_state_locked();
    }
  };

  mutable std::mutex manager_mutex;
  std::shared_ptr<SessionContext> current;

  void start_session(
      std::shared_ptr<DriverConsoleRuntime> runtime,
      const DesktopClientOptions& options,
      std::vector<std::uintptr_t> handles,
      std::string session_id,
      std::uint64_t session_generation,
      std::string vehicle_id) {
    stop_and_join();
    const std::string decoder = resolve_native_h264_decoder(options.decoder);

    auto ctx = std::make_shared<SessionContext>();
    ctx->runtime = std::move(runtime);
    ctx->session_id = std::move(session_id);
    ctx->session_generation = session_generation;
    ctx->vehicle_id = std::move(vehicle_id);
    ctx->decoder = decoder;
    ctx->ice_policy = options.ice_transport_policy;
    ctx->control_transport_mode = options.control_transport_mode;
    ctx->window_handles = std::move(handles);
    ctx->display_enabled = !options.headless_video && !ctx->window_handles.empty();

    ctx->signaling_thread = std::jthread([ctx](std::stop_token stop) {
      run_signaling(ctx, stop);
      ctx->signaling_done.store(true);
      std::lock_guard lock(ctx->mutex);
      ctx->notify_state_locked();
    });
    ctx->courier_thread = std::jthread([ctx](std::stop_token stop) {
      run_courier(ctx, stop);
      ctx->courier_done.store(true);
      std::lock_guard lock(ctx->mutex);
      ctx->notify_state_locked();
    });

    std::lock_guard lock(manager_mutex);
    current = std::move(ctx);
  }

  void request_stop() noexcept {
    std::shared_ptr<SessionContext> ctx;
    {
      std::lock_guard lock(manager_mutex);
      ctx = current;
    }
    if (!ctx) return;
    ctx->signaling_thread.request_stop();
    ctx->courier_thread.request_stop();
    {
      std::lock_guard lock(ctx->mutex);
      ctx->notify_state_locked();
    }
  }

  bool is_active() const noexcept {
    std::shared_ptr<SessionContext> ctx;
    {
      std::lock_guard lock(manager_mutex);
      ctx = current;
    }
    if (!ctx) return false;
    return !ctx->signaling_done.load() || !ctx->courier_done.load();
  }

  void stop_and_join() noexcept {
    std::shared_ptr<SessionContext> ctx;
    {
      std::lock_guard lock(manager_mutex);
      ctx = std::move(current);
    }
    if (!ctx) return;
    ctx->signaling_thread.request_stop();
    ctx->courier_thread.request_stop();
    {
      std::lock_guard lock(ctx->mutex);
      ctx->notify_state_locked();
    }
    if (ctx->signaling_thread.joinable()) ctx->signaling_thread.join();
    if (ctx->courier_thread.joinable()) ctx->courier_thread.join();
    std::shared_ptr<bench::Receiver> rx;
    {
      std::lock_guard lock(ctx->mutex);
      rx = std::move(ctx->receiver);
    }
    if (rx) {
      try {
        rx->stop();
      } catch (...) {
      }
    }
  }

  bool send_raw_datachannel(const std::string& payload) {
    std::shared_ptr<SessionContext> ctx;
    {
      std::lock_guard lock(manager_mutex);
      ctx = current;
    }
    if (!ctx) return false;
    std::shared_ptr<bench::Receiver> rx;
    {
      std::lock_guard lock(ctx->mutex);
      rx = ctx->receiver;
    }
    if (!rx || !rx->control_channel()) return false;
    return rx->control_channel()->send(payload);
  }

  Json snapshot(std::uint64_t since_seq, std::uint64_t since_state_seq, int wait_ms) const {
    std::shared_ptr<SessionContext> ctx;
    {
      std::lock_guard lock(manager_mutex);
      ctx = current;
    }
    if (!ctx) {
      return Json{
          {"active", false},
          {"state_seq", 0},
          {"video_backend", "native"},
          {"peer_connection_state", "closed"},
          {"data_channel_ready_state", "closed"},
          {"events", Json::array()},
      };
    }
    std::unique_lock lock(ctx->mutex);
    const int clamped_wait = std::clamp(wait_ms, 0, 50);
    if (clamped_wait > 0) {
      ctx->state_cv.wait_for(lock, std::chrono::milliseconds(clamped_wait), [&] {
        const bool has_events = !ctx->events.empty() && ctx->events.back().seq > since_seq;
        const bool state_advanced = since_state_seq > 0 && ctx->state_wake_seq > since_state_seq;
        const bool stopped = ctx->signaling_done.load() && ctx->courier_done.load();
        return has_events || state_advanced || stopped;
      });
    }
    Json out_events = Json::array();
    for (const auto& ev : ctx->events) {
      if (ev.seq > since_seq) {
        out_events.push_back(Json{
            {"seq", ev.seq},
            {"feedback_verified", ev.feedback_verified},
            {"feedback", ev.feedback},
            {"message", ev.message},
        });
      }
    }
    return Json{
        {"active", !ctx->signaling_done.load() || !ctx->courier_done.load()},
        {"state_seq", ctx->state_wake_seq},
        {"video_backend", "native"},
        {"session_id", ctx->session_id},
        {"session_generation", ctx->session_generation},
        {"vehicle_id", ctx->vehicle_id},
        {"decoder", ctx->decoder},
        {"display_enabled", ctx->display_enabled},
        {"media_negotiation_id", ctx->media_negotiation_id},
        {"camera_ids", ctx->camera_ids},
        {"peer_connection_state", ctx->peer_connection_state},
        {"data_channel_ready_state", ctx->data_channel_ready_state},
        {"direct_udp", ctx->direct_udp},
        {"dc_send_stats", ctx->dc_send_stats},
        {"transport", ctx->transport_view},
        {"video_health", ctx->video_health},
        {"metrics", ctx->latest_metrics},
        {"media_status", ctx->media_status},
        {"media_status_seq", ctx->media_status_seq},
        {"events", std::move(out_events)},
        {"last_error", ctx->last_error},
    };
  }

  static void run_signaling(const std::shared_ptr<SessionContext>& ctx, std::stop_token stop) {
    std::shared_ptr<bench::Receiver> active_rx;
    auto cleanup_rx = [&]() noexcept {
      std::shared_ptr<bench::Receiver> to_stop;
      {
        std::lock_guard lock(ctx->mutex);
        to_stop = std::move(ctx->receiver);
      }
      if (to_stop) {
        try {
          to_stop->stop();
        } catch (...) {
        }
      }
      if (active_rx && active_rx != to_stop) {
        try {
          active_rx->stop();
        } catch (...) {
        }
      }
      active_rx.reset();
    };

    try {
      Json ice_servers = Json::array();
      try {
        ice_servers = ctx->runtime->ice_servers().value("ice_servers", Json::array());
      } catch (...) {
      }
      static_cast<void>(ctx->runtime->send_media_capabilities({{"codecs", {"h264"}}}));

      std::deque<Json> early_candidates;
      std::string current_negotiation;

      while (!stop.stop_requested()) {
        const auto polled = ctx->runtime->poll_signaling();
        if (stop.stop_requested()) break;
        const auto messages = polled.value("messages", Json::array());
        if (messages.is_array() && !messages.empty()) {
          int latest_offer_idx = -1;
          for (std::size_t i = 0; i < messages.size(); ++i) {
            if (messages[i].value("type", "") == "webrtc_offer") {
              latest_offer_idx = static_cast<int>(i);
            }
          }

          for (std::size_t i = 0; i < messages.size() && !stop.stop_requested(); ++i) {
            const auto& msg = messages[i];
            const auto type = msg.value("type", "");
            const auto payload = msg.value("payload", Json::object());

            if (type == "webrtc_offer") {
              if (static_cast<int>(i) != latest_offer_idx) continue;
              const std::string next_neg = payload.value("media_negotiation_id", "");
              if (next_neg.empty()) continue;

              if (active_rx) {
                {
                  std::lock_guard lock(ctx->mutex);
                  ctx->receiver.reset();
                }
                active_rx->stop();
                active_rx.reset();
              }

              std::vector<std::string> cams;
              if (payload.contains("media_tracks") && payload.at("media_tracks").is_array()) {
                for (const auto& t : payload.at("media_tracks")) {
                  if (t.is_object() && t.contains("camera_id") && t.at("camera_id").is_string()) {
                    const auto cid = t.at("camera_id").get<std::string>();
                    if (!cid.empty()) cams.push_back(cid);
                  }
                }
              }

              bench::Options opts;
              opts.decoder = ctx->decoder;
              opts.collect_frame_events = false;
              opts.jitter_ms = 30;
              opts.ice_servers = payload.value("ice_servers", ice_servers);
              opts.ice_route_mode = (ctx->ice_policy == "relay")
                  ? "relay"
                  : payload.value("ice_route_mode", "all");
              opts.camera_ids = cams;
              if (ctx->display_enabled && !cams.empty() && cams.size() <= ctx->window_handles.size()) {
                opts.display = true;
                opts.window_handles.assign(
                    ctx->window_handles.begin(),
                    ctx->window_handles.begin() + static_cast<std::ptrdiff_t>(cams.size()));
              } else {
                opts.display = false;
              }
              if (payload.value("control_transport_capability", "") ==
                  detail::kControlTransportCapability) {
                opts.courier_wakeup = ctx->runtime->courier_wakeup();
                opts.control_scope = detail::NativeMediaScope{
                    ctx->session_id, ctx->session_generation, next_neg};
              }

              auto next_rx = std::make_shared<bench::Receiver>(opts);
              next_rx->start();
              const std::string sdp_answer = next_rx->answer(payload);

              current_negotiation = next_neg;
              active_rx = next_rx;
              {
                std::lock_guard lock(ctx->mutex);
                ctx->receiver = next_rx;
                ctx->media_negotiation_id = next_neg;
                ctx->camera_ids = cams;
                ctx->peer_connection_state = "connecting";
                ctx->data_channel_ready_state = "connecting";
              }

              static_cast<void>(ctx->runtime->send_webrtc_answer(Json{
                  {"type", "answer"},
                  {"sdp", sdp_answer},
                  {"media_negotiation_id", next_neg},
                  {"source_session_id", ctx->session_id},
                  {"source_control_session_generation", ctx->session_generation},
              }));

              for (const auto& cand : early_candidates) {
                if (cand.value("media_negotiation_id", "") == next_neg) {
                  next_rx->candidate(cand);
                }
              }
              early_candidates.clear();
            } else if (type == "ice_candidate") {
              if (active_rx && payload.value("media_negotiation_id", "") == current_negotiation) {
                active_rx->candidate(payload);
              } else if (early_candidates.size() < 256) {
                early_candidates.push_back(payload);
              }
            } else if (type == "media_status") {
              std::lock_guard lock(ctx->mutex);
              ctx->media_status = payload;
              ++ctx->media_status_seq;
              ctx->notify_state_locked();
            } else if (type == "control_status") {
              std::lock_guard lock(ctx->mutex);
              ctx->push_event_locked(payload, false);
            }
          }
        }
        for (int w = 0; w < 5 && !stop.stop_requested(); ++w) {
          std::this_thread::sleep_for(5ms);
        }
      }
    } catch (const std::exception& error) {
      std::lock_guard lock(ctx->mutex);
      ctx->last_error = error.what();
    } catch (...) {
      std::lock_guard lock(ctx->mutex);
      ctx->last_error = "unknown native signaling error";
    }
    cleanup_rx();
  }

  static void run_courier(const std::shared_ptr<SessionContext>& ctx, std::stop_token stop) {
    std::map<std::string, CameraTrackState> cam_states;
    std::uint64_t bad_revision = 0;
    std::uint64_t brake_revision = 0;
    std::unique_ptr<detail::NativeControlCourier> courier;
    std::optional<detail::NativeCourierScope> courier_scope;
    std::string active_negotiation;
    bool dc_ever_qualified = false;
    std::deque<std::string> courier_inbox;
    std::deque<Json> emergency_results;
    std::uint64_t last_emergency_sent_seq = 0;
    const auto wakeup = ctx->runtime->courier_wakeup();
    auto next_metrics_report = std::chrono::steady_clock::now();

    auto bump_rev = [](std::uint64_t& r) {
      if (r < 9007199254740991ULL) ++r;
    };

    try {
      while (!stop.stop_requested()) {
        std::shared_ptr<bench::Receiver> rx;
        std::string negotiation;
        std::vector<std::string> camera_ids;
        Json media_status;
        bool vehicle_profile_active = false;
        {
          std::lock_guard lock(ctx->mutex);
          rx = ctx->receiver;
          negotiation = ctx->media_negotiation_id;
          camera_ids = ctx->camera_ids;
          media_status = ctx->media_status;
          vehicle_profile_active = ctx->vehicle_profile_active;
        }

        if (!rx || negotiation.empty()) {
          std::this_thread::sleep_for(10ms);
          continue;
        }

        if (negotiation != active_negotiation) {
          active_negotiation = negotiation;
          dc_ever_qualified = false;
          courier.reset();
          courier_scope.reset();
          courier_inbox.clear();
          emergency_results.clear();
          cam_states.clear();
        }

        for (const auto& local_cand : rx->candidates()) {
          try {
            static_cast<void>(ctx->runtime->send_webrtc_ice_candidate(Json{
                {"candidate", local_cand},
                {"media_negotiation_id", negotiation},
                {"source_session_id", ctx->session_id},
                {"source_control_session_generation", ctx->session_generation},
            }));
          } catch (...) {
          }
        }

        rx->check();

        const Json rt_status = ctx->runtime->status(true);
        if (!rt_status.value("connected", false) ||
            rt_status.value("session_id", "") != ctx->session_id ||
            rt_status.value("control_session_generation", std::uint64_t{0}) !=
                ctx->session_generation) {
          break;
        }

        const auto& nc = rt_status.value("native_control", Json::object());
        const std::string owner = nc.value("owner_ui_instance_id", "");
        const std::uint64_t owner_epoch = nc.value("ui_control_epoch", std::uint64_t{0});

        int stale_ms = 500;
        try {
          const auto prof = ctx->runtime->control_profile();
          if (prof.contains("effective_profile") && prof.at("effective_profile").is_object()) {
            stale_ms = prof.at("effective_profile").value("critical_camera_stale_brake_ms", 500);
          }
        } catch (...) {
        }
        stale_ms = std::clamp(stale_ms, 100, 3000);

        const std::string peer_state = rx->peer_connection_state();
        auto* channel = rx->control_channel();
        const bool dc_open = channel != nullptr && channel->ready();
        const Json pair = rx->selected_pair();

        bool is_direct_udp = false;
        if (dc_open && ctx->control_transport_mode != "cloud_only") {
          is_direct_udp = channel->direct_udp();
#if !GST_CHECK_VERSION(1, 28, 0)
          if (!is_direct_udp) {
            is_direct_udp = selected_pair_is_direct_udp(pair);
          }
#endif
        }

        const double now_ms = bench::bench_now_ms();
        const Json track_counters = rx->counters();

        std::unordered_set<std::string> critical_ids;
        bool explicit_zero_critical = false;
        if (media_status.is_object() && media_status.contains("lanes") &&
            media_status.at("lanes").is_array() && !media_status.at("lanes").empty()) {
          for (const auto& lane : media_status.at("lanes")) {
            if (lane.is_object() && lane.value("critical_for_control", false)) {
              const auto cid = lane.value("camera_id", "");
              if (!cid.empty()) critical_ids.insert(cid);
            }
          }
          if (critical_ids.empty()) explicit_zero_critical = true;
        } else {
          for (const auto& cid : camera_ids) critical_ids.insert(cid);
        }

        std::unordered_map<std::string, Json> counter_by_cam;
        if (track_counters.is_array()) {
          for (const auto& item : track_counters) {
            if (item.is_object()) {
              const auto cid = item.value("camera_id", "");
              if (!cid.empty()) counter_by_cam[cid] = item;
            }
          }
        }

        Json health_cameras = Json::array();
        Json metric_streams = Json::array();
        Json missing_cameras = Json::array();
        bool all_critical_healthy = !critical_ids.empty() || explicit_zero_critical;
        bool all_blocked_transient = true;
        bool saw_blocked_critical = false;
        const bool hold_negotiated =
            nc.value("transient_hold", Json::object()).value("negotiated", false);

        for (const auto& cid : camera_ids) {
          auto& st = cam_states[cid];
          const auto found = counter_by_cam.find(cid);
          const std::uint64_t decoded =
              found != counter_by_cam.end() ? found->second.value("decoded", std::uint64_t{0}) : 0;
          const std::uint64_t consumed =
              found != counter_by_cam.end() ? found->second.value("consumed", std::uint64_t{0}) : 0;
          const std::uint64_t drawn =
              found != counter_by_cam.end() ? found->second.value("drawn", std::uint64_t{0}) : 0;
          const double last_consumed_ms =
              found != counter_by_cam.end() ? found->second.value("last_consumed_ms", 0.0) : 0.0;
          const std::uint64_t decode_count =
              found != counter_by_cam.end() ? found->second.value("decode_count", std::uint64_t{0}) : 0;
          const double decode_sum_ms =
              found != counter_by_cam.end() ? found->second.value("decode_sum_ms", 0.0) : 0.0;
          const int frame_width =
              found != counter_by_cam.end() ? found->second.value("frame_width", 0) : 0;
          const int frame_height =
              found != counter_by_cam.end() ? found->second.value("frame_height", 0) : 0;

          if (st.last_fps_sample_ms <= 0.0) {
            st.last_fps_sample_ms = now_ms;
            st.last_fps_decoded = decoded;
          } else if (now_ms - st.last_fps_sample_ms >= 950.0) {
            const double dt = now_ms - st.last_fps_sample_ms;
            const std::uint64_t df = decoded >= st.last_fps_decoded ? (decoded - st.last_fps_decoded) : 0;
            st.fps = dt > 0.0 ? static_cast<int>(std::lround(static_cast<double>(df) * 1000.0 / dt)) : 0;
            st.last_fps_sample_ms = now_ms;
            st.last_fps_decoded = decoded;
          } else if (st.fps == 0 && decoded >= 3) {
            st.fps = 30;
          }

          if (consumed >= 3 && (!ctx->display_enabled || drawn >= 1 || consumed >= 5)) {
            st.admitted = true;
          }

          const double age_ms = last_consumed_ms > 0.0 ? std::max(0.0, now_ms - last_consumed_ms) : 1e9;
          const bool healthy = st.admitted && peer_state == "connected" && age_ms <= static_cast<double>(stale_ms);
          const bool is_critical = critical_ids.contains(cid);

          if (is_critical) {
            if (!healthy) {
              all_critical_healthy = false;
              saw_blocked_critical = true;
              const bool cam_transient =
                  st.admitted && peer_state == "connected" && last_consumed_ms > 0.0;
              if (!cam_transient) all_blocked_transient = false;
              if (!st.admitted) missing_cameras.push_back(cid);
              if (st.prev_healthy) {
                ++st.consecutive_anomalies;
                bump_rev(bad_revision);
                if (!cam_transient || !hold_negotiated) {
                  bump_rev(brake_revision);
                }
              } else if (st.admitted && age_ms > static_cast<double>(stale_ms) && st.consecutive_anomalies == 0) {
                ++st.consecutive_anomalies;
                bump_rev(bad_revision);
                if (!cam_transient || !hold_negotiated) {
                  bump_rev(brake_revision);
                }
              }
            } else {
              st.consecutive_anomalies = 0;
            }
          }
          st.prev_healthy = healthy;

          health_cameras.push_back(Json{
              {"camera_id", cid},
              {"healthy", healthy},
              {"decoded", decoded},
              {"drawn", drawn},
              {"age_ms", last_consumed_ms > 0.0 ? Json(std::round(age_ms)) : Json(nullptr)},
              {"reason", healthy ? "ok" : (!st.admitted ? "awaiting_frames" : "frame_stale")},
              {"consecutive_anomalies", st.consecutive_anomalies},
              {"frame_width", frame_width},
              {"frame_height", frame_height},
          });

          metric_streams.push_back(Json{
              {"camera_id", cid},
              {"fps", healthy ? st.fps : 0},
              {"frame_width", frame_width},
              {"frame_height", frame_height},
              {"frames_decoded", decoded},
              {"frames_dropped", 0},
              {"packets_lost", 0},
              {"freeze_count", 0},
              {"jitter_ms", 1},
              {"decode_ms", decode_count > 0 ? (decode_sum_ms / static_cast<double>(decode_count)) : 0.0},
          });
        }

        for (const auto& req_cid : critical_ids) {
          if (std::find(camera_ids.begin(), camera_ids.end(), req_cid) == camera_ids.end()) {
            all_critical_healthy = false;
            saw_blocked_critical = true;
            all_blocked_transient = false;
            missing_cameras.push_back(req_cid);
          }
        }

        const Json next_video_health{
            {"ready", all_critical_healthy},
            {"sample_healthy", all_critical_healthy},
            {"transient", !all_critical_healthy && saw_blocked_critical && all_blocked_transient},
            {"reason", all_critical_healthy ? "ok" : "critical_camera_not_ready"},
            {"bad_sample_revision", bad_revision},
            {"brake_sample_revision", brake_revision},
            {"missing", std::move(missing_cameras)},
            {"cameras", std::move(health_cameras)},
        };

        if (channel && owner.empty()) {
          // Drain early unsolicited telemetry before UI ownership is established
          // so the bounded 64-slot DataChannel mailbox never overflows.
          for (int drained = 0; drained < 64 && channel->pop(); ++drained) {}
        }

        if (channel && !owner.empty()) {
          for (int drained = 0; drained < 64; ++drained) {
            auto raw = channel->pop();
            if (!raw) break;
            auto parsed = Json::parse(*raw, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object() &&
                parsed.value("event", "") == "vehicle_control_result" &&
                parsed.contains("emergency_stop")) {
              if (emergency_results.size() < 32) emergency_results.push_back(std::move(parsed));
              continue;
            }
            if (courier_inbox.size() < 128) courier_inbox.push_back(std::move(*raw));
          }

          const detail::NativeCourierScope target_scope{
              detail::NativeMediaScope{ctx->session_id, ctx->session_generation, negotiation},
              owner,
              owner_epoch};
          if (!courier || courier->retired() || !courier_scope || *courier_scope != target_scope) {
            courier = std::make_unique<detail::NativeControlCourier>(target_scope);
            courier_scope = target_scope;
          }

          Json latest_feedback_in_tick = Json::object();
          detail::NativeControlCourier::Io io{
              [&]() -> std::optional<std::string> {
                if (courier_inbox.empty()) return std::nullopt;
                auto front = std::move(courier_inbox.front());
                courier_inbox.pop_front();
                return front;
              },
              [&]() { return is_direct_udp && (dc_ever_qualified || vehicle_profile_active); },
              [&](const Json& req) {
                auto resp = ctx->runtime->control_transport_bridge(req);
                if (resp.is_object()) {
                  const auto tr = resp.value("transport", Json::object());
                  const auto fb = resp.value("feedback_transport", Json::object());
                  latest_feedback_in_tick = fb;
                  const bool enabled = resp.value("enabled", false);
                  const bool selecting = tr.value("selecting", true);
                  const bool qualifying = tr.value("qualifying", false);
                  const std::uint64_t ep = tr.value("epoch", std::uint64_t{0});
                  const std::uint64_t rev = tr.value("revision", std::uint64_t{0});
                  const std::string active_path =
                      (enabled && ep > 0) ? (tr.value("path", "") == "dc" ? "dc" : "wss") : "none";
                  if (active_path == "dc" && !selecting && !qualifying) {
                    dc_ever_qualified = true;
                  }
                  std::lock_guard lock(ctx->mutex);
                  const std::uint64_t prev_rev = ctx->transport_view.value("revision", std::uint64_t{0});
                  const std::string prev_path = ctx->transport_view.value("active_path", "none");
                  ctx->transport_view = Json{
                      {"negotiated", enabled && ep > 0},
                      {"active_path", active_path},
                      {"epoch", ep},
                      {"revision", rev},
                      {"selecting", selecting},
                      {"qualifying", qualifying},
                      {"sender", tr},
                      {"feedback", fb},
                  };
                  if (rev != prev_rev || active_path != prev_path) {
                    ctx->notify_state_locked();
                  }
                }
                return resp;
              },
              [&](const std::string& bytes) { return channel->send(bytes); },
              [&](const Json& legacy_status) {
                std::lock_guard lock(ctx->mutex);
                ctx->push_event_locked(legacy_status, false, latest_feedback_in_tick);
              },
              [&](const Json& verified_status) {
                std::lock_guard lock(ctx->mutex);
                ctx->push_event_locked(verified_status, true, latest_feedback_in_tick);
              }};

          try {
            if (!courier->tick(target_scope, io)) {
              std::lock_guard lock(ctx->mutex);
              ctx->last_error = "courier_retired";
              courier.reset();
            }
          } catch (const std::exception& err) {
            std::lock_guard lock(ctx->mutex);
            ctx->last_error = std::string("courier_exception: ") + err.what();
            courier.reset();
          }

          if (!emergency_results.empty() || nc.value("estop", false)) {
            try {
              Json em_req{
                  {"source_session_id", ctx->session_id},
                  {"source_control_session_generation", ctx->session_generation},
                  {"media_negotiation_id", negotiation},
                  {"ui_instance_id", owner},
                  {"ui_control_epoch", owner_epoch},
              };
              if (!emergency_results.empty()) {
                em_req["vehicle_result"] = emergency_results.front();
              }
              const auto em_resp = ctx->runtime->emergency_stop_bridge(em_req);
              if (!emergency_results.empty()) emergency_results.pop_front();
              if (dc_open && em_resp.is_object() && em_resp.value("valid_for_ms", 0) > 0 &&
                  em_resp.contains("frame") && em_resp.at("frame").is_object() &&
                  em_resp.contains("frame_json") && em_resp.at("frame_json").is_string()) {
                const auto seq = em_resp.at("frame").value("seq", std::uint64_t{0});
                if (seq > last_emergency_sent_seq) {
                  if (channel->send(em_resp.at("frame_json").get<std::string>())) {
                    last_emergency_sent_seq = seq;
                  }
                }
              }
            } catch (...) {
            }
          }
        }

        std::string conn_method = "unknown";
        bool turn_in_use = false;
        if (pair.is_object()) {
          const auto lt = pair.value("local_type", "");
          const auto rt = pair.value("remote_type", "");
          if (lt == "relay" || rt == "relay") {
            conn_method = "TURN";
            turn_in_use = true;
          } else if (lt == "srflx" || lt == "prflx" || rt == "srflx" || rt == "prflx") {
            conn_method = "STUN";
          } else if (lt == "host" && rt == "host") {
            conn_method = "direct";
          }
        }

        Json rtt_val = Json(nullptr);
        if (nc.contains("vehicle_result_latency") && nc.at("vehicle_result_latency").is_object()) {
          const auto& vrl = nc.at("vehicle_result_latency");
          if (vrl.contains("round_trip_ms") && vrl.at("round_trip_ms").is_number()) {
            rtt_val = vrl.at("round_trip_ms");
          }
        }
        if (rtt_val.is_null() && nc.contains("ack_timing") && nc.at("ack_timing").is_object()) {
          const auto& ack = nc.at("ack_timing");
          if (ack.contains("last_round_trip_ms") && ack.at("last_round_trip_ms").is_number()) {
            rtt_val = ack.at("last_round_trip_ms");
          }
        }

        const auto now_wall_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const Json metrics_payload{
            {"source_session_id", ctx->session_id},
            {"source_control_session_generation", ctx->session_generation},
            {"media_negotiation_id", negotiation},
            {"sampled_at_ms", now_wall_ms},
            {"connection_state", peer_state},
            {"connection_method", conn_method},
            {"turn_in_use", turn_in_use},
            {"codec", "h264"},
            {"backend", std::string("gstreamer-") + ctx->decoder},
            {"media_transport_rtt_ms", rtt_val},
            {"time_sync", rt_status.value("time_sync", Json::object())},
            {"streams", std::move(metric_streams)},
        };

        {
          Json next_dc_stats = Json::object();
          if (channel) {
            const auto st = channel->send_stats();
            next_dc_stats = Json{
                {"attempted", st.attempted},
                {"queued", st.queued},
                {"buffered", st.buffered},
                {"unavailable", st.unavailable},
                {"errors", st.errors},
            };
          }
          std::lock_guard lock(ctx->mutex);
          const bool conn_changed =
              ctx->peer_connection_state != peer_state ||
              (ctx->data_channel_ready_state == "open") != dc_open ||
              ctx->video_health.value("ready", false) != next_video_health.value("ready", false);
          ctx->peer_connection_state = peer_state;
          ctx->data_channel_ready_state = dc_open ? "open" : (peer_state == "connected" ? "connecting" : "closed");
          ctx->direct_udp = is_direct_udp;
          ctx->dc_send_stats = std::move(next_dc_stats);
          ctx->video_health = next_video_health;
          ctx->latest_metrics = metrics_payload;
          if (conn_changed) ctx->notify_state_locked();
        }

        const auto steady_now = std::chrono::steady_clock::now();
        if (steady_now >= next_metrics_report) {
          next_metrics_report = steady_now + 500ms;
          try {
            static_cast<void>(ctx->runtime->ingest_webrtc_metrics(metrics_payload));
          } catch (...) {
          }
        }

        // Recheck video health, ICE and leases on the existing cadence even
        // when neither a new command nor a remote result has arrived.
        wakeup->wait_for(5ms);
      }
    } catch (const std::exception& error) {
      std::lock_guard lock(ctx->mutex);
      ctx->last_error = error.what();
    } catch (...) {
      std::lock_guard lock(ctx->mutex);
      ctx->last_error = "unknown native courier error";
    }
  }
#else
  void request_stop() noexcept {}
  bool is_active() const noexcept { return false; }
  void stop_and_join() noexcept {}
  bool send_raw_datachannel(const std::string&) { return false; }
  Json snapshot(std::uint64_t, std::uint64_t, int) const {
    return Json{{"active", false}, {"state_seq", 0}, {"video_backend", "webrtc"}, {"events", Json::array()}};
  }
#endif
};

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
  if (value.empty() || value == "auto") return DesktopVideoBackend::Auto;
  if (value == "native") return DesktopVideoBackend::NativeSublayer;
  if (value == "web" || value == "webrtc") return DesktopVideoBackend::WebRtcElement;
  throw std::invalid_argument(
      "unsupported --video-backend value: " + std::string(value) +
      " (expected auto, native, or web)");
}

std::filesystem::path default_desktop_config_path(const char* executable) {
  const auto exe_path = resolve_current_executable_path(executable);
  if (!exe_path.empty()) {
    return find_repo_or_bundle_config(exe_path.parent_path());
  }
  return find_repo_or_bundle_config(std::filesystem::current_path());
}

std::string desktop_help_text() {
  return
      "Usage: mine-teleop-desktop [options]\n"
      "\n"
      "Unified native desktop operator console (macOS Cocoa + GStreamer / Windows Win32 + GStreamer).\n"
      "\n"
      "Options:\n"
      "  --config <path>                Driver console YAML config path\n"
      "  --port <0..65535>              Loopback HTTP port (0 = ephemeral)\n"
      "  --vehicle-id <id>              Default selected vehicle ID\n"
      "  --driver-password <secret>     Optional prefilled password (or MINE_TELEOP_DRIVER_PASSWORD)\n"
      "  --signaling-url <url>          Override signaling server URL\n"
      "  --ice-transport-policy <mode>  Override ICE policy (all | relay)\n"
      "  --control-transport <mode>     Override control transport (p2p_preferred | cloud_only)\n"
      "  --video-backend <mode>         Video layer mode (auto | native | webrtc)\n"
      "  --decoder <factory>            GStreamer H.264 decoder (auto | vtdec_hw | d3d11h264dec | avdec_h264)\n"
      "  --headless-video               Decode video natively without binding OS GL sublayers\n"
      "  --background-window            Do not steal foreground focus on startup\n"
      "  --enable-test-automation       Enable loopback /api/desktop/automation/eval endpoint\n"
      "  --visual-assets-root <dir>     Optional external 3D scene/model directory override\n"
      "  --browser-event-log <path>     Override browser event JSONL path\n"
      "  --width <pixels>               Initial window width (default: 1600)\n"
      "  --height <pixels>              Initial window height (default: 1000)\n"
      "  --smoke-test                   Run automated native window + 3D + GStreamer verification\n"
      "  --smoke-timeout-ms <ms>        Smoke test timeout in milliseconds (default: 6000)\n"
      "  --version                      Print version and exit\n"
      "  --help                         Print this help text\n";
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
      "--video-backend",
      "--decoder",
      "--headless-video",
      "--background-window",
      "--enable-test-automation",
      "--visual-assets-root",
      "--browser-event-log",
      "--width",
      "--height",
      "--smoke-test",
      "--smoke-timeout-ms",
      "--help",
      "--version",
  };
  static const std::unordered_set<std::string> boolean_flags{
      "--headless-video",
      "--background-window",
      "--enable-test-automation",
      "--smoke-test",
      "--help",
      "--version",
  };

  std::unordered_map<std::string, std::string> values;
  std::unordered_set<std::string> flags;
  for (int i = 1; i < argc; ++i) {
    std::string token(argv[i] == nullptr ? "" : argv[i]);
    if (token.starts_with("-psn_")) {
      continue;
    }
    if (token.starts_with("-NS") || token.starts_with("-Apple")) {
      if (i + 1 < argc && argv[i + 1] != nullptr && !std::string_view(argv[i + 1]).starts_with("-")) {
        ++i;
      }
      continue;
    }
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
  opts.executable_path = resolve_current_executable_path(executable).string();
  opts.show_help = flags.contains("--help");
  opts.show_version = flags.contains("--version");
  opts.smoke_test = flags.contains("--smoke-test");
  opts.headless_video = flags.contains("--headless-video");
  opts.background_window = flags.contains("--background-window");
  opts.enable_test_automation = flags.contains("--enable-test-automation");
  opts.load_user_settings = !opts.smoke_test && !opts.enable_test_automation &&
      !values.contains("--config") && !values.contains("--signaling-url");
  opts.config_path = values.contains("--config")
      ? values.at("--config")
      : default_desktop_config_path(opts.executable_path.c_str()).string();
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
  if (values.contains("--decoder")) {
    opts.decoder = values.at("--decoder");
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
    throw std::invalid_argument("video viewport must be an object");
  }
  DesktopVideoViewport out;
  out.camera_id = value.value("camera_id", "");
  if (out.camera_id.empty() || out.camera_id.size() > 64) {
    throw std::invalid_argument("viewport camera_id must be 1..64 bytes");
  }
  auto read_coord = [&](const char* field, bool non_negative) {
    if (!value.contains(field) || !value.at(field).is_number()) {
      throw std::invalid_argument(std::string("viewport missing numeric ") + field);
    }
    const double num = value.at(field).get<double>();
    if (!std::isfinite(num) || std::abs(num) > kMaxViewportCoordinate) {
      throw std::invalid_argument(std::string("viewport coordinate out of range: ") + field);
    }
    if (non_negative && num < 0.0) {
      throw std::invalid_argument(std::string("viewport dimension must be >= 0: ") + field);
    }
    return num;
  };
  out.x = read_coord("x", false);
  out.y = read_coord("y", false);
  out.width = read_coord("width", true);
  out.height = read_coord("height", true);
  out.visible = value.value("visible", false);
  return out;
}

DesktopClientHost::DesktopClientHost(
    DesktopClientOptions options,
    VideoLayoutCallback layout_callback)
    : options_(std::move(options)),
      wifi_streaming_(!options_.smoke_test),
      native_manager_(std::make_unique<NativeSessionManager>()),
      layout_callback_(std::move(layout_callback)) {
  if (options_.executable_path.empty()) {
    options_.executable_path = resolve_current_executable_path(nullptr).string();
  }
  configure_desktop_runtime_environment(options_.executable_path);

  DriverConfig config = load_driver_config(options_.config_path);
  if (!options_.signaling_url.empty()) {
    config.signaling_url = options_.signaling_url;
  } else if (options_.load_user_settings) {
    const auto saved_url = load_saved_signaling_url();
    if (!saved_url.empty() && is_allowed_desktop_signaling_url(saved_url)) {
      config.signaling_url = saved_url;
    }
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
  if (!options_.browser_event_log_path.empty()) {
    config.browser_event_log_path = options_.browser_event_log_path;
  } else if (options_.smoke_test) {
    config.browser_event_log_path.clear();
  } else {
    config.browser_event_log_path = ensure_writable_log_path(
        config.browser_event_log_path, std::filesystem::path(options_.executable_path));
  }
  if (!options_.visual_assets_root.empty()) {
    config.visual_assets_root = options_.visual_assets_root;
  } else {
    config.visual_assets_root =
        resolve_visual_assets_fallback(config.visual_assets_root, options_.executable_path.c_str());
  }
  scene_3d_available_ = check_scene_3d_assets(config);

  if (options_.video_backend == DesktopVideoBackend::Auto) {
    effective_video_backend_ = options_.native_receiver_compiled
        ? DesktopVideoBackend::NativeSublayer
        : DesktopVideoBackend::WebRtcElement;
  } else {
    effective_video_backend_ = options_.video_backend;
  }

  base_config_ = config;
  runtime_ = std::make_shared<DriverConsoleRuntime>(
      std::move(config), options_.vehicle_id, options_.driver_password);
  http_app_ = std::make_shared<DriverConsoleHttpApp>(runtime_);
  server_ = std::make_unique<SimpleHttpServer>(
      "127.0.0.1",
      options_.port,
      [this](const HttpRequest& request) { return handle_http(request); },
      8 * 1024 * 1024,
      SimpleHttpServer::WebSocketHandler{},
      effective_video_backend_ == DesktopVideoBackend::NativeSublayer && options_.native_receiver_compiled
          ? HttpConnectionPolicy::BoundedNativeDesktop : HttpConnectionPolicy::BoundedKeepAlive);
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

void DesktopClientHost::request_native_session_stop() noexcept {
  if (native_manager_) native_manager_->request_stop();
}

bool DesktopClientHost::native_session_active() const noexcept {
  return native_manager_ && native_manager_->is_active();
}

void DesktopClientHost::stop() noexcept {
  if (!running_) {
    if (native_manager_) native_manager_->stop_and_join();
    return;
  }
  running_ = false;
  if (native_manager_) {
    native_manager_->stop_and_join();
  }
  std::shared_ptr<DriverConsoleRuntime> rt;
  {
    std::lock_guard lock(runtime_swap_mutex_);
    rt = runtime_;
  }
  try {
    if (rt) rt->prepare_shutdown();
  } catch (...) {
  }
  try {
    server_->stop();
  } catch (...) {
  }
  try {
    if (rt) static_cast<void>(rt->disconnect("desktop_client_shutdown"));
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
      {"wifi_streaming_mode", wifi_streaming_.status()},
      {"video_backend", std::string(to_string(effective_video_backend_))},
      {"requested_video_backend", std::string(to_string(options_.video_backend))},
      {"native_receiver_compiled", options_.native_receiver_compiled},
      {"native_sublayer_supported", true},
      {"background_window", options_.background_window},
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
      {"registered_native_handles", native_video_handles_.size()},
      {"viewport_width", viewport_css_width_},
      {"viewport_height", viewport_css_height_},
      {"viewports", std::move(items)},
  };
}

Json DesktopClientHost::native_state_json(
    std::uint64_t since_seq,
    std::uint64_t since_state_seq,
    int wait_ms) const {
  return native_manager_
      ? native_manager_->snapshot(since_seq, since_state_seq, wait_ms)
      : Json::object();
}

void DesktopClientHost::set_video_layout_callback(VideoLayoutCallback callback) {
  std::lock_guard lock(layout_mutex_);
  layout_callback_ = std::move(callback);
}

void DesktopClientHost::set_native_video_handles(std::vector<std::uintptr_t> handles) {
  std::lock_guard lock(layout_mutex_);
  native_video_handles_ = std::move(handles);
}

std::vector<std::uintptr_t> DesktopClientHost::native_video_handles() const {
  std::lock_guard lock(layout_mutex_);
  return native_video_handles_;
}

void DesktopClientHost::set_automation_eval_handler(AutomationEvalHandler handler) {
  std::lock_guard lock(automation_mutex_);
  automation_eval_handler_ = std::move(handler);
}

std::pair<double, double> DesktopClientHost::viewport_css_size() const noexcept {
  std::lock_guard lock(layout_mutex_);
  return {viewport_css_width_, viewport_css_height_};
}

void DesktopClientHost::update_video_layout(
    std::vector<DesktopVideoViewport> viewports,
    double viewport_css_width,
    double viewport_css_height) {
  if (viewports.size() > kMaxDesktopVideoViewports) {
    throw std::invalid_argument("too many video viewports");
  }
  VideoLayoutCallback callback_copy;
  const bool native_active =
      effective_video_backend_ == DesktopVideoBackend::NativeSublayer;
  {
    std::lock_guard lock(layout_mutex_);
    viewports_ = std::move(viewports);
    if (std::isfinite(viewport_css_width) && viewport_css_width > 1.0 &&
        viewport_css_width <= kMaxViewportCoordinate) {
      viewport_css_width_ = viewport_css_width;
    }
    if (std::isfinite(viewport_css_height) && viewport_css_height > 1.0 &&
        viewport_css_height <= kMaxViewportCoordinate) {
      viewport_css_height_ = viewport_css_height;
    }
    ++layout_revision_;
    callback_copy = layout_callback_;
  }
  if (callback_copy) {
    callback_copy(viewports_, native_active);
  }
}

ServerResponse DesktopClientHost::handle_http(const HttpRequest& request) {
  if (request.method == "GET" && request.path == "/api/desktop/prebridge.js") {
    auto response = ServerResponse::text(
        200, desktop_prebridge_javascript(), "text/javascript; charset=utf-8");
    response.headers.emplace_back("Cache-Control", "no-store");
    return response;
  }
  if (request.method == "GET" && request.path == "/api/desktop/bridge.js") {
    auto response = ServerResponse::text(
        200, desktop_bridge_javascript(), "text/javascript; charset=utf-8");
    response.headers.emplace_back("Cache-Control", "no-store");
    return response;
  }
  if (request.method == "GET" && request.path == "/api/desktop/capabilities") {
    return ServerResponse::json(200, capabilities_json());
  }
  if (request.method == "GET" && request.path == "/api/desktop/endpoint") {
    std::lock_guard lock(runtime_swap_mutex_);
    return ServerResponse::json(
        200, {{"signaling_url", runtime_->config().signaling_url}});
  }
  if (request.method == "POST" && request.path == "/api/desktop/endpoint") {
    try {
      const auto body = request.json_body();
      const std::string next_url = body.value("signaling_url", "");
      if (next_url.empty()) {
        return ServerResponse::json(400, {{"error", "signaling_url 不能为空"}});
      }
      if (!is_allowed_desktop_signaling_url(next_url)) {
        return ServerResponse::json(
            400, {{"error", "非本机信令地址必须使用 wss://（本机回环可用 ws://127.0.0.1）"}});
      }
      if (native_session_active()) {
        return ServerResponse::json(409, {{"error", "请先断开当前车辆连接后再修改信令地址"}});
      }
      std::lock_guard lock(runtime_swap_mutex_);
      if (runtime_ && runtime_->status(true).value("connected", false)) {
        return ServerResponse::json(409, {{"error", "请先断开当前车辆连接后再修改信令地址"}});
      }
      DriverConfig updated = base_config_;
      updated.signaling_url = next_url;
      auto next_runtime = std::make_shared<DriverConsoleRuntime>(
          updated, options_.vehicle_id, options_.driver_password);
      auto next_app = std::make_shared<DriverConsoleHttpApp>(next_runtime);
      base_config_ = std::move(updated);
      runtime_ = std::move(next_runtime);
      http_app_ = std::move(next_app);
      if (options_.load_user_settings) {
        save_signaling_url_setting(next_url);
      }
      return ServerResponse::json(200, {{"ok", true}, {"signaling_url", next_url}});
    } catch (const std::exception& error) {
      return ServerResponse::json(400, {{"error", error.what()}});
    }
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
      const double css_w = body.contains("viewport_width") && body.at("viewport_width").is_number()
          ? body.at("viewport_width").get<double>()
          : 0.0;
      const double css_h = body.contains("viewport_height") && body.at("viewport_height").is_number()
          ? body.at("viewport_height").get<double>()
          : 0.0;
      update_video_layout(std::move(parsed), css_w, css_h);
      return ServerResponse::json(200, video_layout_json());
    } catch (const std::exception& error) {
      return ServerResponse::json(400, {{"error", error.what()}});
    }
  }

  if (request.method == "GET" && request.path == "/api/desktop/native-state") {
    std::uint64_t since_seq = 0;
    std::uint64_t since_state_seq = 0;
    int wait_ms = 0;
    if (const auto it = request.query.find("since_seq");
        it != request.query.end() && !it->second.empty()) {
      try {
        since_seq = std::stoull(it->second);
      } catch (...) {
        since_seq = 0;
      }
    }
    if (const auto it = request.query.find("since_state_seq");
        it != request.query.end() && !it->second.empty()) {
      try {
        since_state_seq = std::stoull(it->second);
      } catch (...) {
        since_state_seq = 0;
      }
    }
    if (const auto it = request.query.find("wait_ms");
        it != request.query.end() && !it->second.empty()) {
      try {
        wait_ms = std::clamp(std::stoi(it->second), 0, 50);
      } catch (...) {
        wait_ms = 0;
      }
    }
    return ServerResponse::json(200, native_state_json(since_seq, since_state_seq, wait_ms));
  }

  if (request.method == "POST" && request.path == "/api/desktop/native-dc-send") {
    try {
      const auto body = request.json_body();
      const auto payload = body.value("payload", "");
      const bool sent = native_manager_ && native_manager_->send_raw_datachannel(payload);
      return ServerResponse::json(200, {{"sent", sent}});
    } catch (const std::exception& error) {
      return ServerResponse::json(400, {{"error", error.what()}});
    }
  }

  if (request.method == "POST" && request.path == "/api/desktop/automation/eval") {
    if (!options_.enable_test_automation) {
      return ServerResponse::json(403, {{"error", "test automation is disabled"}});
    }
    AutomationEvalHandler handler;
    {
      std::lock_guard lock(automation_mutex_);
      handler = automation_eval_handler_;
    }
    if (!handler) {
      return ServerResponse::json(501, {{"error", "no automation handler registered"}});
    }
    try {
      const auto body = request.json_body();
      const std::string script = body.at("script").get<std::string>();
      const bool await_promise = body.value("await_promise", true);
      return ServerResponse::json(200, handler(script, await_promise));
    } catch (const std::exception& error) {
      return ServerResponse::json(500, {{"error", error.what()}});
    }
  }

  const bool native_mode =
      effective_video_backend_ == DesktopVideoBackend::NativeSublayer &&
      options_.native_receiver_compiled;

  if (native_mode && request.method == "POST" &&
      request.path == "/api/control-transport/bridge") {
    const auto snap = native_state_json(UINT64_MAX, 0, 0);
    const auto tv = snap.value("transport", Json::object());
    const bool negotiated = tv.value("negotiated", false);
    const Json sender = tv.contains("sender") && tv.at("sender").is_object()
        ? tv.at("sender")
        : Json{
              {"protocol", "native-control-transport-v1"},
              {"epoch", tv.value("epoch", std::uint64_t{0})},
              {"path", tv.value("active_path", "wss") == "dc" ? "dc" : "wss"},
              {"revision", tv.value("revision", std::uint64_t{0})},
              {"selecting", tv.value("selecting", false)},
              {"qualifying", tv.value("qualifying", false)},
          };
    return ServerResponse::json(
        200,
        Json{
            {"protocol", "native-control-transport-v1"},
            {"enabled", negotiated},
            {"transport", sender},
            {"feedback_transport", tv.value("feedback", Json::object())},
            {"statuses", Json::array()},
            {"frame", nullptr},
            {"frame_json", nullptr},
            {"valid_for_ms", 0},
        });
  }

  if (native_mode && request.method == "POST" &&
      request.path == "/api/emergency-stop/bridge") {
    return ServerResponse::json(
        200,
        Json{
            {"protocol", "native-emergency-stop-v1"},
            {"enabled", false},
            {"frame", nullptr},
            {"frame_json", nullptr},
            {"valid_for_ms", 0},
            {"software_latched_confirmed", false},
            {"physical_execution_confirmed", false},
            {"covers_all_commands", false},
        });
  }

  if (native_mode && request.method == "POST" &&
      (request.path == "/api/disconnect" || request.path == "/api/end-session")) {
    if (native_manager_) native_manager_->stop_and_join();
  }

  std::shared_ptr<DriverConsoleRuntime> active_runtime;
  std::shared_ptr<DriverConsoleHttpApp> active_http_app;
  {
    std::lock_guard lock(runtime_swap_mutex_);
    active_runtime = runtime_;
    active_http_app = http_app_;
  }
  auto response = active_http_app->handle(request);

#if defined(MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER)
  if (native_mode && request.method == "POST" && request.path == "/api/connect" &&
      response.status == 200) {
    try {
      const auto session = Json::parse(response.body);
      const std::string session_id = session.value("session_id", "");
      const std::uint64_t generation =
          session.value("control_session_generation", std::uint64_t{0});
      const std::string vehicle_id = session.value("vehicle_id", options_.vehicle_id);
      if (!session_id.empty() && generation > 0 && native_manager_) {
        native_manager_->start_session(
            active_runtime, options_, native_video_handles(), session_id, generation, vehicle_id);
      }
    } catch (const std::exception& error) {
      return ServerResponse::json(
          500, {{"error", std::string("native receiver startup failed: ") + error.what()}});
    }
  }
#endif

  if (request.method == "GET" && request.path == "/" && response.status == 200) {
    const std::string caps_json = capabilities_json().dump();
    constexpr std::string_view inline_script_boundary = "</script><script>";
    if (const auto pre_pos = response.body.find(inline_script_boundary);
        pre_pos != std::string::npos) {
      const std::string pre_injected =
          "</script><script>window.__MINE_TELEOP_DESKTOP_CAPS__=" + caps_json +
          ";</script><script src=\"/api/desktop/prebridge.js\"></script><script>";
      response.body.replace(pre_pos, inline_script_boundary.size(), pre_injected);
    }
    constexpr std::string_view closing_body = "</body>";
    const std::string injected =
        "<script>window.__MINE_TELEOP_DESKTOP_CAPS__=window.__MINE_TELEOP_DESKTOP_CAPS__||" +
        caps_json + ";</script><script src=\"/api/desktop/bridge.js\"></script></body>";
    if (const auto pos = response.body.rfind(closing_body); pos != std::string::npos) {
      response.body.replace(pos, closing_body.size(), injected);
    } else {
      response.body.append(injected);
    }
  }
  return response;
}

}  // namespace mine_teleop::desktop

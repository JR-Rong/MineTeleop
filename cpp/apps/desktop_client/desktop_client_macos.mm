#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <WebKit/WebKit.h>

#include "desktop_client_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iostream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace {
using mine_teleop::Json;
using mine_teleop::desktop::DesktopClientHost;
using mine_teleop::desktop::DesktopClientOptions;
using mine_teleop::desktop::DesktopVideoBackend;
using mine_teleop::desktop::DesktopVideoViewport;

constexpr NSUInteger kPreallocatedNativeVideoViews = 8;
}  // namespace

@interface MineTeleopPassThroughVideoView : NSView
@end

@implementation MineTeleopPassThroughVideoView
- (NSView*)hitTest:(NSPoint)point {
  (void)point;
  return nil;
}
@end

@interface MineTeleopDesktopDelegate : NSObject <NSApplicationDelegate, NSWindowDelegate, WKNavigationDelegate, WKUIDelegate, WKScriptMessageHandler>
- (instancetype)initWithHost:(DesktopClientHost*)host;
@property(nonatomic, assign) int exitCode;
@property(nonatomic, copy) NSString* smokeError;
@end

@implementation MineTeleopDesktopDelegate {
  DesktopClientHost* _host;
  NSWindow* _window;
  NSView* _rootContainer;
  WKWebView* _webView;
  NSMutableArray<MineTeleopPassThroughVideoView*>* _videoViews;
  NSTimer* _smokeTimer;
  NSTimer* _realtimePumpTimer;
  id<NSObject> _activityToken;
  std::chrono::steady_clock::time_point _smokeDeadline;
  std::size_t _activeLayoutCount;
  BOOL _pageLoaded;
  BOOL _smokeProbeRunning;
  BOOL _pumpInFlight;
  BOOL _shuttingDown;
}

- (instancetype)initWithHost:(DesktopClientHost*)host {
  self = [super init];
  if (self) {
    _host = host;
    _videoViews = [NSMutableArray array];
    _activeLayoutCount = 0;
    _exitCode = 0;
  }
  return self;
}

- (void)setupMenuBar {
  NSMenu* mainMenu = [[NSMenu alloc] init];

  NSMenuItem* appItem = [[NSMenuItem alloc] init];
  [mainMenu addItem:appItem];
  NSMenu* appMenu = [[NSMenu alloc] initWithTitle:@"MineTeleop"];
  [appMenu addItemWithTitle:@"退出 MineTeleop"
                     action:@selector(terminate:)
              keyEquivalent:@"q"];
  [appItem setSubmenu:appMenu];

  NSMenuItem* editItem = [[NSMenuItem alloc] init];
  [mainMenu addItem:editItem];
  NSMenu* editMenu = [[NSMenu alloc] initWithTitle:@"编辑"];
  [editMenu addItemWithTitle:@"剪切" action:@selector(cut:) keyEquivalent:@"x"];
  [editMenu addItemWithTitle:@"拷贝" action:@selector(copy:) keyEquivalent:@"c"];
  [editMenu addItemWithTitle:@"粘贴" action:@selector(paste:) keyEquivalent:@"v"];
  [editMenu addItemWithTitle:@"全选" action:@selector(selectAll:) keyEquivalent:@"a"];
  [editItem setSubmenu:editMenu];

  NSMenuItem* windowItem = [[NSMenuItem alloc] init];
  [mainMenu addItem:windowItem];
  NSMenu* windowMenu = [[NSMenu alloc] initWithTitle:@"窗口"];
  [windowMenu addItemWithTitle:@"最小化" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
  [windowMenu addItemWithTitle:@"进入全屏幕" action:@selector(toggleFullScreen:) keyEquivalent:@"f"];
  [windowItem setSubmenu:windowMenu];

  [NSApp setMainMenu:mainMenu];
}

- (void)ensureVideoSubviews:(NSUInteger)needed {
  while (_videoViews.count < needed) {
    MineTeleopPassThroughVideoView* view =
        [[MineTeleopPassThroughVideoView alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
    [view setWantsLayer:YES];
    view.layer.masksToBounds = YES;
    view.layer.backgroundColor = [[NSColor colorWithSRGBRed:0.01 green:0.02 blue:0.09 alpha:1.0] CGColor];
    [view setHidden:YES];
    [_rootContainer addSubview:view positioned:NSWindowAbove relativeTo:_webView];
    [_videoViews addObject:view];
  }
}

- (void)applyVideoLayout:(const std::vector<DesktopVideoViewport>&)viewports
           nativeActive:(bool)nativeActive {
  if (_shuttingDown || _rootContainer == nil) return;
  [self ensureVideoSubviews:std::max<NSUInteger>(kPreallocatedNativeVideoViews, viewports.size())];
  _activeLayoutCount = viewports.size();

  const NSRect bounds = _rootContainer.bounds;
  for (NSUInteger i = 0; i < _videoViews.count; ++i) {
    MineTeleopPassThroughVideoView* view = _videoViews[i];
    if (i >= viewports.size()) {
      if (!view.isHidden) [view setHidden:YES];
      continue;
    }
    const auto& vp = viewports[i];
    const CGFloat flippedY = _rootContainer.isFlipped
        ? static_cast<CGFloat>(vp.y)
        : (NSHeight(bounds) - static_cast<CGFloat>(vp.y) - static_cast<CGFloat>(vp.height));
    NSRect target = NSMakeRect(
        static_cast<CGFloat>(vp.x),
        flippedY,
        static_cast<CGFloat>(vp.width),
        static_cast<CGFloat>(vp.height));
    target = NSIntersectionRect(target, bounds);
    if (!NSEqualRects(view.frame, target)) {
      [view setFrame:target];
    }
    const BOOL shouldHide = !nativeActive || !vp.visible || NSIsEmptyRect(target);
    if (view.isHidden != shouldHide) {
      [view setHidden:shouldHide];
    }
  }
}

- (NSUInteger)configuredSublayerCount {
  return static_cast<NSUInteger>(_activeLayoutCount);
}

- (void)installAutomationBridge {
  if (!_host->options().enable_test_automation) return;
  __weak MineTeleopDesktopDelegate* weakSelf = self;
  _host->set_automation_eval_handler(
      [weakSelf](const std::string& script, bool await_promise) -> Json {
        struct EvalWaitState {
          std::mutex mutex;
          std::condition_variable cv;
          bool finished{false};
          Json payload;
        };
        auto state = std::make_shared<EvalWaitState>();
        NSString* nsScript = [NSString stringWithUTF8String:script.c_str()];
        if (nsScript == nil) {
          throw std::invalid_argument("automation script is not valid UTF-8");
        }
        NSString* wrapper = await_promise
            ? [NSString stringWithFormat:
                  @"try { const __v = await (%@); return JSON.stringify({ ok: true, value: __v === undefined ? null : __v }); } "
                  @"catch (__e) { return JSON.stringify({ ok: false, error: String(__e && __e.message ? __e.message : __e) }); }",
                  nsScript]
            : [NSString stringWithFormat:
                  @"try { const __v = (%@); return JSON.stringify({ ok: true, value: __v === undefined ? null : __v }); } "
                  @"catch (__e) { return JSON.stringify({ ok: false, error: String(__e && __e.message ? __e.message : __e) }); }",
                  nsScript];

        dispatch_async(dispatch_get_main_queue(), ^{
          MineTeleopDesktopDelegate* strongSelf = weakSelf;
          if (strongSelf == nil || strongSelf->_shuttingDown || strongSelf->_webView == nil) {
            std::lock_guard lock(state->mutex);
            state->payload = Json{{"ok", false}, {"error", "desktop webview unavailable"}};
            state->finished = true;
            state->cv.notify_all();
            return;
          }
          [strongSelf->_webView callAsyncJavaScript:wrapper
                                          arguments:nil
                                            inFrame:nil
                                     inContentWorld:[WKContentWorld pageWorld]
                                  completionHandler:^(id result, NSError* error) {
                                    Json out;
                                    if (error != nil) {
                                      const char* desc = error.localizedDescription != nil
                                          ? error.localizedDescription.UTF8String
                                          : "WKWebView evaluation error";
                                      out = Json{{"ok", false}, {"error", desc != nullptr ? desc : "eval error"}};
                                    } else if ([result isKindOfClass:[NSString class]]) {
                                      const char* utf8 = [(NSString*)result UTF8String];
                                      out = utf8 != nullptr
                                          ? Json::parse(utf8, nullptr, false)
                                          : Json{{"ok", true}, {"value", nullptr}};
                                      if (out.is_discarded()) {
                                        out = Json{{"ok", false}, {"error", "non-JSON automation return value"}};
                                      }
                                    } else {
                                      out = Json{{"ok", true}, {"value", nullptr}};
                                    }
                                    std::lock_guard lock(state->mutex);
                                    state->payload = std::move(out);
                                    state->finished = true;
                                    state->cv.notify_all();
                                  }];
        });

        std::unique_lock lock(state->mutex);
        if (!state->cv.wait_for(lock, std::chrono::seconds(15), [&] { return state->finished; })) {
          return Json{{"ok", false}, {"error", "WKWebView evaluation timed out"}};
        }
        return state->payload;
      });
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
  (void)notification;
  // Prevent macOS App Nap from coalescing the C++ 20 Hz control loop or courier threads
  // when the operator console window is occluded or running in --background-window mode.
  _activityToken = [[NSProcessInfo processInfo]
      beginActivityWithOptions:(NSActivityUserInitiatedAllowingIdleSystemSleep |
                                NSActivityLatencyCritical)
                        reason:@"MineTeleop realtime 20Hz vehicle control and native video"];
  const auto& opts = _host->options();
  if (!opts.smoke_test && !opts.background_window) {
    [self setupMenuBar];
  }

  const NSRect initialFrame = NSMakeRect(
      0, 0, static_cast<CGFloat>(opts.window_width), static_cast<CGFloat>(opts.window_height));
  const NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
      NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable;
  _window = [[NSWindow alloc] initWithContentRect:initialFrame
                                        styleMask:style
                                          backing:NSBackingStoreBuffered
                                            defer:NO];
  [_window setTitle:@"MineTeleop 控制台"];
  [_window setMinSize:NSMakeSize(900, 640)];
  [_window setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]];
  [_window setBackgroundColor:[NSColor colorWithSRGBRed:0.031 green:0.063 blue:0.114 alpha:1.0]];
  [_window setDelegate:self];
  [_window setReleasedWhenClosed:NO];

  _rootContainer = [[NSView alloc] initWithFrame:initialFrame];
  [_rootContainer setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
  [_rootContainer setWantsLayer:YES];
  [_window setContentView:_rootContainer];

  WKWebViewConfiguration* webConfig = [[WKWebViewConfiguration alloc] init];
  @try {
    [webConfig.preferences setValue:@NO forKey:@"pageVisibilityBasedProcessSuppressionEnabled"];
  } @catch (NSException*) {
  }
  WKUserContentController* contentController = [[WKUserContentController alloc] init];
  [contentController addScriptMessageHandler:self name:@"mineTeleopDesktop"];
  webConfig.userContentController = contentController;

  _webView = [[WKWebView alloc] initWithFrame:initialFrame configuration:webConfig];
  [_webView setAutoresizingMask:NSViewWidthSizable | NSViewHeightSizable];
  [_webView setNavigationDelegate:self];
  [_webView setUIDelegate:self];
  if ([_webView respondsToSelector:@selector(setValue:forKey:)]) {
    [_webView setValue:@NO forKey:@"drawsBackground"];
  }
  [_rootContainer addSubview:_webView];

  // Pre-create native NSView sublayers and register their handles for GStreamer GstVideoOverlay.
  [self ensureVideoSubviews:kPreallocatedNativeVideoViews];
  std::vector<std::uintptr_t> handles;
  handles.reserve(_videoViews.count);
  for (MineTeleopPassThroughVideoView* view in _videoViews) {
    handles.push_back(reinterpret_cast<std::uintptr_t>((__bridge void*)view));
  }
  _host->set_native_video_handles(std::move(handles));
  [self installAutomationBridge];

  __weak MineTeleopDesktopDelegate* weakSelf = self;
  _host->set_video_layout_callback(
      [weakSelf](const std::vector<DesktopVideoViewport>& viewports, bool nativeActive) {
        std::vector<DesktopVideoViewport> copy = viewports;
        dispatch_async(dispatch_get_main_queue(), ^{
          MineTeleopDesktopDelegate* strongSelf = weakSelf;
          if (strongSelf != nil) {
            [strongSelf applyVideoLayout:copy nativeActive:nativeActive];
          }
        });
      });

  NSString* urlString = [NSString stringWithUTF8String:_host->url().c_str()];
  NSURL* targetUrl = [NSURL URLWithString:urlString];
  [_webView loadRequest:[NSURLRequest requestWithURL:targetUrl]];

  if (opts.smoke_test) {
    [_window orderBack:nil];
    _smokeDeadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(opts.smoke_timeout_ms);
    _smokeTimer = [NSTimer scheduledTimerWithTimeInterval:0.05
                                                   target:self
                                                 selector:@selector(tickSmokeTest:)
                                                 userInfo:nil
                                                  repeats:YES];
  } else if (opts.background_window) {
    [_window center];
    [_window orderBack:nil];
  } else {
    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }

  if (!opts.smoke_test) {
    _realtimePumpTimer = [NSTimer timerWithTimeInterval:0.06
                                                 target:self
                                               selector:@selector(tickRealtimePump:)
                                               userInfo:nil
                                                repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:_realtimePumpTimer forMode:NSRunLoopCommonModes];
  }
}

- (void)tickRealtimePump:(NSTimer*)timer {
  (void)timer;
  if (_shuttingDown || !_pageLoaded || _webView == nil || _pumpInFlight) return;
  _pumpInFlight = YES;
  [_webView evaluateJavaScript:
      @"(() => {"
      @"  if (typeof window.__mineTeleopNativePollWake === 'function') window.__mineTeleopNativePollWake();"
      @"  if (typeof refreshControlIntent === 'function' && !document.hidden) refreshControlIntent().catch(() => {});"
      @"  return true;"
      @"})()"
             completionHandler:^(id _Nullable result, NSError* _Nullable error) {
               (void)result;
               (void)error;
               self->_pumpInFlight = NO;
             }];
}

- (void)userContentController:(WKUserContentController*)userContentController
      didReceiveScriptMessage:(WKScriptMessage*)message {
  (void)userContentController;
  if (![message.name isEqualToString:@"mineTeleopDesktop"]) return;
  if (![message.body isKindOfClass:[NSDictionary class]]) return;
  NSDictionary* dict = (NSDictionary*)message.body;
  NSString* type = dict[@"type"];
  if (![type isEqualToString:@"video_layout"]) return;
  NSArray* rawList = dict[@"viewports"];
  if (![rawList isKindOfClass:[NSArray class]]) return;

  std::vector<DesktopVideoViewport> parsed;
  parsed.reserve(std::min<NSUInteger>(rawList.count, 16));
  for (id item in rawList) {
    if (parsed.size() >= 16) break;
    if (![item isKindOfClass:[NSDictionary class]]) continue;
    NSDictionary* v = (NSDictionary*)item;
    NSString* camId = [v[@"camera_id"] isKindOfClass:[NSString class]] ? v[@"camera_id"] : @"";
    if (camId.length == 0 || camId.length > 64) continue;
    NSNumber* nx = [v[@"x"] isKindOfClass:[NSNumber class]] ? v[@"x"] : nil;
    NSNumber* ny = [v[@"y"] isKindOfClass:[NSNumber class]] ? v[@"y"] : nil;
    NSNumber* nw = [v[@"width"] isKindOfClass:[NSNumber class]] ? v[@"width"] : nil;
    NSNumber* nh = [v[@"height"] isKindOfClass:[NSNumber class]] ? v[@"height"] : nil;
    if (!nx || !ny || !nw || !nh) continue;
    DesktopVideoViewport vp;
    vp.camera_id = std::string(camId.UTF8String);
    vp.x = nx.doubleValue;
    vp.y = ny.doubleValue;
    vp.width = std::max(0.0, nw.doubleValue);
    vp.height = std::max(0.0, nh.doubleValue);
    vp.visible = [v[@"visible"] isKindOfClass:[NSNumber class]] ? [v[@"visible"] boolValue] : false;
    if (!std::isfinite(vp.x) || !std::isfinite(vp.y) ||
        !std::isfinite(vp.width) || !std::isfinite(vp.height)) {
      continue;
    }
    parsed.push_back(std::move(vp));
  }
  try {
    _host->update_video_layout(std::move(parsed));
  } catch (...) {
  }
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
  (void)webView;
  (void)navigation;
  _pageLoaded = YES;
}

- (void)webView:(WKWebView*)webView
    didFailNavigation:(WKNavigation*)navigation
            withError:(NSError*)error {
  (void)webView;
  (void)navigation;
  if (_host->options().smoke_test) {
    self.smokeError = [NSString stringWithFormat:@"navigation failed: %@", error.localizedDescription];
    self.exitCode = 1;
    [self shutdownAndStopRunLoop];
  }
}

- (void)webView:(WKWebView*)webView
    didFailProvisionalNavigation:(WKNavigation*)navigation
                       withError:(NSError*)error {
  (void)webView;
  (void)navigation;
  if (_host->options().smoke_test) {
    self.smokeError =
        [NSString stringWithFormat:@"provisional navigation failed: %@", error.localizedDescription];
    self.exitCode = 1;
    [self shutdownAndStopRunLoop];
  }
}

- (void)tickSmokeTest:(NSTimer*)timer {
  (void)timer;
  if (_shuttingDown) return;
  if (std::chrono::steady_clock::now() >= _smokeDeadline) {
    self.smokeError = @"desktop smoke test timed out before console UI + 3D assets initialized";
    self.exitCode = 1;
    [self shutdownAndStopRunLoop];
    return;
  }
  if (!_pageLoaded || _smokeProbeRunning || _webView == nil) return;
  _smokeProbeRunning = YES;

  [_webView callAsyncJavaScript:@"return await (" @"async () => {"
      @"if (typeof MineTeleopControlLogic !== 'object' || !document.getElementById('cameras') || !document.getElementById('operator-status-strip')) return { ready: false };"
      @"const cameras = document.getElementById('cameras');"
      @"if (!cameras.querySelector('.camera')) { const tile = document.createElement('div'); tile.className = 'camera'; tile.dataset.cameraId = 'front_main'; tile.style.width = '320px'; tile.style.height = '180px'; cameras.appendChild(tile); }"
      @"if (typeof window.__mineTeleopDesktopSyncLayout === 'function') window.__mineTeleopDesktopSyncLayout();"
      @"const [capsRes, sceneRes, glbRes] = await Promise.all([fetch('/api/desktop/capabilities'), fetch('/assets/scene.js'), fetch('/assets/models/haul-truck/haul-truck.glb')]);"
      @"const caps = capsRes.ok ? await capsRes.json() : null;"
      @"const sceneBytes = sceneRes.ok ? (await sceneRes.text()).length : 0;"
      @"const glbBytes = glbRes.ok ? (await glbRes.arrayBuffer()).byteLength : 0;"
      @"const browserRtcDisabled = (caps && caps.video_backend === 'native' && caps.native_receiver_compiled) ? (typeof window.RTCPeerConnection === 'undefined') : true;"
      @"return { ready: true, desktopShell: document.documentElement.dataset.desktopShell || '', capsOk: Boolean(caps && caps.desktop_native_shell && caps.scene_3d_available), browserRtcDisabled, nativeCompiled: Boolean(caps && caps.native_receiver_compiled), sceneBytes, glbBytes };"
      @"})();"
                      arguments:nil
                        inFrame:nil
                 inContentWorld:[WKContentWorld pageWorld]
              completionHandler:^(id result, NSError* error) {
                self->_smokeProbeRunning = NO;
                if (error != nil || ![result isKindOfClass:[NSDictionary class]]) {
                  return;
                }
                NSDictionary* info = (NSDictionary*)result;
                if (![info[@"ready"] boolValue]) return;
                const auto layout = self->_host->video_layout_json();
                if (layout.value("revision", std::uint64_t{0}) == 0 ||
                    self.configuredSublayerCount == 0) {
                  return;
                }
                const bool capsOk = [info[@"capsOk"] boolValue];
                const bool browserRtcDisabled = [info[@"browserRtcDisabled"] boolValue];
                const bool nativeCompiled = [info[@"nativeCompiled"] boolValue];
                const long sceneBytes = [info[@"sceneBytes"] longValue];
                const long glbBytes = [info[@"glbBytes"] longValue];
                NSString* shell = info[@"desktopShell"] != nil ? info[@"desktopShell"] : @"";
                if (!capsOk || !browserRtcDisabled || sceneBytes < 1000 || glbBytes < 1000 ||
                    ![shell isEqualToString:@"native"]) {
                  self.smokeError = [NSString stringWithFormat:
                      @"smoke verification failed: capsOk=%d rtcDisabled=%d sceneBytes=%ld glbBytes=%ld shell=%@",
                      capsOk ? 1 : 0, browserRtcDisabled ? 1 : 0, sceneBytes, glbBytes, shell];
                  self.exitCode = 1;
                } else {
                  std::cout << Json{
                      {"event", "desktop_smoke_passed"},
                      {"platform", "macos"},
                      {"url", self->_host->url()},
                      {"video_backend", std::string(to_string(self->_host->effective_video_backend()))},
                      {"native_receiver_compiled", nativeCompiled},
                      {"browser_webrtc_disabled", browserRtcDisabled},
                      {"registered_native_handles", layout.value("registered_native_handles", 0)},
                      {"scene_js_bytes", sceneBytes},
                      {"haul_truck_glb_bytes", glbBytes},
                      {"sublayer_views", static_cast<std::uint64_t>(self.configuredSublayerCount)},
                      {"layout_revision", layout.at("revision")}}.dump() << std::endl;
                  self.exitCode = 0;
                }
                [self shutdownAndStopRunLoop];
              }];
}

- (void)shutdownResources {
  if (_shuttingDown) return;
  _shuttingDown = YES;
  if (_smokeTimer != nil) {
    [_smokeTimer invalidate];
    _smokeTimer = nil;
  }
  if (_realtimePumpTimer != nil) {
    [_realtimePumpTimer invalidate];
    _realtimePumpTimer = nil;
  }
  _host->set_video_layout_callback({});
  _host->set_automation_eval_handler({});

  // Let any active GStreamer Cocoa GL sink finish tearing down on its worker thread
  // while pumping CFRunLoop briefly so dispatch_sync(main_queue) inside GstGLWindowCocoa never deadlocks.
  _host->request_native_session_stop();
  const auto stopDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (_host->native_session_active() && std::chrono::steady_clock::now() < stopDeadline) {
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, false);
  }

  if (_webView != nil) {
    [_webView stopLoading];
    [_webView.configuration.userContentController removeScriptMessageHandlerForName:@"mineTeleopDesktop"];
    [_webView removeFromSuperview];
    _webView = nil;
  }
  for (MineTeleopPassThroughVideoView* view in _videoViews) {
    [view removeFromSuperview];
  }
  [_videoViews removeAllObjects];
  if (_window != nil) {
    [_window setDelegate:nil];
    [_window close];
    _window = nil;
  }
  _host->stop();
  if (_activityToken != nil) {
    [[NSProcessInfo processInfo] endActivity:_activityToken];
    _activityToken = nil;
  }
}

- (void)shutdownAndStopRunLoop {
  [self shutdownResources];
  [NSApp stop:nil];
  NSEvent* wakeup = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                       location:NSMakePoint(0, 0)
                                  modifierFlags:0
                                      timestamp:0
                                   windowNumber:0
                                        context:nil
                                        subtype:0
                                          data1:0
                                          data2:0];
  [NSApp postEvent:wakeup atStart:YES];
}

- (BOOL)windowShouldClose:(NSWindow*)sender {
  (void)sender;
  [self shutdownAndStopRunLoop];
  return NO;
}

- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication*)sender {
  (void)sender;
  [self shutdownResources];
  return NSTerminateNow;
}

@end

int main(int argc, char** argv) {
  @autoreleasepool {
    try {
      const char* executable = (argc > 0 && argv[0] != nullptr) ? argv[0] : "mine-teleop-desktop";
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

      NSApplication* app = [NSApplication sharedApplication];
      if (host.options().smoke_test || host.options().background_window) {
        [app setActivationPolicy:NSApplicationActivationPolicyAccessory];
      } else {
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];
      }

      MineTeleopDesktopDelegate* delegate = [[MineTeleopDesktopDelegate alloc] initWithHost:&host];
      [app setDelegate:delegate];

      if (!host.options().smoke_test) {
        std::cout << Json{
            {"event", "desktop_client_started"},
            {"platform", "macos"},
            {"url", host.url()},
            {"port", host.port()},
            {"video_backend", std::string(to_string(host.effective_video_backend()))},
            {"native_receiver_compiled", host.options().native_receiver_compiled},
            {"scene_3d_available", host.scene_3d_available()}}.dump() << std::endl;
      }

      [app run];

      if (delegate.smokeError != nil) {
        std::cerr << delegate.smokeError.UTF8String << '\n';
      }
      return delegate.exitCode;
    } catch (const std::exception& error) {
      std::cerr << Json{
          {"event", "desktop_client_error"},
          {"platform", mine_teleop::platform_name()},
          {"error", error.what()}}.dump() << std::endl;
      return 2;
    }
  }
}

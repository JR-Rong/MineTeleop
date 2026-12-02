#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <WebKit/WebKit.h>

#include "desktop_client_host.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {
using mine_teleop::Json;
using mine_teleop::desktop::DesktopClientHost;
using mine_teleop::desktop::DesktopClientOptions;
using mine_teleop::desktop::DesktopVideoBackend;
using mine_teleop::desktop::DesktopVideoViewport;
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
  std::chrono::steady_clock::time_point _smokeDeadline;
  BOOL _pageLoaded;
  BOOL _smokeProbeRunning;
  BOOL _shuttingDown;
}

- (instancetype)initWithHost:(DesktopClientHost*)host {
  self = [super init];
  if (self) {
    _host = host;
    _videoViews = [NSMutableArray array];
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

- (void)applyVideoLayout:(const std::vector<DesktopVideoViewport>&)viewports
           nativeActive:(bool)nativeActive {
  if (_shuttingDown || _rootContainer == nil) return;
  while (_videoViews.count < viewports.size()) {
    MineTeleopPassThroughVideoView* view =
        [[MineTeleopPassThroughVideoView alloc] initWithFrame:NSMakeRect(0, 0, 1, 1)];
    [view setWantsLayer:YES];
    view.layer.masksToBounds = YES;
    view.layer.backgroundColor = [[NSColor colorWithSRGBRed:0.01 green:0.02 blue:0.09 alpha:1.0] CGColor];
    [view setHidden:YES];
    [_rootContainer addSubview:view positioned:NSWindowAbove relativeTo:_webView];
    [_videoViews addObject:view];
  }

  const NSRect bounds = _rootContainer.bounds;
  for (NSUInteger i = 0; i < _videoViews.count; ++i) {
    MineTeleopPassThroughVideoView* view = _videoViews[i];
    if (i >= viewports.size()) {
      [view setHidden:YES];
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
  return _videoViews.count;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
  (void)notification;
  const auto& opts = _host->options();
  if (!opts.smoke_test) {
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
  } else {
    [_window center];
    [_window makeKeyAndOrderFront:nil];
    [NSApp activateIgnoringOtherApps:YES];
  }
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

  try {
    std::vector<DesktopVideoViewport> parsed;
    for (id item in rawList) {
      if (![item isKindOfClass:[NSDictionary class]]) continue;
      NSDictionary* entry = (NSDictionary*)item;
      NSString* camId = [entry[@"camera_id"] description];
      if (camId == nil || camId.length == 0) continue;
      DesktopVideoViewport vp;
      vp.camera_id = [camId UTF8String];
      vp.x = [entry[@"x"] doubleValue];
      vp.y = [entry[@"y"] doubleValue];
      vp.width = [entry[@"width"] doubleValue];
      vp.height = [entry[@"height"] doubleValue];
      vp.visible = [entry[@"visible"] boolValue];
      parsed.push_back(std::move(vp));
      if (parsed.size() >= 16) break;
    }
    _host->update_video_layout(std::move(parsed));
  } catch (...) {
  }
}

- (void)webView:(WKWebView*)webView
    decidePolicyForNavigationAction:(WKNavigationAction*)navigationAction
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decisionHandler {
  (void)webView;
  NSURL* url = navigationAction.request.URL;
  NSString* expectedOrigin = [NSString stringWithUTF8String:_host->origin().c_str()];
  NSString* absolute = url.absoluteString != nil ? url.absoluteString : @"";
  if ([absolute hasPrefix:expectedOrigin]) {
    decisionHandler(WKNavigationActionPolicyAllow);
  } else {
    decisionHandler(WKNavigationActionPolicyCancel);
  }
}

- (WKWebView*)webView:(WKWebView*)webView
    createWebViewWithConfiguration:(WKWebViewConfiguration*)configuration
               forNavigationAction:(WKNavigationAction*)navigationAction
                    windowFeatures:(WKWindowFeatures*)windowFeatures {
  (void)webView;
  (void)configuration;
  (void)navigationAction;
  (void)windowFeatures;
  return nil;
}

- (void)webView:(WKWebView*)webView didFinishNavigation:(WKNavigation*)navigation {
  (void)webView;
  (void)navigation;
  _pageLoaded = YES;
}

- (void)webView:(WKWebView*)webView
    didFailProvisionalNavigation:(WKNavigation*)navigation
                       withError:(NSError*)error {
  (void)webView;
  (void)navigation;
  self.smokeError = [NSString stringWithFormat:@"provisional navigation failed: %@", error.localizedDescription];
  if (_host->options().smoke_test) {
    self.exitCode = 1;
    [self shutdownAndStopRunLoop];
  }
}

- (void)tickSmokeTest:(NSTimer*)timer {
  (void)timer;
  if (_shuttingDown) return;
  if (std::chrono::steady_clock::now() >= _smokeDeadline) {
    self.smokeError = @"desktop smoke test timed out waiting for UI + 3D assets";
    self.exitCode = 1;
    [self shutdownAndStopRunLoop];
    return;
  }
  if (!_pageLoaded || _smokeProbeRunning) return;
  _smokeProbeRunning = YES;

  NSString* probeScript = @R"JS(
    (async () => {
      if (typeof MineTeleopControlLogic !== 'object' || !document.getElementById('cameras') ||
          !document.getElementById('operator-status-strip')) {
        return JSON.stringify({ ready: false, reason: 'dom_incomplete' });
      }
      const cameras = document.getElementById('cameras');
      if (!cameras.querySelector('.camera')) {
        const tile = document.createElement('div');
        tile.className = 'camera';
        tile.dataset.cameraId = 'front_main';
        tile.style.minHeight = '220px';
        cameras.appendChild(tile);
      }
      if (typeof window.__mineTeleopDesktopSyncLayout === 'function') {
        window.__mineTeleopDesktopSyncLayout();
      }
      const [capsRes, sceneRes, glbRes] = await Promise.all([
        fetch('/api/desktop/capabilities'),
        fetch('/assets/scene.js'),
        fetch('/assets/models/haul-truck/haul-truck.glb')
      ]);
      const caps = capsRes.ok ? await capsRes.json() : null;
      const sceneBytes = sceneRes.ok ? (await sceneRes.text()).length : 0;
      const glbBytes = glbRes.ok ? (await glbRes.arrayBuffer()).byteLength : 0;
      return JSON.stringify({
        ready: true,
        desktopShell: document.documentElement.dataset.desktopShell || '',
        capsOk: Boolean(caps && caps.desktop_native_shell && caps.scene_3d_available),
        sceneBytes,
        glbBytes
      });
    })()
  )JS";

  [_webView callAsyncJavaScript:@"return await (" @"async () => {"
      @"if (typeof MineTeleopControlLogic !== 'object' || !document.getElementById('cameras') || !document.getElementById('operator-status-strip')) return { ready: false };"
      @"const cameras = document.getElementById('cameras');"
      @"if (!cameras.querySelector('.camera')) { const tile = document.createElement('div'); tile.className = 'camera'; tile.dataset.cameraId = 'front_main'; tile.style.width = '320px'; tile.style.height = '180px'; cameras.appendChild(tile); }"
      @"if (typeof window.__mineTeleopDesktopSyncLayout === 'function') window.__mineTeleopDesktopSyncLayout();"
      @"const [capsRes, sceneRes, glbRes] = await Promise.all([fetch('/api/desktop/capabilities'), fetch('/assets/scene.js'), fetch('/assets/models/haul-truck/haul-truck.glb')]);"
      @"const caps = capsRes.ok ? await capsRes.json() : null;"
      @"const sceneBytes = sceneRes.ok ? (await sceneRes.text()).length : 0;"
      @"const glbBytes = glbRes.ok ? (await glbRes.arrayBuffer()).byteLength : 0;"
      @"return { ready: true, desktopShell: document.documentElement.dataset.desktopShell || '', capsOk: Boolean(caps && caps.desktop_native_shell && caps.scene_3d_available), sceneBytes, glbBytes };"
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
                const long sceneBytes = [info[@"sceneBytes"] longValue];
                const long glbBytes = [info[@"glbBytes"] longValue];
                NSString* shell = info[@"desktopShell"] != nil ? info[@"desktopShell"] : @"";
                if (!capsOk || sceneBytes < 1000 || glbBytes < 1000 ||
                    ![shell isEqualToString:@"native"]) {
                  self.smokeError = [NSString stringWithFormat:
                      @"smoke verification failed: capsOk=%d sceneBytes=%ld glbBytes=%ld shell=%@",
                      capsOk ? 1 : 0, sceneBytes, glbBytes, shell];
                  self.exitCode = 1;
                } else {
                  std::cout << Json{
                      {"event", "desktop_smoke_passed"},
                      {"platform", "macos"},
                      {"url", self->_host->url()},
                      {"video_backend", std::string(to_string(self->_host->effective_video_backend()))},
                      {"scene_js_bytes", sceneBytes},
                      {"haul_truck_glb_bytes", glbBytes},
                      {"sublayer_views", static_cast<std::uint64_t>(self.configuredSublayerCount)},
                      {"layout_revision", layout.at("revision")}}.dump() << std::endl;
                  self.exitCode = 0;
                }
                [self shutdownAndStopRunLoop];
              }];
  (void)probeScript;
}

- (void)shutdownResources {
  if (_shuttingDown) return;
  _shuttingDown = YES;
  if (_smokeTimer != nil) {
    [_smokeTimer invalidate];
    _smokeTimer = nil;
  }
  _host->set_video_layout_callback({});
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

      if (!host.options().smoke_test) {
        std::cout << Json{
            {"event", "desktop_client_started"},
            {"platform", mine_teleop::platform_name()},
            {"url", host.url()},
            {"video_backend", std::string(to_string(host.effective_video_backend()))},
            {"scene_3d_available", host.scene_3d_available()}}.dump() << std::endl;
      }

      NSApplication* app = [NSApplication sharedApplication];
      [app setActivationPolicy:host.options().smoke_test
              ? NSApplicationActivationPolicyAccessory
              : NSApplicationActivationPolicyRegular];
      MineTeleopDesktopDelegate* delegate =
          [[MineTeleopDesktopDelegate alloc] initWithHost:&host];
      [app setDelegate:delegate];
      [app run];
      [delegate shutdownResources];

      if (delegate.exitCode != 0 && delegate.smokeError != nil) {
        std::cerr << Json{
            {"event", "desktop_smoke_failed"},
            {"error", std::string([delegate.smokeError UTF8String])}}.dump() << std::endl;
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

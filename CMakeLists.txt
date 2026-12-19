cmake_minimum_required(VERSION 3.22)

project(mine_teleop VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(WIN32)
  set(MINE_TELEOP_VEHICLE_DEFAULT OFF)
  # winsock2.h/windows.h otherwise define min/max macros before several
  # translation units reach <algorithm> and <limits>. Keep this directory-wide
  # so every current and future Windows target shares the same header contract.
  add_compile_definitions(NOMINMAX)
else()
  set(MINE_TELEOP_VEHICLE_DEFAULT ON)
endif()

option(MINE_TELEOP_BUILD_TESTS "Build the native C++ test suites" OFF)
option(
  MINE_TELEOP_BUILD_PORTABLE_CONTROL_TESTS
  "Build portable native control safety tests"
  OFF
)
option(MINE_TELEOP_BUILD_CONTROL_CLIENT "Build the portable control client" ON)
option(MINE_TELEOP_DESKTOP_NATIVE_RECEIVER "Enable native GStreamer receiver and DataChannel control in mine-teleop-desktop when available" ON)
option(MINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER "Fail CMake configuration if native GStreamer packages for mine-teleop-desktop are missing" OFF)
option(MINE_TELEOP_BUILD_SIGNALING_SERVER "Build the standalone signaling server" ON)
option(MINE_TELEOP_BUILD_VEHICLE_RUNTIME "Build Linux vehicle media and packaging targets" ${MINE_TELEOP_VEHICLE_DEFAULT})
option(MINE_TELEOP_BUILD_BENCH_PROBES "Build explicit camera bench tools (never automatic tests)" OFF)
option(MINE_TELEOP_BUILD_WINDOWS_NATIVE_RECEIVER "Build the opt-in Windows receive-only diagnostic" OFF)
option(MINE_TELEOP_BUILD_VENDOR_CAMERA_BRIDGES "Build camera bridges when bundled vendor SDKs are present" ON)
option(MINE_TELEOP_BUILD_ARAVIS_CAMERA_BRIDGE "Build the lightweight Aravis USB3 Vision camera bridge" ON)
option(MINE_TELEOP_ENABLE_BENCH_EXPERIMENTS "Compile isolated-mock bench diagnostics into runtime binaries (release bundles set OFF)" ON)
option(MINE_TELEOP_FETCH_MISSING_DEPS "Fetch pinned yaml-cpp and nlohmann-json sources when absent" OFF)
set(MINE_TELEOP_MVS_SDK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/vendor/mvs" CACHE PATH "Bundled Hikrobot MVS SDK root")
set(MINE_TELEOP_CURL_LINKAGE "unknown" CACHE STRING "How libcurl is linked into the control client")

find_package(Threads REQUIRED)
if(WIN32)
  find_package(ZLIB REQUIRED)
endif()
find_package(CURL REQUIRED)
if(APPLE)
  find_library(MINE_TELEOP_SECURITY_FRAMEWORK Security REQUIRED)
else()
  find_package(OpenSSL REQUIRED)
endif()
find_package(yaml-cpp QUIET)
find_package(nlohmann_json QUIET)
if((NOT TARGET yaml-cpp AND NOT TARGET yaml-cpp::yaml-cpp) OR NOT TARGET nlohmann_json::nlohmann_json)
  if(NOT MINE_TELEOP_FETCH_MISSING_DEPS)
    message(FATAL_ERROR
      "yaml-cpp and nlohmann-json are required. Install them or configure with "
      "-DMINE_TELEOP_FETCH_MISSING_DEPS=ON to fetch the pinned sources.")
  endif()
  include(FetchContent)
  # yaml-cpp 0.8.0 still declares an older policy baseline. CMake 4 requires
  # callers to opt in explicitly when embedding that pinned release.
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
  set(YAML_CPP_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(YAML_CPP_BUILD_TOOLS OFF CACHE BOOL "" FORCE)
  set(JSON_BuildTests OFF CACHE INTERNAL "")
  if(NOT TARGET yaml-cpp AND NOT TARGET yaml-cpp::yaml-cpp)
    FetchContent_Declare(
      yaml_cpp
      URL https://codeload.github.com/jbeder/yaml-cpp/tar.gz/f7320141120f720aecc4c32be25586e7da9eb978
      URL_HASH SHA256=2fd3bf695ccc056835a70dd6d3046312cc1004e8338b8b5c91646918a27b7ef6
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(yaml_cpp)
  endif()
  if(NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(
      nlohmann_json
      URL https://codeload.github.com/nlohmann/json/tar.gz/65ee68451d8eb2b5f3a30b410476ab83deb3289b
      URL_HASH SHA256=13ef31d691947940a08909f8e0772f1d7d68e5da1678ee812a49c4bb0c996b2f
      DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(nlohmann_json)
  endif()
endif()
if(TARGET yaml-cpp::yaml-cpp)
  set(MINE_TELEOP_YAML_TARGET yaml-cpp::yaml-cpp)
else()
  set(MINE_TELEOP_YAML_TARGET yaml-cpp)
endif()
include(GNUInstallDirs)
include(cmake/SplitMsvcStringLiterals.cmake)

set(MINE_TELEOP_CONTROL_LOGIC_JS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/control_logic.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINE_TELEOP_CONTROL_LOGIC_JS_SOURCE}")
file(READ "${MINE_TELEOP_CONTROL_LOGIC_JS_SOURCE}" MINE_TELEOP_CONTROL_LOGIC_JS)
# Embed camera presentation alongside control logic so native packages need no extra script fetch.
set(MINE_TELEOP_CAMERA_VIEW_JS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/camera_view.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINE_TELEOP_CAMERA_VIEW_JS_SOURCE}")
file(READ "${MINE_TELEOP_CAMERA_VIEW_JS_SOURCE}" MINE_TELEOP_CAMERA_VIEW_JS)
string(APPEND MINE_TELEOP_CONTROL_LOGIC_JS "\n${MINE_TELEOP_CAMERA_VIEW_JS}")
set(MINE_TELEOP_SESSION_LOG_JS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/session_logs.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINE_TELEOP_SESSION_LOG_JS_SOURCE}")
file(READ "${MINE_TELEOP_SESSION_LOG_JS_SOURCE}" MINE_TELEOP_SESSION_LOG_JS)
string(APPEND MINE_TELEOP_CONTROL_LOGIC_JS "\n${MINE_TELEOP_SESSION_LOG_JS}")
set(MINE_TELEOP_CONTROL_TRANSPORT_JS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/control_transport.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINE_TELEOP_CONTROL_TRANSPORT_JS_SOURCE}")
file(READ "${MINE_TELEOP_CONTROL_TRANSPORT_JS_SOURCE}" MINE_TELEOP_CONTROL_TRANSPORT_JS)
string(APPEND MINE_TELEOP_CONTROL_LOGIC_JS "\n${MINE_TELEOP_CONTROL_TRANSPORT_JS}")
set(MINE_TELEOP_CONTROL_WORKER_JS_SOURCE "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/control_transport_worker.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${MINE_TELEOP_CONTROL_WORKER_JS_SOURCE}")
file(READ "${MINE_TELEOP_CONTROL_WORKER_JS_SOURCE}" MINE_TELEOP_CONTROL_WORKER_JS)
string(APPEND MINE_TELEOP_CONTROL_LOGIC_JS "\n${MINE_TELEOP_CONTROL_WORKER_JS}")
string(REPLACE "\r\n" "\n" MINE_TELEOP_CONTROL_LOGIC_JS "${MINE_TELEOP_CONTROL_LOGIC_JS}")
string(REPLACE "\r" "\n" MINE_TELEOP_CONTROL_LOGIC_JS "${MINE_TELEOP_CONTROL_LOGIC_JS}")
mine_teleop_make_adjacent_raw_literals(
  "${MINE_TELEOP_CONTROL_LOGIC_JS}"
  "MT_CONTROL_JS"
  MINE_TELEOP_CONTROL_LOGIC_JS_LITERALS
  MINE_TELEOP_CONTROL_LOGIC_JS_CHUNK_COUNT
  MINE_TELEOP_CONTROL_LOGIC_JS_MAX_CHUNK_BYTES
)
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/console_page.html" MINE_TELEOP_CONSOLE_PAGE_HTML)
string(REPLACE "\r\n" "\n" MINE_TELEOP_CONSOLE_PAGE_HTML "${MINE_TELEOP_CONSOLE_PAGE_HTML}")
string(REPLACE "\r" "\n" MINE_TELEOP_CONSOLE_PAGE_HTML "${MINE_TELEOP_CONSOLE_PAGE_HTML}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/console_page.html")
mine_teleop_make_adjacent_raw_literals(
  "${MINE_TELEOP_CONSOLE_PAGE_HTML}"
  "MT_CONSOLE_HTML"
  MINE_TELEOP_CONSOLE_PAGE_HTML_LITERALS
  MINE_TELEOP_CONSOLE_PAGE_HTML_CHUNK_COUNT
  MINE_TELEOP_CONSOLE_PAGE_HTML_MAX_CHUNK_BYTES
)
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/mine_teleop")
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/cpp/web/console_page.html" MINE_TELEOP_CONSOLE_CPP_SHA256)
string(SHA256 MINE_TELEOP_CONSOLE_SOURCE_SHA256
  "${MINE_TELEOP_CONSOLE_CPP_SHA256}|${MINE_TELEOP_CONTROL_LOGIC_JS}")
configure_file(
  cmake/control_logic_js.hpp.in
  "${CMAKE_CURRENT_BINARY_DIR}/generated/mine_teleop/control_logic_js.hpp"
  @ONLY
)

function(mine_teleop_enable_warnings target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive-)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror=return-type)
  endif()
endfunction()

add_library(mine_teleop_vcu cpp/src/vcu.cpp)
target_include_directories(mine_teleop_vcu
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>
    $<INSTALL_INTERFACE:include>
)
mine_teleop_enable_warnings(mine_teleop_vcu)

# This library is the shared protocol/session/HTTP core used by all control
# packages. It intentionally has no camera, JPEG, or GStreamer dependency.
add_library(mine_teleop_runtime
  cpp/src/protocol_types.cpp
  cpp/src/safety_state_machine.cpp
  cpp/src/vehicle_config.cpp
  cpp/src/vehicle_adapter.cpp
  cpp/src/vehicle_control_service.cpp
  cpp/src/control_recovery.cpp
  cpp/src/http.cpp
  cpp/src/http_server.cpp
  cpp/src/mobile_approval.cpp
  cpp/src/signaling_service.cpp
  cpp/src/driver_console_runtime.cpp
  cpp/src/platform.cpp
  cpp/src/websocket.cpp
  cpp/src/console_assets.cpp
  cpp/src/session_logs.cpp
)
target_include_directories(mine_teleop_runtime
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/deployments/chassis-control-bridge
    ${CMAKE_CURRENT_BINARY_DIR}/generated
)
target_link_libraries(mine_teleop_runtime
  PUBLIC
    CURL::libcurl
    Threads::Threads
    ${MINE_TELEOP_YAML_TARGET}
    nlohmann_json::nlohmann_json
    ${CMAKE_DL_LIBS}
)
if(APPLE)
  target_link_libraries(mine_teleop_runtime PUBLIC "${MINE_TELEOP_SECURITY_FRAMEWORK}")
else()
  target_link_libraries(mine_teleop_runtime PUBLIC OpenSSL::Crypto)
endif()
if(WIN32)
  target_compile_definitions(mine_teleop_runtime PUBLIC _WIN32_WINNT=0x0601)
  target_link_libraries(mine_teleop_runtime PUBLIC ws2_32 shell32 winmm)
endif()
mine_teleop_enable_warnings(mine_teleop_runtime)

# Bench- and viewer-only headers (cpp/bench/include/mine_teleop/bench). They are not part of the runtime
# library's include tree, so they are never installed with it. A target opts in by linking this library.
# It carries only the include directory: several header-only tests deliberately do not link the runtime.
add_library(mine_teleop_bench INTERFACE)
target_include_directories(mine_teleop_bench INTERFACE $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/bench/include>)

function(mine_teleop_copy_msvc_runtime target)
  if(MSVC)
    # Put the compiler's redistributable CRT next to the executable. Operators
    # do not need a separate Visual C++ Redistributable installation.
    set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP TRUE)
    include(InstallRequiredSystemLibraries)
    if(NOT CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
      message(FATAL_ERROR "MSVC redistributable libraries are required for portable Windows target ${target}")
    endif()
    foreach(runtime_library IN LISTS CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS)
      add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          "${runtime_library}" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    endforeach()
  endif()
endfunction()

if(MINE_TELEOP_BUILD_SIGNALING_SERVER)
  add_executable(mine-teleop-signaling-server cpp/apps/mine_teleop_signaling.cpp)
  target_link_libraries(mine-teleop-signaling-server PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-signaling-server)
  mine_teleop_copy_msvc_runtime(mine-teleop-signaling-server)
  if(NOT APPLE)
    install(TARGETS mine-teleop-signaling-server RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  endif()
endif()

if(MINE_TELEOP_BUILD_CONTROL_CLIENT)
  add_executable(mine-teleop-control cpp/apps/mine_teleop_control.cpp)
  target_link_libraries(mine-teleop-control PRIVATE mine_teleop_runtime)
  target_compile_definitions(
    mine-teleop-control
    PRIVATE MINE_TELEOP_CURL_LINKAGE="${MINE_TELEOP_CURL_LINKAGE}"
  )
  mine_teleop_enable_warnings(mine-teleop-control)
  mine_teleop_copy_msvc_runtime(mine-teleop-control)
  set_target_properties(mine-teleop-control PROPERTIES
    BUILD_RPATH "$ORIGIN/../lib"
    INSTALL_RPATH "$ORIGIN/../lib"
  )
  install(TARGETS mine-teleop-control RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

  add_library(mine_teleop_desktop_host
    cpp/apps/desktop_client/desktop_client_host.cpp
  )
  target_include_directories(mine_teleop_desktop_host
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/cpp/apps/desktop_client
  )
  target_link_libraries(mine_teleop_desktop_host PUBLIC mine_teleop_runtime PRIVATE mine_teleop_bench)
  if(MINE_TELEOP_DESKTOP_NATIVE_RECEIVER AND (APPLE OR WIN32))
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
      pkg_check_modules(DESKTOP_GST QUIET IMPORTED_TARGET
        gstreamer-1.0>=1.20 gstreamer-app-1.0>=1.20 gstreamer-sdp-1.0>=1.20
        gstreamer-webrtc-1.0>=1.20 gstreamer-rtp-1.0>=1.20 gstreamer-video-1.0>=1.20 nice>=0.1.18)
      if(APPLE)
        pkg_check_modules(DESKTOP_GL QUIET IMPORTED_TARGET gstreamer-gl-1.0>=1.22)
      else()
        pkg_check_modules(DESKTOP_GL QUIET IMPORTED_TARGET gstreamer-gl-1.0>=1.20)
      endif()
    endif()
    set(MINE_TELEOP_DESKTOP_GST_USABLE FALSE)
    if(DESKTOP_GST_FOUND AND DESKTOP_GL_FOUND)
      if(NOT APPLE OR NOT DESKTOP_GST_gstreamer-1.0_VERSION VERSION_LESS 1.22)
        set(MINE_TELEOP_DESKTOP_GST_USABLE TRUE)
      endif()
    endif()
    if(MINE_TELEOP_DESKTOP_GST_USABLE)
      target_compile_definitions(mine_teleop_desktop_host PUBLIC MINE_TELEOP_DESKTOP_HAS_NATIVE_RECEIVER=1)
      target_link_libraries(mine_teleop_desktop_host PRIVATE PkgConfig::DESKTOP_GST PkgConfig::DESKTOP_GL)
      message(STATUS "mine-teleop-desktop: native GStreamer receiver + DataChannel enabled (${DESKTOP_GST_gstreamer-1.0_VERSION})")
    elseif(MINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER)
      message(FATAL_ERROR "MINE_TELEOP_REQUIRE_DESKTOP_NATIVE_RECEIVER is ON, but GStreamer/GL/libnice pkg-config packages were not found")
    else()
      message(STATUS "mine-teleop-desktop: GStreamer packages not found in PKG_CONFIG_PATH; building fallback WebRtcElement backend")
    endif()
  endif()
  if(MSVC)
    target_compile_options(mine_teleop_desktop_host PRIVATE /utf-8)
  endif()
  mine_teleop_enable_warnings(mine_teleop_desktop_host)

  if(APPLE)
    enable_language(OBJCXX)
    add_executable(mine-teleop-desktop cpp/apps/desktop_client/desktop_client_macos.mm)
    set_source_files_properties(
      cpp/apps/desktop_client/desktop_client_macos.mm
      PROPERTIES COMPILE_OPTIONS "-fobjc-arc"
    )
    target_link_libraries(mine-teleop-desktop
      PRIVATE
        mine_teleop_desktop_host
        "-framework Cocoa"
        "-framework WebKit"
        "-framework QuartzCore"
    )
    mine_teleop_enable_warnings(mine-teleop-desktop)
    install(TARGETS mine-teleop-desktop RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
  elseif(WIN32)
    set(MINE_TELEOP_WEBVIEW2_VERSION "1.0.2903.40")
    set(MINE_TELEOP_WEBVIEW2_DIR "${CMAKE_BINARY_DIR}/_deps/webview2-${MINE_TELEOP_WEBVIEW2_VERSION}")
    set(MINE_TELEOP_WEBVIEW2_NUPKG "${CMAKE_BINARY_DIR}/_deps/Microsoft.Web.WebView2.${MINE_TELEOP_WEBVIEW2_VERSION}.nupkg")
    if(NOT EXISTS "${MINE_TELEOP_WEBVIEW2_DIR}/build/native/include/WebView2.h")
      file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/_deps")
      file(DOWNLOAD
        "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${MINE_TELEOP_WEBVIEW2_VERSION}"
        "${MINE_TELEOP_WEBVIEW2_NUPKG}"
        EXPECTED_HASH SHA256=ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74
        TLS_VERIFY ON
      )
      file(ARCHIVE_EXTRACT
        INPUT "${MINE_TELEOP_WEBVIEW2_NUPKG}"
        DESTINATION "${MINE_TELEOP_WEBVIEW2_DIR}"
      )
    endif()
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
      set(MINE_TELEOP_WEBVIEW2_ARCH "x64")
    else()
      set(MINE_TELEOP_WEBVIEW2_ARCH "x86")
    endif()
    add_executable(
      mine-teleop-desktop
      WIN32
      cpp/apps/desktop_client/desktop_client_win32.cpp
      packaging/desktop/mine_teleop_desktop.rc
    )
    target_include_directories(mine-teleop-desktop
      PRIVATE
        "${MINE_TELEOP_WEBVIEW2_DIR}/build/native/include"
    )
    target_link_libraries(mine-teleop-desktop
      PRIVATE
        mine_teleop_desktop_host
        "${MINE_TELEOP_WEBVIEW2_DIR}/build/native/${MINE_TELEOP_WEBVIEW2_ARCH}/WebView2Loader.dll.lib"
        ole32
        dwmapi
        user32
        gdi32
        shell32
    )
    add_custom_command(
      TARGET mine-teleop-desktop POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${MINE_TELEOP_WEBVIEW2_DIR}/build/native/${MINE_TELEOP_WEBVIEW2_ARCH}/WebView2Loader.dll"
        "$<TARGET_FILE_DIR:mine-teleop-desktop>/WebView2Loader.dll"
    )
    if(MSVC)
      target_compile_options(mine-teleop-desktop PRIVATE /utf-8)
    endif()
    mine_teleop_enable_warnings(mine-teleop-desktop)
    mine_teleop_copy_msvc_runtime(mine-teleop-desktop)
    install(TARGETS mine-teleop-desktop RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
    install(
      FILES "${MINE_TELEOP_WEBVIEW2_DIR}/build/native/${MINE_TELEOP_WEBVIEW2_ARCH}/WebView2Loader.dll"
      DESTINATION ${CMAKE_INSTALL_BINDIR}
    )
  endif()
endif()

# The receive-only bench also builds on macOS, without Linux camera sources.
if(MINE_TELEOP_BUILD_BENCH_PROBES AND (NOT WIN32 OR MINE_TELEOP_BUILD_WINDOWS_NATIVE_RECEIVER))
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(RECEIVER_GST REQUIRED IMPORTED_TARGET
    gstreamer-1.0>=1.20 gstreamer-app-1.0>=1.20 gstreamer-sdp-1.0>=1.20
    gstreamer-webrtc-1.0>=1.20 gstreamer-rtp-1.0>=1.20 gstreamer-video-1.0>=1.20 nice>=0.1.18)
  if(APPLE AND RECEIVER_GST_gstreamer-1.0_VERSION VERSION_LESS 1.22)
    message(FATAL_ERROR "The macOS receiver requires GStreamer >= 1.22 for its Cocoa main loop")
  endif()
  if(APPLE)
    pkg_check_modules(RECEIVER_GL REQUIRED IMPORTED_TARGET gstreamer-gl-1.0>=1.22)
  elseif(WIN32)
    pkg_check_modules(RECEIVER_GL REQUIRED IMPORTED_TARGET gstreamer-gl-1.0>=1.20)
  endif()
  add_executable(mine-teleop-native-receiver-probe cpp/tests/native_receiver_probe.cpp)
  if(MINE_TELEOP_BUILD_TESTS OR MINE_TELEOP_BUILD_PORTABLE_CONTROL_TESTS)
    add_executable(mine-teleop-native-control-channel-tests cpp/tests/native_control_channel_tests.cpp)
    target_include_directories(mine-teleop-native-control-channel-tests PRIVATE cpp/include)
    target_link_libraries(mine-teleop-native-control-channel-tests PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST)
    target_link_libraries(mine-teleop-native-control-channel-tests PRIVATE mine_teleop_bench)
    mine_teleop_enable_warnings(mine-teleop-native-control-channel-tests)
    add_executable(mine-teleop-native-receiver-mid-integration-tests cpp/tests/native_receiver_mid_integration_tests.cpp)
    target_link_libraries(mine-teleop-native-receiver-mid-integration-tests PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST)
    target_link_libraries(mine-teleop-native-receiver-mid-integration-tests PRIVATE mine_teleop_bench)
    if(APPLE OR WIN32)
      target_link_libraries(mine-teleop-native-receiver-mid-integration-tests PRIVATE PkgConfig::RECEIVER_GL)
    endif()
    mine_teleop_enable_warnings(mine-teleop-native-receiver-mid-integration-tests)
  endif()
  if(NOT WIN32)
    add_executable(mine-teleop-codec-roundtrip-probe cpp/tests/codec_roundtrip_probe.cpp cpp/src/video.cpp)
    target_link_libraries(mine-teleop-codec-roundtrip-probe PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST)
    target_link_libraries(mine-teleop-codec-roundtrip-probe PRIVATE mine_teleop_bench)
    mine_teleop_enable_warnings(mine-teleop-codec-roundtrip-probe)
  endif()
  target_link_libraries(mine-teleop-native-receiver-probe PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST)
  target_link_libraries(mine-teleop-native-receiver-probe PRIVATE mine_teleop_bench)
  if(WIN32)
    add_executable(mine-teleop-windows-viewer WIN32 cpp/apps/windows_native_viewer.cpp)
    target_link_libraries(mine-teleop-windows-viewer PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST PkgConfig::RECEIVER_GL user32 shell32 gdi32 comdlg32)
    target_link_libraries(mine-teleop-windows-viewer PRIVATE mine_teleop_bench)
    target_link_libraries(mine-teleop-native-receiver-probe PRIVATE PkgConfig::RECEIVER_GL)
    if(MSVC)
      target_compile_options(mine-teleop-windows-viewer PRIVATE /utf-8)
      target_link_options(mine-teleop-windows-viewer PRIVATE /MAP)
    endif()
    mine_teleop_enable_warnings(mine-teleop-windows-viewer)
    add_executable(mine-teleop-windows-viewer-observation-tests cpp/tests/windows_native_viewer_observation_tests.cpp)
    target_include_directories(mine-teleop-windows-viewer-observation-tests PRIVATE cpp/include)
    target_link_libraries(mine-teleop-windows-viewer-observation-tests PRIVATE mine_teleop_bench)
    mine_teleop_enable_warnings(mine-teleop-windows-viewer-observation-tests)
  endif()
  if(MINE_TELEOP_BUILD_VEHICLE_RUNTIME)
    target_compile_definitions(mine-teleop-native-receiver-probe PRIVATE MINE_TELEOP_PROBE_EMBEDDED_SENDER=1)
    target_link_libraries(mine-teleop-native-receiver-probe PRIVATE mine_teleop_vehicle_runtime)
  endif()
  mine_teleop_enable_warnings(mine-teleop-native-receiver-probe)
  if(APPLE)
    target_link_libraries(mine-teleop-native-receiver-probe PRIVATE PkgConfig::RECEIVER_GL)
    set(MINE_TELEOP_NODE_API_INCLUDE "" CACHE PATH "Node-API headers; opt in to macOS hybrid media bench")
    if(MINE_TELEOP_NODE_API_INCLUDE)
      enable_language(OBJCXX)
      add_library(mine-teleop-native-video-layer MODULE cpp/tests/native_video_layer.mm)
      target_include_directories(mine-teleop-native-video-layer PRIVATE "${MINE_TELEOP_NODE_API_INCLUDE}")
      target_link_libraries(mine-teleop-native-video-layer PRIVATE mine_teleop_runtime PkgConfig::RECEIVER_GST PkgConfig::RECEIVER_GL "-framework Cocoa" "-framework QuartzCore")
      target_link_libraries(mine-teleop-native-video-layer PRIVATE mine_teleop_bench)
      target_link_options(mine-teleop-native-video-layer PRIVATE "-undefined" "dynamic_lookup")
      set_target_properties(mine-teleop-native-video-layer PROPERTIES PREFIX "" SUFFIX ".node" OBJCXX_STANDARD 20)
    endif()
  endif()
endif()

if(MINE_TELEOP_BUILD_VEHICLE_RUNTIME)
  if(WIN32)
    message(FATAL_ERROR "The vehicle media runtime is Linux-only; configure with -DMINE_TELEOP_BUILD_VEHICLE_RUNTIME=OFF")
  endif()
  find_package(JPEG REQUIRED)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(GSTREAMER REQUIRED IMPORTED_TARGET
    gstreamer-1.0>=1.20
    gstreamer-app-1.0>=1.20
    gstreamer-sdp-1.0>=1.20
    gstreamer-webrtc-1.0>=1.20
    gstreamer-video-1.0>=1.20
    nice>=0.1.18
  )

  add_library(mine_teleop_vehicle_runtime
    cpp/src/media.cpp
    cpp/src/video.cpp
    cpp/src/vehicle_signaling_client.cpp
    cpp/src/vehicle_control_link.cpp
    cpp/src/vehicle_control_recovery.cpp
    cpp/src/vehicle_gst_pipeline.cpp
  )
  # Vehicle media runtime units are part of this library. Release bundles build with the option OFF.
  target_compile_definitions(mine_teleop_vehicle_runtime PRIVATE
    MINE_TELEOP_BENCH_EXPERIMENTS=$<IF:$<BOOL:${MINE_TELEOP_ENABLE_BENCH_EXPERIMENTS}>,1,0>)
  target_include_directories(mine_teleop_vehicle_runtime
    PUBLIC
      $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/cpp/include>
      $<INSTALL_INTERFACE:include>
  )
  target_link_libraries(mine_teleop_vehicle_runtime
    PUBLIC
      mine_teleop_runtime
      JPEG::JPEG
      PkgConfig::GSTREAMER
  )
  mine_teleop_enable_warnings(mine_teleop_vehicle_runtime)

  if(MINE_TELEOP_BUILD_BENCH_PROBES)
    pkg_check_modules(GSTREAMER_RTP REQUIRED IMPORTED_TARGET gstreamer-rtp-1.0>=1.20)
    add_executable(mine-teleop-bench-capture-probe cpp/tests/bench_capture_probe.cpp)
    target_link_libraries(mine-teleop-bench-capture-probe PRIVATE mine_teleop_vehicle_runtime)
    mine_teleop_enable_warnings(mine-teleop-bench-capture-probe)
    add_executable(mine-teleop-video-loss-recovery-probe cpp/tests/video_loss_recovery_probe.cpp)
    target_link_libraries(mine-teleop-video-loss-recovery-probe PRIVATE mine_teleop_vehicle_runtime PkgConfig::GSTREAMER_RTP)
    mine_teleop_enable_warnings(mine-teleop-video-loss-recovery-probe)
  endif()

  add_executable(mine-teleop cpp/apps/mine_teleop.cpp)
  target_link_libraries(mine-teleop PRIVATE mine_teleop_vehicle_runtime)
  mine_teleop_enable_warnings(mine-teleop)
  set_target_properties(mine-teleop PROPERTIES
    BUILD_RPATH "$ORIGIN/../lib"
    INSTALL_RPATH "$ORIGIN/../lib"
  )

  add_executable(mine-teleop-run cpp/apps/mine_teleop_launcher.cpp)
  mine_teleop_enable_warnings(mine-teleop-run)
  target_link_options(mine-teleop-run PRIVATE -static)

  if(MINE_TELEOP_BUILD_ARAVIS_CAMERA_BRIDGE)
    pkg_check_modules(ARAVIS QUIET IMPORTED_TARGET aravis-0.8)
    if(ARAVIS_FOUND)
      add_executable(mine-teleop-aravis-camera cpp/bridges/aravis_camera_bridge.cpp)
      target_link_libraries(mine-teleop-aravis-camera PRIVATE PkgConfig::ARAVIS JPEG::JPEG)
      mine_teleop_enable_warnings(mine-teleop-aravis-camera)
      set_target_properties(mine-teleop-aravis-camera PROPERTIES
        BUILD_RPATH "$ORIGIN/../lib"
        INSTALL_RPATH "$ORIGIN/../lib"
      )
      install(TARGETS mine-teleop-aravis-camera RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
      message(STATUS "Aravis USB3 Vision bridge enabled")
    else()
      message(STATUS "Aravis 0.8 development files not found; Aravis camera bridge will not be installed")
    endif()
  endif()

  if(MINE_TELEOP_BUILD_VENDOR_CAMERA_BRIDGES)
    find_path(MINE_TELEOP_MVS_INCLUDE_DIR
      NAMES MvCameraControl.h
      HINTS "${MINE_TELEOP_MVS_SDK_ROOT}/include"
      NO_DEFAULT_PATH
    )
    find_library(MINE_TELEOP_MVS_LIBRARY
      NAMES MvCameraControl
      HINTS
        "${MINE_TELEOP_MVS_SDK_ROOT}/lib"
        "${MINE_TELEOP_MVS_SDK_ROOT}/lib/64"
        "${MINE_TELEOP_MVS_SDK_ROOT}/lib/x86_64"
      NO_DEFAULT_PATH
    )
    if(MINE_TELEOP_MVS_INCLUDE_DIR AND MINE_TELEOP_MVS_LIBRARY)
      add_executable(mine-teleop-mvs-camera cpp/bridges/mvs_camera_bridge.cpp)
      target_include_directories(mine-teleop-mvs-camera PRIVATE "${MINE_TELEOP_MVS_INCLUDE_DIR}")
      target_link_libraries(mine-teleop-mvs-camera PRIVATE "${MINE_TELEOP_MVS_LIBRARY}")
      set_target_properties(mine-teleop-mvs-camera PROPERTIES INSTALL_RPATH "$ORIGIN/../lib/vendor/mvs")
      install(TARGETS mine-teleop-mvs-camera RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
      install(DIRECTORY "${MINE_TELEOP_MVS_SDK_ROOT}/lib/" DESTINATION ${CMAKE_INSTALL_LIBDIR}/vendor/mvs
        FILES_MATCHING PATTERN "*.so" PATTERN "*.so.*")
      message(STATUS "Hikrobot MVS bridge enabled from ${MINE_TELEOP_MVS_SDK_ROOT}")
    else()
      message(STATUS "Hikrobot MVS SDK not bundled; MVS bridge will not be installed")
    endif()
  endif()

  install(TARGETS mine-teleop mine-teleop-run mine_teleop_vehicle_runtime
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  )
endif()

install(TARGETS mine_teleop_runtime
  LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
)
install(PROGRAMS scripts/deploy/setup_orin_isx031.sh DESTINATION share/mine-teleop/scripts)
install(DIRECTORY cpp/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY configs/ DESTINATION share/mine-teleop/configs)
install(DIRECTORY cpp/web/assets/ DESTINATION share/mine-teleop/assets)
install(DIRECTORY protocol/ DESTINATION share/mine-teleop/protocol)

if(MINE_TELEOP_BUILD_PORTABLE_CONTROL_TESTS)
  enable_testing()
  add_executable(
    mine-teleop-native-control-intent-tests
    cpp/tests/native_control_intent_tests.cpp
  )
  target_link_libraries(
    mine-teleop-native-control-intent-tests
    PRIVATE mine_teleop_runtime
  )
  mine_teleop_enable_warnings(mine-teleop-native-control-intent-tests)
  add_test(
    NAME mine-teleop-native-control-intent-tests
    COMMAND mine-teleop-native-control-intent-tests
  )
  add_executable(mine-teleop-native-view-only-integration-tests cpp/tests/native_view_only_integration_tests.cpp)
  target_link_libraries(mine-teleop-native-view-only-integration-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-native-view-only-integration-tests)
  add_test(NAME mine-teleop-native-view-only-integration-tests COMMAND mine-teleop-native-view-only-integration-tests)
  set_tests_properties(mine-teleop-native-view-only-integration-tests PROPERTIES TIMEOUT 20)
  add_executable(mine-teleop-native-control-mailbox-tests cpp/tests/native_control_mailbox_tests.cpp)
  target_link_libraries(mine-teleop-native-control-mailbox-tests PRIVATE mine_teleop_runtime)
  target_link_libraries(mine-teleop-native-control-mailbox-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-native-control-mailbox-tests)
  add_test(NAME mine-teleop-native-control-mailbox-tests COMMAND mine-teleop-native-control-mailbox-tests)
  add_executable(mine-teleop-native-control-publication-tests cpp/tests/native_control_publication_tests.cpp)
  target_link_libraries(mine-teleop-native-control-publication-tests PRIVATE mine_teleop_runtime)
  target_link_libraries(mine-teleop-native-control-publication-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-native-control-publication-tests)
  add_test(NAME mine-teleop-native-control-publication-tests COMMAND mine-teleop-native-control-publication-tests)
  add_executable(mine-teleop-native-video-health-tests cpp/tests/native_video_health_tests.cpp)
  target_include_directories(mine-teleop-native-video-health-tests PRIVATE cpp/include)
  target_link_libraries(mine-teleop-native-video-health-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-native-video-health-tests)
  add_test(NAME mine-teleop-native-video-health-tests COMMAND mine-teleop-native-video-health-tests)
  add_executable(mine-teleop-native-control-courier-tests cpp/tests/native_control_courier_tests.cpp)
  target_link_libraries(mine-teleop-native-control-courier-tests PRIVATE mine_teleop_runtime)
  target_link_libraries(mine-teleop-native-control-courier-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-native-control-courier-tests)
  add_test(NAME mine-teleop-native-control-courier-tests COMMAND mine-teleop-native-control-courier-tests)
  add_executable(mine-teleop-native-mock-media-gate-tests cpp/tests/native_mock_media_gate_tests.cpp)
  target_link_libraries(mine-teleop-native-mock-media-gate-tests PRIVATE mine_teleop_runtime)
  target_link_libraries(mine-teleop-native-mock-media-gate-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-native-mock-media-gate-tests)
  add_test(NAME mine-teleop-native-mock-media-gate-tests COMMAND mine-teleop-native-mock-media-gate-tests)
  add_executable(mine-teleop-native-can-feedback-tests cpp/tests/native_can_feedback_tests.cpp)
  target_link_libraries(mine-teleop-native-can-feedback-tests PRIVATE mine_teleop_runtime)
  target_link_libraries(mine-teleop-native-can-feedback-tests PRIVATE mine_teleop_bench)
  if(MSVC)
    target_compile_options(mine-teleop-native-can-feedback-tests PRIVATE /utf-8)
  endif()
  mine_teleop_enable_warnings(mine-teleop-native-can-feedback-tests)
  add_test(NAME mine-teleop-native-can-feedback-tests COMMAND mine-teleop-native-can-feedback-tests)
  find_program(MINE_TELEOP_PARITY_NODE_EXECUTABLE NAMES node nodejs)
  if(MINE_TELEOP_PARITY_NODE_EXECUTABLE)
    add_executable(mine-teleop-native-web-control-probe cpp/tests/native_web_control_probe.cpp)
    target_include_directories(mine-teleop-native-web-control-probe PRIVATE cpp/include)
    target_link_libraries(mine-teleop-native-web-control-probe PRIVATE mine_teleop_bench)
    mine_teleop_enable_warnings(mine-teleop-native-web-control-probe)
    add_test(NAME mine-teleop-native-web-control-parity
      COMMAND ${MINE_TELEOP_PARITY_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/native_web_control_parity.test.cjs
              $<TARGET_FILE:mine-teleop-native-web-control-probe>)
  endif()
endif()

if(MINE_TELEOP_BUILD_TESTS OR MINE_TELEOP_BUILD_PORTABLE_CONTROL_TESTS)
  enable_testing()
  add_executable(mine-teleop-close-fail-safe-tests cpp/tests/close_fail_safe_tests.cpp)
  target_link_libraries(mine-teleop-close-fail-safe-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-close-fail-safe-tests)
  add_test(NAME mine-teleop-close-fail-safe-tests COMMAND mine-teleop-close-fail-safe-tests)
  set_tests_properties(mine-teleop-close-fail-safe-tests PROPERTIES
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  add_executable(mine-teleop-isolated-mock-bench-tests cpp/tests/isolated_mock_bench_tests.cpp)
  target_link_libraries(mine-teleop-isolated-mock-bench-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-isolated-mock-bench-tests)
  add_test(NAME mine-teleop-isolated-mock-bench-tests COMMAND mine-teleop-isolated-mock-bench-tests)
  add_executable(mine-teleop-owned-callback-guard-tests cpp/tests/owned_callback_guard_tests.cpp)
  target_link_libraries(mine-teleop-owned-callback-guard-tests PRIVATE Threads::Threads)
  target_link_libraries(mine-teleop-owned-callback-guard-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-owned-callback-guard-tests)
  add_test(NAME mine-teleop-owned-callback-guard-tests COMMAND mine-teleop-owned-callback-guard-tests)
  set_tests_properties(mine-teleop-owned-callback-guard-tests PROPERTIES TIMEOUT 20)
  add_executable(mine-teleop-transient-hold-policy-tests cpp/tests/transient_hold_policy_tests.cpp)
  target_link_libraries(mine-teleop-transient-hold-policy-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-transient-hold-policy-tests)
  add_test(NAME mine-teleop-transient-hold-policy-tests COMMAND mine-teleop-transient-hold-policy-tests)
  add_executable(mine-teleop-mock-control-trace-tests cpp/tests/mock_control_trace_tests.cpp)
  target_link_libraries(mine-teleop-mock-control-trace-tests PRIVATE mine_teleop_runtime Threads::Threads)
  target_link_libraries(mine-teleop-mock-control-trace-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-mock-control-trace-tests)
  add_test(NAME mine-teleop-mock-control-trace-tests COMMAND mine-teleop-mock-control-trace-tests)
  set_tests_properties(mine-teleop-mock-control-trace-tests PROPERTIES TIMEOUT 60)
  add_executable(mine-teleop-transient-hold-service-tests cpp/tests/transient_hold_service_tests.cpp)
  target_link_libraries(mine-teleop-transient-hold-service-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-transient-hold-service-tests)
  add_test(NAME mine-teleop-transient-hold-service-tests COMMAND mine-teleop-transient-hold-service-tests)
  set_tests_properties(mine-teleop-transient-hold-service-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  add_executable(mine-teleop-ice-route-policy-tests cpp/tests/ice_route_policy_tests.cpp)
  target_link_libraries(mine-teleop-ice-route-policy-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-ice-route-policy-tests)
  add_test(NAME mine-teleop-ice-route-policy-tests COMMAND mine-teleop-ice-route-policy-tests)
  add_executable(mine-teleop-websocket-send-tests cpp/tests/websocket_send_tests.cpp)
  target_link_libraries(mine-teleop-websocket-send-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-websocket-send-tests)
  add_test(NAME mine-teleop-websocket-send-tests COMMAND mine-teleop-websocket-send-tests)
  set_tests_properties(mine-teleop-websocket-send-tests PROPERTIES TIMEOUT 10)
  find_package(Python3 COMPONENTS Interpreter REQUIRED)
  add_test(NAME mine-teleop-native-mock-input-analysis-tests
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/native_mock_input_analyze.test.py)
  # The bounded keep-alive server is a production behavior of the control client
  # on every platform, so its regression must not be Windows-workflow-only.
  if(TARGET mine-teleop-control)
    add_test(NAME mine-teleop-control-http-keepalive-tests
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/control_http_keepalive.test.py"
        $<TARGET_FILE:mine-teleop-control>)
    set_tests_properties(mine-teleop-control-http-keepalive-tests PROPERTIES
      WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 60)
  endif()
  if(TARGET mine-teleop-native-receiver-probe)
    add_test(NAME mine-teleop-native-control-channel-tests COMMAND mine-teleop-native-control-channel-tests)
    set_tests_properties(mine-teleop-native-control-channel-tests PROPERTIES TIMEOUT 30)
    add_test(NAME mine-teleop-native-receiver-mid-integration-tests COMMAND mine-teleop-native-receiver-mid-integration-tests)
    set_tests_properties(mine-teleop-native-receiver-mid-integration-tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_test(NAME mine-teleop-native-receiver-swapped-mid-tests COMMAND mine-teleop-native-receiver-mid-integration-tests --swap-identity)
    set_tests_properties(mine-teleop-native-receiver-swapped-mid-tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_test(NAME mine-teleop-native-receiver-software-frames-tests COMMAND mine-teleop-native-receiver-mid-integration-tests --software-frames)
    set_tests_properties(mine-teleop-native-receiver-software-frames-tests PROPERTIES TIMEOUT 30 SKIP_RETURN_CODE 77)
    add_test(NAME mine-teleop-hybrid-receiver-analyzer-tests
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/hybrid_receiver_analyze.test.py")
    add_test(NAME mine-teleop-receiver-ab-analyzer-tests
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/receiver_ab_analyze.test.py")
    add_test(NAME mine-teleop-native-receiver-pts-tests COMMAND mine-teleop-native-receiver-probe --self-test)
    set_tests_properties(mine-teleop-native-receiver-pts-tests PROPERTIES TIMEOUT 5)
    add_test(NAME mine-teleop-native-receiver-containment-tests
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/native_receiver_containment.test.py"
        $<TARGET_FILE:mine-teleop-native-receiver-probe> "${CMAKE_CURRENT_SOURCE_DIR}/configs/vehicle-agent.orin-cpu-bench.yaml")
    set_tests_properties(mine-teleop-native-receiver-containment-tests PROPERTIES TIMEOUT 15)
  endif()
  if(Python3_Interpreter_FOUND)
    add_test(NAME mine-teleop-websocket-send-tls-tests
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/websocket_send_tls.test.py" $<TARGET_FILE:mine-teleop-websocket-send-tests>)
    set_tests_properties(mine-teleop-websocket-send-tls-tests PROPERTIES TIMEOUT 30)
    set(MINE_TELEOP_RECOVERY_ENFORCER "${CMAKE_CURRENT_BINARY_DIR}/recovery_enforcer.inc")
    add_custom_command(OUTPUT "${MINE_TELEOP_RECOVERY_ENFORCER}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/extract_recovery_enforcer.py"
        --source
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_signaling_client.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_recovery.cpp"
        --output "${MINE_TELEOP_RECOVERY_ENFORCER}"
      DEPENDS
        cpp/tests/extract_recovery_enforcer.py
        cpp/src/vehicle_signaling_client.cpp
        cpp/src/vehicle_control_recovery.cpp
      VERBATIM)
    add_executable(mine-teleop-recovery-enforcer-tests cpp/tests/recovery_enforcer_tests.cpp "${MINE_TELEOP_RECOVERY_ENFORCER}")
    target_include_directories(mine-teleop-recovery-enforcer-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(mine-teleop-recovery-enforcer-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
    mine_teleop_enable_warnings(mine-teleop-recovery-enforcer-tests)
    add_test(NAME mine-teleop-recovery-enforcer-tests COMMAND mine-teleop-recovery-enforcer-tests)
    set_tests_properties(mine-teleop-recovery-enforcer-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 10)
    set(MINE_TELEOP_AUTHORITY_WORKER "${CMAKE_CURRENT_BINARY_DIR}/authority_worker_methods.inc")
    set(MINE_TELEOP_AUTHORITY_CACHE "${CMAKE_CURRENT_BINARY_DIR}/authority_lease_cache.inc")
    add_custom_command(OUTPUT "${MINE_TELEOP_AUTHORITY_WORKER}" "${MINE_TELEOP_AUTHORITY_CACHE}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/extract_authority_worker_methods.py"
        --source
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_signaling_client.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_link.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_recovery.cpp"
        --output "${MINE_TELEOP_AUTHORITY_WORKER}" --lease-cache-output "${MINE_TELEOP_AUTHORITY_CACHE}"
      DEPENDS
        cpp/tests/extract_authority_worker_methods.py
        cpp/src/vehicle_signaling_client.cpp
        cpp/src/vehicle_control_link.cpp
        cpp/src/vehicle_control_recovery.cpp
      VERBATIM)
    add_executable(mine-teleop-authority-worker-tests cpp/tests/authority_worker_tests.cpp "${MINE_TELEOP_AUTHORITY_WORKER}" "${MINE_TELEOP_AUTHORITY_CACHE}")
    target_include_directories(mine-teleop-authority-worker-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(mine-teleop-authority-worker-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
    mine_teleop_enable_warnings(mine-teleop-authority-worker-tests)
    add_test(NAME mine-teleop-authority-worker-tests COMMAND mine-teleop-authority-worker-tests)
    set_tests_properties(mine-teleop-authority-worker-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 10)
    add_test(NAME mine-teleop-authority-cutoff-tests COMMAND mine-teleop-authority-worker-tests --review-r3-only)
    set_tests_properties(mine-teleop-authority-cutoff-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 10)
    set(MINE_TELEOP_AUTHORITY_ENTRY "${CMAKE_CURRENT_BINARY_DIR}/vehicle_authority_entry.inc")
    add_custom_command(OUTPUT "${MINE_TELEOP_AUTHORITY_ENTRY}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/extract_vehicle_authority_entry.py"
        --source "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_link.cpp" --output "${MINE_TELEOP_AUTHORITY_ENTRY}"
      DEPENDS cpp/tests/extract_vehicle_authority_entry.py cpp/src/vehicle_control_link.cpp VERBATIM)
    add_executable(mine-teleop-vehicle-authority-entry-tests cpp/tests/vehicle_authority_entry_tests.cpp "${MINE_TELEOP_AUTHORITY_ENTRY}")
    target_include_directories(mine-teleop-vehicle-authority-entry-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(mine-teleop-vehicle-authority-entry-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
    mine_teleop_enable_warnings(mine-teleop-vehicle-authority-entry-tests)
    add_test(NAME mine-teleop-vehicle-authority-entry-tests COMMAND mine-teleop-vehicle-authority-entry-tests)
    set_tests_properties(mine-teleop-vehicle-authority-entry-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
    set(MINE_TELEOP_FEEDBACK_METHOD "${CMAKE_CURRENT_BINARY_DIR}/feedback_vehicle_method.inc")
    set(MINE_TELEOP_STARTUP_METHOD "${CMAKE_CURRENT_BINARY_DIR}/control_startup_method.inc")
    set(MINE_TELEOP_EARLY_RESULT "${CMAKE_CURRENT_BINARY_DIR}/control_early_result.inc")
    add_custom_command(OUTPUT "${MINE_TELEOP_FEEDBACK_METHOD}" "${MINE_TELEOP_STARTUP_METHOD}" "${MINE_TELEOP_EARLY_RESULT}"
      COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/extract_feedback_vehicle_method.py"
        --source
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_link.cpp"
          "${CMAKE_CURRENT_SOURCE_DIR}/cpp/src/vehicle_control_recovery.cpp"
        --output "${MINE_TELEOP_FEEDBACK_METHOD}" --startup-output "${MINE_TELEOP_STARTUP_METHOD}"
        --result-output "${MINE_TELEOP_EARLY_RESULT}"
      DEPENDS
        cpp/tests/extract_feedback_vehicle_method.py
        cpp/src/vehicle_control_link.cpp
        cpp/src/vehicle_control_recovery.cpp
      VERBATIM)
    add_executable(mine-teleop-feedback-vehicle-method-tests cpp/tests/feedback_vehicle_method_tests.cpp "${MINE_TELEOP_FEEDBACK_METHOD}" "${MINE_TELEOP_STARTUP_METHOD}" "${MINE_TELEOP_EARLY_RESULT}")
    target_include_directories(mine-teleop-feedback-vehicle-method-tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(mine-teleop-feedback-vehicle-method-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
    mine_teleop_enable_warnings(mine-teleop-feedback-vehicle-method-tests)
    add_test(NAME mine-teleop-feedback-vehicle-method-tests COMMAND mine-teleop-feedback-vehicle-method-tests)
    set_tests_properties(mine-teleop-feedback-vehicle-method-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  endif()
  add_executable(mine-teleop-feedback-transport-tests cpp/tests/feedback_transport_tests.cpp)
  target_link_libraries(mine-teleop-feedback-transport-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
  mine_teleop_enable_warnings(mine-teleop-feedback-transport-tests)
  add_test(NAME mine-teleop-feedback-transport-tests COMMAND mine-teleop-feedback-transport-tests)
  add_test(NAME mine-teleop-feedback-candidate-tests COMMAND mine-teleop-feedback-transport-tests --review-r6-only)
  add_test(NAME mine-teleop-feedback-zero-tests COMMAND mine-teleop-feedback-transport-tests --review-r7-only)
  set_tests_properties(mine-teleop-feedback-zero-tests PROPERTIES TIMEOUT 30)
  set_tests_properties(mine-teleop-feedback-candidate-tests PROPERTIES TIMEOUT 30)
  set_tests_properties(mine-teleop-feedback-transport-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_executable(mine-teleop-emergency-stop-tests cpp/tests/emergency_stop_tests.cpp)
  target_link_libraries(mine-teleop-emergency-stop-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
  mine_teleop_enable_warnings(mine-teleop-emergency-stop-tests)
  add_test(NAME mine-teleop-emergency-stop-tests COMMAND mine-teleop-emergency-stop-tests)
  set_tests_properties(mine-teleop-emergency-stop-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_executable(mine-teleop-direct-authority-tests cpp/tests/direct_authority_tests.cpp)
  target_link_libraries(mine-teleop-direct-authority-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
  mine_teleop_enable_warnings(mine-teleop-direct-authority-tests)
  add_test(NAME mine-teleop-direct-authority-tests COMMAND mine-teleop-direct-authority-tests)
  set_tests_properties(mine-teleop-direct-authority-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_executable(mine-teleop-control-transport-integration-tests cpp/tests/control_transport_integration_tests.cpp)
  target_link_libraries(mine-teleop-control-transport-integration-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
  target_link_libraries(mine-teleop-control-transport-integration-tests PRIVATE mine_teleop_bench)
  mine_teleop_enable_warnings(mine-teleop-control-transport-integration-tests)
  add_test(NAME mine-teleop-control-transport-integration-tests COMMAND mine-teleop-control-transport-integration-tests)
  add_test(NAME mine-teleop-native-mock-estop-integration-tests COMMAND mine-teleop-control-transport-integration-tests --mock-estop-only)
  set_tests_properties(mine-teleop-native-mock-estop-integration-tests
    PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_test(NAME mine-teleop-transient-hold-integration-tests
    COMMAND mine-teleop-control-transport-integration-tests --transient-hold-only)
  set_tests_properties(mine-teleop-transient-hold-integration-tests PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 90)
  add_test(NAME mine-teleop-transient-hold-netem-tests
    COMMAND mine-teleop-control-transport-integration-tests --transient-hold-netem)
  set_tests_properties(mine-teleop-transient-hold-netem-tests PROPERTIES
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 90 SKIP_RETURN_CODE 77)
  add_test(NAME mine-teleop-product-direct-integration-tests COMMAND mine-teleop-control-transport-integration-tests --product-only)
  set_tests_properties(mine-teleop-product-direct-integration-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_test(NAME mine-teleop-stale-stop-integration-tests COMMAND mine-teleop-control-transport-integration-tests --review-r4-only)
  add_test(NAME mine-teleop-feedback-zero-integration-tests COMMAND mine-teleop-control-transport-integration-tests --review-r7-only)
  set_tests_properties(mine-teleop-feedback-zero-integration-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  set_tests_properties(mine-teleop-stale-stop-integration-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  set_tests_properties(mine-teleop-control-transport-integration-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" TIMEOUT 30)
  add_executable(mine-teleop-control-transport-tests cpp/tests/control_transport_tests.cpp)
  target_link_libraries(mine-teleop-control-transport-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
  mine_teleop_enable_warnings(mine-teleop-control-transport-tests)
  add_test(NAME mine-teleop-control-transport-tests COMMAND mine-teleop-control-transport-tests)
  set_tests_properties(mine-teleop-control-transport-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  add_executable(mine-teleop-latency-path-tests cpp/tests/latency_path_tests.cpp)
  target_include_directories(mine-teleop-latency-path-tests PRIVATE cpp/include)
  mine_teleop_enable_warnings(mine-teleop-latency-path-tests)
  add_test(NAME mine-teleop-latency-path-tests COMMAND mine-teleop-latency-path-tests)
  add_executable(mine-teleop-diagnostic-queue-tests cpp/tests/diagnostic_queue_tests.cpp)
  target_include_directories(mine-teleop-diagnostic-queue-tests PRIVATE cpp/include)
  target_link_libraries(mine-teleop-diagnostic-queue-tests PRIVATE Threads::Threads)
  mine_teleop_enable_warnings(mine-teleop-diagnostic-queue-tests)
  add_test(NAME mine-teleop-diagnostic-queue-tests COMMAND mine-teleop-diagnostic-queue-tests)
  set_tests_properties(mine-teleop-diagnostic-queue-tests PROPERTIES TIMEOUT 30)
  if(UNIX)
    add_executable(mine-teleop-bench-containment-tests cpp/tests/bench_capture_containment_tests.cpp)
    target_include_directories(mine-teleop-bench-containment-tests PRIVATE cpp/include)
    target_link_libraries(mine-teleop-bench-containment-tests PRIVATE nlohmann_json::nlohmann_json)
    mine_teleop_enable_warnings(mine-teleop-bench-containment-tests)
    add_test(NAME mine-teleop-bench-containment-tests COMMAND mine-teleop-bench-containment-tests)
  endif()
  foreach(suite IN ITEMS clock-fault native-control-ack control-recovery)
    string(REPLACE "-" "_" source_name "${suite}")
    add_executable(mine-teleop-${suite}-tests cpp/tests/${source_name}_tests.cpp)
    target_link_libraries(mine-teleop-${suite}-tests PRIVATE mine_teleop_runtime mine_teleop_vcu)
    mine_teleop_enable_warnings(mine-teleop-${suite}-tests)
    add_test(NAME mine-teleop-${suite}-tests COMMAND mine-teleop-${suite}-tests)
    set_tests_properties(mine-teleop-${suite}-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
  endforeach()
  add_executable(mine-teleop-session-logs-tests cpp/tests/session_logs_tests.cpp)
  target_link_libraries(mine-teleop-session-logs-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-session-logs-tests)
  add_test(NAME mine-teleop-session-logs-tests COMMAND mine-teleop-session-logs-tests)
  set_tests_properties(mine-teleop-session-logs-tests PROPERTIES WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if(MINE_TELEOP_BUILD_TESTS)
  enable_testing()
  if(TARGET mine-teleop-codec-roundtrip-probe)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    add_test(NAME mine-teleop-codec-roundtrip-test
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/codec_roundtrip_probe.py
        --probe $<TARGET_FILE:mine-teleop-codec-roundtrip-probe>
        --decoders avdec_h264,nvv4l2decoder,vtdec_hw
        --width 160 --height 128)
    set_tests_properties(mine-teleop-codec-roundtrip-test PROPERTIES TIMEOUT 15)
  endif()
  add_executable(mine-teleop-console-assets-tests cpp/tests/console_assets_tests.cpp)
  target_link_libraries(mine-teleop-console-assets-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-console-assets-tests)
  add_test(NAME mine-teleop-console-assets-tests COMMAND mine-teleop-console-assets-tests)
  if(MINE_TELEOP_BUILD_CONTROL_CLIENT)
    find_program(MINE_TELEOP_NODE_EXECUTABLE NAMES node nodejs REQUIRED)
    add_test(NAME mine-teleop-camera-view-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/camera_view.test.cjs)
    add_test(NAME mine-teleop-session-logs-js-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/session_logs.test.cjs)
    add_test(NAME mine-teleop-scene-state-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/scene_state.test.mjs)
    add_test(NAME mine-teleop-console-layout-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/console_layout.test.cjs)
    add_test(
      NAME mine-teleop-control-logic-js-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/control_logic.test.cjs
    )
    add_test(NAME mine-teleop-control-transport-js-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/control_transport.test.cjs)
    add_test(NAME mine-teleop-control-worker-js-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/control_transport_worker.test.cjs)
    add_test(NAME mine-teleop-ice-page-tests
      COMMAND ${MINE_TELEOP_NODE_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/ice_page.test.cjs)
  endif()
  if(MINE_TELEOP_BUILD_CONTROL_CLIENT)
    add_executable(mine-teleop-desktop-host-tests cpp/tests/desktop_client_host_tests.cpp)
    target_link_libraries(mine-teleop-desktop-host-tests PRIVATE mine_teleop_desktop_host)
    mine_teleop_enable_warnings(mine-teleop-desktop-host-tests)
    add_test(NAME mine-teleop-desktop-host-tests COMMAND mine-teleop-desktop-host-tests)
    set_tests_properties(mine-teleop-desktop-host-tests
      PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 20)
    if(APPLE)
      add_test(
        NAME mine-teleop-desktop-smoke-tests
        COMMAND mine-teleop-desktop --smoke-test --video-backend=native
      )
      set_tests_properties(mine-teleop-desktop-smoke-tests
        PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} TIMEOUT 20)
    endif()
  endif()
  if(MINE_TELEOP_BUILD_CONTROL_CLIENT AND MINE_TELEOP_BUILD_SIGNALING_SERVER)
    add_executable(mine-teleop-ice-signaling-tests cpp/tests/ice_signaling_tests.cpp)
    target_link_libraries(mine-teleop-ice-signaling-tests PRIVATE mine_teleop_runtime)
    mine_teleop_enable_warnings(mine-teleop-ice-signaling-tests)
    add_test(NAME mine-teleop-ice-signaling-tests COMMAND mine-teleop-ice-signaling-tests)
    set_tests_properties(mine-teleop-ice-signaling-tests PROPERTIES TIMEOUT 60)
  endif()
  if(MINE_TELEOP_BUILD_SIGNALING_SERVER)
    add_test(NAME mine-teleop-signaling-help COMMAND mine-teleop-signaling-server --help)
    set_tests_properties(
      mine-teleop-signaling-help
      PROPERTIES PASS_REGULAR_EXPRESSION "Usage:.*mine-teleop-signaling-server"
    )
    add_test(NAME mine-teleop-signaling-version COMMAND mine-teleop-signaling-server --version)
    set_tests_properties(
      mine-teleop-signaling-version
      PROPERTIES PASS_REGULAR_EXPRESSION "mine-teleop-signaling-server 0\\.2\\.0"
    )
    add_test(
      NAME mine-teleop-signaling-validates-multi-identity-config
      COMMAND ${CMAKE_COMMAND} -E env
        --unset=MINE_TELEOP_DRIVER_PASSWORD
        --unset=MINE_TELEOP_DEVICE_TOKEN
        MINE_TELEOP_DRIVER_001_PASSWORD=test-driver-1
        MINE_TELEOP_DRIVER_002_PASSWORD=test-driver-2
        MINE_TELEOP_VEHICLE_001_TOKEN=test-vehicle-1
        MINE_TELEOP_VEHICLE_002_TOKEN=test-vehicle-2
        $<TARGET_FILE:mine-teleop-signaling-server>
        --config ${CMAKE_CURRENT_SOURCE_DIR}/configs/signaling-server.2x2.dev.yaml
        --validate-config
    )
    set_tests_properties(
      mine-teleop-signaling-validates-multi-identity-config
      PROPERTIES
        PASS_REGULAR_EXPRESSION "\"driver_count\":2.*\"permission_count\":2.*\"vehicle_count\":2"
    )
    add_test(
      NAME mine-teleop-signaling-validates-browser-switch-config
      COMMAND ${CMAKE_COMMAND} -E env
        --unset=MINE_TELEOP_DRIVER_PASSWORD
        --unset=MINE_TELEOP_DEVICE_TOKEN
        MINE_TELEOP_DRIVER_001_PASSWORD=test-driver-1
        MINE_TELEOP_DRIVER_002_PASSWORD=test-driver-2
        MINE_TELEOP_VEHICLE_001_TOKEN=test-vehicle-1
        MINE_TELEOP_VEHICLE_002_TOKEN=test-vehicle-2
        $<TARGET_FILE:mine-teleop-signaling-server>
        --config ${CMAKE_CURRENT_SOURCE_DIR}/configs/signaling-server.browser-switch.dev.yaml
        --validate-config
    )
    set_tests_properties(
      mine-teleop-signaling-validates-browser-switch-config
      PROPERTIES
        PASS_REGULAR_EXPRESSION "\"driver_count\":2.*\"permission_count\":3.*\"vehicle_count\":2"
    )
    add_test(
      NAME mine-teleop-signaling-rejects-mixed-identity-modes
      COMMAND mine-teleop-signaling-server
        --config ${CMAKE_CURRENT_SOURCE_DIR}/configs/signaling-server.2x2.dev.yaml
        --driver-id driver-console-001
        --validate-config
    )
    set_tests_properties(mine-teleop-signaling-rejects-mixed-identity-modes PROPERTIES WILL_FAIL TRUE)
    add_test(
      NAME mine-teleop-signaling-rejects-unknown-option
      COMMAND mine-teleop-signaling-server --definitely-not-an-option
    )
    set_tests_properties(mine-teleop-signaling-rejects-unknown-option PROPERTIES WILL_FAIL TRUE)
    add_test(
      NAME mine-teleop-signaling-rejects-public-bind
      COMMAND mine-teleop-signaling-server --host 0.0.0.0 --port 0
    )
    set_tests_properties(mine-teleop-signaling-rejects-public-bind PROPERTIES WILL_FAIL TRUE)
  endif()
  add_executable(mine-teleop-mobile-approval-tests cpp/tests/mobile_approval_tests.cpp)
  target_link_libraries(mine-teleop-mobile-approval-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-mobile-approval-tests)
  add_test(NAME mine-teleop-mobile-approval-tests COMMAND mine-teleop-mobile-approval-tests)

  add_executable(mine-teleop-mock-login-ttl-tests cpp/tests/mock_login_ttl_tests.cpp)
  target_link_libraries(mine-teleop-mock-login-ttl-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-mock-login-ttl-tests)
  add_test(NAME mine-teleop-mock-login-ttl-tests COMMAND mine-teleop-mock-login-ttl-tests)
  set_tests_properties(mine-teleop-mock-login-ttl-tests PROPERTIES TIMEOUT 20)

  add_executable(mine-teleop-control-tests cpp/tests/control_tests.cpp)
  target_link_libraries(mine-teleop-control-tests PRIVATE mine_teleop_runtime)
  mine_teleop_enable_warnings(mine-teleop-control-tests)
  add_test(NAME mine-teleop-control-tests COMMAND mine-teleop-control-tests)
  set_tests_properties(mine-teleop-control-tests PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

  add_executable(mine-teleop-media-freshness-tests cpp/tests/media_freshness_tests.cpp)
  target_include_directories(mine-teleop-media-freshness-tests PRIVATE cpp/include)
  target_link_libraries(mine-teleop-media-freshness-tests PRIVATE nlohmann_json::nlohmann_json)
  mine_teleop_enable_warnings(mine-teleop-media-freshness-tests)
  add_test(NAME mine-teleop-media-freshness-tests COMMAND mine-teleop-media-freshness-tests)
  if(MINE_TELEOP_BUILD_VEHICLE_RUNTIME)
    add_executable(mine-teleop-nx-wifi-lease-tests cpp/tests/nx_wifi_lease_tests.cpp)
    mine_teleop_enable_warnings(mine-teleop-nx-wifi-lease-tests)
    add_test(NAME mine-teleop-nx-wifi-lease-tests COMMAND mine-teleop-nx-wifi-lease-tests)
    set_tests_properties(mine-teleop-nx-wifi-lease-tests PROPERTIES TIMEOUT 10)
    add_executable(mine-teleop-gstreamer-cold-start-tests cpp/tests/gstreamer_cold_start_tests.cpp)
    target_link_libraries(mine-teleop-gstreamer-cold-start-tests PRIVATE mine_teleop_vehicle_runtime)
    mine_teleop_enable_warnings(mine-teleop-gstreamer-cold-start-tests)
    add_test(NAME mine-teleop-gstreamer-cold-start-tests COMMAND mine-teleop-gstreamer-cold-start-tests)
    set_tests_properties(mine-teleop-gstreamer-cold-start-tests PROPERTIES TIMEOUT 30)
    add_test(NAME mine-teleop-control-console-entry-tests
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/control_console_entry.test.py $<TARGET_FILE:mine-teleop>)
    set_tests_properties(mine-teleop-control-console-entry-tests PROPERTIES TIMEOUT 30)
    add_executable(mine-teleop-media-freshness-gstreamer-tests cpp/tests/media_freshness_gstreamer_tests.cpp)
    target_link_libraries(mine-teleop-media-freshness-gstreamer-tests PRIVATE mine_teleop_vehicle_runtime)
    target_link_libraries(mine-teleop-media-freshness-gstreamer-tests PRIVATE mine_teleop_bench)
    mine_teleop_enable_warnings(mine-teleop-media-freshness-gstreamer-tests)
    add_test(NAME mine-teleop-media-freshness-gstreamer-tests COMMAND mine-teleop-media-freshness-gstreamer-tests)
    set_tests_properties(mine-teleop-media-freshness-gstreamer-tests PROPERTIES TIMEOUT 60)
    add_executable(mine-teleop-ice-fallback-gstreamer-tests cpp/tests/ice_fallback_gstreamer_tests.cpp)
    target_include_directories(mine-teleop-ice-fallback-gstreamer-tests PRIVATE cpp/include)
    target_link_libraries(mine-teleop-ice-fallback-gstreamer-tests PRIVATE PkgConfig::GSTREAMER nlohmann_json::nlohmann_json)
    mine_teleop_enable_warnings(mine-teleop-ice-fallback-gstreamer-tests)
    add_test(NAME mine-teleop-ice-fallback-gstreamer-tests
      COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/ice_fallback_gstreamer.test.py
        $<TARGET_FILE:mine-teleop-ice-fallback-gstreamer-tests>)
    set_tests_properties(mine-teleop-ice-fallback-gstreamer-tests PROPERTIES TIMEOUT 70 SKIP_RETURN_CODE 77)
    add_executable(mine-teleop-vehicle-ice-fallback-runtime-tests cpp/tests/vehicle_ice_fallback_runtime_tests.cpp)
    target_link_libraries(mine-teleop-vehicle-ice-fallback-runtime-tests PRIVATE mine_teleop_vehicle_runtime)
    mine_teleop_enable_warnings(mine-teleop-vehicle-ice-fallback-runtime-tests)
    add_test(NAME mine-teleop-vehicle-ice-fallback-runtime-tests COMMAND mine-teleop-vehicle-ice-fallback-runtime-tests)
    set_tests_properties(mine-teleop-vehicle-ice-fallback-runtime-tests PROPERTIES TIMEOUT 45 WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    add_executable(mine-teleop-webrtc-recovery-tests cpp/tests/webrtc_recovery_gstreamer_tests.cpp)
    target_include_directories(mine-teleop-webrtc-recovery-tests PRIVATE cpp/include)
    target_link_libraries(mine-teleop-webrtc-recovery-tests PRIVATE PkgConfig::GSTREAMER)
    mine_teleop_enable_warnings(mine-teleop-webrtc-recovery-tests)
    add_test(NAME mine-teleop-webrtc-recovery-tests COMMAND mine-teleop-webrtc-recovery-tests)
    set_tests_properties(mine-teleop-webrtc-recovery-tests PROPERTIES TIMEOUT 45)
    if(UNIX)
      find_package(Python3 COMPONENTS Interpreter REQUIRED)
      add_test(NAME mine-teleop-ice-vehicle-callback-mock-tests
        COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/ice_vehicle_callbacks.test.py
          --output ${CMAKE_CURRENT_BINARY_DIR}/ice-vehicle-callback-mock
          --compiler ${CMAKE_CXX_COMPILER}
          --json-include "$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>")
      set_tests_properties(mine-teleop-ice-vehicle-callback-mock-tests PROPERTIES TIMEOUT 90)
      add_test(NAME mine-teleop-ice-gstreamer-init-tests
        COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/ice_gstreamer_init.test.py
          --output ${CMAKE_CURRENT_BINARY_DIR}/ice-gstreamer-init
          --compiler ${CMAKE_CXX_COMPILER}
          --json-include "$<TARGET_PROPERTY:nlohmann_json::nlohmann_json,INTERFACE_INCLUDE_DIRECTORIES>")
      set_tests_properties(mine-teleop-ice-gstreamer-init-tests PROPERTIES TIMEOUT 90)
    endif()
  endif()

  add_executable(mine-teleop-vcu-tests cpp/tests/vcu_tests.cpp)
  target_link_libraries(mine-teleop-vcu-tests PRIVATE mine_teleop_vcu)
  mine_teleop_enable_warnings(mine-teleop-vcu-tests)
  add_test(NAME mine-teleop-vcu-tests COMMAND mine-teleop-vcu-tests)

  if(UNIX AND NOT APPLE)
    enable_language(C)

    function(mine_teleop_add_chassis_abi_fixture
        target version wrong_v4_size wrong_runtime_v3_size
        wrong_stop_context_v1_size has_apply_v3)
      add_library(${target} SHARED
        cpp/tests/fixtures/chassis-bridge-abi/chassis_bridge_abi_fixture.c
      )
      target_include_directories(${target}
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deployments/chassis-control-bridge
      )
      target_compile_definitions(${target}
        PRIVATE
          MINE_TELEOP_TEST_CHASSIS_ABI_VERSION=${version}
          MINE_TELEOP_TEST_CHASSIS_WRONG_V4_SIZE=${wrong_v4_size}
          MINE_TELEOP_TEST_CHASSIS_WRONG_RUNTIME_CONTROL_V3_SIZE=${wrong_runtime_v3_size}
          MINE_TELEOP_TEST_CHASSIS_WRONG_STOP_CONTEXT_V1_SIZE=${wrong_stop_context_v1_size}
          MINE_TELEOP_TEST_CHASSIS_HAS_APPLY_V3=${has_apply_v3}
      )
      set_target_properties(${target} PROPERTIES
        C_STANDARD 11
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
      )
    endfunction()

    mine_teleop_add_chassis_abi_fixture(mine-teleop-chassis-abi-v5-fixture 5U 0 0 0 1)
    mine_teleop_add_chassis_abi_fixture(mine-teleop-chassis-abi-v6-complete-fixture 6U 0 0 0 1)
    mine_teleop_add_chassis_abi_fixture(mine-teleop-chassis-abi-v6-wrong-open-size-fixture 6U 1 0 0 1)
    mine_teleop_add_chassis_abi_fixture(mine-teleop-chassis-abi-v6-wrong-runtime-v3-size-fixture 6U 0 1 0 1)
    mine_teleop_add_chassis_abi_fixture(mine-teleop-chassis-abi-v6-missing-apply-v3-fixture 6U 0 0 0 0)

    add_executable(mine-teleop-chassis-bridge-abi-loader-tests
      cpp/tests/chassis_bridge_abi_loader_tests.cpp
    )
    target_include_directories(mine-teleop-chassis-bridge-abi-loader-tests
      PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/deployments/chassis-control-bridge
    )
    target_link_libraries(mine-teleop-chassis-bridge-abi-loader-tests
      PRIVATE mine_teleop_runtime
    )
    add_dependencies(mine-teleop-chassis-bridge-abi-loader-tests
      mine-teleop-chassis-abi-v5-fixture
      mine-teleop-chassis-abi-v6-complete-fixture
      mine-teleop-chassis-abi-v6-wrong-open-size-fixture
      mine-teleop-chassis-abi-v6-wrong-runtime-v3-size-fixture
      mine-teleop-chassis-abi-v6-missing-apply-v3-fixture
    )
    mine_teleop_enable_warnings(mine-teleop-chassis-bridge-abi-loader-tests)
    add_test(
      NAME mine-teleop-chassis-bridge-abi-loader-tests
      COMMAND mine-teleop-chassis-bridge-abi-loader-tests
        $<TARGET_FILE:mine-teleop-chassis-abi-v5-fixture>
        $<TARGET_FILE:mine-teleop-chassis-abi-v6-complete-fixture>
        $<TARGET_FILE:mine-teleop-chassis-abi-v6-wrong-open-size-fixture>
        $<TARGET_FILE:mine-teleop-chassis-abi-v6-wrong-runtime-v3-size-fixture>
        $<TARGET_FILE:mine-teleop-chassis-abi-v6-missing-apply-v3-fixture>
    )

    # The production bridge links against the field-only ChassisControl
    # package.  This object target compiles the complete bridge against a
    # minimal ABI fixture so logging and SocketCAN changes are still covered
    # in ordinary Docker CI without pretending to validate the vendor library.
    add_library(mine-teleop-chassis-bridge-compile-test OBJECT
      deployments/chassis-control-bridge/chassis_control_bridge.cpp
      deployments/chassis-control-bridge/chassis_bridge_io.cpp
    )
    target_include_directories(mine-teleop-chassis-bridge-compile-test
      PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/cpp/include
        ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/fixtures/chassis-control
    )
    target_compile_definitions(mine-teleop-chassis-bridge-compile-test
      PRIVATE MINE_TELEOP_CHASSIS_TESTING=1
    )
    mine_teleop_enable_warnings(mine-teleop-chassis-bridge-compile-test)
    include(cmake/ChassisDiagnosticsIdentity.cmake)
    mine_teleop_chassis_diagnostics_identity(
      mine-teleop-chassis-bridge-compile-test "${CMAKE_CURRENT_SOURCE_DIR}")

    add_executable(mine-teleop-chassis-bridge-diagnostics-smoke
      cpp/tests/chassis_bridge_diagnostics_smoke.cpp
      $<TARGET_OBJECTS:mine-teleop-chassis-bridge-compile-test>
    )
    target_include_directories(mine-teleop-chassis-bridge-diagnostics-smoke
      PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/cpp/include
        ${CMAKE_CURRENT_SOURCE_DIR}/cpp/tests/fixtures/chassis-control
        ${CMAKE_CURRENT_SOURCE_DIR}/deployments/chassis-control-bridge
    )
    target_link_libraries(mine-teleop-chassis-bridge-diagnostics-smoke
      PRIVATE
        mine_teleop_vcu
        nlohmann_json::nlohmann_json
        Threads::Threads
    )
    mine_teleop_enable_warnings(mine-teleop-chassis-bridge-diagnostics-smoke)
    add_test(
      NAME mine-teleop-chassis-bridge-diagnostics-smoke
      COMMAND mine-teleop-chassis-bridge-diagnostics-smoke
    )
    set_tests_properties(mine-teleop-chassis-bridge-diagnostics-smoke PROPERTIES RUN_SERIAL TRUE)
  endif()

  if(UNIX)
    add_test(
      NAME mine-teleop-runtime-diagnostics-contract
      COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/check_runtime_diagnostics.sh
    )
    add_test(
      NAME mine-teleop-coturn-usage-report-self-test
      COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/coturn_usage_report.sh --self-test
    )
    add_test(
      NAME mine-teleop-turnserver-config-render-self-test
      COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/scripts/deploy/render_turnserver_config.sh --self-test
    )
  endif()

  if(MINE_TELEOP_BUILD_VEHICLE_RUNTIME)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      find_package(Python3 COMPONENTS Interpreter REQUIRED)
      add_test(
        NAME mine-teleop-control-smoke-loopback
        COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/control_smoke_loopback.py
          --binary $<TARGET_FILE:mine-teleop>
          --output-dir ${CMAKE_CURRENT_BINARY_DIR}/control-smoke-loopback-results
      )
      set_tests_properties(mine-teleop-control-smoke-loopback PROPERTIES TIMEOUT 30)
      add_test(
        NAME mine-teleop-media-time-sync-retry-loopback
        COMMAND ${Python3_EXECUTABLE}
          ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/media_time_sync_retry_loopback.py
          --binary $<TARGET_FILE:mine-teleop>
          --output-dir ${CMAKE_CURRENT_BINARY_DIR}/media-time-sync-retry-results
      )
      set_tests_properties(mine-teleop-media-time-sync-retry-loopback PROPERTIES TIMEOUT 45)
    endif()
    add_test(
      NAME mine-teleop-vehicle-runtime-log-relay
      COMMAND bash
        ${CMAKE_CURRENT_SOURCE_DIR}/scripts/test/check_vehicle_runtime_log_relay.sh
        $<TARGET_FILE:mine-teleop-run>
    )
    set_tests_properties(
      mine-teleop-vehicle-runtime-log-relay
      PROPERTIES TIMEOUT 30
    )
    add_executable(mine-teleop-cpp-tests cpp/tests/core_tests.cpp)
    target_link_libraries(mine-teleop-cpp-tests PRIVATE mine_teleop_vehicle_runtime)
    mine_teleop_enable_warnings(mine-teleop-cpp-tests)
    add_test(NAME mine-teleop-cpp-tests COMMAND mine-teleop-cpp-tests)
    set_tests_properties(mine-teleop-cpp-tests PROPERTIES WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  endif()
endif()

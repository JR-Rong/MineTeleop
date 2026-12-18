#include "core_internal.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <optional>
#include <stdexcept>
#include <utility>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#if defined(__linux__)
#include <linux/can/netlink.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace mine_teleop {
using namespace internal;
namespace {
int gear_to_bridge_value(std::string_view gear) {
  if (gear == "N") return 1;
  if (gear == "R") return 2;
  if (gear == "D") return 3;
  if (gear == "P") return 4;
  throw std::invalid_argument("unsupported gear");
}

std::string bridge_value_to_gear(int gear) {
  switch (gear) {
    case 2:
      return "R";
    case 3:
      return "D";
    case 4:
      return "P";
    default:
      return "N";
  }
}

struct BridgeTelemetry {
  double speed_mps;
  int gear;
  double steering_feedback;
  double throttle_feedback;
  double brake_feedback;
  int estop;
  std::uint32_t stop_source;
  std::uint32_t stop_reason;
  std::uint64_t stop_sequence;
};

struct BridgeStopContextV1 {
  std::uint32_t struct_size;
  std::uint32_t stop_source;
  std::uint32_t stop_reason;
  std::uint32_t reserved;
};


struct BridgeOpenConfigV4 {
  std::uint32_t struct_size;
  const char* can_interface;
  double full_scale_motor_torque_nm;
  double hard_speed_limit_mps;
  std::int32_t control_timeout_ms;
  std::int32_t speed_feedback_timeout_ms;
  double speed_pid_kp;
  double speed_pid_ki;
  double speed_pid_kd;
  double speed_pid_derivative_filter_tau_ms;
  std::int32_t speed_pid_max_dt_ms;
  double hard_overspeed_margin_mps;
  double max_ordinary_brake_pressure_bar;
  double motor_torque_rise_rate_nm_per_s;
};

struct BridgeApplyResultV1 {
  std::uint32_t struct_size;
  std::int32_t result_code;
  std::uint32_t issue_id;
  std::uint32_t reserved;
};


struct BridgeRuntimeControlConfigV3 {
  std::uint32_t struct_size;
  std::uint32_t profile_version;
  std::uint64_t profile_revision;
  double target_speed_limit_mps;
  double max_motor_torque_nm;
  double max_brake_pressure_bar;
  double max_steering_request;
  double speed_pid_kp;
  double speed_pid_ki;
  double speed_pid_kd;
  double speed_pid_derivative_filter_tau_ms;
  std::int32_t speed_pid_max_dt_ms;
  std::uint32_t reserved;
  double motor_torque_rise_rate_nm_per_s;
  std::int32_t parking_idle_timeout_ms;
  std::uint32_t parking_reserved;
};

struct BridgeRuntimeControlResultV1 {
  std::uint32_t struct_size;
  std::int32_t result_code;
  std::uint32_t issue_id;
  std::uint32_t reserved;
  std::uint64_t applied_revision;
};

static_assert(sizeof(BridgeApplyResultV1) == 16U);
static_assert(sizeof(BridgeRuntimeControlConfigV3) == 104U);
static_assert(offsetof(BridgeRuntimeControlConfigV3, parking_idle_timeout_ms) == 96U);
static_assert(sizeof(BridgeRuntimeControlResultV1) == 24U);

constexpr std::uint32_t kBridgeApplyIssueNone = 0U;
constexpr std::uint32_t kBridgeApplyIssueDriveGearChangeMovingOrStale = 5U;

std::string bridge_apply_issue_code(std::uint32_t issue_id) {
  return issue_id == kBridgeApplyIssueDriveGearChangeMovingOrStale
      ? "vcu_drive_gear_change_moving_or_stale"
      : "vcu_control_apply_rejected";
}

struct BridgeFeedback {
  int shake_hand_status;
  int epb_status[4];
  int gear_status;
  int mcu_mode[8];
  int eps_mode[4];
  double eps_angle[4];
  int ehb_mode[8];
  double vehicle_speed;
  int vehicle_speed_valid;
  int driver_gear_request;
  int driver_gear_request_valid;
};

struct BridgeHandshakeStatus {
  int state;
  int requested;
  int ready;
  int disarming;
  int parking_ready;
  int driver_gear_request;
  int driver_gear_request_valid;
  int handshake_status;
  int handshake_valid;
  int epb_status[4];
  int epb_valid[4];
  double speed_mps;
  int speed_valid;
  int handshake_revoked;
  int revoked_handshake_status;
  int vmc_fault_code;
  int vmc_fault_code_valid;
  int parking_brake_switch;
  int parking_brake_switch_valid;
  int brake_pedal_switch;
  int brake_pedal_switch_valid;
};

struct BridgeCanFeedbackV1 {
  int feedback_fresh;
  long long max_feedback_age_ms;
  double speed_mps;
  int speed_valid;
  int gear;
  int gear_valid;
  int emergency_switch;
  int driver_gear_request;
  int driver_gear_request_valid;
  int handshake_status;
  int handshake_valid;
  int epb_status[4];
  int epb_valid[4];
  int motor_mode[8];
  int motor_mode_valid[8];
  double motor_torque_nm[8];
  int motor_torque_valid[8];
  double motor_speed_rpm[8];
  int motor_speed_valid[8];
  int steering_mode[4];
  int steering_valid[4];
  double steering_angle_deg[4];
  int brake_mode[8];
  int brake_valid[8];
  double brake_pressure_bar[8];
  int vmc_fault_code;
  int vmc_fault_code_valid;
  int parking_brake_switch;
  int parking_brake_switch_valid;
  int brake_pedal_switch;
  int brake_pedal_switch_valid;
};

static_assert(sizeof(BridgeTelemetry) == 64U);
static_assert(sizeof(BridgeStopContextV1) == 16U);

std::string bridge_stop_source(
    std::uint32_t source_value,
    std::uint32_t reason_value) {
  const auto source = static_cast<VehicleStopSource>(source_value);
  const auto reason = static_cast<VehicleStopReason>(reason_value);
  switch (source) {
    case VehicleStopSource::None:
      return "none";
    case VehicleStopSource::DriverPage:
      return reason == VehicleStopReason::VcuHandshakeDisconnect ||
              reason == VehicleStopReason::DriverDisconnect
          ? "page_disconnect"
          : "page_request";
    case VehicleStopSource::Session:
      return "session_loss";
    case VehicleStopSource::Watchdog:
      return "watchdog";
    case VehicleStopSource::SoftwareFault:
      return "software_fault";
    case VehicleStopSource::PhysicalEmergency:
      return "physical_estop";
    case VehicleStopSource::Unknown:
      return "unknown";
  }
  return "unknown";
}

std::string bridge_stop_reason(std::uint32_t value) {
  switch (static_cast<VehicleStopReason>(value)) {
    case VehicleStopReason::None:
      return "none";
    case VehicleStopReason::OperatorEstop:
      return "operator_estop";
    case VehicleStopReason::VcuHandshakeDisconnect:
      return "vcu_handshake_disconnect";
    case VehicleStopReason::DriverDisconnect:
      return "driver_disconnect";
    case VehicleStopReason::SessionLost:
      return "session_lost";
    case VehicleStopReason::ControlApplyTimeout:
      return "control_apply_timeout";
    case VehicleStopReason::OuterControlTimeout:
      return "outer_control_timeout";
    case VehicleStopReason::FeedbackTimeout:
      return "feedback_timeout";
    case VehicleStopReason::ControlApplyFailed:
      return "control_apply_failed";
    case VehicleStopReason::ChassisControlFault:
      return "chassis_control_fault";
    case VehicleStopReason::CanReceiveFailed:
      return "can_receive_failed";
    case VehicleStopReason::CanSendFailed:
      return "can_send_failed";
    case VehicleStopReason::IoThreadException:
      return "io_thread_exception";
    case VehicleStopReason::HardOverspeed:
      return "hard_overspeed";
    case VehicleStopReason::OppositeDirectionMotion:
      return "opposite_direction_motion";
    case VehicleStopReason::ArmingMotion:
      return "arming_motion";
    case VehicleStopReason::ControlCommandInvalid:
      return "control_command_invalid";
    case VehicleStopReason::PhysicalEmergencySwitch:
      return "physical_emergency_switch";
    case VehicleStopReason::HandshakeRevoked:
      return "handshake_revoked";
    case VehicleStopReason::CriticalCameraFailed:
      return "critical_camera_failed";
    case VehicleStopReason::MediaPipelineFailed:
      return "media_pipeline_failed";
    case VehicleStopReason::VcuStateFault:
      return "vcu_state_fault";
    case VehicleStopReason::SessionProfileRequired:
      return "session_profile_required";
    case VehicleStopReason::CanFeedbackMissing:
      return "can_feedback_missing";
    case VehicleStopReason::AdapterSafetyStatusUnavailable:
      return "adapter_safety_status_unavailable";
    case VehicleStopReason::LegacyUnspecified:
      return "legacy_unspecified";
  }
  return "unknown";
}

std::string bridge_handshake_state(int state) {
  static constexpr std::array<std::string_view, 14> kStates{
      "standby",
      "initial",
      "wait_parallel_handshake",
      "wait_parking_brake_released",
      "wait_gear",
      "wait_actuator_modes",
      "ready",
      "disarm_torque",
      "disarm_stop",
      "disarm_neutral",
      "disarm_parking_brake",
      "disarm_manual",
      "disarmed",
      "fault",
  };
  if (state < 0 || static_cast<std::size_t>(state) >= kStates.size()) {
    return "unknown";
  }
  return std::string(kStates[static_cast<std::size_t>(state)]);
}

template <typename Function>
Function load_symbol(void* handle, const char* name) {
#if defined(_WIN32)
  const auto symbol = GetProcAddress(static_cast<HMODULE>(handle), name);
  if (symbol == nullptr) {
    throw std::runtime_error(
        std::string("dynamic library is missing required symbol ") + name +
        " (Windows error " + std::to_string(GetLastError()) + ")");
  }
  return reinterpret_cast<Function>(symbol);
#else
  dlerror();
  void* symbol = dlsym(handle, name);
  const char* error = dlerror();
  if (error != nullptr || symbol == nullptr) {
    throw std::runtime_error(std::string("dynamic library is missing required symbol ") + name +
                             (error == nullptr ? "" : std::string(": ") + error));
  }
  return reinterpret_cast<Function>(symbol);
#endif
}

template <typename Function>
Function load_optional_symbol(void* handle, const char* name) noexcept {
#if defined(_WIN32)
  return reinterpret_cast<Function>(
      GetProcAddress(static_cast<HMODULE>(handle), name));
#else
  dlerror();
  void* symbol = dlsym(handle, name);
  if (dlerror() != nullptr) return nullptr;
  return reinterpret_cast<Function>(symbol);
#endif
}

void unload_dynamic_library(void* handle) {
  if (handle == nullptr) return;
#if defined(_WIN32)
  FreeLibrary(static_cast<HMODULE>(handle));
#else
  dlclose(handle);
#endif
}

void* open_dynamic_library(const std::filesystem::path& path) {
#if defined(_WIN32)
  void* handle = static_cast<void*>(LoadLibraryW(path.wstring().c_str()));
  if (handle == nullptr) {
    throw std::runtime_error(
        "failed to load dynamic library (Windows error " +
        std::to_string(GetLastError()) + ")");
  }
#else
  void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (handle == nullptr) {
    throw std::runtime_error(
        std::string("failed to load dynamic library: ") + dlerror());
  }
#endif
  return handle;
}


void validate_chassis_bridge_abi_handle(void* handle) {
  using QueryFn = std::uint32_t (*)();
  using OpenV4Fn = int (*)(const BridgeOpenConfigV4*);
  using ApplyFn = int (*)(int, double, double, const double*, int);
  using ApplyV3Fn = int (*)(int, double, double, const double*, int, int, BridgeApplyResultV1*);
  using ConfigureRuntimeControlV3Fn = int (*)(const BridgeRuntimeControlConfigV3*, BridgeRuntimeControlResultV1*);
  using ClearRuntimeControlFn = int (*)(BridgeRuntimeControlResultV1*);
  using SetStopContextV1Fn = int (*)(const BridgeStopContextV1*);
  const auto version = load_symbol<QueryFn>(handle, "mine_teleop_chassis_abi_version")();
  const auto open_v4_size = load_symbol<QueryFn>(handle, "mine_teleop_chassis_open_config_v4_size")();
  const auto runtime_v3_size = load_symbol<QueryFn>(handle, "mine_teleop_chassis_runtime_control_config_v3_size")();
  const auto stop_context_v1_size = load_symbol<QueryFn>(handle, "mine_teleop_chassis_stop_context_v1_size")();
  static_cast<void>(load_symbol<OpenV4Fn>(handle, "mine_teleop_chassis_open_v4"));
  static_cast<void>(load_symbol<ApplyFn>(handle, "mine_teleop_chassis_apply_state"));
  static_cast<void>(load_symbol<ApplyV3Fn>(handle, "mine_teleop_chassis_apply_state_v3"));
  static_cast<void>(load_symbol<ConfigureRuntimeControlV3Fn>(handle, "mine_teleop_chassis_configure_runtime_control_v3"));
  static_cast<void>(load_symbol<ClearRuntimeControlFn>(handle, "mine_teleop_chassis_clear_runtime_control_v1"));
  static_cast<void>(load_symbol<SetStopContextV1Fn>(handle, "mine_teleop_chassis_set_stop_context_v1"));
  if (version != 6U || open_v4_size != sizeof(BridgeOpenConfigV4) ||
      runtime_v3_size != sizeof(BridgeRuntimeControlConfigV3) ||
      stop_context_v1_size != sizeof(BridgeStopContextV1)) {
    throw std::runtime_error(
        "chassis bridge ABI mismatch: expected version 6, open_v4 size " +
        std::to_string(sizeof(BridgeOpenConfigV4)) + ", runtime_v3 size " +
        std::to_string(sizeof(BridgeRuntimeControlConfigV3)) + ", stop_context_v1 size " +
        std::to_string(sizeof(BridgeStopContextV1)) + "; got version " +
        std::to_string(version) + ", open_v4 size " + std::to_string(open_v4_size) +
        ", runtime_v3 size " + std::to_string(runtime_v3_size) +
        ", stop_context_v1 size " + std::to_string(stop_context_v1_size));
  }
}

#if defined(__linux__)
class ScopedFileDescriptor {
 public:
  explicit ScopedFileDescriptor(int value) : value_(value) {}
  ~ScopedFileDescriptor() {
    if (value_ >= 0) ::close(value_);
  }

  ScopedFileDescriptor(const ScopedFileDescriptor&) = delete;
  ScopedFileDescriptor& operator=(const ScopedFileDescriptor&) = delete;

  [[nodiscard]] int get() const { return value_; }

 private:
  int value_;
};

std::runtime_error socketcan_system_error(
    std::string_view operation,
    std::string_view interface,
    int error_number = errno) {
  return std::runtime_error(
      "SocketCAN " + std::string(operation) + " failed for interface " +
      std::string(interface) + ": " + std::strerror(error_number) +
      " (errno " + std::to_string(error_number) + ")");
}

int socketcan_bitrate(int interface_index, std::string_view interface) {
  ScopedFileDescriptor socket_fd(
      ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE));
  if (socket_fd.get() < 0) {
    throw socketcan_system_error("netlink socket", interface);
  }

  struct LinkRequest {
    nlmsghdr header;
    ifinfomsg link;
  };
  LinkRequest request{};
  request.header.nlmsg_len = NLMSG_LENGTH(sizeof(ifinfomsg));
  request.header.nlmsg_type = RTM_GETLINK;
  request.header.nlmsg_flags = NLM_F_REQUEST;
  request.header.nlmsg_seq = 1;
  request.link.ifi_family = AF_UNSPEC;
  request.link.ifi_index = interface_index;

  sockaddr_nl kernel{};
  kernel.nl_family = AF_NETLINK;
  if (::sendto(
          socket_fd.get(),
          &request,
          request.header.nlmsg_len,
          0,
          reinterpret_cast<const sockaddr*>(&kernel),
          sizeof(kernel)) < 0) {
    throw socketcan_system_error("bitrate query", interface);
  }

  std::array<char, 8192> response{};
  while (true) {
    const ssize_t received = ::recv(socket_fd.get(), response.data(), response.size(), 0);
    if (received < 0) {
      if (errno == EINTR) continue;
      throw socketcan_system_error("bitrate response", interface);
    }
    if (received == 0) {
      throw std::runtime_error(
          "SocketCAN bitrate query returned an empty response for interface " +
          std::string(interface));
    }

    int remaining = static_cast<int>(received);
    for (auto* message = reinterpret_cast<nlmsghdr*>(response.data());
         NLMSG_OK(message, remaining);
         message = NLMSG_NEXT(message, remaining)) {
      if (message->nlmsg_seq != request.header.nlmsg_seq) continue;
      if (message->nlmsg_type == NLMSG_ERROR) {
        const auto* error = reinterpret_cast<const nlmsgerr*>(NLMSG_DATA(message));
        if (error->error == 0) continue;
        throw socketcan_system_error("bitrate query", interface, -error->error);
      }
      if (message->nlmsg_type == NLMSG_DONE) {
        throw std::runtime_error(
            "SocketCAN bitrate is unavailable for interface " +
            std::string(interface));
      }
      if (message->nlmsg_type != RTM_NEWLINK) continue;

      const auto* link = reinterpret_cast<const ifinfomsg*>(NLMSG_DATA(message));
      if (link->ifi_index != interface_index) continue;

      std::string link_kind;
      std::optional<int> bitrate;
      int attributes_length = IFLA_PAYLOAD(message);
      for (auto* attribute = IFLA_RTA(link);
           RTA_OK(attribute, attributes_length);
           attribute = RTA_NEXT(attribute, attributes_length)) {
        if (attribute->rta_type != IFLA_LINKINFO) continue;
        int link_info_length = RTA_PAYLOAD(attribute);
        for (auto* link_info = reinterpret_cast<rtattr*>(RTA_DATA(attribute));
             RTA_OK(link_info, link_info_length);
             link_info = RTA_NEXT(link_info, link_info_length)) {
          if (link_info->rta_type == IFLA_INFO_KIND) {
            const auto* begin = static_cast<const char*>(RTA_DATA(link_info));
            const auto* end = begin + RTA_PAYLOAD(link_info);
            link_kind.assign(begin, std::find(begin, end, '\0'));
          } else if (link_info->rta_type == IFLA_INFO_DATA) {
            int can_info_length = RTA_PAYLOAD(link_info);
            for (auto* can_info = reinterpret_cast<rtattr*>(RTA_DATA(link_info));
                 RTA_OK(can_info, can_info_length);
                 can_info = RTA_NEXT(can_info, can_info_length)) {
              if (can_info->rta_type != IFLA_CAN_BITTIMING ||
                  RTA_PAYLOAD(can_info) < static_cast<int>(sizeof(can_bittiming))) {
                continue;
              }
              can_bittiming bit_timing{};
              std::memcpy(&bit_timing, RTA_DATA(can_info), sizeof(bit_timing));
              bitrate = static_cast<int>(bit_timing.bitrate);
            }
          }
        }
      }
      if (link_kind != "can") {
        throw std::runtime_error(
            "configured SocketCAN interface " + std::string(interface) +
            " is not a CAN network device");
      }
      if (!bitrate || *bitrate <= 0) {
        throw std::runtime_error(
            "SocketCAN bitrate is unavailable for interface " +
            std::string(interface));
      }
      return *bitrate;
    }
  }
}

ifreq socketcan_interface_request(
    int socket_fd,
    std::string_view interface,
    unsigned long operation,
    std::string_view operation_name) {
  ifreq request{};
  std::memcpy(request.ifr_name, interface.data(), interface.size());
  request.ifr_name[interface.size()] = '\0';
  if (::ioctl(socket_fd, operation, &request) < 0) {
    throw socketcan_system_error(operation_name, interface);
  }
  return request;
}

void prepare_socketcan(
    std::string_view interface,
    int configured_bitrate,
    int configured_tx_queue_length) {
  if (interface.empty() || interface.size() >= IFNAMSIZ) {
    throw std::runtime_error("configured SocketCAN interface name is invalid");
  }
  ScopedFileDescriptor socket_fd(
      ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0));
  if (socket_fd.get() < 0) {
    throw socketcan_system_error("control socket", interface);
  }

  const auto index_request =
      socketcan_interface_request(socket_fd.get(), interface, SIOCGIFINDEX, "interface lookup");
  const auto flags_request =
      socketcan_interface_request(socket_fd.get(), interface, SIOCGIFFLAGS, "state query");
  if ((flags_request.ifr_flags & IFF_UP) == 0) {
    throw std::runtime_error(
        "configured SocketCAN interface " + std::string(interface) +
        " is down; bring it up with bitrate " +
        std::to_string(configured_bitrate) + " before starting the vehicle runtime");
  }

  const int actual_bitrate = socketcan_bitrate(index_request.ifr_ifindex, interface);
  if (actual_bitrate != configured_bitrate) {
    throw std::runtime_error(
        "SocketCAN bitrate mismatch for interface " + std::string(interface) +
        ": configured " + std::to_string(configured_bitrate) +
        ", actual " + std::to_string(actual_bitrate));
  }

  auto queue_request =
      socketcan_interface_request(socket_fd.get(), interface, SIOCGIFTXQLEN, "tx queue query");
  if (queue_request.ifr_qlen != configured_tx_queue_length) {
    queue_request.ifr_qlen = configured_tx_queue_length;
    if (::ioctl(socket_fd.get(), SIOCSIFTXQLEN, &queue_request) < 0) {
      throw socketcan_system_error("tx queue configuration", interface);
    }
    queue_request =
        socketcan_interface_request(socket_fd.get(), interface, SIOCGIFTXQLEN, "tx queue verification");
    if (queue_request.ifr_qlen != configured_tx_queue_length) {
      throw std::runtime_error(
          "SocketCAN tx queue verification failed for interface " +
          std::string(interface) + ": configured " +
          std::to_string(configured_tx_queue_length) + ", actual " +
          std::to_string(queue_request.ifr_qlen));
    }
  }
}

#endif

}  // namespace

VehicleAdapterControlRejected::VehicleAdapterControlRejected(
    std::string issue_code,
    int result_code)
    : std::runtime_error(
          "vehicle adapter rejected control with code " +
          std::to_string(result_code)),
      issue_code_(
          issue_code == "vcu_drive_gear_change_moving_or_stale"
              ? std::move(issue_code)
              : std::string("vcu_control_apply_rejected")),
      result_code_(result_code) {}

void validate_chassis_bridge_abi(const std::filesystem::path& library_path) {
  if (library_path.empty()) {
    throw std::invalid_argument("chassis bridge library path is empty");
  }
  void* handle = open_dynamic_library(library_path);
  try {
    validate_chassis_bridge_abi_handle(handle);
  } catch (...) {
    unload_dynamic_library(handle);
    throw;
  }
  unload_dynamic_library(handle);
}


Json VehicleAdapterStatus::to_json() const {
  Json value = {
      {"adapter_type", adapter_type},
      {"opened", opened},
      {"healthy", healthy},
      {"applied_command_count", applied_command_count},
      {"safe_stop_count", safe_stop_count},
      {"feedback_ready", feedback_ready},
  };
  if (!can_interface.empty()) value["can_interface"] = can_interface;
  if (!library_path.empty()) value["library_path"] = library_path;
  if (!last_error.empty()) value["last_error"] = last_error;
  if (can_bitrate > 0) value["can_bitrate"] = can_bitrate;
  if (can_tx_queue_length > 0) value["can_tx_queue_length"] = can_tx_queue_length;
  return value;
}

Json VehicleCanFeedback::to_json() const {
  return {
      {"supported", supported},
      {"feedback_fresh", feedback_fresh},
      {"max_feedback_age_ms", max_feedback_age_ms},
      {"speed_mps", speed_mps},
      {"speed_valid", speed_valid},
      {"gear", gear},
      {"gear_valid", gear_valid},
      {"emergency_switch", emergency_switch},
      {"driver_gear_request", driver_gear_request},
      {"driver_gear_request_valid", driver_gear_request_valid},
      {"handshake_status", handshake_status},
      {"handshake_valid", handshake_valid},
      {"vmc_fault_code", vmc_fault_code},
      {"vmc_fault_code_valid", vmc_fault_code_valid},
      {"parking_brake_switch", parking_brake_switch},
      {"parking_brake_switch_valid", parking_brake_switch_valid},
      {"brake_pedal_switch", brake_pedal_switch},
      {"brake_pedal_switch_valid", brake_pedal_switch_valid},
      {"parking_brake_status", parking_brake_status},
      {"parking_brake_valid", parking_brake_valid},
      {"motor_mode", motor_mode},
      {"motor_mode_valid", motor_mode_valid},
      {"motor_torque_nm", motor_torque_nm},
      {"motor_torque_valid", motor_torque_valid},
      {"motor_speed_rpm", motor_speed_rpm},
      {"motor_speed_valid", motor_speed_valid},
      {"steering_mode", steering_mode},
      {"steering_valid", steering_valid},
      {"steering_angle_deg", steering_angle_deg},
      {"brake_mode", brake_mode},
      {"brake_valid", brake_valid},
      {"brake_pressure_bar", brake_pressure_bar},
  };
}

Json VcuHandshakeStatus::to_json() const {
  return {
      {"supported", supported},
      {"state", state},
      {"requested", requested},
      {"ready", ready},
      {"disarming", disarming},
      {"parking_ready", parking_ready},
      {"driver_gear_request", driver_gear_request},
      {"driver_gear_request_valid", driver_gear_request_valid},
      {"handshake_status", handshake_status},
      {"handshake_valid", handshake_valid},
      {"handshake_revoked", handshake_revoked},
      {"revoked_handshake_status", revoked_handshake_status},
      {"vmc_fault_code", vmc_fault_code},
      {"vmc_fault_code_valid", vmc_fault_code_valid},
      {"parking_brake_switch", parking_brake_switch},
      {"parking_brake_switch_valid", parking_brake_switch_valid},
      {"brake_pedal_switch", brake_pedal_switch},
      {"brake_pedal_switch_valid", brake_pedal_switch_valid},
      {"epb_status", epb_status},
      {"epb_valid", epb_valid},
      {"speed_mps", speed_mps},
      {"speed_valid", speed_valid},
  };
}

void MockVehicleAdapter::open() { opened_ = true; }
void MockVehicleAdapter::close() { opened_ = false; }

std::uint64_t MockVehicleAdapter::configure_runtime_control_profile(
    const SessionControlProfile& profile,
    std::uint64_t profile_revision) {
  profile.validate();
  if (profile_revision == 0) {
    throw std::invalid_argument("profile_revision must be positive");
  }
  session_motor_torque_limit_nm_ = profile.max_motor_torque_nm;
  session_brake_pressure_limit_bar_ = profile.max_brake_pressure_bar;
  runtime_control_profile_revision_ = profile_revision;
  return runtime_control_profile_revision_;
}

void MockVehicleAdapter::clear_runtime_control_profile() {
  session_motor_torque_limit_nm_ = 0.0;
  session_brake_pressure_limit_bar_ = 0.0;
  runtime_control_profile_revision_ = 0;
}

double MockVehicleAdapter::session_motor_torque_limit_nm() const {
  return session_motor_torque_limit_nm_;
}

double MockVehicleAdapter::session_brake_pressure_limit_bar() const {
  return session_brake_pressure_limit_bar_;
}

void MockVehicleAdapter::apply_control(const ControlCommand& command) {
  if (!opened_) throw std::runtime_error("mock vehicle adapter is not open");
  latest_output_ = ControlOutput{command.gear, command.steering, command.throttle, command.brake, command.estop};
  ++applied_command_count_;
}

void MockVehicleAdapter::apply_safe_stop(
    const ControlOutput& output,
    VehicleStopContext context) {
  if (!opened_) throw std::runtime_error("mock vehicle adapter is not open");
  const bool stop_was_active =
      latest_output_ && latest_output_->estop;
  const bool stop_is_active = output.estop;
  latest_output_ = output;
  if (stop_is_active && !stop_was_active) {
    latest_stop_context_ = context;
    ++stop_sequence_;
  } else if (!stop_is_active) {
    latest_stop_context_ = {};
  }
  ++safe_stop_count_;
}

VehicleTelemetry MockVehicleAdapter::read_telemetry() {
  if (!latest_output_) return {};
  VehicleTelemetry telemetry;
  telemetry.speed_mps = latest_output_->throttle * 2.0;
  telemetry.gear = latest_output_->gear;
  telemetry.steering_feedback = latest_output_->steering;
  telemetry.throttle_feedback = latest_output_->throttle;
  telemetry.brake_feedback = latest_output_->brake;
  telemetry.estop = latest_output_->estop;
  if (latest_output_->estop) {
    telemetry.stop_source = bridge_stop_source(
        static_cast<std::uint32_t>(latest_stop_context_.source),
        static_cast<std::uint32_t>(latest_stop_context_.reason));
    telemetry.stop_reason = bridge_stop_reason(
        static_cast<std::uint32_t>(latest_stop_context_.reason));
    telemetry.stop_sequence = stop_sequence_;
  }
  return telemetry;
}

bool MockVehicleAdapter::poll_feedback() { return opened_; }

bool MockVehicleAdapter::request_vcu_handshake() { return false; }

bool MockVehicleAdapter::disconnect_vcu_handshake() { return false; }

bool MockVehicleAdapter::feedback_ready() const { return opened_; }

VcuHandshakeStatus MockVehicleAdapter::vcu_handshake_status() const {
  return {};
}

VehicleAdapterStatus MockVehicleAdapter::status() const {
  return {
      "mock",
      opened_,
      true,
      "",
      "",
      applied_command_count_,
      safe_stop_count_,
      "",
      opened_,
      0,
      0,
  };
}

DynamicLibraryVehicleAdapter::DynamicLibraryVehicleAdapter(
    std::filesystem::path library_path,
    std::string can_interface,
    int can_bitrate,
    int can_tx_queue_length,
    double max_speed_mps,
    double full_scale_motor_torque_nm,
    double motor_torque_rise_rate_nm_per_s,
    double max_ordinary_brake_pressure_bar,
    int control_timeout_ms,
    int speed_feedback_timeout_ms,
    double speed_pid_kp,
    double speed_pid_ki,
    double speed_pid_kd,
    double speed_pid_derivative_filter_tau_ms,
    int speed_pid_max_dt_ms,
    double hard_overspeed_margin_mps)
    : library_path_(std::move(library_path)),
      can_interface_(std::move(can_interface)),
      can_bitrate_(can_bitrate),
      can_tx_queue_length_(can_tx_queue_length),
      max_speed_mps_(max_speed_mps),
      full_scale_motor_torque_nm_(full_scale_motor_torque_nm),
      motor_torque_rise_rate_nm_per_s_(motor_torque_rise_rate_nm_per_s),
      max_ordinary_brake_pressure_bar_(max_ordinary_brake_pressure_bar),
      session_motor_torque_limit_nm_(0.0),
      session_brake_pressure_limit_bar_(0.0),
      control_timeout_ms_(control_timeout_ms),
      speed_feedback_timeout_ms_(speed_feedback_timeout_ms),
      speed_pid_kp_(speed_pid_kp),
      speed_pid_ki_(speed_pid_ki),
      speed_pid_kd_(speed_pid_kd),
      speed_pid_derivative_filter_tau_ms_(speed_pid_derivative_filter_tau_ms),
      speed_pid_max_dt_ms_(speed_pid_max_dt_ms),
      hard_overspeed_margin_mps_(hard_overspeed_margin_mps) {
  if (library_path_.empty() || can_interface_.empty() || can_bitrate_ <= 0 ||
      can_tx_queue_length_ < 16 || !std::isfinite(max_speed_mps_) ||
      max_speed_mps_ < 0.0 ||
      max_speed_mps_ > kChassisControlMaxTargetSpeedMps ||
      !std::isfinite(full_scale_motor_torque_nm_) ||
      full_scale_motor_torque_nm_ < 0.0 ||
      full_scale_motor_torque_nm_ > kMaxFullScaleMotorTorqueNm ||
      !std::isfinite(motor_torque_rise_rate_nm_per_s_) ||
      motor_torque_rise_rate_nm_per_s_ < 0.0 ||
      motor_torque_rise_rate_nm_per_s_ >
          kMaxMotorTorqueRiseRateNmPerSecond ||
      !std::isfinite(max_ordinary_brake_pressure_bar_) ||
      max_ordinary_brake_pressure_bar_ < 0.0 ||
      max_ordinary_brake_pressure_bar_ > kMaxOrdinaryBrakePressureBar ||
      control_timeout_ms_ < 20 || control_timeout_ms_ > 60000 ||
      speed_feedback_timeout_ms_ < kMinSpeedFeedbackTimeoutMs ||
      speed_feedback_timeout_ms_ > kMaxSpeedFeedbackTimeoutMs ||
      speed_feedback_timeout_ms_ > control_timeout_ms_ ||
      !std::isfinite(speed_pid_kp_) || speed_pid_kp_ <= 0.0 ||
      speed_pid_kp_ > kMaxSpeedPidGain ||
      !std::isfinite(speed_pid_ki_) || speed_pid_ki_ < 0.0 ||
      speed_pid_ki_ > kMaxSpeedPidGain ||
      !std::isfinite(speed_pid_kd_) || speed_pid_kd_ < 0.0 ||
      speed_pid_kd_ > kMaxSpeedPidGain ||
      !std::isfinite(speed_pid_derivative_filter_tau_ms_) ||
      speed_pid_derivative_filter_tau_ms_ < 0.0 ||
      speed_pid_derivative_filter_tau_ms_ > kMaxSpeedPidDerivativeFilterTauMs ||
      speed_pid_max_dt_ms_ < kMinSpeedPidMaxDtMs ||
      speed_pid_max_dt_ms_ > kMaxSpeedPidMaxDtMs ||
      !std::isfinite(hard_overspeed_margin_mps_) ||
      hard_overspeed_margin_mps_ <= 0.0 ||
      hard_overspeed_margin_mps_ > kMaxHardOverspeedMarginKph / 3.6) {
    throw std::invalid_argument("dynamic adapter configuration is incomplete");
  }
}

DynamicLibraryVehicleAdapter::~DynamicLibraryVehicleAdapter() {
  try {
    close();
  } catch (...) {
  }
  unload_dynamic_library(handle_);
}

void DynamicLibraryVehicleAdapter::ensure_loaded() {
  if (handle_ != nullptr) return;
  handle_ = open_dynamic_library(library_path_);
  try {
    validate_chassis_bridge_abi_handle(handle_);
    open_v4_fn_ = load_symbol<OpenV4Fn>(handle_, "mine_teleop_chassis_open_v4");
    apply_fn_ = load_symbol<ApplyFn>(handle_, "mine_teleop_chassis_apply_state");
    apply_v3_fn_ = load_symbol<ApplyV3Fn>(
        handle_, "mine_teleop_chassis_apply_state_v3");
    configure_runtime_control_v3_fn_ = load_symbol<ConfigureRuntimeControlV3Fn>(
        handle_, "mine_teleop_chassis_configure_runtime_control_v3");
    clear_runtime_control_fn_ = load_symbol<ClearRuntimeControlFn>(
        handle_, "mine_teleop_chassis_clear_runtime_control_v1");
    stop_fn_ = load_symbol<StopFn>(handle_, "mine_teleop_chassis_emergency_stop");
    request_handshake_fn_ = load_symbol<HandshakeFn>(
        handle_,
        "mine_teleop_chassis_request_parallel_handshake");
    disconnect_handshake_fn_ = load_symbol<HandshakeFn>(
        handle_,
        "mine_teleop_chassis_disconnect_parallel_handshake");
    poll_feedback_fn_ = load_symbol<PollFeedbackFn>(handle_, "mine_teleop_chassis_poll_feedback");
    read_handshake_fn_ = load_symbol<ReadHandshakeFn>(
        handle_,
        "mine_teleop_chassis_read_handshake_status");
    read_fn_ = load_symbol<ReadFn>(handle_, "mine_teleop_chassis_read_telemetry");
    read_can_feedback_v1_fn_ = load_symbol<ReadCanFeedbackV1Fn>(
        handle_,
        "mine_teleop_chassis_read_can_feedback_v1");
    set_stop_context_v1_fn_ = load_symbol<SetStopContextV1Fn>(
        handle_,
        "mine_teleop_chassis_set_stop_context_v1");
    close_fn_ = load_symbol<CloseFn>(handle_, "mine_teleop_chassis_close");
  } catch (...) {
    unload_dynamic_library(handle_);
    handle_ = nullptr;
    throw;
  }
}

void DynamicLibraryVehicleAdapter::check_result(int result, std::string_view operation) {
  if (result == 0) {
    last_error_.clear();
    return;
  }
  last_error_ = std::string(operation) + " failed with code " + std::to_string(result);
  throw std::runtime_error(last_error_);
}

void DynamicLibraryVehicleAdapter::open() {
  try {
    ensure_loaded();
#if defined(__linux__)
    prepare_socketcan(can_interface_, can_bitrate_, can_tx_queue_length_);
#endif
    const BridgeOpenConfigV4 config{
        sizeof(BridgeOpenConfigV4),
        can_interface_.c_str(),
        full_scale_motor_torque_nm_,
        max_speed_mps_,
        control_timeout_ms_,
        speed_feedback_timeout_ms_,
        speed_pid_kp_,
        speed_pid_ki_,
        speed_pid_kd_,
        speed_pid_derivative_filter_tau_ms_,
        speed_pid_max_dt_ms_,
        hard_overspeed_margin_mps_,
        max_ordinary_brake_pressure_bar_,
        motor_torque_rise_rate_nm_per_s_};
    check_result(open_v4_fn_(&config), "mine_teleop_chassis_open_v4");
    opened_ = true;
  } catch (const std::exception& error) {
    last_error_ = error.what();
    throw;
  }
}

void DynamicLibraryVehicleAdapter::close() {
  if (!opened_ || close_fn_ == nullptr) return;
  check_result(close_fn_(), "mine_teleop_chassis_close");
  opened_ = false;
  feedback_ready_ = false;
}

std::uint64_t DynamicLibraryVehicleAdapter::configure_runtime_control_profile(
    const SessionControlProfile& profile,
    std::uint64_t profile_revision) {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  profile.validate();
  if (profile_revision == 0 ||
      profile.target_speed_kph > max_speed_mps_ * 3.6 + 1e-9 ||
      profile.max_motor_torque_nm > full_scale_motor_torque_nm_ + 1e-9 ||
      profile.max_brake_pressure_bar > max_ordinary_brake_pressure_bar_ + 1e-9) {
    throw std::invalid_argument("runtime control profile exceeds vehicle limits");
  }
  const BridgeRuntimeControlConfigV3 config{
      sizeof(BridgeRuntimeControlConfigV3),
      4U, // The chassis V3 ABI remains V4; frame tolerance is owned by the service.
      profile_revision,
      profile.target_speed_kph / 3.6,
      profile.max_motor_torque_nm,
      profile.max_brake_pressure_bar,
      profile.max_steering_angle_deg / kChassisControlMaxSteeringAngleDeg,
      profile.speed_pid_kp,
      profile.speed_pid_ki,
      profile.speed_pid_kd,
      profile.speed_pid_derivative_filter_tau_ms,
      profile.speed_pid_max_dt_ms,
      0U,
      profile.motor_torque_rise_rate_nm_per_s,
      profile.parking_idle_timeout_ms,
      0U};
  BridgeRuntimeControlResultV1 result{};
  const int result_code = configure_runtime_control_v3_fn_(&config, &result);
  if (result.struct_size != sizeof(BridgeRuntimeControlResultV1) ||
      result.result_code != result_code || result.reserved != 0U ||
      (result_code == 0 &&
       (result.issue_id != 0U || result.applied_revision != profile_revision))) {
    throw std::runtime_error(
        "mine_teleop_chassis_configure_runtime_control_v3 returned an invalid result structure");
  }
  if (result_code != 0) {
    throw std::runtime_error(
        "mine_teleop_chassis_configure_runtime_control_v3 rejected profile with code " +
        std::to_string(result_code) + " and issue " +
        std::to_string(result.issue_id));
  }
  session_motor_torque_limit_nm_ = profile.max_motor_torque_nm;
  session_brake_pressure_limit_bar_ = profile.max_brake_pressure_bar;
  runtime_control_profile_revision_ = result.applied_revision;
  return runtime_control_profile_revision_;
}

void DynamicLibraryVehicleAdapter::clear_runtime_control_profile() {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  BridgeRuntimeControlResultV1 result{};
  const int result_code = clear_runtime_control_fn_(&result);
  if (result.struct_size != sizeof(BridgeRuntimeControlResultV1) ||
      result.result_code != result_code || result.reserved != 0U ||
      (result_code == 0 &&
       (result.issue_id != 0U || result.applied_revision != 0U))) {
    throw std::runtime_error(
        "mine_teleop_chassis_clear_runtime_control_v1 returned an invalid result structure");
  }
  check_result(result_code, "mine_teleop_chassis_clear_runtime_control_v1");
  session_motor_torque_limit_nm_ = 0.0;
  session_brake_pressure_limit_bar_ = 0.0;
  runtime_control_profile_revision_ = 0;
}

double DynamicLibraryVehicleAdapter::session_motor_torque_limit_nm() const {
  return session_motor_torque_limit_nm_;
}

double DynamicLibraryVehicleAdapter::session_brake_pressure_limit_bar() const {
  return session_brake_pressure_limit_bar_;
}

void DynamicLibraryVehicleAdapter::apply_control(const ControlCommand& command) {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  const double velocity = dynamic_adapter_target_speed_mps(command, max_speed_mps_);
  const double traction_ceiling = full_scale_motor_torque_nm_ > 0.0
      ? session_motor_torque_limit_nm_ / full_scale_motor_torque_nm_
      : 0.0;
  const double acceleration = dynamic_adapter_target_acceleration(
      command,
      traction_ceiling,
      session_brake_pressure_limit_bar_,
      max_ordinary_brake_pressure_bar_);
  const double steering[4]{command.steering, command.steering, command.steering, command.steering};
  BridgeApplyResultV1 apply_result{};
  const int result = apply_v3_fn_(
      gear_to_bridge_value(command.gear),
      velocity,
      acceleration,
      steering,
      4,
      command.operator_active && !command.estop ? 1 : 0,
      &apply_result);
  if (apply_result.struct_size != sizeof(BridgeApplyResultV1) ||
      apply_result.result_code != result || apply_result.reserved != 0U ||
      (result == 0 && apply_result.issue_id != kBridgeApplyIssueNone)) {
    last_error_ = "mine_teleop_chassis_apply_state_v3 returned an invalid result structure";
    throw std::runtime_error(last_error_);
  }
  if (result != 0) {
    last_error_ = "mine_teleop_chassis_apply_state_v3 rejected control with code " +
        std::to_string(result);
    throw VehicleAdapterControlRejected(
        bridge_apply_issue_code(apply_result.issue_id),
        result);
  }
  last_error_.clear();
  ++applied_command_count_;
}

void DynamicLibraryVehicleAdapter::apply_safe_stop(
    const ControlOutput& output,
    VehicleStopContext context) {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  if (output.estop || output.full_emergency_brake) {
    const BridgeStopContextV1 raw_context{
        sizeof(BridgeStopContextV1),
        static_cast<std::uint32_t>(context.source),
        static_cast<std::uint32_t>(context.reason),
        0U};
    check_result(
        set_stop_context_v1_fn_(&raw_context),
        "mine_teleop_chassis_set_stop_context_v1");
    check_result(stop_fn_(), "mine_teleop_chassis_emergency_stop");
  } else {
    const double steering[4]{output.steering, output.steering, output.steering, output.steering};
    check_result(
        apply_fn_(gear_to_bridge_value(output.gear), 0.0, -output.brake, steering, 4),
        "mine_teleop_chassis_apply_state");
  }
  ++safe_stop_count_;
}

bool DynamicLibraryVehicleAdapter::poll_feedback() {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  BridgeFeedback feedback{};
  const int result = poll_feedback_fn_(&feedback);
  if (result == 1) return false;
  check_result(result, "mine_teleop_chassis_poll_feedback");
  feedback_ready_ = true;
  return true;
}

bool DynamicLibraryVehicleAdapter::request_vcu_handshake() {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  const int result = request_handshake_fn_();
  if (result != 0) return false;
  feedback_ready_ = false;
  return true;
}

bool DynamicLibraryVehicleAdapter::disconnect_vcu_handshake() {
  if (!opened_) throw std::runtime_error("dynamic vehicle adapter is not open");
  check_result(
      disconnect_handshake_fn_(),
      "mine_teleop_chassis_disconnect_parallel_handshake");
  feedback_ready_ = false;
  return true;
}

bool DynamicLibraryVehicleAdapter::feedback_ready() const { return feedback_ready_; }

VcuHandshakeStatus DynamicLibraryVehicleAdapter::vcu_handshake_status() const {
  if (!opened_) {
    VcuHandshakeStatus status;
    status.supported = true;
    status.state = "closed";
    return status;
  }
  BridgeHandshakeStatus raw{};
  const int result = read_handshake_fn_(&raw);
  if (result != 0) {
    throw std::runtime_error(
        "mine_teleop_chassis_read_handshake_status failed with code " +
        std::to_string(result));
  }
  VcuHandshakeStatus status;
  status.supported = true;
  status.state = bridge_handshake_state(raw.state);
  status.requested = raw.requested != 0;
  status.ready = raw.ready != 0;
  status.disarming = raw.disarming != 0;
  status.parking_ready = raw.parking_ready != 0;
  status.driver_gear_request = raw.driver_gear_request;
  status.driver_gear_request_valid = raw.driver_gear_request_valid != 0;
  status.handshake_status = raw.handshake_status;
  status.handshake_valid = raw.handshake_valid != 0;
  status.handshake_revoked = raw.handshake_revoked != 0;
  status.revoked_handshake_status = raw.revoked_handshake_status;
  status.vmc_fault_code = raw.vmc_fault_code;
  status.vmc_fault_code_valid = raw.vmc_fault_code_valid != 0;
  status.parking_brake_switch = raw.parking_brake_switch;
  status.parking_brake_switch_valid = raw.parking_brake_switch_valid != 0;
  status.brake_pedal_switch = raw.brake_pedal_switch;
  status.brake_pedal_switch_valid = raw.brake_pedal_switch_valid != 0;
  for (std::size_t index = 0; index < status.epb_status.size(); ++index) {
    status.epb_status[index] = raw.epb_status[index];
    status.epb_valid[index] = raw.epb_valid[index] != 0;
  }
  status.speed_mps = raw.speed_mps;
  status.speed_valid = raw.speed_valid != 0;
  return status;
}

VehicleTelemetry DynamicLibraryVehicleAdapter::read_telemetry() {
  BridgeTelemetry telemetry{};
  check_result(read_fn_(&telemetry), "mine_teleop_chassis_read_telemetry");
  VehicleTelemetry result;
  result.speed_mps = telemetry.speed_mps;
  result.gear = bridge_value_to_gear(telemetry.gear);
  result.steering_feedback = telemetry.steering_feedback;
  result.throttle_feedback = telemetry.throttle_feedback;
  result.brake_feedback = telemetry.brake_feedback;
  result.estop = telemetry.estop != 0;
  result.stop_source = bridge_stop_source(
      telemetry.stop_source,
      telemetry.stop_reason);
  result.stop_reason = bridge_stop_reason(telemetry.stop_reason);
  result.stop_sequence = telemetry.stop_sequence;

  BridgeCanFeedbackV1 raw{};
  check_result(
      read_can_feedback_v1_fn_(&raw),
      "mine_teleop_chassis_read_can_feedback_v1");
  auto& feedback = result.can_feedback;
  feedback.supported = true;
  feedback.feedback_fresh = raw.feedback_fresh != 0;
  feedback.max_feedback_age_ms = raw.max_feedback_age_ms;
  feedback.speed_mps = raw.speed_mps;
  feedback.speed_valid = raw.speed_valid != 0;
  feedback.gear = raw.gear;
  feedback.gear_valid = raw.gear_valid != 0;
  feedback.emergency_switch = raw.emergency_switch;
  feedback.driver_gear_request = raw.driver_gear_request;
  feedback.driver_gear_request_valid = raw.driver_gear_request_valid != 0;
  feedback.handshake_status = raw.handshake_status;
  feedback.handshake_valid = raw.handshake_valid != 0;
  feedback.vmc_fault_code = raw.vmc_fault_code;
  feedback.vmc_fault_code_valid = raw.vmc_fault_code_valid != 0;
  feedback.parking_brake_switch = raw.parking_brake_switch;
  feedback.parking_brake_switch_valid = raw.parking_brake_switch_valid != 0;
  feedback.brake_pedal_switch = raw.brake_pedal_switch;
  feedback.brake_pedal_switch_valid = raw.brake_pedal_switch_valid != 0;
  for (std::size_t index = 0; index < feedback.parking_brake_status.size(); ++index) {
    feedback.parking_brake_status[index] = raw.epb_status[index];
    feedback.parking_brake_valid[index] = raw.epb_valid[index] != 0;
  }
  for (std::size_t index = 0; index < feedback.motor_mode.size(); ++index) {
    feedback.motor_mode[index] = raw.motor_mode[index];
    feedback.motor_mode_valid[index] = raw.motor_mode_valid[index] != 0;
    feedback.motor_torque_nm[index] = raw.motor_torque_nm[index];
    feedback.motor_torque_valid[index] = raw.motor_torque_valid[index] != 0;
    feedback.motor_speed_rpm[index] = raw.motor_speed_rpm[index];
    feedback.motor_speed_valid[index] = raw.motor_speed_valid[index] != 0;
    feedback.brake_mode[index] = raw.brake_mode[index];
    feedback.brake_valid[index] = raw.brake_valid[index] != 0;
    feedback.brake_pressure_bar[index] = raw.brake_pressure_bar[index];
  }
  for (std::size_t index = 0; index < feedback.steering_mode.size(); ++index) {
    feedback.steering_mode[index] = raw.steering_mode[index];
    feedback.steering_valid[index] = raw.steering_valid[index] != 0;
    feedback.steering_angle_deg[index] = raw.steering_angle_deg[index];
  }
  return result;
}

VehicleAdapterStatus DynamicLibraryVehicleAdapter::status() const {
  return {
      "dynamic_library",
      opened_,
      last_error_.empty(),
      can_interface_,
      library_path_.string(),
      applied_command_count_,
      safe_stop_count_,
      last_error_,
      feedback_ready_,
      can_bitrate_,
      can_tx_queue_length_,
  };
}

std::unique_ptr<VehicleAdapter> create_vehicle_adapter(const VehicleConfig& config) {
  validate_mock_control_diagnostic(config);
  if (config.vehicle_adapter.type == "mock") return std::make_unique<MockVehicleAdapter>();
  if (config.vehicle_adapter.type == "can" || config.vehicle_adapter.type == "dynamic_library") {
    return std::make_unique<DynamicLibraryVehicleAdapter>(
        config.vehicle_adapter.bridge_library_path,
        config.vehicle_adapter.can_interface,
        config.hardware.can_bitrate,
        config.hardware.can_tx_queue_length,
        config.field_safety.max_speed_kph / 3.6,
        config.field_safety.full_scale_motor_torque_nm,
        config.field_safety.motor_torque_rise_rate_nm_per_s,
        config.field_safety.max_brake_pressure_bar,
        config.control.bridge_apply_timeout_ms,
        config.field_safety.speed_feedback_timeout_ms,
        config.field_safety.speed_pid_kp,
        config.field_safety.speed_pid_ki,
        config.field_safety.speed_pid_kd,
        config.field_safety.speed_pid_derivative_filter_tau_ms,
        config.field_safety.speed_pid_max_dt_ms,
        config.field_safety.hard_overspeed_margin_kph / 3.6);
  }
  throw std::runtime_error("unsupported vehicle adapter type: " + config.vehicle_adapter.type);
}


}  // namespace mine_teleop

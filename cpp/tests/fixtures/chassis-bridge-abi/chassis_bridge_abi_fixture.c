#include "mine_teleop_chassis_bridge.h"
#include <stddef.h>
#include <stdint.h>

uint32_t mine_teleop_chassis_abi_version(void) { return MINE_TELEOP_TEST_CHASSIS_ABI_VERSION; }

uint32_t mine_teleop_chassis_open_config_v4_size(void) {
  return (uint32_t)sizeof(struct MineTeleopChassisOpenConfigV4) - (MINE_TELEOP_TEST_CHASSIS_WRONG_V4_SIZE ? 1U : 0U);
}

uint32_t mine_teleop_chassis_runtime_control_config_v3_size(void) {
  return (uint32_t)sizeof(struct MineTeleopChassisRuntimeControlConfigV3) - (MINE_TELEOP_TEST_CHASSIS_WRONG_RUNTIME_CONTROL_V3_SIZE ? 1U : 0U);
}

uint32_t mine_teleop_chassis_stop_context_v1_size(void) {
  return (uint32_t)sizeof(struct MineTeleopChassisStopContextV1) - (MINE_TELEOP_TEST_CHASSIS_WRONG_STOP_CONTEXT_V1_SIZE ? 1U : 0U);
}

int mine_teleop_chassis_open_v4(const struct MineTeleopChassisOpenConfigV4* config) { return config ? 0 : -1; }
int mine_teleop_chassis_apply_state(int g, double v, double a, const double* s, int n) { (void)g; (void)v; (void)a; (void)s; (void)n; return 0; }

#if MINE_TELEOP_TEST_CHASSIS_HAS_APPLY_V3
int mine_teleop_chassis_apply_state_v3(int g, double v, double a, const double* s, int n, int active,
    struct MineTeleopChassisApplyResultV1* result) {
  (void)g; (void)v; (void)a; (void)s; (void)n; (void)active;
  if (!result) return -1;
  result->struct_size = sizeof(*result); result->result_code = 0; result->issue_id = 0; result->reserved = 0;
  return 0;
}
#endif

int mine_teleop_chassis_configure_runtime_control_v3(
    const struct MineTeleopChassisRuntimeControlConfigV3* config,
    struct MineTeleopChassisRuntimeControlResultV1* result) {
  if (!config || !result) return -1;
  result->struct_size = sizeof(*result); result->result_code = 0; result->issue_id = 0; result->reserved = 0;
  result->applied_revision = config->profile_revision;
  return 0;
}

int mine_teleop_chassis_clear_runtime_control_v1(struct MineTeleopChassisRuntimeControlResultV1* result) {
  if (!result) return -1;
  result->struct_size = sizeof(*result); result->result_code = 0; result->issue_id = 0; result->reserved = 0; result->applied_revision = 0;
  return 0;
}

int mine_teleop_chassis_set_stop_context_v1(const struct MineTeleopChassisStopContextV1* ctx) { (void)ctx; return 0; }
int mine_teleop_chassis_emergency_stop(void) { return 0; }
int mine_teleop_chassis_request_parallel_handshake(void) { return 0; }
int mine_teleop_chassis_disconnect_parallel_handshake(void) { return 0; }
int mine_teleop_chassis_read_handshake_status(struct MineTeleopChassisHandshakeStatus* s) { (void)s; return 0; }
int mine_teleop_chassis_poll_feedback(struct MineTeleopChassisFeedback* f) { (void)f; return 0; }
int mine_teleop_chassis_read_telemetry(struct MineTeleopChassisTelemetry* t) { (void)t; return 0; }
int mine_teleop_chassis_read_can_feedback_v1(struct MineTeleopChassisCanFeedbackV1* f) { (void)f; return 0; }
int mine_teleop_chassis_close(void) { return 0; }

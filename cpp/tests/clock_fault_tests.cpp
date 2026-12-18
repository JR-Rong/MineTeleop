#include "mine_teleop/http.hpp"

#include <chrono>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

void expect(bool value, const std::string& message) {
  if (!value) throw std::runtime_error(message);
}

// Every test drives the complete production SynchronizedClock instance. Only
// its clock readings and exchange transport are substituted; no host clock,
// public listener, credentials, or real endpoint are involved.
struct SimulatedTime {
  static constexpr std::int64_t base_utc_ms = 1791943484483;
  std::int64_t steady_ms{1000};
  std::int64_t wall_step_ms{0};
  int wall_reads{0};
  int pause_on_wall_read{0};
  int pause_ms{0};
  int step_on_wall_read{0};
  int scheduled_step_ms{0};

  Clock::time_point steady() const { return Clock::time_point(std::chrono::milliseconds(steady_ms)); }
  std::int64_t utc() const { return base_utc_ms + steady_ms; }
  mine_teleop::TimeSyncClockSource source() {
    return {[this] {
      ++wall_reads;
      if (wall_reads == step_on_wall_read) wall_step_ms += scheduled_step_ms;
      const auto result = utc() + wall_step_ms;
      if (wall_reads == pause_on_wall_read) steady_ms += pause_ms;
      return result;
    }, [this] { return steady(); }};
  }
  mine_teleop::HttpResponse reply(std::int64_t sent, int exchange_ms = 2, int server_offset_ms = 0,
                                int server_processing_ms = 0, int end_wall_step_ms = 0) {
    const auto receive = utc() + (exchange_ms - server_processing_ms) / 2 + server_offset_ms;
    steady_ms += exchange_ms;
    wall_step_ms += end_wall_step_ms;
    return {200, mine_teleop::Json{{"client_send_ms", sent}, {"server_receive_ms", receive},
        {"server_send_ms", receive + server_processing_ms}}.dump(), {}};
  }
  void clear_read_faults() {
    wall_reads = 0;
    pause_on_wall_read = step_on_wall_read = 0;
    pause_ms = scheduled_step_ms = 0;
  }
};

mine_teleop::TimeSyncStatus establish(SimulatedTime& time, mine_teleop::SynchronizedClock& clock) {
  const auto status = clock.synchronize([&](auto sent) { return time.reply(sent); }, 3, 25);
  expect(status.acceptable(25) && status.anchor_accepted && status.has_accepted_anchor,
      "a symmetric 2ms exchange did not establish a trusted anchor");
  expect(clock.now_ms() == time.utc(), "complete clock produced incorrect UTC for symmetric exchange");
  time.clear_read_faults();
  return status;
}

void expect_failed_cohort_preserved(SimulatedTime& time, mine_teleop::SynchronizedClock& clock,
                                   const mine_teleop::TimeSyncStatus& previous,
                                   const mine_teleop::SynchronizedClock::TimeExchange& exchange,
                                   int sample_count = 3) {
  bool detailed_failure = false;
  try { static_cast<void>(clock.synchronize(exchange, sample_count, 25)); }
  catch (const mine_teleop::TimeSyncSampleError& error) {
    detailed_failure = error.diagnostics().contains("completed_samples") &&
        error.diagnostics().contains("failed_sample_index");
  }
  expect(detailed_failure, "clock fault did not reject the cohort with diagnostics");
  const auto status = clock.status();
  expect(!status.acceptable(25) && !status.anchor_accepted && status.has_accepted_anchor,
      "failed candidate appeared trusted or discarded the accepted anchor");
  expect(status.accepted_anchor_local_ms == previous.accepted_anchor_local_ms,
      "failed cohort replaced the old anchor");
  expect(status.candidate_generation == previous.candidate_generation + 1,
      "one failed cohort did not produce exactly one new observation");
  expect(clock.now_ms() == time.utc(), "failed refresh shifted the retained UTC/steady mapping");
  expect(clock.refresh_due(30000), "failed cohort postponed retry for the normal interval");
}

void stable_mapping_and_capture_conversion() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  establish(time, clock);
  const auto capture_steady = time.steady();
  const auto capture_utc = time.utc();
  const auto legacy = clock.from_local_system_ms(capture_utc);
  time.wall_step_ms = 1000;
  time.steady_ms += 17;
  expect(clock.now_ms() == time.utc(), "accepted clock followed a system wall-clock step");
  expect(clock.from_steady_time(capture_steady) == capture_utc,
      "historical capture steady timestamp was replaced with callback arrival time");
  expect(clock.from_local_system_ms(capture_utc) == legacy,
      "legacy historical wall conversion changed without a new accepted anchor");
}

void between_sample_wall_jump_is_rejected() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  // First three fast samples are complete before the wall jumps at the fourth
  // send boundary. Old fastest-three selection accepted a +1000ms bad anchor.
  time.step_on_wall_read = 7;
  time.scheduled_step_ms = 1000;
  expect_failed_cohort_preserved(time, clock, previous, [&](auto sent) { return time.reply(sent); }, 5);
  expect(clock.status().samples->size() == 3, "fixture did not inject a step between completed samples");
}

void final_wall_steady_pair_pause_is_rejected() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  // Three call/receive pairs are six wall reads. Pause after the seventh wall
  // read but before its second steady reading, reproducing the final anchor gap.
  time.pause_on_wall_read = 7;
  time.pause_ms = 300;
  expect_failed_cohort_preserved(time, clock, previous, [&](auto sent) { return time.reply(sent); });
  expect(clock.status().samples->size() == 3, "final-pair fault did not occur after the complete sample group");
}

void repeated_small_wall_steps_do_not_shorten_rtt() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  expect_failed_cohort_preserved(time, clock, previous,
      [&](auto sent) { return time.reply(sent, 28, 0, 0, -20); });
  expect(clock.status().samples->front().at("round_trip_ms") == 28,
      "backward wall movement falsely narrowed 28ms real exchange to 8ms");
}

void permitted_small_step_is_inside_the_error_budget() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  int sample = 0;
  const auto status = clock.synchronize([&](auto sent) { return time.reply(sent, 20, 0, 0, sample++ == 0 ? -10 : 0); }, 3, 25);
  expect(status.acceptable(25) && status.uncertainty_ms >= 10,
      "permitted wall movement was absent from the reported error budget");
  expect(std::abs(clock.now_ms() - time.utc()) <= status.uncertainty_ms,
      "accepted UTC mapping exceeded its reported uncertainty");
}

void poor_and_failed_cohorts_are_distinct_observations() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  const auto old_capture = clock.from_steady_time(time.steady());
  const auto old_steady = time.steady();
  const auto poor = clock.synchronize([&](auto sent) { return time.reply(sent, 80, 10000); }, 3, 25);
  expect(!poor.acceptable(25) && !poor.anchor_accepted && poor.has_accepted_anchor,
      "poor cohort replaced accepted anchor or bypassed the 25ms budget");
  expect(poor.candidate_generation == previous.candidate_generation + 1,
      "completed poor cohort did not advance one generation");
  expect(clock.now_ms() == time.utc() && clock.from_steady_time(old_steady) == old_capture,
      "poor network estimate moved command/capture UTC");
  time.steady_ms += 100;
  const auto age = clock.status().accepted_anchor_age_ms;
  for (int count = 0; count < 100; ++count) static_cast<void>(clock.status());
  clock.mark_refresh_failed();
  expect(clock.status().candidate_generation == poor.candidate_generation,
      "polling/duplicate failure notification was counted as a new cohort");
  expect(clock.status().accepted_anchor_age_ms == age && age >= 340,
      "old anchor age did not advance independently of polling");
  try {
    static_cast<void>(clock.synchronize([&](auto) -> mine_teleop::HttpResponse {
      time.steady_ms += 500;
      throw mine_teleop::HttpTransportError("injected exchange timeout", {{"total_ms", 500}});
    }, 3, 25));
    throw std::runtime_error("injected transport failure was accepted");
  } catch (const mine_teleop::TimeSyncSampleError& error) {
    expect(error.diagnostics().at("http_failure").at("total_ms") == 500,
        "failed exchange lost phase evidence");
  }
  expect(clock.status().candidate_generation == poor.candidate_generation + 1 && clock.now_ms() == time.utc(),
      "transport failure lost the mapping or did not advance one cohort generation");
  const auto recovered = clock.synchronize([&](auto sent) { return time.reply(sent); }, 3, 25);
  expect(recovered.acceptable(25) && recovered.anchor_accepted && recovered.accepted_anchor_age_ms == 0,
      "new normal cohort did not restore trust and reset accepted-anchor age");
}

void initial_58ms_cohort_is_rejected_with_safe_complete_diagnostics() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto rejected = clock.synchronize([&](auto sent) {
    auto response = time.reply(sent, 108);
    auto body = mine_teleop::Json::parse(response.body);
    body["device_token"] = "diagnostic-secret-canary";
    body["timestamp_scope"] = "Bearer diagnostic-secret-canary";
    body["server_api_gate_wait_ms"] = {{"password", "diagnostic-secret-canary"}};
    body["server_before_handler_ms"] = 2;
    body["server_parse_ms"] = 1;
    body["server_processing_monotonic_ms"] = 0;
    response.body = body.dump();
    response.timing = {{"dns_ms", 1.0}, {"connect_ms", 2.0}, {"tls_ms", 3.0},
        {"first_byte_ms", 107.0}, {"total_ms", 108.0}, {"requests_sent", 1}};
    return response;
  }, 7, 25);
  expect(rejected.uncertainty_ms == 58 && !rejected.acceptable(25) &&
      !rejected.anchor_accepted && !rejected.has_accepted_anchor &&
      rejected.candidate_classification_max_uncertainty_ms == 25,
      "initial 58ms cohort established an anchor under the production 25ms policy");
  const auto diagnostic = rejected.to_json(true);
  expect(diagnostic.at("samples").size() == 7, "rejected startup cohort lost samples");
  expect(diagnostic.dump().find("diagnostic-secret-canary") == std::string::npos,
      "remote response text or objects leaked credentials into timing diagnostics");
  for (const auto& sample : diagnostic.at("samples")) {
    expect(sample.at("round_trip_ms") == 108 && sample.at("valid") == true &&
        sample.at("server_timestamp_scope") == "unrecognized" &&
        sample.at("server_api_gate_wait_ms").is_null() &&
        sample.at("server_before_handler_ms") == 2 && sample.at("server_parse_ms") == 1 &&
        sample.at("server_processing_monotonic_ms") == 0 &&
        sample.at("http").at("total_ms") == 108.0 &&
        sample.at("http").contains("dns_ms") && sample.at("http").contains("connect_ms") &&
        sample.at("http").contains("tls_ms") && sample.at("http").contains("first_byte_ms"),
        "safe sample metadata or existing HTTP phase timings were discarded");
  }
  const auto accepted = clock.synchronize([&](auto sent) { return time.reply(sent); }, 7, 25);
  expect(accepted.acceptable(25) && accepted.anchor_accepted && accepted.has_accepted_anchor &&
      accepted.to_json(true).at("samples").size() == 7,
      "normal initial samples did not establish a trusted anchor after a rejected cohort");
}

void server_processing_and_median_uncertainty_are_bounded() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  int sample = 0;
  const auto status = clock.synchronize([&](auto sent) {
    const int index = sample++;
    return time.reply(sent, index == 0 ? 20 : index == 1 ? 200 : 250, index == 0 ? 0 : 500);
  }, 3, 25);
  expect(status.offset_ms == 500 && status.uncertainty_ms >= 510 && !status.anchor_accepted,
      "median estimate falsely narrowed the best sample's uncertainty interval");
  SimulatedTime other;
  mine_teleop::SynchronizedClock invalid(other.source());
  bool rejected = false;
  try {
    static_cast<void>(invalid.synchronize([&](auto sent) { return other.reply(sent, 2, 0, 500); }, 3, 25));
  } catch (const mine_teleop::TimeSyncSampleError&) { rejected = true; }
  expect(rejected && !invalid.status().has_accepted_anchor,
      "impossible server duration fabricated a trusted initial anchor");
}

void paired_wire_boundaries_exclude_client_queue() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto status = clock.synchronize([&](auto sent) {
    time.steady_ms += 150;  // client mutex / pre-wire queue
    const auto wire_sent = time.steady_ms;
    const auto wire_sent_wall = time.utc();
    auto response = time.reply(sent);
    const auto wire_received = time.steady_ms;
    const auto wire_received_wall = time.utc();
    time.steady_ms += 80;  // post-body processing, outside wire scope
    response.timing = {{"request_sent_at_utc_ms", wire_sent_wall}, {"body_received_at_utc_ms", wire_received_wall},
        {"request_sent_at_monotonic_ns", wire_sent * 1000000}, {"body_received_at_monotonic_ns", wire_received * 1000000},
        {"request_timestamp_uncertainty_ms", 1}, {"body_timestamp_uncertainty_ms", 1}};
    return response;
  }, 3, 25);
  expect(status.acceptable(25) && status.round_trip_ms == 2 && clock.now_ms() == time.utc(),
      "pre-wire queue or post-body processing contaminated the UTC estimate");
  expect(status.samples->front().at("timestamp_scope") == "http_header_out_to_body_received",
      "paired wire test fell back to call timing");
}

void send_receive_pair_uncertainty_cannot_be_hidden() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  time.pause_on_wall_read = 1;
  time.pause_ms = 300;
  expect_failed_cohort_preserved(time, clock, previous, [&](auto sent) { return time.reply(sent); });
}

void slower_samples_cannot_hide_a_server_utc_step() {
  SimulatedTime time;
  mine_teleop::SynchronizedClock clock(time.source());
  const auto previous = establish(time, clock);
  int sample = 0;
  const auto status = clock.synchronize([&](auto sent) {
    const auto index = sample++;
    return time.reply(sent, index < 3 ? 2 : 20, index < 3 ? 0 : 1000);
  }, 5, 25);
  expect(!status.synchronized && !status.anchor_accepted && status.has_accepted_anchor,
      "unselected slower samples concealed a changed server UTC domain");
  expect(status.accepted_anchor_local_ms == previous.accepted_anchor_local_ms && clock.now_ms() == time.utc(),
      "inconsistent server cohort moved the old accepted mapping");
  expect(!status.samples->front().at("cohort_utc_intervals_consistent").get<bool>(),
      "cohort disagreement was absent from diagnostics");
}

}  // namespace

int main() {
  const std::vector<std::pair<std::string, std::function<void()>>> tests{
      {"stable_mapping_and_capture_conversion", stable_mapping_and_capture_conversion},
      {"between_sample_wall_jump_is_rejected", between_sample_wall_jump_is_rejected},
      {"final_wall_steady_pair_pause_is_rejected", final_wall_steady_pair_pause_is_rejected},
      {"repeated_small_wall_steps_do_not_shorten_rtt", repeated_small_wall_steps_do_not_shorten_rtt},
      {"permitted_small_step_is_inside_the_error_budget", permitted_small_step_is_inside_the_error_budget},
      {"poor_and_failed_cohorts_are_distinct_observations", poor_and_failed_cohorts_are_distinct_observations},
      {"initial_58ms_cohort_is_rejected_with_safe_complete_diagnostics", initial_58ms_cohort_is_rejected_with_safe_complete_diagnostics},
      {"server_processing_and_median_uncertainty_are_bounded", server_processing_and_median_uncertainty_are_bounded},
      {"paired_wire_boundaries_exclude_client_queue", paired_wire_boundaries_exclude_client_queue},
      {"send_receive_pair_uncertainty_cannot_be_hidden", send_receive_pair_uncertainty_cannot_be_hidden},
      {"slower_samples_cannot_hide_a_server_utc_step", slower_samples_cannot_hide_a_server_utc_step}};
  int failures = 0;
  for (const auto& [name, test] : tests) {
    try { test(); std::cout << "PASS " << name << '\n'; }
    catch (const std::exception& error) { ++failures; std::cerr << "FAIL " << name << ": " << error.what() << '\n'; }
  }
  std::cout << tests.size() << " tests, " << failures << " failures\n";
  return failures == 0 ? 0 : 1;
}

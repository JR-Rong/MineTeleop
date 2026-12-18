#!/usr/bin/env python3
"""Compile actual vehicle signaling methods with fake Gst primitives.

This is a deterministic ownership/order mock, not GStreamer ABI, UDP/NAT,
or production webrtc_media.cpp compilation. No socket or service is used.
"""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]
SOURCES = [
    ROOT / "src/vehicle_media_internal.hpp",
    ROOT / "src/vehicle_gst_pipeline.cpp",
    ROOT / "src/vehicle_control_link.cpp",
]


def load_sources(paths):
    parts = []
    for path in paths:
        text = path.read_text()
        if path.suffix == ".hpp":
            # Keep only up to kControlTrace constants so member declarations do not shadow definitions.
            cutoff = text.find("  static constexpr std::size_t kControlTrace")
            if cutoff >= 0:
                end_line = text.find("\n", cutoff)
                text = text[: end_line + 1 if end_line >= 0 else len(text)]
        elif path.suffix == ".cpp":
            for cb in ("on_ice_candidate", "on_offer_created", "on_answer_applied", "on_negotiation_needed"):
                text = text.replace(f"void VehicleMediaRuntime::Impl::{cb}(", f"  static void {cb}(")
            lines = []
            for line in text.splitlines():
                if "VehicleMediaRuntime::Impl::" in line and not line.startswith(" "):
                    line = "  " + line.replace("VehicleMediaRuntime::Impl::", "", 1)
                lines.append(line)
            text = "\n".join(lines) + "\n"
        parts.append(text)
    return "\n".join(parts)


def section(source, begin, end):
    first = source.index(begin)
    return source[first:source.index(end, first)]


PRELUDE = r'''
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <nlohmann/json.hpp>
#include "mine_teleop/detail/ice_diagnostics.hpp"
#include "mine_teleop/detail/isolated_mock_bench.hpp"
namespace detail { using mine_teleop::detail::ice_candidate_summary; using mine_teleop::detail::ice_direct_sdp; using mine_teleop::detail::isolated_mock_bench_offer; using mine_teleop::detail::kIsolatedMockBenchCapability; }
using Json=nlohmann::json;
namespace detail { constexpr std::string_view kControlTransportCapability = "native-control-transport-v1"; constexpr std::string_view kEmergencyStopCapability = "native-stop-only-v1"; constexpr std::string_view kFeedbackTransportCapability = "native-feedback-transport-v1"; }
using guint=unsigned;using guint8=unsigned char;using gchar=char;using gpointer=void*;
struct GstSDPMessage {std::string text;};
struct GstWebRTCSessionDescription {GstSDPMessage* sdp;};
struct GstStructure {std::string sdp;bool error=false;};
struct GstPromise {void(*callback)(GstPromise*,void*){};void* data{};void(*destroy)(void*){};GstStructure reply;bool replied=true;};
struct GstElement {int refs=1;std::vector<GstPromise*> offers,answers;std::vector<std::string> local,remote,added;};
#define GST_ELEMENT(x) (x)
constexpr int GST_PROMISE_RESULT_REPLIED=1,GST_TYPE_WEBRTC_SESSION_DESCRIPTION=0,GST_SDP_OK=0,GST_WEBRTC_SDP_TYPE_ANSWER=1;
GstElement* gst_object_ref(GstElement* p){++p->refs;return p;}
void gst_object_unref(GstElement* p){if(--p->refs<1)throw std::runtime_error("mock peer reference underflow");}
int gst_promise_wait(GstPromise* p){return p->replied?GST_PROMISE_RESULT_REPLIED:0;}
void gst_promise_unref(GstPromise* p){if(p->destroy)p->destroy(p->data);delete p;}
const GstStructure* gst_promise_get_reply(GstPromise* p){return &p->reply;}
bool gst_structure_has_field(const GstStructure* reply,const char* name){return std::string(name)=="error"&&reply->error;}
void gst_structure_get(const GstStructure* reply,const char*,int,GstWebRTCSessionDescription** out,void*) {
  *out=new GstWebRTCSessionDescription{new GstSDPMessage{reply->sdp}};
}
gchar* gst_sdp_message_as_text(GstSDPMessage* sdp){auto* result=new char[sdp->text.size()+1];std::copy(sdp->text.begin(),sdp->text.end(),result);result[sdp->text.size()]=0;return result;}
void g_free(gchar* text){delete[] text;}
void gst_webrtc_session_description_free(GstWebRTCSessionDescription* d){delete d->sdp;delete d;}
std::function<void()> before_description;
GstPromise* gst_promise_new(){auto callback=std::exchange(before_description,{});if(callback)callback();return new GstPromise;}
GstPromise* gst_promise_new_with_change_func(void(*callback)(GstPromise*,void*),void* data,void(*destroy)(void*)) {
  auto* p=gst_promise_new();p->callback=callback;p->data=data;p->destroy=destroy;return p;
}
void gst_promise_interrupt(GstPromise*){}
std::function<void(GstElement*)> local_hook;
std::function<void()> parse_hook;
bool invalid_parse=false;
bool defer_answers=false;
void g_signal_emit_by_name(GstElement* p,const char*,std::nullptr_t,GstPromise* promise){p->offers.push_back(promise);}
void g_signal_emit_by_name(GstElement* p,const char* signal,GstWebRTCSessionDescription* description,GstPromise* promise) {
  if(std::string(signal)=="set-local-description") {p->local.push_back(description->sdp->text);if(local_hook)local_hook(p);}
  else {
    p->remote.push_back(description->sdp->text);
    if(defer_answers)p->answers.push_back(promise);
    else if(promise->callback)promise->callback(promise,promise->data);
  }
}
void g_signal_emit_by_name(GstElement* p,const char*,guint,const char* text){p->added.emplace_back(text);}
int gst_sdp_message_new(GstSDPMessage** sdp){*sdp=new GstSDPMessage;return GST_SDP_OK;}
int gst_sdp_message_parse_buffer(const guint8* text,std::size_t size,GstSDPMessage* sdp) {
  sdp->text.assign(reinterpret_cast<const char*>(text),size);if(parse_hook)parse_hook();return invalid_parse?1:GST_SDP_OK;
}
void gst_sdp_message_free(GstSDPMessage* sdp){delete sdp;}
GstWebRTCSessionDescription* gst_webrtc_session_description_new(int,GstSDPMessage* sdp){return new GstWebRTCSessionDescription{sdp};}
std::string random_token(int){static int n=0;return "mock-negotiation-"+std::to_string(++n);}
enum class VideoCodec{H264,H265};
const char* to_string(VideoCodec value){return value==VideoCodec::H264?"h264":"h265";}
struct Signaling {Json incoming={{"messages",Json::array()}};std::vector<std::pair<std::string,Json>> sent;
  Json poll(const char*){return std::exchange(incoming,Json{{"messages",Json::array()}});}
  void send(const std::string& type,const Json& payload){sent.emplace_back(type,payload);}
  std::int64_t now_ms(){return 42;}
  const std::string& transport_mac_key() const { static const std::string key(32, 'f'); return key; }
};
struct Impl {
'''
MEMBERS = r'''
  bool attested=false;
  bool isolated_mock_bench_attested() const {return attested;}
  struct { struct { int experimental_direct_authority_max_ms=0; bool mock_control_diagnostic=false; int critical_camera_stale_brake_ms=500; } runtime;
           struct { int degraded_timeout_ms=300; struct { bool enabled=false; int max_hold_ms=700; } transient_hold; } control; } config;
  void flush_control_status() {} // Control status has separate protocol/service coverage.
  void process_control_management(const Json&,const Json&) {}
  struct Lane {struct {std::string id="front";} camera;struct {int width=1,height=1,fps=1,bitrate_kbps=1;} profile;};
  std::vector<std::unique_ptr<Lane>> lanes;
  struct {VideoCodec codec=VideoCodec::H264,backend=VideoCodec::H264;} active_candidate;
  std::atomic<std::uint64_t> local_ice_candidate_count{0},remote_ice_candidate_count{0};
  std::shared_ptr<MediaSignalState> media_signal_state=std::make_shared<MediaSignalState>();
  Signaling signaling;bool answer_received=false,codec_fallback_requested=false;std::optional<std::int64_t> answer_received_at_ms;
  std::vector<std::string> errors,diagnostics;
  void emit_diagnostic(std::string_view event,std::string_view,std::string_view,std::string_view,std::string_view,bool,Json) {diagnostics.emplace_back(event);}
  void set_pipeline_error(std::string_view error,std::string_view,std::string_view,std::string_view,bool){errors.emplace_back(error);}
};
void expect(bool value,const char* reason){if(!value)throw std::runtime_error(reason);}
void activate(Impl& impl,GstElement& peer,std::size_t attempt=1) {
  auto state=impl.media_signal_state;
#ifdef HAS_MEDIA_SCOPE_STATUS
  state->begin_attempt(&impl,&peer,"mock-session");
  expect(state->attempt_count==attempt,"begin_attempt session counter differs from fixture attempt");
#else
  state->owner=&impl;state->peer=&peer;state->attempt_count=attempt;
  state->negotiation_id.clear();state->local_description_ready=false;state->offer_queued=false;
  state->local_ufrags.clear();state->remote_ufrags.clear();state->pending_remote_candidates.clear();state->pending_local_candidates.clear();state->pending.clear();
#endif
}
void negotiate(Impl& impl,GstElement& peer){auto state=impl.media_signal_state;Impl::on_negotiation_needed(&peer,&state);}
void complete(GstElement& peer,const std::string& ufrag="local",bool failed=false) {
  expect(!peer.offers.empty(),"fixture promise missing");auto* promise=peer.offers.front();peer.offers.erase(peer.offers.begin());
  promise->reply.sdp="v=0\r\na=ice-ufrag:"+ufrag+"\r\n";promise->replied=!failed;promise->callback(promise,promise->data);
}
Json ice(const std::string& id,const std::string& ufrag="remote") {
  Json payload={{"candidate","candidate:fixture 1 udp 1 127.0.0.1 9000 typ host"},{"sdpMLineIndex",0}};
  if(!id.empty())payload["media_negotiation_id"]=id;
  if(!ufrag.empty())payload["usernameFragment"]=ufrag;
  return payload;
}
void received(Impl& impl,const std::string& type,Json payload) {
  impl.signaling.incoming={{"messages",Json::array({{{"type",type},{"payload",std::move(payload)}}})}};impl.process_signaling();
}
void answer(Impl& impl,const std::string& id,const std::string& ufrag="remote") {
  Json payload={{"sdp","v=0\r\na=ice-ufrag:"+ufrag+"\r\n"}};if(!id.empty())payload["media_negotiation_id"]=id;received(impl,"webrtc_answer",payload);
}
void case_order() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);
  local_hook=[&](GstElement* source){auto state=impl.media_signal_state;char candidate[]="candidate:fixture 1 udp 1 127.0.0.1 9000 typ host ufrag local";
    Impl::on_ice_candidate(source,0,candidate,&state);impl.flush_outgoing_signals();expect(impl.signaling.sent.empty(),"candidate escaped before offer queue");};
  complete(peer);local_hook={};impl.flush_outgoing_signals();
  expect(impl.signaling.sent.size()==2,"offer/candidate missing");expect(impl.signaling.sent[0].first=="webrtc_offer"&&impl.signaling.sent[1].first=="ice_candidate","producer ICE arrived before offer");
  expect(impl.signaling.sent[0].second["media_negotiation_id"]==impl.signaling.sent[1].second["media_negotiation_id"],"producer candidate scope differed");expect(peer.refs==1,"offer context leaked peer reference");
#ifdef HAS_MEDIA_SCOPE_STATUS
  expect(impl.signaling.sent[0].second.value("legacy_bootstrap_allowed",false),"producer bootstrap declaration missing");
#endif
}
void case_isolated_mock_attestation() {
  for (bool attested : {false,true}) {
    Impl impl;impl.attested=attested;GstElement peer;activate(impl,peer);negotiate(impl,peer);
    complete(peer);impl.flush_outgoing_signals();
    expect(impl.signaling.sent.size()==1&&impl.signaling.sent[0].first=="webrtc_offer","attestation offer missing");
    expect(impl.signaling.sent[0].second.value("isolated_mock_bench_capability","")==
        (attested?std::string(detail::kIsolatedMockBenchCapability):std::string{}),"isolated mock bench attestation mismatch");
    expect(detail::isolated_mock_bench_offer(impl.signaling.sent[0].second)==attested,"attestation did not satisfy the viewer predicate");
  }
}

void case_late_callbacks() {
  Impl impl;GstElement old,replacement;activate(impl,old);negotiate(impl,old);auto state=impl.media_signal_state;
  state->owner=nullptr;state->peer=nullptr;activate(impl,replacement,2);negotiate(impl,replacement);const auto active=state->negotiation_id;
  complete(old,"old");char candidate[]="candidate:old 1 udp 1 127.0.0.1 9000 typ host";Impl::on_ice_candidate(&old,0,candidate,&state);
  expect(old.local.empty()&&replacement.local.empty()&&state->pending.empty(),"old promise/candidate touched replacement");
  expect(state->negotiation_id==active&&impl.errors.empty(),"old callback damaged current identity/error state");
  complete(replacement);impl.flush_outgoing_signals();expect(impl.signaling.sent.size()==1,"old callback left outgoing signaling");expect(old.refs==1&&replacement.refs==1,"late callback reference leaked");
  GstElement third;activate(impl,third,3);negotiate(impl,third);state->owner=nullptr;state->peer=nullptr;complete(third,"ignored",true);expect(impl.errors.empty(),"retired failed promise surfaced as current error");
}
void case_remote_order() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);const auto id=impl.media_signal_state->negotiation_id;
  received(impl,"ice_candidate",ice(id));received(impl,"ice_candidate",ice(id,"wrong"));received(impl,"ice_candidate",ice("old"));
  expect(peer.added.empty()&&impl.media_signal_state->pending_remote_candidates.size()==2,"pre-answer candidates not bounded/scoped in application");
  answer(impl,id);expect(peer.remote.size()==1&&peer.added.size()==1&&impl.answer_received,"matching answer did not drain matching ICE");
  expect(impl.media_signal_state->pending_remote_candidates.empty(),"pending candidate not drained");answer(impl,"old");expect(peer.remote.size()==1,"old answer applied");
}
void case_legacy_retry() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);answer(impl,"");expect(peer.remote.size()==1,"legacy first bootstrap broken");
  activate(impl,peer,2);negotiate(impl,peer);complete(peer);const auto id=impl.media_signal_state->negotiation_id;
  answer(impl,"");expect(peer.remote.size()==1,"untagged retry answer contaminated current offer");
#ifdef HAS_MEDIA_SCOPE_STATUS
  expect(impl.media_scope_status().value("issue_code","")=="media_negotiation_scope_missing"&&
      !impl.media_scope_status().value("next_action","").empty(),"legacy retry lacks visible status/next action");
#endif
  received(impl,"ice_candidate",ice("",""));expect(impl.media_signal_state->pending_remote_candidates.empty(),"unknown legacy retry candidate retained");
  answer(impl,id);received(impl,"ice_candidate",ice(id,""));received(impl,"ice_candidate",ice("","remote"));
  expect(peer.remote.size()==2&&peer.added.size()==2,"current tagged/ufrag retry rejected");
}
void case_stale_invalid_answer() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);const auto old=impl.media_signal_state->negotiation_id;
  GstElement replacement;
  parse_hook=[&]{activate(impl,replacement,2);negotiate(impl,replacement);};invalid_parse=true;answer(impl,old);parse_hook={};invalid_parse=false;
  expect(impl.errors.empty()&&peer.remote.empty(),"old invalid answer error failed replacement attempt");complete(replacement);
}
void case_bounded_pending() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);const auto id=impl.media_signal_state->negotiation_id;
  for(int n=0;n<128;n++)received(impl,"ice_candidate",ice(id));
  bool rejected=false;
  try{received(impl,"ice_candidate",ice(id));}catch(const std::runtime_error&){rejected=true;}
  expect(rejected&&impl.media_signal_state->pending_remote_candidates.size()==128,"remote queue exceeded bound");
}
void case_offer_check_to_emit() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);const auto original=impl.media_signal_state->negotiation_id;
  before_description=[&]{negotiate(impl,peer);if(!peer.offers.empty())complete(peer,"replacement");};
  complete(peer,"original");
  expect(impl.media_signal_state->negotiation_id==original,"offer epoch changed in check-to-emit gap");
  expect(peer.local.size()==1&&peer.local[0].find("original")!=std::string::npos,"old offer overwrote a newer same-peer description");
  negotiate(impl,peer);expect(peer.offers.empty(),"duplicate negotiation signal created a second offer");
}
void case_answer_check_to_emit() {
  Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);const auto original=impl.media_signal_state->negotiation_id;
  before_description=[&]{negotiate(impl,peer);if(!peer.offers.empty())complete(peer,"replacement");};
  answer(impl,original);
  expect(impl.media_signal_state->negotiation_id==original,"answer epoch changed in check-to-emit gap");
  expect(peer.local.size()==1&&peer.remote.size()==1&&impl.answer_received,"old answer contaminated a newer same-peer offer");
}
void case_failed_unpublished_attempt() {
#ifdef HAS_MEDIA_SCOPE_STATUS
  Impl impl;GstElement failed,peer;activate(impl,failed); // Fails before any offer.
  activate(impl,peer,2);negotiate(impl,peer);complete(peer);impl.flush_outgoing_signals();
  expect(!impl.signaling.sent[0].second.value("legacy_bootstrap_allowed",true),"unpublished previous attempt not declared to native peer");
  answer(impl,"");expect(!impl.answer_received&&!impl.media_scope_status().value("issue_code","").empty(),"missing id retry did not report visible issue");
  GstElement new_session;impl.media_signal_state->begin_attempt(&impl,&new_session,"new-mock-session");negotiate(impl,new_session);complete(new_session);
  expect(impl.media_signal_state->attempt_count==1&&impl.media_signal_state->offer_count==1,"fresh session retained legacy retry counters");
#endif
}
void case_answer_completion() {
  for(int outcome=0;outcome<3;++outcome) {
    Impl impl;GstElement peer;activate(impl,peer);negotiate(impl,peer);complete(peer);
    defer_answers=true;answer(impl,impl.media_signal_state->negotiation_id);defer_answers=false;
    expect(impl.answer_received,"received answer was not recorded");
    expect(impl.media_scope_status().value("answer_apply_pending",false)&&!impl.media_scope_status().value("answer_applied",false),"queued answer was reported as applied");
    expect(std::count(impl.diagnostics.begin(),impl.diagnostics.end(),"vehicle_webrtc_answer_applied")==0,"applied event preceded GStreamer completion");
    expect(peer.answers.size()==1,"answer promise missing");
    auto* p=peer.answers.front();peer.answers.clear();p->reply.error=outcome==1;p->replied=outcome!=2;p->callback(p,p->data);
    expect(!impl.media_scope_status().value("answer_apply_pending",true),"completed answer remained pending");
    expect(impl.media_scope_status().value("answer_applied",false)==(outcome==0),"answer outcome differed from GStreamer reply");
    expect(impl.errors.size()==(outcome==0?0U:1U),"rejected or interrupted answer was not surfaced");
    expect(std::count(impl.diagnostics.begin(),impl.diagnostics.end(),"vehicle_webrtc_answer_applied")== (outcome==0?1:0),"applied event did not match successful completion");
    expect(peer.refs==1,"answer promise leaked peer reference");
  }
}
void case_retired_answer_completion() {
  for(bool rejected:{false,true}) {
    Impl impl;GstElement peer,replacement;activate(impl,peer);negotiate(impl,peer);complete(peer);
    defer_answers=true;answer(impl,impl.media_signal_state->negotiation_id);defer_answers=false;
    expect(impl.media_scope_status().value("answer_apply_pending",false),"answer callback was not retained until completion");
    activate(impl,replacement,2);negotiate(impl,replacement);complete(replacement);
    auto* p=peer.answers.front();peer.answers.clear();p->reply.error=rejected;p->callback(p,p->data);
    expect(impl.errors.empty()&&!impl.media_scope_status().value("answer_applied",false),"retired answer changed the replacement attempt");
    expect(std::count(impl.diagnostics.begin(),impl.diagnostics.end(),"vehicle_webrtc_answer_applied")==0,"retired answer emitted success for replacement");
    expect(peer.refs==1&&replacement.refs==1,"retired answer leaked a peer reference");
  }
}
void case_direct_filter_and_fresh_fallback() {
  Impl impl;GstElement old,replacement;
  activate(impl,old);impl.media_signal_state->ice_route_mode="direct";
  negotiate(impl,old);complete(old);const auto first=impl.media_signal_state->negotiation_id;
  received(impl,"webrtc_answer",{{"media_negotiation_id",first},{"sdp","v=0\r\na=ice-ufrag:remote\r\na=candidate:r 1 UDP 1 8.8.8.8 5000 typ relay\r\n"}});
  expect(old.remote.back().find("typ relay")==std::string::npos,"embedded relay admitted in direct stage");
  auto relay=ice(first);relay["candidate"]="candidate:r 1 UDP 1 8.8.8.8 5000 typ relay";
  received(impl,"ice_candidate",relay);expect(old.added.empty(),"trickle relay admitted in direct stage");
  auto host=ice(first);host["candidate"]="candidate:v6 1 UDP 100 2001:4860::1 5000 typ host";
  received(impl,"ice_candidate",host);expect(old.added.size()==1,"public IPv6 host was excluded");
  activate(impl,replacement,2);impl.media_signal_state->ice_route_mode="all";
  negotiate(impl,replacement);complete(replacement);const auto second=impl.media_signal_state->negotiation_id;
  answer(impl,second);received(impl,"ice_candidate",relay);expect(replacement.added.empty(),"old relay crossed negotiation fence");
  relay["media_negotiation_id"]=second;received(impl,"ice_candidate",relay);
  expect(replacement.added.size()==1,"fresh fallback did not admit TURN");
}
int main(){int failed=0;const std::vector<std::pair<const char*,void(*)()>> cases={
  {"ICE-VEHICLE-MOCK-001",case_order},{"ICE-VEHICLE-MOCK-ATTEST",case_isolated_mock_attestation},{"ICE-VEHICLE-MOCK-002",case_late_callbacks},
  {"ICE-VEHICLE-MOCK-003",case_remote_order},{"ICE-VEHICLE-MOCK-004",case_legacy_retry},
  {"ICE-VEHICLE-MOCK-005",case_stale_invalid_answer},{"ICE-VEHICLE-MOCK-006",case_bounded_pending}};
  auto selected=cases;
#ifdef RACE_ONLY
  selected.clear();
#endif
  selected.emplace_back("ICE-VEHICLE-RACE-001",case_offer_check_to_emit);
  selected.emplace_back("ICE-VEHICLE-RACE-002",case_answer_check_to_emit);
#ifndef RACE_ONLY
  selected.emplace_back("ICE-VEHICLE-MIXED-001",case_failed_unpublished_attempt);
  selected.emplace_back("ICE-ANSWER-COMPLETION-001",case_answer_completion);
  selected.emplace_back("ICE-ANSWER-COMPLETION-002",case_retired_answer_completion);
  selected.emplace_back("ICE-DIRECT-FALLBACK-VEHICLE-001",case_direct_filter_and_fresh_fallback);
#endif
  for(const auto& [id,run]:selected){try{run();std::cout<<"PASS "<<id<<'\n';}catch(const std::exception& e){++failed;std::cerr<<"FAIL "<<id<<": "<<e.what()<<'\n';}}
  return failed?1:0;
}
'''


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--sanitize", action="store_true")
    parser.add_argument("--source", type=Path, nargs="*", default=SOURCES)
    parser.add_argument("--race-only", action="store_true")
    parser.add_argument("--compiler", default="/usr/bin/c++")
    parser.add_argument("--json-include")
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    source_paths = args.source if isinstance(args.source, list) else [args.source]
    source = load_sources(source_paths)
    methods = section(source, "  struct MediaSignalState {", "  static constexpr std::size_t kControlTrace")
    methods += section(source, "  static void on_ice_candidate(", "// The single definition")
    methods += section(source, "  static void on_offer_created(", "  void emit_diagnostic(")
    methods += section(source, "  void flush_outgoing_signals()", "  void poll_bus()")
    # Selected-pair observation is diagnostic only. Upstream documents the libnice
    # "agent" property as unsafe to rely on, so its absence must never abort media.
    observe = section(source, "  bool observe_ice_agent() {", "\n  }\n")
    if "throw" in observe:
        raise AssertionError("selected-pair observation must never abort the media pipeline")
    if "vehicle_ice_selected_pair_unavailable" not in observe:
        raise AssertionError("missing diagnostic when libnice selected-pair observation is unavailable")
    attested = section(source, "  bool isolated_mock_bench_attested() const {", "\n  }\n")
    for needle in ("detail::isolated_mock_bench(", "config.vehicle_id", "config.vehicle_adapter.type",
                   "config.field_safety.max_speed_kph", "config.field_safety.commissioning_mode"):
        if needle not in attested:
            raise AssertionError(f"isolated mock bench attestation no longer uses {needle}")
    if 'starts_with("test_bench_")' in source:
        raise AssertionError("scattered bench identity check; use isolated_mock_bench_attested()")
    # Release bundles compile the bench tracing out. The switch gates diagnostics only: the attestation carried in the
    # offer is a safety proof that a native mock client requires, so it must never depend on how the binary was built.
    trace = section(source, "  bool isolated_mock_trace() const {", "\n  }\n")
    if "isolated_mock_trace_enabled(" not in trace or "kBenchExperimentsCompiled" not in trace:
        raise AssertionError("isolated mock tracing must honor the bench experiments compile switch")
    if "kBenchExperimentsCompiled" in attested or "MINE_TELEOP_BENCH_EXPERIMENTS" in attested:
        raise AssertionError("the isolated mock attestation must not depend on the bench experiments compile switch")
    offer_payload = section(source, 'state->pending.emplace_back("webrtc_offer", Json{', "{\"media_tracks\"")
    if "kBenchExperimentsCompiled" in offer_payload:
        raise AssertionError("the offer's bench attestation must not depend on the bench experiments compile switch")
    if source.count("kBenchExperimentsCompiled") != 2:
        raise AssertionError("kBenchExperimentsCompiled must be defined once and used only by isolated_mock_trace()")
    epoch = section(source, "        if (decision.changed) {", "        }\n")
    if "note_transport_epoch_changed" not in epoch:
        raise AssertionError("transport epoch changes must escalate an active hold with their own reason")
    call_site = section(source, "      configure_ice_servers();", "    } catch (const std::exception& error) {")
    if "observe_ice_agent();" not in call_site:
        raise AssertionError("ICE agent observation call site moved unexpectedly")
    unit = args.output / "actual-vehicle-methods-mock.cpp"
    definitions = "#define HAS_MEDIA_SCOPE_STATUS\n" if "media_scope_status()" in source else ""
    if args.race_only:
        definitions += "#define RACE_ONLY\n"
    unit.write_text(definitions + PRELUDE + methods + MEMBERS)
    binary = args.output / "actual-vehicle-methods-mock"
    includes = list((ROOT.parent / "offline-deps").glob("json-*/include"))
    if args.json_include is not None:
        includes = [Path(value) for value in args.json_include.split(";") if value]
    elif len(includes) > 1:
        raise RuntimeError("ambiguous local JSON include; pass --json-include")
    # With no local checkout/override, use the compiler's system include path.
    # Missing dependencies fail compilation and never become a skipped PASS.
    command = [args.compiler, "-std=c++20", "-Wall", "-Wextra", "-Wpedantic", "-Werror"]
    command += ["-I" + str(ROOT / "include")]
    command += ["-I" + str(value) for value in includes]
    if args.sanitize:
        command += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    command += [str(unit), "-o", str(binary)]
    built = subprocess.run(command, capture_output=True, text=True)
    (args.output / "build.log").write_text(built.stdout + built.stderr)
    # CTest's output-on-failure must show the compiler/runtime diagnostics,
    # rather than only the artifact manifest and an opaque exit code.
    if built.stdout:
        print(built.stdout, end="", file=sys.stdout)
    if built.stderr:
        print(built.stderr, end="", file=sys.stderr)
    result = subprocess.run([str(binary)], capture_output=True, text=True) if built.returncode == 0 else None
    if result:
        (args.output / "result.log").write_text(result.stdout + result.stderr)
        if result.stdout:
            print(result.stdout, end="", file=sys.stdout)
        if result.stderr:
            print(result.stderr, end="", file=sys.stderr)
    manifest = {"scope":__doc__, "source_sha256":hashlib.sha256(source.encode()).hexdigest(), "source_path":[str(p) for p in source_paths],
        "script_sha256":hashlib.sha256(Path(__file__).read_bytes()).hexdigest(), "command":command,
        "generated_unit_sha256":hashlib.sha256(unit.read_bytes()).hexdigest(),"compile_exit":built.returncode,
        "run_exit":result.returncode if result else None,
        "binary_sha256":hashlib.sha256(binary.read_bytes()).hexdigest() if built.returncode == 0 and binary.exists() else None}
    (args.output / "manifest.json").write_text(json.dumps(manifest, indent=2)+"\n")
    print(json.dumps(manifest, indent=2))
    return built.returncode or (result.returncode if result else 1)


if __name__ == "__main__":
    raise SystemExit(main())

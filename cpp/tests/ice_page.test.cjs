// Executes the shipped page methods from server.cpp. Peer/HTTP fixtures never
// create sockets. Direct/TURN cases model connectivity, not real ICE checks.
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const crypto = require('node:crypto');
const controlLogic = require('../web/control_logic.js');
const sourcePath = path.resolve(__dirname, '../web/console_page.html');
const source = fs.readFileSync(sourcePath, 'utf8');
function section(start, end) {
  const begin = source.indexOf(start), stop = source.indexOf(end, begin);
  assert(begin >= 0 && stop > begin, `production boundary missing: ${start}`);
  return source.slice(begin, stop);
}
const methods = section('async function pollSignaling(', '\nfunction currentMediaPeer(') + '\n' + section('function applyMediaStatus(', '\nasync function pollSignaling(') + '\n' + section('function currentMediaPeer(', '\nfunction offeredVideoCameraIds(') + '\n' +
  section('async function fetchIceServers(', '\nsetInterval(()=>cameraView.refresh()') + '\n' +
  section('async function collectMetrics(){', '\nsetInterval(()=>collectMetrics()');
function deferred() {
  let resolve, reject;
  const promise = new Promise((a, b) => { resolve = a; reject = b; });
  return {promise, resolve, reject};
}
function fixture() {
  const posts = [], peers = [], logs = [], gates = {}, resets = [], adopts = [];
  const presentation = {sampled_at_monotonic_ms:123, timestamp_scope:'browser_monotonic',
    frame_age_scope:'since_last_observed_valid_presented_frame_not_capture_latency',
    cameras:[{camera_id:'fixture-camera',frame_age_ms:7,presented_frames:12}]};
  class Peer {
    constructor(config) { this.config = config; this.added = []; this.connectionState = 'connected'; peers.push(this); }
    close() { this.closed = true; }
    async setRemoteDescription(value) { if (gates.remote) { gates.remote.entered=true; await gates.remote.promise; } this.remoteDescription = value; }
    async createAnswer() { if (gates.answer) { gates.answer.entered=true; await gates.answer.promise; } return {type:'answer', sdp:'v=0\r\na=ice-ufrag:driver\r\n'}; }
    async setLocalDescription(value) { if (gates.local) { gates.local.entered=true; await gates.local.promise; } this.localDescription = value; }
    async addIceCandidate(value) { if (gates.candidate) { gates.candidate.entered=true; await gates.candidate.promise; } this.added.push(value); }
    async getStats() { if (gates.stats) { gates.stats.entered=true; await gates.stats.promise; } return this.stats || new Map(); }
  }
  const context = vm.createContext({
    MineTeleopControlWorker:{create(options) {
      const actor=require('../web/control_transport_worker.js').create(options);
      return {...actor,adopt(channel){adopts.push(channel);return actor.adopt(channel)}};
    }},URLSearchParams,location:{search:'?control_courier=page'},
    MineTeleopControlTransport:require('../web/control_transport.js'),setInterval(){},
    peer:null,controlChannel:null,pendingIce:[],mediaPeerEpoch:0,mediaOfferScope:null,mediaHasOffer:false,
    retiredMediaScopes:new Set(),mediaScopeIssue:'',nativeControlSessionId:'session-fixture',nativeControlSessionGeneration:7,
    lastControlStatusSeq:0,cameraByMid:new Map(),assignedCameraIds:new Set(),previousStats:new Map(),
    remoteCameraIds:[],h265FailureSamples:0,h265FallbackSent:false,
    iceServers:[{urls:['stun:fixture.invalid','turn:fixture.invalid']}],consoleConfig:{ice_transport_policy:'all'},
    RTCPeerConnection:Peer,cameraView:{configure(){},setConnectionState(){},presentationSnapshot(){return presentation}},webrtcLabel:{},
    updateVcuHandshakeState(){},resetControlProfileSession(){resets.push('profile')},resetControlAuthorityInput(){resets.push('input')},
    offeredVideoCameraIds(){return new Map()},clientLog(event,details){logs.push({event,details})},renderMonitoring(){},
    post:async(route,body)=>{posts.push({route,body}); if(route==='/api/webrtc/ice-servers'){const servers=context.nextIceServers||context.iceServers;if(gates.iceFetch){gates.iceFetch.entered=true;await gates.iceFetch.promise;}return {ice_servers:servers}} if (gates.post) await gates.post.promise; return {}},
    console,safeIceEndpoint(){return 'fixture'},controlLogic,performance,AbortController,setTimeout:callback=>callback(),
    polling:false,signalingGeneration:11,signalingPollAbort:null,controlAuthorityLost:false,
    pageReleaseScope(){return {}},safeLogoutReleaseBody(){return {}},closeRealtimeSession(){context.closed=(context.closed||0)+1;context.polling=false},
    mediaStatus:{lanes:[]},latencyBreakdown:{},estimatedLatency:{},timeSync:{},latestMetrics:null,
    currentTimeSync(){return {synchronized:true,uncertainty_ms:1}},controlOutcomeSnapshot(){return {}},
    controlTraceScope:{session_id:'session-fixture',vehicle_id:'vehicle-fixture'},lastMediaMetricsLogAt:null,
    selectedCodec:'h264',renderMetrics(){},renderLatency(){},flushControlTrace(){},attach(){},
    latestRuntimeStatus:{time_sync:{synchronized:true,uncertainty_ms:1}},hasTurnServer(){return true},
    controlOutcomeSession:{metrics:controlLogic.createControlOutcomeMetrics()},statusPanel:{},formatMetric(){return 'fixture'},
  });
  vm.runInContext(methods, context, {filename:'actual-shipped-ice-methods'});
  return {context, peers, posts, logs, gates, resets, presentation, adopts};
}
const offer = (id, ufrag=id) => ({media_negotiation_id:id,sdp:`v=0\r\na=ice-ufrag:${ufrag}\r\n`,media_tracks:[]});
const candidate = (id, ufrag=id, type='host') => ({media_negotiation_id:id,usernameFragment:ufrag,
  candidate:`candidate:fixture 1 udp 100 127.0.0.1 9000 typ ${type}`,sdpMLineIndex:0});
const icePosts = f => f.posts.filter(p=>p.route==='/api/webrtc/ice-candidate');
const tests = [];
function test(id, fn) { tests.push({id,fn}); }
test('ICE-WORKER-ADOPTION-001', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));
  const old=f.peers[0];await f.context.startFromOffer(offer('b'));
  const channel=()=>({label:'control',protocol:'mine-teleop-control-v1',ordered:false,maxRetransmits:0,close(){this.closed=true}});
  const retired=channel();old.ondatachannel({channel:retired});assert.equal(retired.closed,true);assert.equal(f.adopts.length,0);
  const invalid=channel();invalid.ordered=true;f.peers[1].ondatachannel({channel:invalid});
  assert.equal(invalid.closed,true);assert.equal(f.adopts.length,0);
  f.context.lastControlStatusSeq=99;const current=channel();f.peers[1].ondatachannel({channel:current});
  assert.deepEqual(f.adopts,[current]);assert.equal(f.context.controlChannel,current);assert.equal(f.context.lastControlStatusSeq,0);
});
test('ICE-DIRECT-FALLBACK-001', async()=>{
  const f=fixture();
  await f.context.startFromOffer({...offer('direct-1'),ice_route_mode:'direct'});
  assert.equal(f.peers[0].config.iceServers.length,1);
  assert.deepEqual(Array.from(f.peers[0].config.iceServers[0].urls),['stun:fixture.invalid']);
  const old=f.peers[0];
  f.context.nextIceServers=[{urls:['stun:fixture.invalid','turn:fixture.invalid'],username:'fresh-expiry:fixture',credential:'fresh-credential'}];
  await f.context.startFromOffer({...offer('fallback-2'),ice_route_mode:'all'});
  assert(old.closed,'fallback did not retire old peer');
  assert.equal(f.peers[1].config.iceServers[0].credential,'fresh-credential','fallback reused expired TURN credentials');
  assert(f.peers[1].config.iceServers[0].urls.includes('turn:fixture.invalid'),'fallback has no TURN');
  const count=icePosts(f).length;
  old.onicecandidate({candidate:{toJSON:()=>candidate('direct-1')}});await Promise.resolve();
  assert.equal(icePosts(f).length,count,'retired direct candidate crossed fallback fence');
  await assert.rejects(()=>f.context.startFromOffer({...offer('invalid'),ice_route_mode:'invalid'}),/unsupported/);
  assert(!f.peers[1].closed,'invalid route mode closed active peer');
});
test('ICE-REFRESH-FENCE-001', async()=>{
  for(const outcome of ['resolve','reject']){
  const f=fixture();await f.context.startFromOffer(offer('first'));
  const gate=f.gates.iceFetch=deferred();const pending=f.context.startFromOffer(offer('stale-refresh'));
  assert(gate.entered);assert(f.peers[0].closed);
  delete f.gates.iceFetch;
  f.context.nextIceServers=[{urls:'turn:fixture.invalid',credential:'newer'}];
  await f.context.startFromOffer({...offer('current'),ice_route_mode:'relay'});
  if(outcome==='resolve')gate.resolve();else gate.reject(Error('retired fetch failed'));await pending;
  assert.equal(f.peers.length,2,'stale credential fetch created a retired peer');
  assert.equal(f.peers[1].config.iceTransportPolicy,'relay');
  assert.equal(f.peers[1].config.iceServers[0].credential,'newer');
  }
});
test('ICE-ADDRESS-CLASS-001', async()=>{
  for (const [address,scope] of [['100.64.1.1','shared_cgnat'],['192.168.1.1','private'],['8.8.8.8','public'],
    ['2001:4860::1','public'],['fe80::1','link_local'],['fd00::1','private'],['2001:db8::1','documentation']]) {
    const value=controlLogic.iceCandidateSummary({candidate:'candidate:x 1 UDP 100 '+address+' 4567 typ host'});
    assert.equal(value.address_class,scope);assert(!JSON.stringify(value).includes(address));
  }
});
test('ICE-PAGE-001', async()=>{
  const f=fixture(); await f.context.addIce(candidate('attempt-a'));
  await f.context.startFromOffer(offer('attempt-a'));
  assert.equal(f.peers[0].added.length,1,'matching pre-offer ICE was lost');
  assert.equal(f.context.pendingIce.length,0);
});
test('ICE-IP-FAMILY-001', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('ipv6'));
  const remote={...candidate('ipv6'),candidate:'candidate:v6 1 UDP 100 2001:db8::2 9000 typ host'};
  await f.context.addIce(remote);
  const local={...candidate('ipv6'),candidate:'candidate:v6 1 udp 100 2001:db8::1 9001 typ host'};
  f.peers[0].onicecandidate({candidate:{toJSON:()=>local}});await Promise.resolve();
  assert.equal(f.peers[0].added[0].candidate,remote.candidate,'diagnostics changed candidate forwarding');
  for(const event of ['webrtc_remote_ice_candidate_applied','webrtc_local_ice_candidate_discovered']) {
    const value=f.logs.find(x=>x.event===event);assert(value,event);
    assert.equal(value.details.address_family,'ipv6');assert.equal(value.details.candidate_type,'host');
    assert(!JSON.stringify(value).includes('2001:db8'),'diagnostic leaked full address');
  }
  const report=new Map([['l',{type:'local-candidate',candidateType:'host',protocol:'udp',address:'peer.local'}],
    ['r',{type:'remote-candidate',candidateType:'host',protocol:'udp',address:'2001:db8::2'}],
    ['p',{id:'p',type:'candidate-pair',state:'waiting',localCandidateId:'l',remoteCandidateId:'r'}]]);
  const evidence=controlLogic.iceConnectivity(report,null);
  assert.equal(evidence.candidate_families.local['host/udp/mdns'],1);
  assert.equal(evidence.candidate_families.remote['host/udp/ipv6'],1);
  assert.equal(evidence.pairs[0].remote_address_family,'ipv6');
  assert.equal(evidence.pairs[0].selected,false,'diagnostics promoted an unselected path');
});
test('ICE-PAGE-002', async()=>{
  const f=fixture(); await f.context.startFromOffer(offer('a')); const old=f.peers[0];
  await f.context.startFromOffer(offer('b')); const initialLogs=f.logs.length, initialResets=f.resets.length;
  old.onicecandidate({candidate:{toJSON:()=>candidate('a')}});
  old.onicecandidateerror({url:'turn:fixture.invalid',errorCode:701});
  old.connectionState='failed'; old.onconnectionstatechange(); old.ontrack({track:{kind:'video'}});
  const channel={label:'invalid',close(){this.closed=true}};old.ondatachannel({channel});
  await Promise.resolve(); assert.equal(icePosts(f).length,0);assert.equal(f.logs.length,initialLogs);
  assert.equal(f.resets.length,initialResets);assert.equal(channel.closed,true);assert.equal(old.closed,true);
  f.peers[1].onicecandidate({candidate:{toJSON:()=>candidate('b')}});await Promise.resolve();
  assert.equal(icePosts(f).length,1); assert.equal(icePosts(f)[0].body.media_negotiation_id,'b');
  assert.equal(icePosts(f)[0].body.source_control_session_generation,7);
});
test('ICE-PAGE-003', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));
  await f.context.addIce(candidate('future'));await f.context.addIce(candidate('a'));
  await f.context.startFromOffer(offer('b'));await f.context.addIce(candidate('a'));
  assert.equal(f.peers[1].added.length,0,'retired candidate entered replacement');
  assert.equal(f.context.pendingIce.length,1,'future scoped candidate was lost');
  await f.context.startFromOffer(offer('future'));assert.equal(f.peers[2].added.length,1);
  await f.context.startFromOffer(offer('a'));assert.equal(f.peers.length,3,'retired offer revived');
  await f.context.startFromOffer(offer('future'));assert.equal(f.peers.length,3,'duplicate offer replaced current peer');
});
test('ICE-PAGE-004', async()=>{
  const f=fixture();const legacy={candidate:'candidate:fixture 1 udp 1 127.0.0.1 9000 typ host',sdpMLineIndex:0};
  await f.context.addIce(legacy);await f.context.startFromOffer({sdp:'v=0\r\na=ice-ufrag:first\r\n'});
  assert.equal(f.peers[0].added.length,1,'first legacy bootstrap was broken');
  await f.context.startFromOffer({sdp:'v=0\r\na=ice-ufrag:second\r\n'});await f.context.addIce(legacy);
  await f.context.addIce({...legacy,usernameFragment:'first'});assert.equal(f.peers[1].added.length,0);
  await f.context.addIce({...legacy,usernameFragment:'second'});assert.equal(f.peers[1].added.length,1);
});
test('ICE-PAGE-005', async()=>{
  for(const stage of ['remote','answer','local']) {
    const f=fixture();f.gates[stage]=deferred();const gate=f.gates[stage];
    const old=f.context.startFromOffer(offer('a'));
    for(let n=0;n<20&&!gate.entered;n++)await Promise.resolve();assert.equal(gate.entered,true,stage+' gate not reached');
    delete f.gates[stage];await f.context.startFromOffer(offer('b'));gate.reject(Error('stale fixture failure'));
    await old;assert.equal(f.posts.filter(p=>p.route==='/api/webrtc/answer').length,1,stage);
  }
});
test('ICE-PAGE-006', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));f.gates.post=deferred();const gate=f.gates.post;
  f.peers[0].onicecandidate({candidate:{toJSON:()=>candidate('a')}});
  delete f.gates.post;await f.context.startFromOffer(offer('b'));gate.reject(Error('stale fixture post'));
  await Promise.resolve();await Promise.resolve();assert(!f.logs.some(v=>v.event==='webrtc_ice_signal_error'));
  assert.equal(icePosts(f)[0].body.media_negotiation_id,'a','inflight candidate relabelled as replacement');
});
test('ICE-PAGE-007', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));f.gates.stats=deferred();const gate=f.gates.stats;
  const old=f.context.collectMetrics();delete f.gates.stats;await f.context.startFromOffer(offer('b'));
  gate.reject(Error('stale stats fixture'));await old;
  assert.equal(f.posts.filter(p=>p.route==='/api/webrtc/metrics').length,0);
  assert.equal(f.context.latestMetrics,null);assert.equal(f.context.previousStats.size,0);
});
test('ICE-PAGE-008', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));const old=f.peers[0];
  const logCount=f.logs.length;
  f.context.nativeControlSessionGeneration=8;old.onicecandidate({candidate:{toJSON:()=>candidate('a')}});
  old.onicecandidateerror({url:'turn:fixture.invalid',errorCode:701});assert.equal(icePosts(f).length,0);assert.equal(f.logs.length,logCount);
  for(let n=0;n<128;n++)await f.context.addIce(candidate(`future-${n}`));
  await assert.rejects(f.context.addIce(candidate('overflow')),/buffer exceeds limit/);assert.equal(f.context.pendingIce.length,128);
});
test('ICE-PAGE-009', async()=>{
  const f=fixture();f.gates.remote=deferred();const gate=f.gates.remote;
  const active=f.context.startFromOffer({sdp:'v=0\r\na=ice-ufrag:legacy\r\n'});
  await f.context.addIce({candidate:'candidate:fixture 1 udp 1 127.0.0.1 9000 typ host',sdpMLineIndex:0});
  gate.resolve();await active;assert.equal(f.peers[0].added.length,1,'legacy ICE arriving during description was dropped');
});
test('ICE-PAGE-010', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));f.gates.post=deferred();const gate=f.gates.post;
  const old=f.context.collectMetrics();for(let n=0;n<20&&!f.posts.some(p=>p.route==='/api/webrtc/metrics');n++)await Promise.resolve();
  assert(f.posts.some(p=>p.route==='/api/webrtc/metrics'));
  delete f.gates.post;await f.context.startFromOffer(offer('b'));gate.resolve();await old;
  assert.equal(f.context.latestMetrics,null,'old metrics response changed replacement UI');
});
test('ICE-MIXED-PAGE-001', async()=>{
  const f=fixture();const legacy={candidate:'candidate:fixture 1 udp 1 127.0.0.1 9000 typ host',sdpMLineIndex:0};
  await f.context.startFromOffer({sdp:'v=0\r\na=ice-ufrag:old-first\r\n'});await f.context.addIce(legacy);
  assert.equal(f.peers[0].added.length,1,'legacy bootstrap failed');
  await f.context.startFromOffer({sdp:'v=0\r\na=ice-ufrag:old-retry\r\n'});
  await f.context.addIce(legacy);await f.context.addIce(legacy);
  assert.equal(f.peers[1].added.length,0);assert.equal(f.context.mediaScopeIssue,'media_ice_scope_missing');
  assert.match(f.context.statusPanel.textContent,/统一更新控制端和车端包/);
  assert.equal(f.logs.filter(v=>v.event==='driver_media_scope_rejected').length,1,'scope warning repeated per candidate');
  await f.context.addIce({...legacy,usernameFragment:'old-retry'});assert.equal(f.peers[1].added.length,1,'known legacy ufrag filtering was weakened');
});
test('ICE-MIXED-PAGE-002', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('b'));
  f.context.applyMediaStatus({media_negotiation:{id:'a',issue_code:'media_negotiation_scope_missing'}});
  assert.equal(f.context.mediaStatus.media_negotiation,undefined,'stale offer status updated current media state');
  f.context.applyMediaStatus({media_negotiation:{id:'b',issue_code:'media_negotiation_scope_missing'}});
  assert.match(f.context.statusPanel.textContent,/重新打开控制页面并建立新会话/);
  assert.equal(controlLogic.mediaScopeDiagnostic('unknown-code'),null);
});
test('ICE-POLL-BATCH-001', async()=>{
  const f=fixture();f.context.polling=true;const batches=[
    {type:'ice_candidate',payload:candidate('a')},{type:'webrtc_offer',payload:offer('a')},
    {type:'ice_candidate',payload:candidate('b')},{type:'webrtc_offer',payload:offer('b')},
    {type:'ice_candidate',payload:candidate('a')},{type:'ice_candidate',payload:candidate('b')}];
  f.context.post=async(route,body)=>{f.posts.push({route,body});if(route==='/api/poll-signaling'){f.context.polling=false;return {messages:batches}}
    if(route==='/api/webrtc/answer'&&body.media_negotiation_id!=='b')throw Error('current native offer is b');return {}};
  await f.context.pollSignaling(11);assert.equal(f.peers.length,1,'obsolete offer created a peer');
  assert.equal(f.peers[0].added.length,2,'latest offer scoped ICE lost');assert.equal(f.context.closed,undefined,'correct latest-offer fence closed session');
  assert.equal(f.posts.filter(p=>p.route==='/api/end-session').length,0);assert.equal(f.context.mediaOfferScope.id,'b');
});
test('ICE-ROUTE-SIM-001', async()=>{
  // Connectivity outcome is explicitly supplied by the fixture. This tests
  // ordering + diagnostics with all policy; it does not prove UDP/NAT paths.
  for(const directReachable of [true,false]) {
    const f=fixture();await f.context.addIce(candidate('a','a','host'));await f.context.addIce(candidate('a','a','relay'));
    await f.context.startFromOffer(offer('a'));assert.equal(f.peers[0].config.iceTransportPolicy,'all');
    assert.deepEqual(f.peers[0].added.map(v=>v.candidate.split(' typ ')[1]),['host','relay']);
    const report=new Map([['transport',{id:'transport',type:'transport',selectedCandidatePairId:'selected'}],
      ['selected',{id:'selected',type:'candidate-pair',state:'succeeded',nominated:true,localCandidateId:'local',remoteCandidateId:'remote',currentRoundTripTime:0.03}],
      ['local',{id:'local',type:'local-candidate',candidateType:directReachable?'host':'relay',protocol:'udp',relayProtocol:directReachable?undefined:'tcp'}],
      ['remote',{id:'remote',type:'remote-candidate',candidateType:directReachable?'host':'relay',protocol:'udp'}]]);
    f.peers[0].stats=report;await f.context.collectMetrics();
    const reported=f.posts.find(p=>p.route==='/api/webrtc/metrics').body;
    assert.equal(reported.connection_method,directReachable?'direct':'TURN');
    assert.equal(reported.media_transport_rtt_ms,30);assert.equal(reported.control_rtt_ms,null);
    assert.equal(reported.source_session_id,'session-fixture');assert.equal(reported.media_negotiation_id,'a');
    const selected=controlLogic.selectedIcePair(report);assert.equal(selected.pair.id,'selected');
    const diagnostic=controlLogic.iceConnectivity(report,selected.pair);assert.equal(diagnostic.pairs.find(p=>p.selected).local_type,directReachable?'host':'relay');
  }
});
test('ICE-PATH-METRICS-001', async()=>{
  const f=fixture();await f.context.startFromOffer(offer('a'));
  const report=new Map([['t',{type:'transport',selectedCandidatePairId:'p'}],
    ['p',{id:'p',type:'candidate-pair',state:'succeeded',localCandidateId:'l',remoteCandidateId:'r',currentRoundTripTime:0.05}],
    ['l',{type:'local-candidate',candidateType:'relay',protocol:'udp',relayProtocol:'tcp'}],
    ['r',{type:'remote-candidate',candidateType:'relay',protocol:'udp'}]]);
  f.peers[0].stats=report;await f.context.collectMetrics();
  const value=f.posts.find(p=>p.route==='/api/webrtc/metrics').body;
  assert.deepEqual(value.presentation,f.presentation,'presentation evidence was not included with path metrics');
  assert.equal(value.network_path,'turn_tcp');assert.equal(value.media_transport_rtt_ms,50);
  assert.equal(value.control_rtt_source,'not_measured_by_media_stats');
  assert.equal(value.control_rtt_ms,null,'media RTT falsely populated control latency');
  assert.equal(value.ice_connectivity.path_checks.turn_tcp.selected_pairs,1);
  report.delete('r');await f.context.collectMetrics();
  const unknown=f.posts.filter(p=>p.route==='/api/webrtc/metrics').at(-1).body;
  assert.equal(unknown.network_path,'unknown');assert.equal(unknown.connection_method,'TURN');
  assert.equal(unknown.turn_in_use,true,'known local relay must remain compatible with native ingress');
});
(async()=>{
  const results=[];
  for(const {id,fn} of tests) {
    try { await fn();results.push({id,status:'passed'}); }
    catch(error) { results.push({id,status:'failed',error:error.stack}); }
  }
  console.log(JSON.stringify({scope:'actual shipped page methods; Peer/HTTP mocked; no sockets or UDP reachability proof',
    source_sha256:crypto.createHash('sha256').update(source).digest('hex'),results},null,2));
  process.exitCode=results.every(v=>v.status==='passed')?0:1;
})().catch(error=>{console.error(error);process.exitCode=2});

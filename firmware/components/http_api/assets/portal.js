const $ = (q,r=document)=>r.querySelector(q);
const $$ = (q,r=document)=>Array.from(r.querySelectorAll(q));

/* Bootstrap-timing overlay rendered into #ft-bench on the FLARM card.
 * Captures first-occurrence wall-clock (relative to script load) for each
 * page-bring-up milestone so a slow-traffic-on-refresh report becomes
 * "boot 0.0 · ws 0.4 · status 0.5 · nmea 1.2 · pflaa 1.4 · rc 0" — one
 * screenshot tells us whether WS, the server, or PFLAA cadence is the
 * culprit.
 *
 * Visibility: gated on `?debug=1` in the URL since a row of dev-facing
 * timings confuses pilots who don't know they're looking at one. The
 * mark*() functions still record timestamps unconditionally so a bug
 * report that turns into "?debug=1 me a screenshot" works without a
 * page reload. */
const BenchDebug = (() => {
  try { return new URLSearchParams(location.search).get('debug') === '1'; }
  catch (_) { return false; }
})();
const BenchTiming = {
  t0: performance.now(),
  tWsOpen: null, tFirstStatus: null, tFirstNmea: null, tFirstPflaa: null,
  reconnects: 0,
  fmt(t){ return t == null ? '—' : ((t - this.t0) / 1000).toFixed(1) + 's'; },
  // Customer-facing version stamp. Bumped on each release. Bench
  // diagnostics live behind ?debug=1, so the stamp shows up only for
  // the developer who asked for it.
  buildStamp: 'v0.1.2',
  render(){
    if (!BenchDebug) return;
    const el = document.getElementById('ft-bench');
    if (!el) return;
    el.hidden = false;
    el.textContent =
      `${this.buildStamp} · ws ${this.fmt(this.tWsOpen)} · status ${this.fmt(this.tFirstStatus)} ` +
      `· nmea ${this.fmt(this.tFirstNmea)} · pflaa ${this.fmt(this.tFirstPflaa)} · rc ${this.reconnects}`;
  },
  markWsOpen(){       if (this.tWsOpen       == null) { this.tWsOpen       = performance.now(); this.render(); } },
  markFirstStatus(){  if (this.tFirstStatus  == null) { this.tFirstStatus  = performance.now(); this.render(); } },
  markFirstNmea(){    if (this.tFirstNmea    == null) { this.tFirstNmea    = performance.now(); this.render(); } },
  markFirstPflaa(){   if (this.tFirstPflaa   == null) { this.tFirstPflaa   = performance.now(); this.render(); } },
};

/* ——— view routing ———
   Five tabs (PRIMARY) and the pages opened from them (PUSH). Every page
   change is a browser history entry, so the phone's back gesture steps back
   inside the portal instead of leaving it. */
const PRIMARY = ['traffic','status','task','flights','settings'];
const PUSH = ['ports','wifi','ble','flarmcfg','library','sd','charge','display','firmware','live','rf'];
const ALL_VIEWS = [...PRIMARY, ...PUSH];
// Every page below Settings belongs to the Settings tab.
const parentTab = name => PRIMARY.includes(name) ? name : 'settings';

/* The FLARM session belongs to the page that opened it (bench 2026-11-11,
   finding 14). Every request that opens, uses or closes it carries this page's
   id; the bridge ignores a close from any other page. sessionStorage keeps the
   id across a reload of the same tab. */
const PAGE_ID = (() => {
  try {
    let id = sessionStorage.getItem('osb_page');
    if (!id) { id = Math.random().toString(36).slice(2, 12); sessionStorage.setItem('osb_page', id); }
    return id;
  } catch(_) { return Math.random().toString(36).slice(2, 12); }
})();
const withPage = url => url + (url.includes('?') ? '&' : '?') + 'page=' + PAGE_ID;

/* The last scanned flight list. The IGC file name ends in the flight of the
   day (YYYY-MM-DD-XFL-SER-NN): flights on the same date, ordered by start
   time, from the FLARM's own list. Without it the bridge numbered every file
   01 when no SD card was present, and same-day downloads overwrote each other
   (bench 2026-11-11). */
let FlightList = [];
function flightOfDay(f){
  if (!f || !f.date) return 0;
  return FlightList.filter(x => x.date === f.date && String(x.start) <= String(f.start)).length || 0;
}
function flightQuery(f){
  if (!f || !f.date) return '';
  const nn = flightOfDay(f);
  return '?date=' + encodeURIComponent(f.date) + (nn ? '&nn=' + nn : '');
}

// Pending session-close timer. Fires 30 s after leaving Flights so the pilot
// can look at other pages without a FLARM restart each time. Cancelled when
// the pilot comes back to Flights.
let pendingSessionClose = null;
function cancelPendingClose() {
  if (pendingSessionClose) {
    clearTimeout(pendingSessionClose);
    pendingSessionClose = null;
  }
}
function resetFlightsView() {
  const list = $('#flights-list');
  if (list) list.innerHTML = '<li class="empty"><div class="empty-hint">Tap <b>Scan</b> to read the flights stored on the FLARM.</div></li>';
  const cnt = $('#flights-count'); if (cnt) cnt.textContent = '0';
  const bulk = $('#flights-bulk'); if (bulk) bulk.hidden = true;
  const arch = $('#flights-archive-row'); if (arch) arch.hidden = true;
}

function currentView(){
  const on = $$('.view').find(v => v.classList.contains('on'));
  return on ? on.dataset.view : null;
}
// The save-bar key of what is on screen: the view, or the Task pane.
function currentPageKey(){
  const v = currentView();
  return v === 'task' ? 'task:' + taskPane() : v;
}

function showView(name, opts={}){
  if (!ALL_VIEWS.includes(name)) name = 'traffic';
  const prev = currentView();
  // Leaving Flights starts the 30 s grace window; coming back cancels it.
  if (prev === 'flights' && name !== 'flights') {
    cancelPendingClose();
    pendingSessionClose = setTimeout(() => {
      pendingSessionClose = null;
      try { fetch(withPage('/api/session/close'), { method: 'POST', keepalive: true }); } catch(_){}
      sessionActive(false);
      resetFlightsView();
    }, 30000);
  }
  if (prev !== 'flights' && name === 'flights') cancelPendingClose();
  $$('.view').forEach(v => v.classList.toggle('on', v.dataset.view === name));
  const tab = parentTab(name);
  $$('.tabbar button').forEach(b => {
    if (b.dataset.tab === tab) b.setAttribute('aria-current','page');
    else b.removeAttribute('aria-current');
  });
  const view = $('#view-' + name);
  const title = (view && view.dataset.title) || 'OpenSoaringBridge';
  $('#app-title').textContent = title;
  document.title = title + ' · OpenSoaringBridge';
  $('#app-back').hidden = !PUSH.includes(name);
  document.body.dataset.view = name;
  // Pages that show live data refresh when they open.
  if (name === 'ports') loadPorts();
  // The card may have gone in after the page loaded: list its images afresh.
  if (name === 'firmware' && refreshFwSdList) refreshFwSdList();
  if (name === 'rf') rfStartWatch(); else rfStopWatch();
  if (name === 'settings') renderSettingsSummaries();
  if (name === 'status') { renderStatusPage(); renderStatus(); }
  if (name === 'flights') FlightsDot.seen();
  if (name === 'traffic') { sizeRadar(); FlarmTraffic.dirty = true; }
  SaveBar.update();
  if (!opts.keepScroll) window.scrollTo({ top: 0, behavior: 'instant' in window ? 'instant' : 'auto' });
}

// Leaving a page with unapplied changes asks first. Resolves true when it is
// fine to leave (no changes, or the pilot chose to discard them).
async function leaveOk(){
  const key = currentPageKey();
  const n = SaveBar.dirty(key).length;
  if (!n) return true;
  const ok = await openConfirm({
    title: 'Discard changes?',
    body: `${n} change${n === 1 ? '' : 's'} on this page ${n === 1 ? 'is' : 'are'} not applied yet.`,
    okLabel: 'Discard', cancelLabel: 'Keep editing', danger: true});
  if (ok) SaveBar.undo(key);
  return !!ok;
}

// A tab replaces the current history entry, so tabs do not pile up history.
async function switchTab(name){
  if (name === currentView()) { window.scrollTo({top: 0}); return; }
  if (!await leaveOk()) return;
  history.replaceState({v: name}, '', '#' + name);
  showView(name);
}
// A page below a tab is a new history entry, so Back returns to the tab.
async function goTo(name){
  if (!await leaveOk()) return;
  history.pushState({v: name, pushed: true}, '', '#' + name);
  showView(name);
}
async function goBack(){
  if (history.state && history.state.pushed) { history.back(); return; }
  if (!await leaveOk()) return;
  const to = parentTab(currentView());
  history.replaceState({v: to}, '', '#' + to);
  showView(to);
}
window.addEventListener('popstate', async (ev) => {
  const want = (ev.state && ev.state.v) || 'traffic';
  if (want === currentView()) return;
  if (SaveBar.dirty(currentPageKey()).length) {
    // The browser has already moved; restore the entry until the pilot decides.
    const here = currentView();
    history.pushState({v: here, pushed: true}, '', '#' + here);
    if (await leaveOk()) history.back();
    return;
  }
  showView(want);
});

/* Task: Declaration | Goto. The pane is remembered per phone. */
const LS_TASKPANE = 'osb.taskpane';
function taskPane(){
  const on = $('#view-task .pane.on');
  return on ? on.dataset.pane : 'decl';
}
async function setTaskPane(name, opts={}){
  if (!['decl','goto'].includes(name)) name = 'decl';
  if (!opts.force && name !== taskPane() && currentView() === 'task' && !await leaveOk()) return;
  $$('#view-task .seg button').forEach(b => b.setAttribute('aria-pressed', b.dataset.pane === name ? 'true' : 'false'));
  $$('#view-task .pane').forEach(p => p.classList.toggle('on', p.dataset.pane === name));
  try { localStorage.setItem(LS_TASKPANE, name); } catch(_){}
  SaveBar.update();
}

/* Libraries: Pilots / Waypoints / Tasks / Aircraft. */
const LIB_LS = 'cfb.libpane';
function setLibPane(name){
  if (!['pilots','waypoints','tasks','ddb'].includes(name)) name = 'pilots';
  $$('#view-library .seg button').forEach(b => b.setAttribute('aria-pressed', b.dataset.pane === name ? 'true' : 'false'));
  $$('#view-library .pane').forEach(p => p.classList.toggle('on', p.dataset.pane === name));
  try { localStorage.setItem(LIB_LS, name); } catch(_){}
}

document.addEventListener('DOMContentLoaded', () => {
  $$('.tabbar button').forEach(b => b.addEventListener('click', () => switchTab(b.dataset.tab)));
  $$('[data-goto]').forEach(b => b.addEventListener('click', () => goTo(b.dataset.goto)));
  $$('[data-tab-goto]').forEach(b => b.addEventListener('click', () => switchTab(b.dataset.tabGoto)));
  $$('[data-task-pane]').forEach(b => b.addEventListener('click', async () => {
    await switchTab('task');
    if (currentView() === 'task') setTaskPane(b.dataset.taskPane);
  }));
  $('#app-back').addEventListener('click', goBack);
  $('#status-pill').addEventListener('click', () => switchTab('status'));
  $$('#view-task .seg button').forEach(b => b.addEventListener('click', () => setTaskPane(b.dataset.pane)));
  $$('#view-library .seg button').forEach(b => b.addEventListener('click', () => setLibPane(b.dataset.pane)));
  try { setLibPane(localStorage.getItem(LIB_LS) || 'pilots'); } catch(_){ setLibPane('pilots'); }
  try { setTaskPane(localStorage.getItem(LS_TASKPANE) || 'decl', {force: true}); } catch(_){ setTaskPane('decl', {force: true}); }
  // SD folder links: "library:<pane>" or "firmware".
  $$('[data-sd-deeplink]').forEach(b => b.addEventListener('click', () => {
    const [view, pane] = (b.dataset.sdDeeplink || '').split(':');
    if (view === 'library' && pane) setLibPane(pane);
    goTo(view);
  }));
  // Traffic is the start screen; a #hash opens another page (handy on a PC).
  const hash = location.hash.slice(1);
  const start = ALL_VIEWS.includes(hash) ? hash : 'traffic';
  history.replaceState({v: start}, '', '#' + start);
  showView(start, { keepScroll: true });
});

/* Mock detection — on unless we're talking to the device */
const MOCK = (function(){
  if (location.protocol === 'file:') return true;
  const h = location.hostname;
  if (h === '192.168.4.1') return false;
  if (h === 'flarmbridge.local' || h === 'classicflarmbridge.local') return false;
  if (/[?&]live=1\b/.test(location.search)) return false;
  return true;
})();

const MOCK_STATE = {
  status: { uptime_s: 15672, tcp_clients: 1, wifi_clients: 2, bincom_active: false, version: "v1.3.2", link: "NMEA",
            nmea_lines: 48210, last_line_age_ms: 120,
            gps: {fix:1, sats:9, hdop:0.9, lat:44.7051, lon:6.6163, alt_m:900, track:274, gs_kt:0},
            flarm: {alarm:0, rx:3, tx:1, power_ok:1, baud:19200, auto:false, auto_changed:false},
            rmb: {source:"bridge", force_bridge:false},
            flight: {airborne:false, landed:true, landed_ago_s:420},
            apps: {tcp:[1,1,0], ble:true},
            instr_tx: [{dropped:0, age_s:-1}, {dropped:0, age_s:-1}],
            charge: { control:true, sense:true, user_on:true, thermal_off:false, backoff:false,
                      host_off:false, brownout_off:false, on:true, fault:false, usb_host:false, die_c:52.4,
                      vsense:true, at_limit:false, no_output:false, vbus_v:5.06 } },
  rf: { uptime_s: 15672, since_reset_s: 340,
        wifi: [
          {mac:"f2:3a:91:0c:44:17", connected:true,  rssi:-58, worst:-74, avg:-63, samples:340, disconnects:0, last_reason:0},
          {mac:"5e:10:cd:72:9b:02", connected:true,  rssi:-83, worst:-88, avg:-79, samples:212, disconnects:2, last_reason:4},
          {mac:"a6:77:02:ee:18:5c", connected:false, rssi:null, worst:-81, avg:-76, samples:96, disconnects:1, last_reason:8},
        ],
        ble: {enabled:true, subscribed:true, notifies:1840, connected:true, rssi:-71, worst:-84, avg:-73, samples:340, disconnects:1, last_reason:520},
        stream: {enabled:false, stopped_by_nmea:false, lines:0} },
  // V3 three-port config — positional [0]=FLARM, [1]=INSTR1, [2]=INSTR2.
  ports: [
    {name:"FLARM",  role:1, filter:1, baud:19200, tcp_port:2000, forward_waypoint:false, auto_detect:false, detected_family:0, detected_id:"", link_live:true},
    {name:"INSTR1", role:1, filter:2, pass:0, baud:4800,  tcp_port:8880, forward_waypoint:true,  auto_detect:false, detected_family:0, detected_id:"", link_live:false},
    {name:"INSTR2", role:0, filter:0, pass:0, baud:4800,  tcp_port:8881, forward_waypoint:false, auto_detect:false, detected_family:0, detected_id:"", link_live:false},
  ],
  flights: [
    {index:1, date:"2026-04-19", start:"09:14:22", duration:"04:32:10"},
    {index:2, date:"2026-04-14", start:"10:02:44", duration:"02:15:44"},
    {index:3, date:"2026-04-11", start:"08:47:01", duration:"05:48:32"},
    {index:4, date:"2026-04-02", start:"11:20:15", duration:"01:55:18"},
  ],
  pilots: [
    { name:"Anna Keller" },
    { name:"Élodie Rochet" },
    { name:"Matthias Oberlin" },
  ],
  aircraft: { reg:"F-CMSG", type:"Schleicher ASW 27", compid:"MSG", cls:"15-Metre" },
  waypoints: [
    { id:"w1",  name:"Saint-Crépin",        lat:44.7051, lon:6.6163, elev:900 },
    { id:"w2",  name:"Mont Blanc (summit)", lat:45.8326, lon:6.8652, elev:4809 },
    { id:"w3",  name:"Grenoble (LFLS)",     lat:45.3629, lon:5.3294, elev:384 },
    { id:"w4",  name:"Col du Lautaret",     lat:45.0337, lon:6.4075, elev:2058 },
    { id:"w5",  name:"Sisteron (LFNS)",     lat:44.2885, lon:5.9297, elev:1624 },
    { id:"w6",  name:"Gap-Tallard (LFNA)",  lat:44.4550, lon:6.0378, elev:1965 },
    { id:"w7",  name:"Aspres-sur-Buëch",    lat:44.5228, lon:5.7419, elev:2700 },
    { id:"w8",  name:"Briançon",            lat:44.9009, lon:6.6357, elev:1326 },
    { id:"w9",  name:"Serre-Chevalier",     lat:44.9395, lon:6.5499, elev:2491 },
    { id:"w10", name:"Chamonix – Bossons",  lat:45.9070, lon:6.8260, elev:1042 },
  ],
  tasks: [
    { name:"Saint-Crépin Local",   waypoints:["Saint-Crépin","Sisteron (LFNS)","Gap-Tallard (LFNA)","Saint-Crépin"] },
    { name:"Mont Blanc Triangle",  waypoints:["Saint-Crépin","Mont Blanc (summit)","Briançon","Saint-Crépin"] },
  ],
  config: { wifi:{ssid:"OpenSoaringBridge-1A2B", unit_ssid:"OpenSoaringBridge-1A2B", unit_pass:"K7RX-9QMH-4TPA"}, firmware:{version:"v1.3.2"},
            ble:{enabled:true, include_lx:false, name:"FLARM-OSB-1A2B", addr:"48:27:e2:00:1a:2b"},
            leds:{mode:"on"}, charge:{enabled:true},
            nav_target:{name:"SISTERON", lat:44.2885, lon:5.9297, active:true} },
  recent_task: { name:"Saint-Crépin Local",
                 waypoints:["Saint-Crépin","Sisteron (LFNS)","Gap-Tallard (LFNA)","Saint-Crépin"] },
  capabilities: {
    PILOT:{supported:true,rw:true}, COPIL:{supported:true,rw:true},
    GLIDERTYPE:{supported:true,rw:true}, GLIDERID:{supported:true,rw:true},
    COMPID:{supported:true,rw:true}, COMPCLASS:{supported:true,rw:true},
    PRIV:{supported:true,rw:true}, NOTRACK:{supported:true,rw:true}, ID:{supported:true,rw:true},
    // Single-port keys are supported on every FLARM, so the DP1 card is
    // always visible in the mock.
    NMEAOUT:{supported:true,rw:true,value:'61'},
    BAUD:{supported:true,rw:true,value:'2'},
    // PowerFLARM-only — Classic has no DP2. Mock defaults to Classic
    // (matches the product name) so the offline preview reflects what
    // a Classic-attached pilot sees. Append `?live=1` against a real
    // PowerFLARM to render the DP2 card.
    NMEAOUT2:{supported:false,rw:false}, BAUD2:{supported:false,rw:false},
    NMEAOUT1:{supported:false,rw:false}, BAUD1:{supported:false,rw:false},
    PCASPFLAU:{supported:false,rw:false}, PCASPFLAU1:{supported:false,rw:false}, PCASPFLAU2:{supported:false,rw:false},
    PCASRANGE:{supported:false,rw:false}, PCASVRANGE:{supported:false,rw:false},
    ADSBRANGE:{supported:false,rw:false}, ADSBVRANGE:{supported:false,rw:false},
    ADSBWARNINGS:{supported:false,rw:false}, PCASBEEP:{supported:false,rw:false},
    OWNMODEC:{supported:false,rw:false}, MODESALT:{supported:false,rw:false},
    CLEARMEM:{supported:true,rw:true},  // Classic combined wipe (mock default = Classic)
    CLEARLOGS:{supported:false,rw:false}, CLEAROBST:{supported:false,rw:false},
    CFLAGS:{supported:true,rw:true,value:'0'},
  },
};

async function api(method, path, body){
  if (MOCK) return mockAPI(method, path, body);
  const opts = { method, headers: {} };
  if (body !== undefined){
    opts.headers['Content-Type']='application/json';
    opts.body = JSON.stringify(body);
  }
  // A browser keeps connections to the bridge open and reuses them. After the
  // bridge restarts, or closes an idle one, the next request on such a
  // connection fails before it is sent. Browsers repeat a GET by themselves but
  // never a POST, so a switch flipped back and a button did nothing while the
  // page itself kept updating (owner's iPhone, 2026-11-07 and 2026-11-22).
  // Repeat only where sending twice is harmless: settings and the RF test set
  // a state, they do not start an action. One repeat was not enough: Safari
  // keeps up to six connections per host, and after an hour with the page open
  // every one of them was dead, so each tap used up two and the phone-charging
  // switch went back three times before the fourth tap worked (2026-12-01).
  // Each failed attempt removes a dead connection, so repeat up to six times.
  const repeatable = method === 'GET' || path.startsWith('/api/config') || path.startsWith('/api/rf');
  let r;
  for (let attempt = 0; ; attempt++) {
    try {
      r = await fetch(path, opts);
      break;
    } catch (e) {
      if (!repeatable || attempt >= 6) throw e;
      await new Promise(res => setTimeout(res, attempt === 0 ? 100 : 300));
    }
  }
  if (!r.ok){
    let detail = '';
    try {
      const t = await r.text();
      if (t){
        try { const j = JSON.parse(t); detail = j.error || t.slice(0, 200); }
        catch { detail = t.slice(0, 200); }
      }
    } catch {}
    const e = new Error('HTTP '+r.status+(detail ? ': '+detail : ''));
    e.status = r.status;
    e.detail = detail;
    throw e;
  }
  const ct = r.headers.get('content-type')||'';
  return ct.includes('json') ? r.json() : r.blob();
}
const delay = ms => new Promise(r=>setTimeout(r, ms));

// Shared helper for the three "→ SD as…" library-export buttons (Pilots,
// Tasks, Waypoints). Prompts for a basename pre-filled with today's date,
// POSTs ?sd=1&name=<encoded>, and refreshes the SD-import dropdown on
// success. The server does authoritative path-traversal-safe sanitization;
// this side just trims whitespace and gates empty input.
async function exportSdAs(url, label, refreshFn){
  const today = new Date().toISOString().slice(0, 10);
  const raw = await openPrompt({
    title:        `Export ${label.toLowerCase()} to SD`,
    body:         'Pick a filename for the SD card. The bridge sanitises the name.',
    label:        'Filename',
    placeholder:  `${today}-italy`,
    defaultValue: `${today}-`,
    okLabel:      'Export',
  });
  if (raw === null) return;
  const trimmed = raw.trim();
  if (!trimmed){ say('Name required','err'); return; }
  try {
    const r = await fetch(`${url}?sd=1&name=${encodeURIComponent(trimmed)}`, {method:'POST'});
    const j = await r.json();
    if (j.ok){
      say(`${label} saved to ${j.path || ('/sdcard/.../' + trimmed)}`, 'ok');
      if (refreshFn) refreshFn();
    } else {
      say(j.error || 'Export failed','err');
    }
  } catch(e){ say('Export failed','err'); }
}

async function mockAPI(method, path, body){
  await delay(140+Math.random()*200);
  path = path.replace(/([?&])page=[^&]*&?/, '$1').replace(/[?&]$/, '');
  if (path==='/api/status' && method==='GET'){ MOCK_STATE.status.uptime_s+=3; return JSON.parse(JSON.stringify(MOCK_STATE.status));}
  if (path==='/api/config' && method==='GET') return JSON.parse(JSON.stringify(MOCK_STATE.config));
  if (path==='/api/restart' && method==='POST') return {ok:true, reboot_in_s:2};
  if ((path==='/api/nav/target' || path==='/api/nav/source') && method==='POST'){
    if (path==='/api/nav/target') MOCK_STATE.config.nav_target = {...MOCK_STATE.config.nav_target, ...body, active: body.active !== false};
    else MOCK_STATE.status.rmb.force_bridge = !!body.force_bridge;
    return {ok:true};
  }
  if (path==='/api/flights' && method==='GET') return MOCK_STATE.flights.map(f=>({...f}));
  const mf = path.match(/^\/api\/flights\/(\d+)$/);
  if (mf && method==='GET'){
    const f = MOCK_STATE.flights.find(x=>x.index===+mf[1]);
    if (!f) throw new Error('not found');
    const lines = [
      'AXXXCFB Classic FLARM Bridge (mock)',
      'HFDTE'+f.date.slice(8,10)+f.date.slice(5,7)+f.date.slice(2,4),
      'HFPLTPILOTINCHARGE: '+(MOCK_STATE.pilots[0]?.name||''),
      'HFGTYGLIDERTYPE: '+MOCK_STATE.aircraft.type,
      'HFGIDGLIDERID: '+MOCK_STATE.aircraft.reg,
    ];
    return new Blob([lines.join('\r\n')+'\r\n'], {type:'application/octet-stream'});
  }
  if (path==='/api/flarm/capabilities' && method==='GET') return JSON.parse(JSON.stringify(MOCK_STATE.capabilities));
  if (path==='/api/pilots' || path.startsWith('/api/pilots?')){
    if (method==='GET') return MOCK_STATE.pilots.map(p=>({...p}));
    if (method==='PUT'){
      const replaced = MOCK_STATE.pilots.length;
      // ?sd=<file> import has no body in real API; mock just keeps current.
      const list = Array.isArray(body) ? body
        : (path.includes('sd=') ? MOCK_STATE.pilots : []);
      MOCK_STATE.pilots = list.map(p => ({name: (p.name||'').trim()})).filter(p=>p.name);
      return {ok:true, count: MOCK_STATE.pilots.length, replaced};
    }
  }
  if (path==='/api/sd/pilots' && method==='GET') return [];
  if (path.startsWith('/api/pilots/export') && method==='POST'){
    return { ok:false, error:'sd_not_present' };
  }
  if (path==='/api/tasks' || path.startsWith('/api/tasks?')){
    if (method==='GET') return MOCK_STATE.tasks.map(t=>({name:t.name, waypoints:[...t.waypoints]}));
    if (method==='PUT'){
      const replaced = MOCK_STATE.tasks.length;
      const list = Array.isArray(body) ? body : [];
      MOCK_STATE.tasks = list
        .map(t => ({ name:(t.name||'').trim(), waypoints: Array.isArray(t.waypoints) ? t.waypoints.map(s=>String(s||'').trim()).filter(Boolean) : [] }))
        .filter(t => t.name && t.waypoints.length >= 2);
      return { ok:true, count: MOCK_STATE.tasks.length, replaced };
    }
  }
  if (path==='/api/sd/tasks' && method==='GET') return [];
  if (path.startsWith('/api/tasks/export') && method==='POST'){
    return { ok:false, error:'sd_not_present' };
  }
  if (path==='/api/recent-task'){
    if (method==='GET')    return MOCK_STATE.recent_task ? {...MOCK_STATE.recent_task} : null;
    if (method==='DELETE'){ MOCK_STATE.recent_task = null; return { ok:true }; }
  }
  if (path==='/api/aircraft'){
    if (method==='GET') return {...MOCK_STATE.aircraft};
    if (method==='PUT'){ MOCK_STATE.aircraft = {...MOCK_STATE.aircraft, ...body}; return {ok:true};}
  }
  if (path==='/api/waypoints'){
    if (method==='GET') return MOCK_STATE.waypoints.map(w=>({...w}));
    if (method==='PUT'){ MOCK_STATE.waypoints = body.slice(); return {ok:true};}
  }
  // Phase 6b mock: /api/sd/waypoints stays empty by default. Preview/import
  // run the existing JS parseImport so dev-without-device exercises the UI.
  if (path==='/api/sd/waypoints' && method==='GET') return [];
  if (path.startsWith('/api/waypoints/preview') && method==='POST'){
    const text = typeof body === 'string' ? body : (body?.text || '');
    const r = parseImport('cup', text);
    return { format:'cup', count:r.items.length,
             sample:r.items.slice(0,10).map(it=>({name:it.name, lat:it.lat, lon:it.lon})),
             warnings: r.errors.slice(0,5) };
  }
  if (path.startsWith('/api/waypoints/import') && method==='POST'){
    const text = typeof body === 'string' ? body : (body?.text || '');
    const r = parseImport('cup', text);
    MOCK_STATE.waypoints = r.items.map(it=>({id:'w'+Math.random().toString(36).slice(2),
                                              ...it}));
    return { ok:true, count:r.items.length };
  }
  if (path.startsWith('/api/waypoints/export') && method==='POST'){
    return { ok:false, error:'sd_not_present' };
  }
  if (path==='/api/flarm/settings'){
    if (method==='GET')  return { PRIV:'0', NOTRACK:'0', ID:'3D4F7A',
                                  NMEAOUT:'61', BAUD:'2', CFLAGS:'0' };
    if (method==='POST') return {ok:true};
  }
  if (path==='/api/flarm/wipe' && method==='POST'){
    // Mock: always succeed; reboots flag mirrors what the real bridge would
    // emit so the toast wording flips correctly during dev preview.
    const target = (body && body.target) || '';
    return { ok:true, key: target==='all' ? 'CLEARMEM' : (target==='logs' ? 'CLEARLOGS' : 'CLEAROBST'),
             reboots: target==='all' };
  }
  if (path==='/api/declaration' && method==='POST') return {ok:true, wrote:(body.waypoints||[]).length+2};
  if (path==='/api/firmware/sd' && method==='GET') return ['firmware/osb-1.0.bin','osb-older.bin'];
  if (path.startsWith('/api/firmware/sd-flash') && method==='POST') return {ok:true, size_bytes:1450000, sha8:'deadbeef', reboot_in_s:3};
  if (path==='/api/ports' && method==='GET') return MOCK_STATE.ports.map(p=>({...p}));
  if (path==='/api/rf' && method==='GET'){
    const r = MOCK_STATE.rf;
    r.uptime_s += 2; r.since_reset_s += 2;
    if (r.stream.enabled) r.stream.lines += 6;
    return JSON.parse(JSON.stringify(r));
  }
  if (path==='/api/rf/reset' && method==='POST'){
    const r = MOCK_STATE.rf;
    r.since_reset_s = 0;
    r.wifi = r.wifi.filter(c=>c.connected);
    for (const l of [...r.wifi, r.ble]) Object.assign(l, {rssi:null, worst:null, avg:null, samples:0, disconnects:0, last_reason:0});
    return JSON.parse(JSON.stringify(r));
  }
  if (path==='/api/rf/stream' && method==='POST'){
    MOCK_STATE.rf.stream.enabled = !!body.enabled;
    return JSON.parse(JSON.stringify(MOCK_STATE.rf));
  }
  if (path==='/api/config' && method==='POST'){
    if (body && body.leds && Object.keys(body).length === 1){
      MOCK_STATE.config.leds.mode = body.leds.mode;
      return {ok:true, persisted:true, fields_written:1, reboot_in_s:0};
    }
    if (body && body.charge && typeof body.charge.enabled === 'boolean'
        && Object.keys(body).length === 1){
      const c = MOCK_STATE.status.charge;
      // Off → on is a manual retry, as in charge_port::Controller.
      if (body.charge.enabled && !c.user_on) { c.backoff = false; c.brownout_off = false; }
      c.user_on = body.charge.enabled;
      c.on = c.user_on && !c.thermal_off && !c.backoff && !c.brownout_off;
      return {ok:true, persisted:true, fields_written:1, reboot_in_s:0};
    }
    if (body && Array.isArray(body.ports)){
      body.ports.forEach((p,i)=>{
        if (!MOCK_STATE.ports[i]) return;
        const {index, ...rest} = p || {};
        Object.assign(MOCK_STATE.ports[i], rest);
      });
    }
    return {ok:true, fields_written:1, reboot_in_s:4};
  }
  if (path==='/api/recover' && method==='POST'){
    MOCK_STATE.status.link='DOWN'; MOCK_STATE.status.bincom_active=false;
    setTimeout(()=>{ MOCK_STATE.status.link='NMEA'; MOCK_STATE.status.bincom_active=true; renderStatus();}, 8000);
    return {ok:true, outage_s:30};
  }
  throw new Error('mock: unknown '+method+' '+path);
}

const toast = $('#toast');
let toastTO;
function say(msg, kind=''){
  toast.textContent = msg;
  toast.className = 'toast show '+kind;
  clearTimeout(toastTO);
  toastTO = setTimeout(()=>{ toast.className='toast '+kind;}, 2400);
}

/* ——— QR code (WiFi label) ———
   A small QR encoder for the Wi-Fi page: byte mode, error correction level M,
   versions 1 to 10 (up to 213 bytes), best of the eight masks. Written here
   because the portal runs without internet and cannot load a library. Follows
   ISO/IEC 18004; checked by decoding its output with OpenCV for every version.
   qrMatrix(text) returns rows of booleans (true = dark), without quiet zone. */
const QR = (() => {
  const ECC_PER_BLOCK = [0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26];   // level M
  const NUM_BLOCKS    = [0, 1, 1, 1, 2, 2, 4, 4, 4, 5, 5];             // level M
  const FORMAT_M = 0;                                                 // ECL bits of M

  const rawModules = v => {
    let r = (16 * v + 128) * v + 64;
    if (v >= 2) {
      const n = Math.floor(v / 7) + 2;
      r -= (25 * n - 10) * n - 55;
      if (v >= 7) r -= 36;
    }
    return r;
  };
  const dataCodewords = v => Math.floor(rawModules(v) / 8) - ECC_PER_BLOCK[v] * NUM_BLOCKS[v];

  const gfMul = (x, y) => {
    let z = 0;
    for (let i = 7; i >= 0; i--) {
      z = (z << 1) ^ ((z >>> 7) * 0x11D);
      z ^= ((y >>> i) & 1) * x;
    }
    return z;
  };
  const rsDivisor = degree => {
    const r = new Array(degree).fill(0);
    r[degree - 1] = 1;
    let root = 1;
    for (let i = 0; i < degree; i++) {
      for (let j = 0; j < r.length; j++) {
        r[j] = gfMul(r[j], root);
        if (j + 1 < r.length) r[j] ^= r[j + 1];
      }
      root = gfMul(root, 0x02);
    }
    return r;
  };
  const rsRemainder = (data, div) => {
    const r = new Array(div.length).fill(0);
    for (const b of data) {
      const f = b ^ r.shift();
      r.push(0);
      div.forEach((c, i) => { r[i] ^= gfMul(c, f); });
    }
    return r;
  };

  const alignPositions = (v, size) => {
    if (v === 1) return [];
    const n = Math.floor(v / 7) + 2;
    const step = Math.ceil((v * 4 + 4) / (n * 2 - 2)) * 2;
    const r = [6];
    for (let pos = size - 7; r.length < n; pos -= step) r.splice(1, 0, pos);
    return r;
  };

  const MASKS = [
    (x, y) => (x + y) % 2 === 0,
    (x, y) => y % 2 === 0,
    (x, y) => x % 3 === 0,
    (x, y) => (x + y) % 3 === 0,
    (x, y) => (Math.floor(x / 3) + Math.floor(y / 2)) % 2 === 0,
    (x, y) => x * y % 2 + x * y % 3 === 0,
    (x, y) => (x * y % 2 + x * y % 3) % 2 === 0,
    (x, y) => ((x + y) % 2 + x * y % 3) % 2 === 0,
  ];

  // Penalty score (ISO 18004 §7.8.3): runs, 2x2 blocks, finder-like
  // patterns, dark/light balance. Lower is easier to scan.
  function penalty(m) {
    const n = m.length;
    let p = 0;
    const lines = [];
    for (let y = 0; y < n; y++) lines.push(m[y]);
    for (let x = 0; x < n; x++) lines.push(m.map(row => row[x]));
    for (const line of lines) {
      let run = 1;
      for (let i = 1; i <= n; i++) {
        if (i < n && line[i] === line[i - 1]) { run++; continue; }
        if (run >= 5) p += run - 2;
        run = 1;
      }
      const s = line.map(b => (b ? '1' : '0')).join('');
      for (const pat of ['10111010000', '00001011101']) {
        for (let i = s.indexOf(pat); i >= 0; i = s.indexOf(pat, i + 1)) p += 40;
      }
    }
    for (let y = 0; y < n - 1; y++) {
      for (let x = 0; x < n - 1; x++) {
        const c = m[y][x];
        if (c === m[y][x + 1] && c === m[y + 1][x] && c === m[y + 1][x + 1]) p += 3;
      }
    }
    const dark = m.reduce((a, row) => a + row.filter(Boolean).length, 0);
    p += Math.floor(Math.abs(dark * 20 - n * n * 10) / (n * n)) * 10;
    return p;
  }

  function encode(text) {
    const bytes = Array.from(new TextEncoder().encode(text));
    let v = 1;
    for (; v <= 10; v++) {
      const countBits = v <= 9 ? 8 : 16;
      if (4 + countBits + bytes.length * 8 <= dataCodewords(v) * 8) break;
    }
    if (v > 10) throw new Error('text too long for a QR code');
    const countBits = v <= 9 ? 8 : 16;
    const capacity = dataCodewords(v) * 8;

    // Data bits: byte mode, count, bytes, terminator, pad to bytes, pad codewords.
    const bits = [];
    const put = (val, len) => { for (let i = len - 1; i >= 0; i--) bits.push((val >>> i) & 1); };
    put(0b0100, 4);
    put(bytes.length, countBits);
    bytes.forEach(b => put(b, 8));
    put(0, Math.min(4, capacity - bits.length));
    put(0, (8 - bits.length % 8) % 8);
    for (let pad = 0xEC; bits.length < capacity; pad ^= 0xEC ^ 0x11) put(pad, 8);
    const data = [];
    for (let i = 0; i < bits.length; i += 8) {
      data.push(bits.slice(i, i + 8).reduce((a, b) => (a << 1) | b, 0));
    }

    // Split into blocks, add error correction, interleave.
    const nb = NUM_BLOCKS[v], ecLen = ECC_PER_BLOCK[v];
    const raw = Math.floor(rawModules(v) / 8);
    const numShort = nb - raw % nb, shortLen = Math.floor(raw / nb);
    const div = rsDivisor(ecLen);
    const blocks = [];
    for (let i = 0, k = 0; i < nb; i++) {
      const dat = data.slice(k, k + shortLen - ecLen + (i < numShort ? 0 : 1));
      k += dat.length;
      const ecc = rsRemainder(dat, div);
      if (i < numShort) dat.push(0);
      blocks.push(dat.concat(ecc));
    }
    const codewords = [];
    for (let i = 0; i < blocks[0].length; i++) {
      blocks.forEach((b, j) => { if (i !== shortLen - ecLen || j >= numShort) codewords.push(b[i]); });
    }

    // Function patterns.
    const size = v * 4 + 17;
    const mod = Array.from({ length: size }, () => new Array(size).fill(false));
    const fn = Array.from({ length: size }, () => new Array(size).fill(false));
    const set = (x, y, dark) => { mod[y][x] = dark; fn[y][x] = true; };
    for (let i = 0; i < size; i++) { set(6, i, i % 2 === 0); set(i, 6, i % 2 === 0); }
    for (const [cx, cy] of [[3, 3], [size - 4, 3], [3, size - 4]]) {
      for (let dy = -4; dy <= 4; dy++) {
        for (let dx = -4; dx <= 4; dx++) {
          const d = Math.max(Math.abs(dx), Math.abs(dy)), x = cx + dx, y = cy + dy;
          if (x >= 0 && x < size && y >= 0 && y < size) set(x, y, d !== 2 && d !== 4);
        }
      }
    }
    const al = alignPositions(v, size);
    al.forEach((ax, i) => al.forEach((ay, j) => {
      const last = al.length - 1;
      if ((i === 0 && j === 0) || (i === 0 && j === last) || (i === last && j === 0)) return;
      for (let dy = -2; dy <= 2; dy++) {
        for (let dx = -2; dx <= 2; dx++) set(ax + dx, ay + dy, Math.max(Math.abs(dx), Math.abs(dy)) !== 1);
      }
    }));
    const drawFormat = mask => {
      const d = (FORMAT_M << 3) | mask;
      let r = d;
      for (let i = 0; i < 10; i++) r = (r << 1) ^ ((r >>> 9) * 0x537);
      const b = ((d << 10) | r) ^ 0x5412;
      const bit = i => ((b >>> i) & 1) === 1;
      for (let i = 0; i <= 5; i++) set(8, i, bit(i));
      set(8, 7, bit(6)); set(8, 8, bit(7)); set(7, 8, bit(8));
      for (let i = 9; i < 15; i++) set(14 - i, 8, bit(i));
      for (let i = 0; i < 8; i++) set(size - 1 - i, 8, bit(i));
      for (let i = 8; i < 15; i++) set(8, size - 15 + i, bit(i));
      set(8, size - 8, true);
    };
    drawFormat(0);  // reserve the area
    if (v >= 7) {
      let r = v;
      for (let i = 0; i < 12; i++) r = (r << 1) ^ ((r >>> 11) * 0x1F25);
      const b = (v << 12) | r;
      for (let i = 0; i < 18; i++) {
        const dark = ((b >>> i) & 1) === 1, a = size - 11 + i % 3, c = Math.floor(i / 3);
        set(a, c, dark); set(c, a, dark);
      }
    }

    // Data in the zigzag.
    let i = 0;
    for (let right = size - 1; right >= 1; right -= 2) {
      if (right === 6) right = 5;
      for (let vert = 0; vert < size; vert++) {
        for (let j = 0; j < 2; j++) {
          const x = right - j, up = ((right + 1) & 2) === 0, y = up ? size - 1 - vert : vert;
          if (!fn[y][x] && i < codewords.length * 8) {
            mod[y][x] = ((codewords[i >>> 3] >>> (7 - (i & 7))) & 1) === 1;
            i++;
          }
        }
      }
    }

    // Best mask.
    let best = null, bestScore = Infinity;
    for (let mk = 0; mk < 8; mk++) {
      const m = mod.map((row, y) => row.map((dark, x) => (!fn[y][x] && MASKS[mk](x, y) ? !dark : dark)));
      const saved = mod.map(r => r.slice());
      for (let y = 0; y < size; y++) mod[y] = m[y];
      drawFormat(mk);
      const score = penalty(mod);
      if (score < bestScore) { bestScore = score; best = mod.map(r => r.slice()); }
      for (let y = 0; y < size; y++) mod[y] = saved[y];
    }
    return best;
  }

  // WiFi join text; \ ; , : " are escaped as the format requires.
  const wifiText = (ssid, pass) => {
    const esc = s => String(s).replace(/([\\;,:"])/g, '\\$1');
    return `WIFI:T:WPA;S:${esc(ssid)};P:${esc(pass)};;`;
  };

  // SVG with a 4-module quiet zone; `mm` sets the printed size.
  const svg = (matrix, mm) => {
    const n = matrix.length + 8;
    let d = '';
    matrix.forEach((row, y) => row.forEach((dark, x) => { if (dark) d += `M${x + 4} ${y + 4}h1v1h-1z`; }));
    const dim = mm ? `width="${mm}mm" height="${mm}mm"` : 'width="100%" height="100%"';
    return `<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 ${n} ${n}" ${dim} shape-rendering="crispEdges">`
         + `<rect width="${n}" height="${n}" fill="#fff"/><path d="${d}" fill="#000"/></svg>`;
  };

  return { encode, wifiText, svg };
})();


/* ——— modal helpers (replace native confirm() / prompt()) ———————————————
   Built on the platform <dialog> element (#confirm-modal in portal.html)
   so focus trap, ESC-to-close and the inert backdrop are handled by the
   browser. Returns a Promise that resolves to:
     openConfirm(opts)              -> true | false
     openPrompt({title, label, ...}) -> string | null
   Why not use the native confirm()/prompt():
   - iOS Safari shows the origin URL ("192.168.4.1 says:") in the title
   - they block the JS thread (matters during live WS frames)
   - they can't carry a typed-confirmation pattern for irreversible actions
   - they can't be styled to match the portal */
const _cm = {
  el:        () => document.getElementById('confirm-modal'),
  title:     () => document.getElementById('cm-title'),
  text:      () => document.getElementById('cm-text'),
  inputWrap: () => document.getElementById('cm-input-wrap'),
  inputLab:  () => document.getElementById('cm-input-lab'),
  input:     () => document.getElementById('cm-input'),
  cWrap:     () => document.getElementById('cm-confirm-wrap'),
  cLab:      () => document.getElementById('cm-confirm-lab'),
  cInput:    () => document.getElementById('cm-confirm'),
  ok:        () => document.getElementById('cm-ok'),
  cancel:    () => document.getElementById('cm-cancel'),
};
let _cmPending = null;  // resolver for the in-flight open*() Promise
function _cmClose(value){
  const dlg = _cm.el(); if (!dlg) return;
  if (dlg.open) dlg.close();
  if (_cmPending){ const r = _cmPending; _cmPending = null; r(value); }
}
function _cmInit(){
  const dlg = _cm.el(); if (!dlg || dlg.dataset.wired) return;
  dlg.dataset.wired = '1';
  // Cancel button — reject. ESC also fires the dialog 'cancel' event.
  _cm.cancel().addEventListener('click', () => _cmClose(null));
  dlg.addEventListener('cancel', (ev) => { ev.preventDefault(); _cmClose(null); });
  // Form submit (OK button) — resolve with input value or true.
  dlg.querySelector('form').addEventListener('submit', (ev) => {
    ev.preventDefault();
    const inWrap = _cm.inputWrap();
    const value = !inWrap.hidden ? _cm.input().value : true;
    _cmClose(value);
  });
  // Click on backdrop (outside .modal-form) → cancel.
  dlg.addEventListener('click', (ev) => {
    if (ev.target === dlg) _cmClose(null);
  });

  // ——— hold-to-confirm wiring on the OK button ———
  // Active only when openConfirm({hold:true}) added the .hold class.
  // Pointer-only safety: tapping the button does nothing until the press
  // has been held long enough for the rAF loop to reach 100%. Keyboard
  // (Enter/Space) still fires submit immediately — keyboard accidents
  // are vanishingly rare and forcing them to mouse-hold would punish
  // accessibility for no real safety gain.
  const ok = _cm.ok();
  let holdRaf = null, holdStart = 0, holdMs = 1500, holdDone = false;
  const setPct = (p) => ok.style.setProperty('--hold-pct', p + '%');
  const resetHold = () => {
    if (holdRaf) cancelAnimationFrame(holdRaf);
    holdRaf = null; holdStart = 0;
    setPct(0);
    ok.classList.remove('is-holding');
  };
  const tickHold = () => {
    if (!holdStart) return;
    const elapsed = performance.now() - holdStart;
    const pct = Math.min(100, (elapsed / holdMs) * 100);
    setPct(pct);
    if (elapsed >= holdMs){
      holdDone = true;
      resetHold();
      // Use requestSubmit so the existing submit handler fires (and the
      // ev.preventDefault inside it doesn't get bypassed).
      dlg.querySelector('form').requestSubmit(ok);
    } else {
      holdRaf = requestAnimationFrame(tickHold);
    }
  };
  ok.addEventListener('pointerdown', (ev) => {
    if (ok.disabled || !ok.classList.contains('hold')) return;
    holdMs = parseInt(ok.dataset.holdMs, 10) || 1500;
    holdDone = false;
    ok.classList.add('is-holding');
    holdStart = performance.now();
    holdRaf = requestAnimationFrame(tickHold);
  });
  const stopHold = () => { if (!holdDone) resetHold(); };
  ok.addEventListener('pointerup', stopHold);
  ok.addEventListener('pointerleave', stopHold);
  ok.addEventListener('pointercancel', stopHold);
  // Suppress the click that follows pointerup (touch / mouse). Keyboard
  // activations have ev.detail === 0; let those through so Enter still
  // works. ev.detail > 0 means a real pointer click.
  ok.addEventListener('click', (ev) => {
    if (ok.classList.contains('hold') && ev.detail > 0) ev.preventDefault();
  });
}
/* opts:
     title         - heading text                       (default "Confirm")
     body          - body text (\n preserved)           (required)
     okLabel       - confirm button text                (default "OK")
     cancelLabel   - cancel button text                 (default "Cancel")
     danger        - boolean → red confirm button
     confirmWord   - require typing this word to enable confirm (e.g. "ERASE")
                     for IRRECOVERABLE data loss only — typing on a phone
                     in gloves is real friction.
     hold          - boolean → press-and-hold for ~1.5 s to confirm,
                     mobile-friendly alternative for "destructive but
                     recoverable" actions (factory reset, OTA flash, …).
                     The label is auto-prefixed "Hold to …" when no
                     explicit okLabel is given.
     holdMs        - hold duration in ms                (default 1500)
   confirmWord and hold are mutually exclusive; if both pass, confirmWord
   wins (the typed gate is the stronger guarantee).
*/
function openConfirm(opts={}){
  _cmInit();
  return new Promise(resolve => {
    _cmPending = resolve;
    _cm.title().textContent  = opts.title || 'Confirm';
    _cm.text().textContent   = opts.body  || '';
    _cm.inputWrap().hidden   = true;
    _cm.input().value        = '';
    const ok = _cm.ok();
    _cm.cancel().textContent = opts.cancelLabel || 'Cancel';
    ok.classList.toggle('danger', !!opts.danger);
    ok.classList.toggle('primary', !opts.danger);
    // Reset transient state from previous opens.
    ok.classList.remove('hold', 'is-holding');
    ok.style.removeProperty('--hold-pct');
    // Typed-confirmation gate (strongest) for irreversible actions.
    const cw = _cm.cWrap();
    if (opts.confirmWord){
      ok.textContent = opts.okLabel || 'OK';
      cw.hidden = false;
      _cm.cLab().textContent = `Type ${opts.confirmWord} to confirm:`;
      _cm.cInput().value = '';
      ok.disabled = true;
      const onInput = () => {
        ok.disabled = _cm.cInput().value.trim().toUpperCase()
                      !== opts.confirmWord.toUpperCase();
      };
      _cm.cInput().oninput = onInput;
    } else if (opts.hold){
      // Hold-to-confirm: button caption auto-prefixes "Hold to" when no
      // explicit label is set, so the affordance is unmistakable.
      const label = opts.okLabel
        ? (/^hold/i.test(opts.okLabel) ? opts.okLabel : `Hold to ${opts.okLabel.toLowerCase()}`)
        : 'Hold to confirm';
      ok.textContent = label;
      ok.dataset.holdMs = String(opts.holdMs || 1500);
      ok.classList.add('hold');
      cw.hidden = true;
      ok.disabled = false;
      _cm.cInput().oninput = null;
    } else {
      ok.textContent = opts.okLabel || 'OK';
      cw.hidden = true;
      ok.disabled = false;
      _cm.cInput().oninput = null;
    }
    _cm.el().showModal();
    // Initial focus: typed-confirm input if shown, else cancel button so a
    // stray Enter on a destructive prompt doesn't auto-confirm.
    setTimeout(() => {
      (opts.confirmWord ? _cm.cInput() : _cm.cancel()).focus();
    }, 0);
  });
}
/* String-input prompt. Returns the entered string, or null on cancel.
   Empty string is returned as null too (matches native prompt()). */
function openPrompt(opts={}){
  _cmInit();
  return new Promise(resolve => {
    _cmPending = (v) => {
      if (v === null || v === true) return resolve(null);
      const s = String(v || '').trim();
      resolve(s || null);
    };
    _cm.title().textContent  = opts.title || 'Enter value';
    _cm.text().textContent   = opts.body  || '';
    _cm.inputWrap().hidden   = false;
    _cm.inputLab().textContent = opts.label || 'Value';
    _cm.input().value        = opts.defaultValue || '';
    _cm.input().placeholder  = opts.placeholder || '';
    _cm.cWrap().hidden       = true;
    const ok = _cm.ok();
    ok.disabled              = false;
    ok.textContent           = opts.okLabel     || 'OK';
    _cm.cancel().textContent = opts.cancelLabel || 'Cancel';
    ok.classList.add('primary');
    ok.classList.remove('danger');
    _cm.el().showModal();
    setTimeout(() => { _cm.input().focus(); _cm.input().select(); }, 0);
  });
}

/* ——— button loading state ——————————————————————————————————————————
   withLoading(btn, fn) toggles .is-loading + disabled while fn() runs.
   The CSS spinner replaces button text via color:transparent; remember to
   keep the text node intact so the spinner is centred over it. */
async function withLoading(btn, fn){
  if (!btn) return fn();
  btn.classList.add('is-loading');
  btn.disabled = true;
  try { return await fn(); }
  finally {
    btn.classList.remove('is-loading');
    btn.disabled = false;
  }
}

/* ——— inline form validation —————————————————————————————————————————
   setFieldError(input, msg) toggles .invalid on the wrapping .field and
   writes msg into the .err slot. Pass falsy msg to clear. */
function setFieldError(input, msg){
  const field = input?.closest?.('.field');
  if (!field) return;
  field.classList.toggle('invalid', !!msg);
  let err = field.querySelector(':scope > .err');
  if (!err){
    err = document.createElement('span');
    err.className = 'err';
    field.appendChild(err);
  }
  err.textContent = msg || '';
}
function clearFieldErrors(scope=document){
  scope.querySelectorAll('.field.invalid').forEach(f => {
    f.classList.remove('invalid');
    const e = f.querySelector(':scope > .err'); if (e) e.textContent = '';
  });
}

function hms(s){
  s = Math.max(0, Math.floor(s||0));
  const h = String(Math.floor(s/3600)).padStart(2,'0');
  const m = String(Math.floor((s%3600)/60)).padStart(2,'0');
  const x = String(s%60).padStart(2,'0');
  return h+':'+m+':'+x;
}
function dmsLat(dd){
  const sign=dd<0?'S':'N'; const a=Math.abs(dd); const d=Math.floor(a); const min=(a-d)*60;
  return String(d).padStart(2,'0')+min.toFixed(3).padStart(6,'0')+sign;
}
function dmsLon(dd){
  const sign=dd<0?'W':'E'; const a=Math.abs(dd); const d=Math.floor(a); const min=(a-d)*60;
  return String(d).padStart(3,'0')+min.toFixed(3).padStart(6,'0')+sign;
}
const fmtLat = v => (v>=0?'+':'')+Number(v).toFixed(4);
const fmtLon = v => (v>=0?'+':'')+Number(v).toFixed(4);
const esc = s => String(s??'').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));

/* STATUS */
let capabilities = null;
/* SSID subline, labelled "AP:" so it reads as the Wi-Fi name. The pill fits
   about 16 characters, and the unit suffix is the part worth keeping. */
function renderSsid(ssid){
  setText('st-ssid', ssid);
  setText('set-sum-wifi', ssid);
}

async function renderStatus(){
  try{
    const s = await api('GET','/api/status');
    Links.http = s;
    Links.bridgeDown = false;
    const f = s.flight || {};
    const lc = $('#landed-card');
    if (lc) {
      lc.hidden = !f.landed;
      if (f.landed && f.landed_ago_s >= 0) {
        const at = new Date(Date.now() - f.landed_ago_s * 1000);
        $('#landed-title').textContent = 'Landed at ' + at.toTimeString().slice(0, 5);
      }
    }
    FlightsDot.set(!!f.landed, f.landed_ago_s);
    // The /ws frames carry the link twice a second; this poll is the safety
    // net when the socket is down.
    if (!wsFresh()) { applyFlarmGating(s.link || 'OFFLINE'); renderGotoNow(s.rmb); hydrateGotoMode(s.rmb); }
    renderCharge(s.charge);
    renderStatusPage();
    if (currentView() === 'settings') renderSettingsSummaries();
  }catch(e){
    // Bridge unreachable: show it, and grey out FLARM actions until it
    // answers again. Not an edge for the capability refresh: the bridge was
    // unreachable (e.g. restarting), not the FLARM. Counting it forced a
    // 34 s capability sweep on every bridge restart (bench 2026-11-11).
    Links.bridgeDown = true;
    applyFlarmGating('OFFLINE', {bridgeDown: true});
    renderStatusPage();
  }
}
const wsFresh = () => !!Links.ws && LiveState.ws && performance.now() - LiveState.lastFrameTs < 3000;

/* ——— FLARM-presence UI gating ——————————————————————————————————————
   Single source of truth for "is the FLARM there?" — toggles a body
   class consumed by data-needs-flarm CSS rules and swaps the Flights
   empty-state hint. Called from renderStatus() (10 s poll) and from the
   WS onStatus() handler (sub-second).
   Also auto-refetches capabilities on the OFFLINE → online edge so the
   Device card + Privacy form populate within ~3 s of the FLARM coming
   alive — matches pilot intuition: "I plugged it in, it should show". */
let _lastFlarmLink = null;
function applyFlarmGating(link, opts = {}){
  const offline = link === 'OFFLINE';
  document.body.classList.toggle('flarm-offline', offline);
  const empty = document.getElementById('flights-empty');
  const hint = empty ? empty.querySelector('.empty-hint') : null;
  if (hint) {
    hint.innerHTML = offline
      ? 'No FLARM data. Check the FLARM cable, then tap <b>Scan</b>.'
      : 'Tap <b>Scan</b> to read the flights stored on the FLARM.';
  }
  // Edge-trigger: OFFLINE → NMEA/BINCOM. Force-refresh capabilities so
  // the cooldown'd "all unsupported" cache from a boot-time miss is
  // discarded and replaced with live values.
  // Only on → NMEA: during a bincom session (BINCOM) the bridge can only
  // serve its cache, so a forced probe then is wasted. BINCOM also does not
  // reset the edge, so OFFLINE → BINCOM → NMEA still refreshes once.
  if (_lastFlarmLink === 'OFFLINE' && link === 'NMEA') {
    refreshCapabilities();
  }
  if (link !== 'BINCOM' && !opts.bridgeDown) _lastFlarmLink = link;
}
async function refreshCapabilities(){
  try {
    capabilities = await api('GET','/api/flarm/capabilities?force=1');
    applyCapabilities();
  } catch(e){ /* keep prior values; user can hit ↻ Refresh */ }
}

async function loadCapabilities(){
  try{ capabilities = await api('GET','/api/flarm/capabilities'); applyCapabilities(); }catch(e){}
}

/* DEVICE CONFIG — GET /api/config: Wi-Fi name, Bluetooth, LEDs, charging,
   the bridge's Goto and the firmware version. Fills the Wi-Fi, Bluetooth,
   Display and Goto pages and takes their values as the save-bar baseline. */
/* The unit's own network (Settings > Wi-Fi): name, password, a QR code that
   joins it, and a printable 45 x 22 mm label for under the unit. */
function renderUnitWifi(ssid, pass){
  const btn = $('#btn-print-label');
  if (!ssid || !pass) { if (btn) btn.disabled = true; return; }
  setText('d-unit-ssid', ssid);
  setText('d-unit-pass', pass);
  let matrix;
  try { matrix = QR.encode(QR.wifiText(ssid, pass)); } catch (e) { return; }
  const box = document.getElementById('d-unit-qr');
  if (box) box.innerHTML = QR.svg(matrix);
  let label = document.getElementById('wifi-label');
  if (!label) {
    label = document.createElement('div');
    label.id = 'wifi-label';
    document.body.appendChild(label);
  }
  label.innerHTML = `<div class="wl-qr">${QR.svg(matrix, 19)}</div>`
    + '<div class="wl-txt"><b>WiFi</b><span></span><b>Password</b><span class="wl-pass"></span></div>';
  const spans = label.querySelectorAll('.wl-txt span');
  // The name may break after its dash, never inside a word.
  ssid.split(/(?<=-)/).forEach((part, i) => {
    if (i) spans[0].append(document.createElement('wbr'));
    spans[0].append(part);
  });
  spans[1].textContent = pass;
  if (btn) btn.disabled = false;
}

function printWifiLabel(){
  document.body.classList.add('print-label');
  const done = () => { document.body.classList.remove('print-label'); window.removeEventListener('afterprint', done); document.removeEventListener('pointerdown', done); };
  window.addEventListener('afterprint', done);
  window.print();
  // Browsers without afterprint: the next touch on the page ends it.
  setTimeout(() => document.addEventListener('pointerdown', done, { once: true }), 0);
}
document.addEventListener('click', e => {
  if (e.target && e.target.id === 'btn-print-label') printWifiLabel();
});

async function loadDeviceConfig(){
  let c;
  try { c = await api('GET','/api/config'); } catch(e){ return; }
  deviceConfig = c;
  if (c.wifi && c.wifi.ssid && !SaveBar.dirty('wifi').length) {
    $('#d-ssid').value = c.wifi.ssid;
    $('#d-pass').value = '';   // the bridge never returns the password in use
    renderSsid(c.wifi.ssid);
    renderUnitWifi(c.wifi.unit_ssid, c.wifi.unit_pass);
    SaveBar.rebase('wifi');
  }
  if (c.ble && !SaveBar.dirty('ble').length) {
    if (typeof c.ble.enabled === 'boolean')    $('#d-ble-enabled').checked = c.ble.enabled;
    if (typeof c.ble.include_lx === 'boolean') $('#d-ble-include-lx').checked = c.ble.include_lx;
    if (c.ble.name) setText('ble-name', `Apps find the bridge as ${c.ble.name}`);
    syncBleEnableUi();
    SaveBar.rebase('ble');
  }
  if (c.leds && c.leds.mode) $$('input[name="led-mode"]').forEach(r => { r.checked = r.value === c.leds.mode; });
  if (c.charge && typeof c.charge.enabled === 'boolean' && !chargeSaving) $('#d-charge-enabled').checked = c.charge.enabled;
  // Goto: the stored target. Whether the bridge forces it comes with the
  // first status frame (rmb.force_bridge), see hydrateGotoMode().
  if (c.nav_target && !SaveBar.dirty('task:goto').length) {
    const t = c.nav_target;
    navTarget = { name: t.name || '', lat: t.lat, lon: t.lon, active: !!t.active };
    $('#nt-name').value = t.name || '';
    $('#nt-lat').value  = t.lat ? t.lat.toFixed(6) : '';
    $('#nt-lon').value  = t.lon ? t.lon.toFixed(6) : '';
    SaveBar.set('radio:nt-mode', t.active ? 'auto' : 'off');
    applyNavModeUI();
    SaveBar.rebase('task:goto');
    gotoModeHydrated = false;
  }
  renderSettingsSummaries();
}
// "Bridge" (forced) is known only from the status frames; apply it once.
let gotoModeHydrated = false;
function hydrateGotoMode(rmb){
  if (gotoModeHydrated || !rmb || !navTarget || SaveBar.dirty('task:goto').length) return;
  gotoModeHydrated = true;
  if (navTarget.active && rmb.force_bridge) {
    SaveBar.set('radio:nt-mode', 'bridge');
    applyNavModeUI();
    SaveBar.rebase('task:goto');
  }
}

/* PORTS — V3 three-port config. GET /api/ports returns a positional array
   ([0]=FLARM J1/J2, [1]=INSTR1 P2, [2]=INSTR2 P3); writes go through the
   transactional POST /api/config {ports:[…]} padded with {} so only the
   edited port changes. FLARM's card is read-mostly — the server ignores
   role / forward_waypoint on port 0 anyway, so it gets no controls.
   detected_* / auto_detect are β.4 (fingerprinter) — no UI yet. */
let portsState = null;   // last GET /api/ports payload
let refreshFwSdList = null;   // set by the firmware page wiring; reloads the SD image list

// Device → Navigation derived line: which ports receive the active waypoint.
function renderNavForwarding(){
  const el = $('#nt-forward-list');
  if (!el) return;
  if (!Array.isArray(portsState)){ el.textContent = '—'; return; }
  const to = portsState.filter(p => p.role === 1 && p.forward_waypoint)
                       .map(p => p.name);
  el.textContent = to.length ? to.join(' and ') : 'no port';
  // How an app's waypoint reaches the instrument. Bench 2026-11-22/23: XCSoar
  // sends one only from a device with the LX160 (or L-Nav) driver, so it needs
  // a second device on the instrument's own TCP port. Navigator sends none.
  const help = $('#nt-app-help');
  if (help) {
    const p = portsState.find(x => x.role === 1 && x.forward_waypoint && x.tcp_port);
    help.textContent = p
      ? 'From an app: in XCSoar, add a second device on TCP port ' + p.tcp_port +
        ' with the driver "LX160". XCSoar then sends the waypoint you navigate to. SeeYou Navigator does not send one.'
      : 'No instrument port is set to receive the Goto waypoint. Switch it on under Ports.';
  }
}

// What each "Send to this instrument" choice lets through, as the bridge's
// sentence-class bits (port_config::kPass*): GGA 1, RMC 2, GSA 4, PGRMZ 8,
// PFLAU 16, PFLAA 32, any other sentence 128. Choice 5 (Custom) uses the tick
// boxes. Bits 16, 32 and 128 carry FLARM traffic or an unknown volume.
const PORT_PASS_PRESETS = {0: 0, 1: 63, 2: 3, 3: 48, 4: 191};
const PORT_PASS_KEYS = ['gga', 'rmc', 'gsa', 'pgrmz', 'pflau', 'pflaa', 'other'];
const PORT_PASS_HEAVY = 16 | 32 | 128;

function portPassBoxes(i){
  return PORT_PASS_KEYS.map(k => $('#port-pass-' + k + '-' + i)).filter(Boolean);
}
function portPassRead(i){
  return portPassBoxes(i).reduce((m, b) => m | (b.checked ? +b.dataset.bit : 0), 0);
}
function portPassWrite(i, mask){
  portPassBoxes(i).forEach(b => { b.checked = !!(mask & +b.dataset.bit); });
}
// The sentence classes port `i` would send with the form as it stands.
function portPassEffective(i){
  const f = +$('#port-filter-' + i).value || 0;
  return f === 5 ? portPassRead(i) : (PORT_PASS_PRESETS[f] ?? 3);
}
// The tick boxes show only for Custom. Coming from a preset they start as
// that preset, so the pilot adjusts a known list and does not build one from
// nothing.
let portFilterShown = {};
function syncPortPassUi(i, userChange){
  const sel = $('#port-filter-' + i), box = $('#port-pass-' + i);
  if (!sel || !box) return;
  const f = +sel.value || 0;
  if (userChange && f === 5 && portFilterShown[i] !== 5) {
    portPassWrite(i, PORT_PASS_PRESETS[portFilterShown[i]] ?? 3);
  }
  portFilterShown[i] = f;
  box.hidden = (f !== 5);
}

// Role-driven progressive disclosure: Disabled hides everything below the
// role select; the $GPRMB forward toggle only shows for Instrument (ADS-B
// out / Logger don't consume the active waypoint).
function syncPortRoleUi(i){
  const sel = $('#port-role-'+i); if (!sel) return;
  const role = +sel.value || 0;
  const detail = $('#port-detail-'+i);
  if (detail) detail.style.display = (role === 0) ? 'none' : '';
  const fwRow = $('#port-fw-row-'+i);
  if (fwRow) fwRow.style.display = (role === 1) ? '' : 'none';
}

// Collapsed-card summary, e.g. "Instrument · 4800 · TCP 8880", so a port's
// working settings show without opening it.
function portSummary(p, i){
  if (i > 0 && p.role === 0) return 'Not used';
  const parts = [];
  if (i > 0) parts.push(PORT_ROLE_LABELS[p.role] || 'Role ' + p.role);
  if (p.baud) parts.push(String(p.baud));
  if (p.tcp_port) parts.push('TCP ' + p.tcp_port);
  return parts.join(' · ') || '—';
}

// Set a <select> to `v`. A value the list does not offer gets its own option,
// because a select with no matching option shows blank and Apply would then
// post an empty value (bench 2026-11-10: blank baud → "baud invalid").
function setSelect(sel, v){
  if (!sel || v === undefined || v === null) return;
  const s = String(v);
  if (![...sel.options].some(o => o.value === s)) sel.add(new Option(s, s));
  sel.value = s;
}

function renderPorts(){
  if (!Array.isArray(portsState)) return;
  renderSettingsSummaries();
  renderStatusPage();
  // Never overwrite edits the pilot has not applied yet.
  if (SaveBar.dirty('ports').length) return;
  portsState.forEach((p, i) => {
    const dot = $('#port-dot-'+i);
    if (dot) dot.className = 'dot' + (p.link_live ? ' ok' : '');
    const sum = $('#port-sum-'+i);
    if (sum) sum.textContent = portSummary(p, i);
    // tcp_port is editable on every port (FLARM included) — set it first.
    const tcp = $('#port-tcp-'+i);
    if (tcp && p.tcp_port) {
      // A port saved before the preset list has no option: without one the
      // select goes blank and Apply would reset the port.
      const v = String(p.tcp_port);
      if (![...tcp.options].some(o => o.value === v)) tcp.add(new Option(v, v));
      tcp.value = v;
    }
    if (i === 0) return;  // FLARM card has no other editable fields
    // Role 4 (Auto) exists in the schema but has no detection backend yet —
    // the select doesn't offer it, so show such a port as Disabled.
    const role = $('#port-role-'+i);
    if (role) role.value = String(p.role >= 0 && p.role <= 3 ? p.role : 0);
    const fw   = $('#port-fw-'+i);     if (fw)   fw.checked  = !!p.forward_waypoint;
    // Baud 0 = never saved (firmware before the 2026-11-11 default seeding):
    // show the 4800 default rather than a blank select.
    setSelect($('#port-baud-'+i), p.baud || 4800);
    // Filter 0 is "Off", a real value; only fall back when the field is absent.
    setSelect($('#port-filter-'+i), p.filter ?? 2);
    portPassWrite(i, p.pass || 0);
    portFilterShown[i] = p.filter ?? 2;
    syncPortPassUi(i, false);
    syncPortRoleUi(i);
  });
  renderNavForwarding();
  SaveBar.rebase('ports');
}

async function loadPorts(){
  try { portsState = await api('GET','/api/ports'); } catch(e){ return false; }
  renderPorts();
  return true;
}

// After a save that reboots the bridge, reload the port list only once it
// answers again. Reloading straight away hit a bridge that was going down,
// and the failed reload was reported as "Save failed" although the save
// itself had succeeded.
async function reloadPortsAfterSave(r){
  const reboot_s = (r && r.reboot_in_s) || 0;
  if (reboot_s <= 0) { await loadPorts(); return; }
  await new Promise(res => setTimeout(res, (reboot_s + 4) * 1000));
  for (let t = 0; t < 30; t++) {
    if (await loadPorts()) return;
    await new Promise(res => setTimeout(res, 2000));
  }
}

// Show the bridge's own reason (e.g. "ports[].baud invalid") instead of a bare
// "Save failed"; api() puts it in e.detail.
function saySaveFailed(e){
  const why = (e && (e.detail || e.message)) || '';
  say('Save failed' + (why ? ' — ' + why : ''), 'err');
}

function wirePorts(){
  [1,2].forEach(i => $('#port-role-'+i)?.addEventListener('change', () => syncPortRoleUi(i)));
  [1,2].forEach(i => $('#port-filter-'+i)?.addEventListener('change', () => syncPortPassUi(i, true)));
  wireMonitors();
}

/* Per-port live NMEA monitor (V3β.2). The bridge tags every line with its
   port + direction over the same /ws stream ({topic:"mon",port,dir,line}); we
   render it into the matching port card's Monitor panel — but only while that
   panel is open (cheap when closed) and not paused. Capped to MonState.max
   lines so the DOM can't grow without bound under a chatty instrument. */
const MonState = { paused:{}, max:200, dotTimers:{} };
// Live link-live dot: an RX line means the instrument on that port is talking
// right now. Light its dot and fade after 3 s of silence (matches the backend
// /api/ports freshness window). Driven off the WS monitor stream so it updates
// without re-polling /api/ports. Runs even when the Monitor panel is collapsed.
function pingPortDot(port){
  const dot = document.getElementById('port-dot-'+port);
  if (!dot) return;
  dot.classList.add('ok');
  clearTimeout(MonState.dotTimers[port]);
  MonState.dotTimers[port] = setTimeout(() => dot.classList.remove('ok'), 3000);
}
function onMonitorLine(msg){
  const port = msg.port|0;
  noteMonLine(port, msg.dir);
  if (msg.dir !== 'tx') pingPortDot(port);   // RX = the instrument is alive
  const det = document.getElementById('port-mon-'+port);
  if (!det || !det.open || MonState.paused[port]) return;
  const log = document.getElementById('port-mon-log-'+port);
  if (!log) return;
  const t = new Date();
  const ts = t.toLocaleTimeString('en-GB',{hour12:false}) + '.' +
             String(t.getMilliseconds()).padStart(3,'0');
  const div = document.createElement('div');
  div.className = 'mon-line ' + (msg.dir === 'tx' ? 'mon-tx' : 'mon-rx');
  div.textContent = ts + '  ' + (msg.dir === 'tx' ? 'TX' : 'RX') + '  ' + (msg.line||'');
  log.appendChild(div);
  while (log.childElementCount > MonState.max) log.removeChild(log.firstChild);
  log.scrollTop = log.scrollHeight;
}
function wireMonitors(){
  [0,1,2].forEach(port => {
    const pause = document.getElementById('port-mon-pause-'+port);
    if (pause) pause.addEventListener('click', () => {
      MonState.paused[port] = !MonState.paused[port];
      pause.textContent = MonState.paused[port] ? 'Resume' : 'Pause';
    });
    const clear = document.getElementById('port-mon-clear-'+port);
    if (clear) clear.addEventListener('click', () => {
      const log = document.getElementById('port-mon-log-'+port);
      if (log) log.innerHTML = '';
    });
  });
}

/* FIRMWARE + SD — both polled once on boot and again when the pilot asks
   for a refresh. Firmware info is static across a single boot; SD status
   updates opportunistically (/api/sd/status poll) and after file ops. */
async function loadFirmwareInfo() {
  try {
    const f = await api('GET','/api/firmware/info');
    const set = (id, v) => { const el=$('#'+id); if (el) el.textContent = v; };
    if (f.running) {
      set('fw-running', `${f.running.label} (state ${f.running.state})`);
      set('fw-version', f.running.version || '—');
    }
    if (f.next) set('fw-next', `${f.next.label} · ${(f.next.size/1024/1024).toFixed(2)} MB`);
  } catch(e) { /* leave placeholders */ }
}

// Cached SD status — populated by loadSdStatus, consumed by the flights
// row renderer (To SD button) and any other UI bit that needs to know
// whether a card is mounted without a fresh round-trip.
let _sdStatus = {enabled: false, mounted: false};
async function loadSdStatus() {
  let s;
  try { s = await api('GET','/api/sd/status'); } catch(e) { return; }
  _sdStatus = s;
  // Refresh "To SD" buttons in any visible flights list to reflect the
  // current mount state without forcing a re-scan.
  document.querySelectorAll('[data-act="sd"]').forEach(b => {
    b.disabled = !s.mounted;
    b.title    = s.mounted ? 'Save IGC directly to SD card' : 'No SD card mounted';
  });
  // Library "→ SD" export buttons (Pilots / Tasks / Waypoints): same gate.
  // Without this the per-library refresh functions would only enable them
  // when the user explicitly browses to that view's import section, leaving
  // tasks (which has no import section) permanently disabled. With it, all
  // three light up the moment loadSdStatus reports the card mounted.
  ['btn-pl-export-sd','btn-tk-export-sd','btn-export-sd',
   'btn-pl-export-sd-as','btn-tk-export-sd-as','btn-export-sd-as'].forEach(id => {
    const b = document.getElementById(id);
    if (!b) return;
    b.disabled = !s.mounted;
    b.title    = s.mounted ? 'Export to SD card' : 'No SD card mounted';
  });
  const chip = $('#sd-chip');
  const state = $('#sd-state');
  const space = $('#sd-space');
  const hint  = $('#sd-hint');
  const fmtRow  = $('#sd-format-row');
  const ul   = $('#sd-list');
  const folders = document.getElementById('card-sd-folders');
  // Format button is mount-failed-only (recovery path). Hidden in every
  // other state — pilot can't accidentally wipe a working card.
  if (fmtRow) fmtRow.hidden = !(s.enabled && s.present && !s.mounted);
  // Folders card is mounted-only.
  if (folders) folders.hidden = !(s.enabled && s.present && s.mounted);
  if (currentView() === 'settings') renderSettingsSummaries();
  if (!s.enabled) {
    if (chip)  chip.textContent  = 'disabled';
    if (state) state.textContent = 'Disabled at build time';
    if (space) space.textContent = '—';
    if (hint)  hint.textContent  = 'This firmware was built without SD card support.';
    return;
  }
  if (!s.present) {
    if (chip)  chip.textContent  = 'no card';
    if (state) state.textContent = 'No card detected';
    if (space) space.textContent = '—';
    if (hint)  hint.textContent  = 'Insert a FAT32 microSD card. The bridge picks it up within 2 seconds.';
    return;
  }
  if (!s.mounted) {
    if (chip)  chip.textContent  = 'mount failed';
    if (state) state.textContent = 'Card present, mount failed';
    if (space) space.textContent = s.fs_error || '(no detail)';
    if (hint)  hint.textContent  = 'The card has another file system or is damaged.';
    return;
  }
  const mb = n => (n/1024/1024).toFixed(1);
  if (chip)  chip.textContent  = 'mounted';
  if (state) state.textContent = `Mounted at /sdcard`;
  if (space) space.textContent = `${mb(s.free_bytes)} / ${mb(s.size_bytes)} MB free`;
  if (hint)  hint.textContent  = 'Flights saved to the card go to its igc folder.';
  // Auto-load the file lists whenever the card is mounted — saves a click
  // and matches what the pilot expects when entering the SD storage view.
  sdListIgc();
  loadSdSimpleFolders();
  // Free-space callout. Thresholds chosen against typical IGC sizes
  // (50-500 kB): 50 MB ≈ 100-1000 flights of headroom (warn), 5 MB ≈
  // 10-100 flights (danger — pilot should clear something soon).
  const warn = $('#sd-space-warn');
  if (warn) {
    if (s.free_bytes < 5 * 1024 * 1024) {
      warn.hidden = false;
      warn.className = 'callout danger';
      warn.innerHTML = '<b>Card almost full</b> — download or delete IGCs to free space, or new flights will fail to record.';
    } else if (s.free_bytes < 50 * 1024 * 1024) {
      warn.hidden = false;
      warn.className = 'callout warn';
      warn.innerHTML = '<b>Card running low</b> — under 50 MB free. Consider clearing older IGCs.';
    } else {
      warn.hidden = true;
    }
  }
}

async function sdListIgc() {
  const ul = $('#sd-list');
  if (!ul) return;
  ul.innerHTML = '<li class="empty-row">Loading…</li>';
  try {
    const r = await api('GET','/api/sd/igc');
    if (!r.files || !r.files.length) {
      ul.innerHTML = '<li class="empty-row">No files</li>';
      return;
    }
    // Sort newest-first. Filenames built from GPRMC sort lexicographically
    // by date+time; uptime-fallback names sort by uptime within the boot.
    r.files.sort((a, b) => b.name.localeCompare(a.name));
    ul.innerHTML = r.files.map(f => {
      const kb = (f.size_bytes/1024).toFixed(1);
      return `<li class="sd-file">
        <span class="row-main"><span class="mono">${esc(f.name)}</span><span class="row-sub">${kb} kB</span></span>
        <span class="sd-acts">
          <a class="btn tiny" href="/api/sd/igc/${encodeURIComponent(f.name)}" download="${esc(f.name)}">Save</a>
          <button type="button" class="btn tiny sd-del" data-name="${esc(f.name)}">Delete</button>
        </span>
      </li>`;
    }).join('');
    ul.querySelectorAll('.sd-del').forEach(a => a.addEventListener('click', async ev => {
      ev.preventDefault();
      const name = ev.target.dataset.name;
      if (!await openConfirm({title:'Delete?', body:`Delete ${name}?`, okLabel:'Delete', danger:true})) return;
      try {
        await fetch('/api/sd/igc/' + encodeURIComponent(name), {method:'DELETE'});
        await sdListIgc();
      } catch(e) { say('Delete failed','err'); }
    }));
    // Update count chip on the flights folder
    const c = document.getElementById('sd-c-flights');
    if (c) c.textContent = `${r.files.length} file${r.files.length === 1 ? '' : 's'}`;
  } catch(e) {
    ul.innerHTML = '<li class="empty-row">Could not read the folder</li>';
  }
}

// Loads the four read-only folders (pilots / waypoints / tasks / firmware)
// alongside the IGC list. Each list endpoint returns a flat array of
// filenames; we just render names + count chips. Per-folder fetch failures
// surface as "(failed)" without taking down the rest of the browser.
async function loadSdSimpleFolders() {
  const folders = [
    {endpoint: '/api/sd/pilots',    listId: 'sd-pilots-list', countId: 'sd-c-pilots'},
    {endpoint: '/api/sd/waypoints', listId: 'sd-wp-list',     countId: 'sd-c-waypoints'},
    {endpoint: '/api/sd/tasks',     listId: 'sd-tk-list',     countId: 'sd-c-tasks'},
    {endpoint: '/api/firmware/sd',  listId: 'sd-fw-list',     countId: 'sd-c-firmware'},
  ];
  const results = await Promise.allSettled(folders.map(f => api('GET', f.endpoint)));
  results.forEach((res, i) => {
    const f = folders[i];
    const ul = document.getElementById(f.listId);
    const c  = document.getElementById(f.countId);
    if (!ul) return;
    if (res.status !== 'fulfilled' || !Array.isArray(res.value)) {
      ul.innerHTML = '<li class="empty">(failed)</li>';
      if (c) c.textContent = '—';
      return;
    }
    const files = res.value;
    if (!files.length) {
      ul.innerHTML = '<li class="empty">(empty)</li>';
      if (c) c.textContent = '0 files';
      return;
    }
    ul.innerHTML = files.map(n => `<li><span class="mono">${esc(n)}</span></li>`).join('');
    if (c) c.textContent = `${files.length} file${files.length === 1 ? '' : 's'}`;
  });
}

function wireFirmwareAndSd() {
  const file = $('#fw-file');
  const btn  = $('#btn-fw-upload');
  if (file && btn) {
    file.addEventListener('change', () => { btn.disabled = !file.files.length; });
    btn.addEventListener('click', async () => {
      if (!file.files.length) return;
      const f = file.files[0];
      if (f.size < 100000 || f.size > 4 * 1024 * 1024) {
        say('Image must be 100 kB .. 4 MB','err');
        return;
      }
      if (!await openConfirm({title:'Flash firmware?', body:`Flash ${f.name} (${(f.size/1024/1024).toFixed(2)} MB) and reboot the bridge?

The portal will reload after the new firmware boots.`, okLabel:'flash & reboot', danger:true, hold:true})) return;
      btn.disabled = true; btn.textContent = 'Flashing…';
      $('#fw-bar').hidden = false; $('#fw-pct-wrap').hidden = false;
      $('#fw-bar-fill').style.width = '0%';
      $('#fw-pct').textContent = '0';
      await new Promise((resolve) => {
        const xhr = new XMLHttpRequest();
        xhr.open('POST','/api/firmware/upload');
        xhr.setRequestHeader('Content-Type','application/octet-stream');
        xhr.upload.onprogress = (e) => {
          if (!e.lengthComputable) return;
          const pct = Math.round(e.loaded * 100 / e.total);
          $('#fw-bar-fill').style.width = pct + '%';
          $('#fw-pct').textContent = String(pct);
        };
        xhr.onload = () => {
          if (xhr.status >= 200 && xhr.status < 300) {
            say('OTA accepted · rebooting…','ok');
          } else {
            try { say(JSON.parse(xhr.responseText).error || 'OTA failed','err'); }
            catch(_) { say(`OTA failed (HTTP ${xhr.status})`,'err'); }
          }
          resolve();
        };
        xhr.onerror = () => { say('OTA upload error','err'); resolve(); };
        xhr.send(f);
      });
      btn.textContent = 'Flash and restart';
      // Leave btn disabled until pilot picks a new file — avoids accidental re-click.
    });
  }

  // SD-card OTA — list the .bin files in the card's root and its firmware
  // folder, flash on demand. The boot scan in app_main is the automatic path.
  const sdSel    = $('#fw-sd-file');
  const sdRef    = $('#btn-fw-sd-refresh');
  const sdFlash  = $('#btn-fw-sd-flash');
  const sdStatus = $('#fw-sd-status');
  async function refreshSdFirmwareList(){
    if (!sdSel || !sdStatus) return;
    sdSel.disabled = true; if (sdFlash) sdFlash.disabled = true;
    try {
      const files = await api('GET','/api/firmware/sd');
      sdStatus.textContent = (files && files.length)
        ? `${files.length} file${files.length === 1 ? '' : 's'} on the card`
        : 'no .bin file on the card';
      sdSel.innerHTML = '<option value="">Pick a file</option>' +
        (files || []).map(f => `<option value="${esc(f)}">${esc(f)}</option>`).join('');
      sdSel.disabled = !(files && files.length);
    } catch(e) {
      sdStatus.textContent = e.message && /503/.test(e.message)
        ? 'no SD card inserted'
        : 'list failed';
      sdSel.innerHTML = '<option value="">Pick a file</option>';
    }
    if (sdFlash) sdFlash.disabled = !sdSel.value;
  }
  if (sdRef)   sdRef.addEventListener('click', refreshSdFirmwareList);
  if (sdSel)   sdSel.addEventListener('change', () => {
    if (sdFlash) sdFlash.disabled = !sdSel.value;
  });
  if (sdFlash) sdFlash.addEventListener('click', async () => {
    const file = sdSel.value;
    if (!file) return;
    if (!await openConfirm({title:'Flash firmware?', body:`Install ${file} from the SD card and restart the bridge?`, okLabel:'flash & reboot', danger:true, hold:true})) return;
    sdFlash.disabled = true; const orig = sdFlash.textContent;
    sdFlash.textContent = 'Flashing…';
    try {
      const r = await api('POST','/api/firmware/sd-flash?file=' + encodeURIComponent(file));
      if (r && r.noop) {
        say(r.reason || 'Already up to date', 'ok');
      } else if (r && r.ok) {
        say(`OTA accepted · ${r.size_bytes} B · rebooting…`, 'ok');
      } else {
        say('Flash failed', 'err');
      }
    } catch(e) {
      say(/flarm_session/.test(e.message || '') ? 'Close the FLARM download session first'
                                                : 'Flash failed: ' + (e.message || 'unknown'), 'err');
    } finally {
      sdFlash.textContent = orig;
      sdFlash.disabled = !sdSel.value;
    }
  });
  // Populate the dropdown when the user enters the firmware view (or on
  // boot if they're already there). Cheap: a single GET that returns []
  // when no card is mounted.
  refreshSdFirmwareList();
  refreshFwSdList = refreshSdFirmwareList;

  const refresh = $('#btn-sd-refresh');
  if (refresh) refresh.addEventListener('click', loadSdStatus);
  const fmtBtn = $('#btn-sd-format');
  if (fmtBtn) fmtBtn.addEventListener('click', async () => {
    if (!await openConfirm({title:'Format SD card?', body:'This erases EVERY file on the SD card — flights, waypoints, tasks, firmware. There is no undo.', okLabel:'Format card', danger:true, confirmWord:'FORMAT'})) return;
    fmtBtn.disabled = true;
    fmtBtn.textContent = 'Formatting…';
    try {
      const r = await api('POST','/api/sd/format');
      if (r && r.ok) {
        say('Card formatted','ok');
      } else {
        say('Format failed: ' + ((r && r.fs_error) || 'see device log'), 'err');
      }
    } catch (e) {
      say('Format failed','err');
    } finally {
      fmtBtn.textContent = 'Format card';
      fmtBtn.disabled = false;
      await loadSdStatus();
    }
  });

  // Navigation Mode picker — radio drives both the target.active flag and
  // the arbiter's force_bridge flag.
  $$('input[name="nt-mode"]').forEach(r => r.addEventListener('change', applyNavModeUI));

  // Library picker — type-to-search, fills name/lat/lon from the chosen
  // waypoint. Pilot can edit afterwards if they want a tweaked variant.
  const pickEl   = $('#nt-pick');
  const pickMenu = $('#nt-pick-menu');
  if (pickEl && pickMenu) {
    attachTypeahead(pickEl, pickMenu, () => waypoints, w => {
      pickEl.value = w.name || '';
      $('#nt-name').value = (w.name || '').slice(0, 11);
      $('#nt-lat').value  = Number.isFinite(w.lat) ? w.lat.toFixed(6) : '';
      $('#nt-lon').value  = Number.isFinite(w.lon) ? w.lon.toFixed(6) : '';
    }, w => `<span>${esc(w.name)}</span><small>${fmtLat(w.lat)}, ${fmtLon(w.lon)}</small>`);
  }

}

/* Toast for a POST /api/config result. The bridge reports how many fields it
   wrote and whether it reboots; "0 fields" means nothing was stored. */
function sayConfigSaved(r){
  const n = (r && r.fields_written) || 0;
  if (!n) { say('No changes to save'); return; }
  say(`Saved ${n} field${n === 1 ? '' : 's'}` +
      (r.reboot_in_s > 0 ? ' · rebooting…' : ''), 'ok');
}

/* RF TEST — cockpit range test, firmware side in components/rf_test. The /ws
   `rf` topic pushes a snapshot once a second. A third browser gets no WS slot
   (ws_server allows 2), so while this view is open a slow poll covers any gap
   in the frames. */
const RF_WIFI_REASONS = {
  2:'Auth expired', 3:'Client left', 4:'Inactive, timed out', 8:'Client left',
  15:'Handshake timed out', 34:'Missed acks', 36:'Client left', 39:'Timed out',
  200:'Beacon timeout', 65535:'Silent re-join',
};
// NimBLE reports 0x200 + the HCI error code.
const RF_BLE_REASONS = {
  0x208:'Signal lost', 0x213:'Phone disconnected',
  0x216:'Bridge disconnected', 0x222:'Link layer timeout', 0x23e:'Failed to establish',
};
const RfState = { lastFrame: 0, timer: null, streamSaving: false };

function rfWifiClass(dbm){
  if (dbm == null) return '';
  return dbm > -70 ? 'rf-good' : dbm < -80 ? 'rf-bad' : 'rf-mid';
}
const rfDbm = v => v == null ? '—' : String(v).replace('-', '−') + ' dBm';

function rfLinkHtml(name, l, reasons, cls){
  const reason = l.disconnects || l.last_reason
    ? (reasons[l.last_reason] || 'Code ' + l.last_reason) : '—';
  return `<div class="rf-link">
    <div class="rf-head">
      <span class="rf-name">${esc(name)}</span>
      <span class="rf-now ${cls(l.rssi)}">${l.connected ? rfDbm(l.rssi) : 'Not connected'}</span>
    </div>
    <dl class="kv">
      <div><dt>Worst</dt><dd class="mono ${cls(l.worst)}">${rfDbm(l.worst)}</dd></div>
      <div><dt>Average</dt><dd class="mono ${cls(l.avg)}">${rfDbm(l.avg)}</dd></div>
      <div><dt>Dropouts</dt><dd class="mono ${l.disconnects ? 'rf-bad' : ''}">${l.disconnects}</dd></div>
      <div><dt>Last cause</dt><dd class="mono">${esc(reason)}</dd></div>
    </dl>
  </div>`;
}

function onRf(d){
  RfState.lastFrame = performance.now();
  if (currentView() !== 'rf' || !d) return;
  $('#rf-uptime').textContent = hms(d.uptime_s);
  $('#rf-since').textContent  = hms(d.since_reset_s);
  $('#rf-wifi').innerHTML = d.wifi.length
    ? d.wifi.map(c => rfLinkHtml(c.mac, c, RF_WIFI_REASONS, rfWifiClass)).join('')
    : '<p class="dim rf-note">No clients have joined yet.</p>';
  const bleData = !d.ble.connected ? ''
    : d.ble.subscribed ? `<p class="dim rf-note">Receiving data: ${d.ble.notifies} notifications sent.</p>`
    : '<p class="dim rf-note">Connected, but the app has not subscribed, so it gets no data. Connect from inside the app, not from the phone\'s Bluetooth settings.</p>';
  $('#rf-ble').innerHTML = d.ble.enabled
    ? rfLinkHtml('Bluetooth', d.ble, RF_BLE_REASONS, () => '') + bleData
    : '<p class="dim rf-note">Bluetooth is switched off on the Device tab.</p>';
  if (!RfState.streamSaving) $('#rf-stream').checked = d.stream.enabled;
  $('#rf-stream-lines').textContent = d.stream.lines ? d.stream.lines + ' lines sent' : '';
  $('#rf-stream-note').hidden = !d.stream.stopped_by_nmea;
}

async function rfLoad(){
  try { onRf(await api('GET', '/api/rf')); } catch(_){ /* next tick retries */ }
}
function rfStartWatch(){
  if (RfState.timer) return;
  rfLoad();
  RfState.timer = setInterval(() => {
    if (performance.now() - RfState.lastFrame > 2500) rfLoad();
  }, 2000);
}
function rfStopWatch(){
  clearInterval(RfState.timer);
  RfState.timer = null;
}

/* CHARGE PORT — fed by both /api/status (10 s poll) and the /ws status
   topic. `c` is the "charge" object; absent on firmware that predates it,
   which keeps the card hidden. The switch mirrors the stored user setting
   (user_on) except while a POST is in flight. */
let chargeSaving = false;
function renderCharge(c){
  if (!c) return;
  const row = $('#d-charge-row');
  if (row) row.hidden = !c.control;  // no EN line (V3.1 and older): read-only
  const en = $('#d-charge-enabled');
  if (en && !chargeSaving) en.checked = !!c.user_on;
  const set = (id, v) => { const e = $('#'+id); if (e) e.textContent = v; };
  set('chg-state',
      !c.control     ? 'On (not switchable on this board)' :
      c.on && c.no_output ? 'On — but no output voltage (hardware?)' :
      c.on           ? 'On' :
      c.host_off     ? 'Off — USB host attached (PROG)' :
      c.brownout_off ? 'Paused — supply too weak (bridge restarted), retrying' :
      c.backoff      ? 'Paused — short / overload, retrying' :
      c.thermal_off  ? 'Paused — processor hot' :
                       'Off');
  // Fault line + port voltage together tell "phone at the limit" (fine)
  // from a short. Without VBUS sense the bridge can't tell them apart.
  const hasV = typeof c.vbus_v === 'number';
  set('chg-fault',
      !c.sense       ? '—' :
      !c.fault       ? 'OK' :
      c.usb_host     ? 'Low (USB host attached — expected in PROG)' :
      c.at_limit     ? 'At current limit — phone charging' :
      hasV           ? 'Short / overload' :
                       'Fault / at current limit');
  const vRow = $('#chg-vbus-row');
  if (vRow) vRow.hidden = !c.vsense;
  // vbus_v is null while the port is off (a floating USB_VBUS reads
  // anything up to ~5 V when the board is hot), and when the ADC is down.
  set('chg-vbus', hasV ? c.vbus_v.toFixed(2) + ' V' : (c.control && !c.on ? '— (port off)' : '—'));
  set('chg-die', typeof c.die_c === 'number' ? c.die_c.toFixed(1) + ' °C' : '—');
}

function syncBleEnableUi(){
  const en  = $('#d-ble-enabled');
  const inc = $('#d-ble-include-lx');
  if (!en || !inc) return;
  inc.disabled = !en.checked;
  const row = $('#d-ble-include-lx-row');
  if (row) row.style.opacity = en.checked ? '' : '.45';
}

// Show/hide waypoint inputs based on mode + populate library options.
function applyNavModeUI() {
  const mode = (document.querySelector('input[name="nt-mode"]:checked') || {}).value || 'auto';
  const wpSection = $('#nt-wp-section');
  if (wpSection) wpSection.hidden = (mode === 'off');
  setText('nt-mode-help', NT_HELP[mode] || '');
}

function applyCapabilities(){
  if (!capabilities) return;
  $$('[data-cap-check]').forEach(el=>{
    const c = capabilities[el.dataset.key];
    if (!c) return;
    if (!c.supported) el.setAttribute('data-cap','unsupported');
    else el.setAttribute('data-cap','');
  });
  applyFlarmDeviceInfo();
  applyFlarmPrivacyFields();
  applyFlarmPortLabels();
  renderSettingsSummaries();
}

/* On Classic FLARM the single data port is configured via the bare PFLAC
   keys (NMEAOUT, BAUD); on PowerFLARM each port is suffixed (NMEAOUT1/2,
   BAUD1/2). The DP1 card always uses the same JS handlers and capability
   gating, but the labels read better when they reflect the device class —
   "FLARM data port" reads cleaner on Classic, where there isn't a "port 2"
   to disambiguate against. */
function applyFlarmPortLabels(){
  if (!capabilities) return;
  const hasDp2 = capabilities.NMEAOUT2 && capabilities.NMEAOUT2.supported;
  const title = document.getElementById('dp1-title');
  if (title) title.textContent = hasDp2 ? 'FLARM data port 1' : 'FLARM data port';
  // The labels below show the PFLAC key; drop the old "ones digit" note.
  const baudKey  = document.getElementById('dp1-baud-key');
  const nmeaKey  = document.getElementById('dp1-nmeaout-key');
  const pflauKey = document.getElementById('dp1-pflau-key');
  if (baudKey)  baudKey.textContent  = hasDp2 ? 'BAUD1' : 'BAUD';
  if (nmeaKey)  nmeaKey.textContent  = hasDp2 ? 'NMEAOUT1' : 'NMEAOUT';
  if (pflauKey) pflauKey.textContent = hasDp2 ? 'PCASPFLAU1' : 'PCASPFLAU';
  // The DP1 PCAS-PFLAU toggle needs three-way gating:
  //   1. No PCAS hardware at all (Classic FLARM, no SSR/ADS-B module per
  //      FTD-014 §3.2.2): hide the toggle entirely. Showing it greyed
  //      with "not supported" misleads — Classic doesn't lack the per-
  //      port form, it lacks the entire PCAS subsystem. Use PCASRANGE
  //      as the proxy for "has PCAS hardware" (same gate the PCAS card
  //      itself uses).
  //   2. PCAS hardware + DP2 exists (PowerFLARM/PowerMouse): bind to
  //      PCASPFLAU1, the port-specific form.
  //   3. PCAS hardware + no DP2 (single-port SSR-equipped device): bind
  //      to bare PCASPFLAU, which configures whichever port the command
  //      arrives on.
  const dp1PflauInput = document.getElementById('u1-pcas-pflau');
  const dp1PflauLabel = dp1PflauInput && dp1PflauInput.closest('label.switch');
  if (dp1PflauLabel) {
    const hasPcas = capabilities.PCASRANGE && capabilities.PCASRANGE.supported;
    if (!hasPcas) {
      // Hide entirely — no PCAS subsystem on this device.
      dp1PflauLabel.style.display = 'none';
    } else {
      dp1PflauLabel.style.display = '';
      const dp1Key = hasDp2 ? 'PCASPFLAU1' : 'PCASPFLAU';
      dp1PflauLabel.dataset.key = dp1Key;
      const cap = capabilities[dp1Key];
      dp1PflauLabel.dataset.cap = (cap && cap.supported) ? '' : 'unsupported';
    }
  }
}

/* Pre-fill the Privacy card (ICAO override, stealth, no-track) from the
   capabilities snapshot so the page is "live" the moment it loads — pilots
   shouldn't have to click "Read current" just to see what their FLARM is
   already configured to. The cap snapshot is hydrated from NVS in <500 ms
   on warm boots, so this happens before the user can scroll.
   Side effect: clobbers any edits the user made before capabilities arrived.
   Today applyCapabilities only runs once per page load, so safe. */
function applyFlarmPrivacyFields(){
  if (!capabilities) return;
  if (SaveBar.dirty('flarmcfg').length) return;   // never overwrite unapplied edits
  const v = (k) => (capabilities[k] && capabilities[k].supported) ? (capabilities[k].value || '') : '';
  // ICAO: FLARM answers "FFFFFF" (or "0xFFFFFF") per FTD-014 §3.1.1 when
  // no override is set. Treat that as empty so the placeholder + the
  // "no override set" hint stay visible.
  const id_raw = v('ID').replace(/^0x/i, '');
  const idEl   = document.getElementById('p-icao');
  const hintEl = document.getElementById('p-icao-hint');
  if (idEl) {
    if (id_raw && id_raw.toUpperCase() !== 'FFFFFF') {
      idEl.value = id_raw.toUpperCase();
      if (hintEl) hintEl.hidden = true;
    } else {
      idEl.value = '';
      if (hintEl) hintEl.hidden = false;
    }
  }
  // PRIV / NOTRACK: 0|1 per FTD-014 §3.1.7 / §3.1.8.
  const setSwitch = (id, key) => {
    const el = document.getElementById(id);
    if (!el) return;
    const val = v(key);
    if (val) el.checked = (val === '1' || val.toLowerCase() === 'true');
  };
  setSwitch('p-priv',    'PRIV');
  setSwitch('p-notrack', 'NOTRACK');
  const cf = v('CFLAGS');
  if (cf !== '') { const el = $('#p-comp'); if (el) el.checked = !!((parseInt(cf, 10) || 0) & 0x2); }
  SaveBar.rebase('flarmcfg');
}

/* Populate the FLARM "Device" card on the FLARM view from the same
   capabilities snapshot that drives data-cap-check. Read-only. Rows whose
   keys came back unsupported are hidden so a Classic FLARM doesn't show
   blank dashes for PowerFLARM-only fields. */
function applyFlarmDeviceInfo(){
  if (!capabilities) return;
  const v = (k) => (capabilities[k] && capabilities[k].supported) ? (capabilities[k].value || '') : '';
  const setRow = (rowId, valId, val) => {
    const row = document.getElementById(rowId);
    const dd  = document.getElementById(valId);
    if (!row || !dd) return;
    if (val) { dd.textContent = val; row.style.display = ''; }
    else     { row.style.display = 'none'; }
  };
  // Prefer DEVTYPE (e.g. "Atom UAV", "PowerFLARM Fusion") for the user-facing
  // label; fall back to HWVER (a bare "3.0") on devices that don't expose it.
  setRow('fdi-row-model',     'fdi-model',      v('DEVTYPE') || v('HWVER'));
  // Firmware: SWVER alone unless a BUILD number is also present. SWEXP
  // (firmware expiry) is appended inline rather than getting its own row,
  // because (a) Classic FLARMs don't return it and a conditionally hidden
  // row would shift the .kv grid parity and break column dividers; (b)
  // expires-on date is naturally read alongside the version anyway.
  const sw = v('SWVER'), bld = v('BUILD'), exp = v('SWEXP');
  let fw = '';
  if (sw) {
    fw = bld ? sw + ' (build ' + bld + ')' : sw;
    if (exp) fw += ' · expires ' + exp;
  }
  setRow('fdi-row-firmware',  'fdi-firmware',   fw);
  setRow('fdi-row-serial',    'fdi-serial',     v('SER'));
  setRow('fdi-row-region',    'fdi-region',     v('REGION'));
  // RADIOID per FTD-014 §4.1.10: "<type>,<id-hex>" e.g. "1,A832ED". Pilots
  // recognise the hex; the leading type rarely matters in the cockpit.
  const rid = v('RADIOID');
  if (rid) {
    const parts = rid.split(',');
    setRow('fdi-row-radio-id', 'fdi-radio-id', parts.length > 1 ? parts[1] : rid);
  } else {
    setRow('fdi-row-radio-id', 'fdi-radio-id', '');
  }
  // CAP per FTD-014 §4.1.11: semicolon-list, e.g. "OBST;IGC;SD;BARO". Render
  // verbatim — these tokens already match what FlarmCfg shows.
  setRow('fdi-row-features',  'fdi-features',   v('CAP'));
  // OBSTDB per FTD-014 §4.1.12 sample: "1,1,alps20110919_,28.09.2011"
  // (status,version,name,date). Show "<name> (<date>)" with the FLARM's
  // trailing underscore stripped. When name AND date are both empty (e.g.
  // FLARM responds "1,3,,") that's "no DB loaded" — show "none" regardless
  // of the leading status / version flags. Always show the row so the
  // pilot can see it's been queried; spans full width so the date string
  // doesn't truncate when present.
  const ob = v('OBSTDB');
  let obDisplay = 'none';
  if (ob) {
    const parts = ob.split(',');
    const name = (parts[2] || '').replace(/_$/, '');
    const date = (parts[3] || '');
    if (name && date)      obDisplay = name + ' (' + date + ')';
    else if (name)         obDisplay = name;
    // else leave as 'none' — empty name+date means no DB loaded.
  }
  setRow('fdi-row-obst', 'fdi-obst', obDisplay);
}

/* FLIGHTS */
async function scanFlights(){
  const btn = $('#btn-scan-flights');
  const list = $('#flights-list');
  list.innerHTML = '<li class="empty"><div class="empty-hint">Reading the flight list…</div></li>';
  // Two distinct error paths from the bridge:
  //   503 — FLARM is silent on UART1 (send_503_if_flarm_offline). Don't
  //         retry; the cable's unplugged or the FLARM is dead. Surface
  //         "FLARM not detected" and return.
  //   409 — FLARM is busy mid-session (e.g. session manager mid-reboot
  //         after a recently-closed bincom). Retry once after 5 s; the
  //         second attempt usually wins.
  const fetchWithRetry = async () => {
    try { return await api('GET',withPage('/api/flights')); }
    catch (e) {
      const msg = e.message || '';
      if (/HTTP 503/.test(msg)) { e.flarm_offline = true; throw e; }
      if (!/HTTP 409/.test(msg)) throw e;
      list.innerHTML = '<li class="empty"><div class="empty-hint">The FLARM is busy; trying again…</div></li>';
      await new Promise(r => setTimeout(r, 5000));
      return api('GET',withPage('/api/flights'));
    }
  };
  await withLoading(btn, async () => {
  try{
    const flights = await fetchWithRetry();
    FlightList = flights;
    $('#flights-count').textContent = flights.length;
    if (!flights.length){ list.innerHTML = '<li class="empty"><div class="empty-hint">No flights on this FLARM.</div></li>'; return;}
    list.innerHTML = '';
    flights.forEach(f=>{
      const li = document.createElement('li');
      li.className = 'flight';
      const isNew = FlightsDot.landedAt && f.date === new Date().toISOString().slice(0, 10);
      li.innerHTML = `
        <label class="fl-pick-wrap">
          <input type="checkbox" class="fl-pick" data-idx="${f.index}" aria-label="Select flight ${f.index}">
          <span class="row-main">
            <b>${esc(flightDateLabel(f.date))} · ${esc(String(f.start).slice(0, 5))}${isNew ? ' <span class="tag new">New</span>' : ''}</b>
            <span class="row-sub">${esc(durationLabel(f.duration))} · #${String(f.index).padStart(2,'0')}</span>
          </span>
        </label>
        <span class="flight-actions">
          <button class="btn tiny" type="button" data-act="dl" data-idx="${f.index}">Save</button>
          <button class="btn tiny" type="button" data-act="sd" data-idx="${f.index}"
                  title="${_sdStatus.mounted ? 'Save to the SD card' : 'No SD card'}"
                  ${_sdStatus.mounted ? '' : 'disabled'}>To SD</button>
        </span>`;
      li.querySelector('[data-act="dl"]').addEventListener('click', () => pullIGC(f));
      li.querySelector('[data-act="sd"]').addEventListener('click', () => saveIGCToSD(f));
      li.querySelector('.fl-pick').addEventListener('change', updateFlightsBulkBar);
      list.appendChild(li);
    });
    $('#flights-bulk').hidden = !flights.length;
    $('#flights-archive-row').hidden = !flights.length;
    updateFlightsBulkBar();
    sessionActive(true);
  }catch(e){
    list.innerHTML = e.flarm_offline
      ? '<li class="empty"><div class="empty-hint">No FLARM data. Check the FLARM cable and try again.</div></li>'
      : '<li class="empty"><div class="empty-hint">The FLARM did not answer. Check the cable and try again.</div></li>';
  }
  });
}
/* IGC download progress modal.
   Real 0-100% progress comes from FLARM's GETIGCDATA payload byte (same
   byte XCSoar reads) and is broadcast to the portal over /ws as a
   {topic:"archive"} message by ws_server's broadcaster task. The WS path
   sidesteps the single-threaded httpd worker that's busy streaming the
   IGC body, so progress frames keep arriving during the download. */
let dlAbort = null;
/* Sets the title and subtitle every time. onArchiveProgress rewrites the
   subtitle as "File N of M", which used to delete the #dl-idx span, so a
   single-flight download after a multi-flight one threw before it started. */
function dlShow(sub, title){
  $('#dl-title').textContent = title || 'Reading the flight…';
  $('#dl-modal .sub').textContent = sub;
  $('#dl-pct').textContent = '0';
  $('#dl-bar-fill').style.width = '0%';
  $('#dl-modal').classList.add('on');
}
async function dlCancelClick(){
  if (dlAbort) try{ dlAbort.abort(); }catch(_){}
  // Explicit session close so the FLARM returns to NMEA rather than waiting
  // out the 5-min hold_ms watchdog after a cancelled download.
  try{ await api('POST',withPage('/api/session/close')); }catch(_){}
  sessionActive(false);
  dlHide();
}
function dlUpdate(pct){
  const clamped = Math.max(0, Math.min(100, Math.round(pct)));
  $('#dl-pct').textContent = String(clamped);
  $('#dl-bar-fill').style.width = clamped + '%';
}
function dlHide(){
  $('#dl-modal').classList.remove('on');
}


/* FLARM session banner: shown after scan/download so the pilot knows the
   bridge is still holding bincom and can close it explicitly. */
function sessionActive(on){
  $('#session-banner').classList.toggle('on', !!on);
}
async function sessionCloseClick(){
  try{
    await api('POST','/api/session/close');
    say('FLARM session closed','ok');
  }catch(e){ say('Close failed','err'); }
  sessionActive(false);
}

/* The phone's WiFi sign-in window (iOS captive sheet, Android captive-portal
   app) is a cut-down browser that cannot save a downloaded file. A download
   started there runs the whole FLARM transfer and then goes nowhere (bench
   2026-11-10). iOS: its user agent has no "Safari/" token. Android: the
   sign-in app is a WebView ("; wv)"). Other in-app WebViews match too, and
   those cannot save files either, so the warning still fits. */
function inCaptiveWindow(){
  const ua = navigator.userAgent || '';
  const ios = /iPhone|iPad|iPod/.test(ua) && !/Safari\//.test(ua);
  const androidWv = /Android/.test(ua) && /; wv\)/.test(ua);
  return ios || androidWv;
}
async function okToSaveFiles(){
  if (!inCaptiveWindow()) return true;
  return openConfirm({
    title: 'This window cannot save files',
    body: 'You are in the phone’s WiFi sign-in window. Close it, stay ' +
          'connected to the bridge, and open http://192.168.4.1 in Safari or ' +
          'Chrome to save files.',
    okLabel: 'Try anyway'});
}

/* Hand one file to the browser's download. The object URL lives for a
   minute: iOS Safari reads it only after the pilot answers its "Download?"
   prompt, so revoking it after 2 s could lose the file. */
function saveBlob(blob, name){
  const url = URL.createObjectURL(blob);
  const a = document.createElement('a');
  a.href = url; a.download = name;
  document.body.appendChild(a); a.click(); a.remove();
  setTimeout(()=>URL.revokeObjectURL(url), 60000);
}

/* Uncompressed (stored) ZIP of [{name, bytes: Uint8Array}]. IGC is text that
   would compress well, but a stored zip needs no library and every phone's
   file manager opens it. ASCII names only, which the bridge's IGC names are. */
const _crcTable = (() => {
  const t = new Uint32Array(256);
  for (let n = 0; n < 256; n++){
    let c = n;
    for (let k = 0; k < 8; k++) c = (c & 1) ? (0xEDB88320 ^ (c >>> 1)) : (c >>> 1);
    t[n] = c >>> 0;
  }
  return t;
})();
function crc32(u8){
  let c = 0xFFFFFFFF;
  for (let i = 0; i < u8.length; i++) c = _crcTable[(c ^ u8[i]) & 0xFF] ^ (c >>> 8);
  return (c ^ 0xFFFFFFFF) >>> 0;
}
function buildZip(files){
  const now = new Date();
  const dosTime = (now.getHours() << 11) | (now.getMinutes() << 5) | (now.getSeconds() >> 1);
  const dosDate = ((now.getFullYear() - 1980) << 9) | ((now.getMonth() + 1) << 5) | now.getDate();
  const enc = new TextEncoder();
  const chunks = [], central = [];
  let offset = 0;
  for (const f of files){
    const name = enc.encode(f.name);
    const crc = crc32(f.bytes), size = f.bytes.length;
    const lh = new DataView(new ArrayBuffer(30));
    lh.setUint32(0, 0x04034b50, true);   // local file header
    lh.setUint16(4, 20, true);           // version needed
    lh.setUint16(6, 0, true);            // flags
    lh.setUint16(8, 0, true);            // method: stored
    lh.setUint16(10, dosTime, true);
    lh.setUint16(12, dosDate, true);
    lh.setUint32(14, crc, true);
    lh.setUint32(18, size, true);
    lh.setUint32(22, size, true);
    lh.setUint16(26, name.length, true);
    lh.setUint16(28, 0, true);
    chunks.push(lh.buffer, name, f.bytes);
    const ch = new DataView(new ArrayBuffer(46));
    ch.setUint32(0, 0x02014b50, true);   // central directory header
    ch.setUint16(4, 20, true);           // version made by
    ch.setUint16(6, 20, true);           // version needed
    ch.setUint16(8, 0, true);
    ch.setUint16(10, 0, true);
    ch.setUint16(12, dosTime, true);
    ch.setUint16(14, dosDate, true);
    ch.setUint32(16, crc, true);
    ch.setUint32(20, size, true);
    ch.setUint32(24, size, true);
    ch.setUint16(28, name.length, true);
    // extra, comment, disk, internal attrs, external attrs: all 0
    ch.setUint32(42, offset, true);
    central.push(ch.buffer, name);
    offset += 30 + name.length + size;
  }
  const cdSize = central.reduce((s, c) => s + c.byteLength, 0);
  const end = new DataView(new ArrayBuffer(22));
  end.setUint32(0, 0x06054b50, true);    // end of central directory
  end.setUint16(8, files.length, true);
  end.setUint16(10, files.length, true);
  end.setUint32(12, cdSize, true);
  end.setUint32(16, offset, true);
  return new Blob([...chunks, ...central, end.buffer], {type: 'application/zip'});
}
// "2026-11-08-flights.zip", or "2026-11-01_2026-11-08-flights.zip" for a range.
function zipNameFor(files){
  const days = files.map(f => (/^\d{4}-\d{2}-\d{2}/.exec(f.name) || [''])[0])
                    .filter(Boolean).sort();
  if (!days.length) return 'flights.zip';
  const a = days[0], b = days[days.length - 1];
  return (a === b ? a : `${a}_${b}`) + '-flights.zip';
}

/* After a multi-flight read: a browser saves only one file per tap (iOS
   Safari and Chrome drop the rest of a burst), and the tap that started the
   read is minutes old by the time the FLARM is done. So the files wait here
   and every Save is its own tap. */
function openSavesModal(files, requested){
  const dlg = $('#saves-modal');
  const list = $('#saves-list');
  $('#saves-title').textContent = `${files.length} flight${files.length === 1 ? '' : 's'} ready`;
  $('#saves-text').textContent = files.length < requested
    ? `${requested - files.length} of the ${requested} selected flights could not be read.`
    : 'Save them all as one zip, or one by one.';
  list.innerHTML = '';
  files.forEach(f => {
    const li = document.createElement('li');
    const name = document.createElement('span');
    name.className = 'nm';
    name.textContent = f.name;
    const size = document.createElement('span');
    size.className = 'sz';
    size.textContent = `${Math.max(1, Math.round(f.bytes.length / 1024))} kB`;
    const b = document.createElement('button');
    b.type = 'button'; b.className = 'btn tiny'; b.textContent = 'Save';
    b.addEventListener('click', () => {
      saveBlob(new Blob([f.bytes], {type: 'application/octet-stream'}), f.name);
      b.textContent = 'Saved ✓';
    });
    li.append(name, size, b);
    list.appendChild(li);
  });
  const zipBtn = $('#saves-zip');
  zipBtn.textContent = 'Save all (.zip)';
  zipBtn.onclick = () => {
    const name = zipNameFor(files);
    saveBlob(buildZip(files), name);
    zipBtn.textContent = 'Saved ✓';
    say('Saved ' + name, 'ok');
  };
  $('#saves-done').onclick = () => dlg.close();
  dlg.showModal();
}

async function pullIGC(f){
  if (!await okToSaveFiles()) return;
  dlShow('Flight ' + String(f.index).padStart(2,'0'));
  dlAbort = new AbortController();
  try{
    // Pass the FLIGHT's own date (from FlightInfo.date) so the server can
    // build the FAI long-form filename (YYYY-MM-DD-MMM-NNN-NN.igc, where
    // MMM/NNN come from the file's IGC A-record) tagged with the day the
    // flight happened, not today's GPS fix.
    const dq = flightQuery(f);
    const r = await fetch(withPage('/api/flights/'+f.index + dq), { signal: dlAbort.signal });
    if (!r.ok) throw new Error('HTTP '+r.status);
    const blob = await r.blob();
    // The bridge names the file after the IGC convention
    // (YYYY-MM-DD-MMM-SSS-NN.igc) in Content-Disposition; keep that name.
    const cd = r.headers.get('Content-Disposition') || '';
    const named = /filename="?([^";]+)"?/.exec(cd);
    const fname = named ? named[1] : `flight-${String(f.index).padStart(2,'0')}-${f.date}.igc`;
    saveBlob(blob, fname);
    say('Saved ' + fname, 'ok');
    dlUpdate(100);
    setTimeout(dlHide, 500);
    sessionActive(true);
  }catch(e){
    if (e.name === 'AbortError') {
      say('Download cancelled','err');
    } else {
      say('Pull failed','err');
    }
    dlHide();
  } finally {
    dlAbort = null;
  }
}

/* POST /api/flights/<idx> — runs the bincom session and writes only to SD,
   no IGC bytes over Wi-Fi. Progress is broadcast over the existing /ws
   `archive` topic so the IGC progress modal animates exactly like a
   browser-side download. Sequential clicks: the 30 s session hold means
   subsequent saves reuse the same FLARM session. */
async function saveIGCToSD(f){
  if (!_sdStatus.mounted) { say('No SD card mounted','err'); return; }
  // Show the same progress modal as the to-device download. The firmware's
  // POST /api/flights/<idx> handler bumps the WS `archive` topic the same
  // way the GET handler does (see flight_to_sd_handler), and onArchiveProgress
  // drives dlUpdate / dlHide off those frames. Previously this function
  // skipped dlShow() so the bar was emitting frames into a hidden modal.
  dlShow('Flight ' + String(f.index).padStart(2,'0'), 'Saving the flight to SD…');
  try {
    // ?date= → flight's own day in the saved filename (see pullIGC for
    // rationale). Without it the server falls back to the legacy
    // uptime-stamped name rather than today's GPS fix.
    const dq = flightQuery(f);
    const r = await api('POST',withPage('/api/flights/' + f.index + dq));
    if (r && r.ok) {
      say(`Saved ${r.filename} (${(r.bytes/1024).toFixed(0)} kB)`, 'ok');
      dlUpdate(100);
      setTimeout(dlHide, 500);
      // Refresh the SD list so the new file shows up in the SD storage view.
      await sdListIgc();
      await loadSdStatus();
      sessionActive(true);
    } else {
      say(`To-SD failed: ${(r && r.error) || 'unknown'}`, 'err');
      dlHide();
    }
  } catch (e) {
    say('To-SD failed','err');
    dlHide();
  }
}

/* Multi-flight archive download (POST /api/archive). Streams every picked
   flight in one bincom session → one FLARM reboot at the end, rather than
   one reboot per file. Response is multipart/mixed; we split it in the
   browser and hand each part to the download plumbing. */
function getSelectedFlightIndices(){
  return Array.from(document.querySelectorAll('#flights-list .fl-pick:checked'))
              .map(el => Number(el.dataset.idx))
              .filter(n => Number.isFinite(n));
}
function updateFlightsBulkBar(){
  const n = getSelectedFlightIndices().length;
  $('#flights-selected-count').textContent = n;
  const b = $('#btn-flights-archive');
  b.disabled = n === 0;
  b.textContent = n > 1 ? `Save ${n} flights` : n === 1 ? 'Save 1 flight' : 'Save selected';
}
// "Today", "Yesterday", or "Sat 8 Nov" for a flight date (YYYY-MM-DD).
function flightDateLabel(iso){
  const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(iso || '');
  if (!m) return iso || '—';
  const day = new Date(+m[1], +m[2] - 1, +m[3]);
  const today = new Date(); today.setHours(0, 0, 0, 0);
  const diff = Math.round((today - day) / 86400000);
  if (diff === 0) return 'Today';
  if (diff === 1) return 'Yesterday';
  const opts = { weekday: 'short', day: 'numeric', month: 'short' };
  if (day.getFullYear() !== today.getFullYear()) opts.year = 'numeric';
  return day.toLocaleDateString('en-GB', opts);
}
// "04:32:10" → "4 h 32 min".
function durationLabel(hms){
  const m = /^(\d+):(\d{2})(?::(\d{2}))?$/.exec(hms || '');
  if (!m) return hms || '';
  const h = +m[1], min = +m[2];
  return h ? `${h} h ${String(min).padStart(2, '0')} min` : `${min} min`;
}
function setAllFlightChecks(on){
  document.querySelectorAll('#flights-list .fl-pick').forEach(el => { el.checked = on; });
  updateFlightsBulkBar();
}

// Parse a multipart/mixed blob into per-part { headers, body } objects. We
// do this manually because fetch() hands us one Blob — browsers don't know
// multipart/mixed natively.
async function parseMultipart(buf, boundary){
  const needle = new TextEncoder().encode('--' + boundary);
  const u8 = new Uint8Array(buf);
  const parts = [];
  let i = 0;
  function findBoundary(from){
    for (let j = from; j <= u8.length - needle.length; j++){
      let hit = true;
      for (let k = 0; k < needle.length; k++){
        if (u8[j+k] !== needle[k]) { hit = false; break; }
      }
      if (hit) return j;
    }
    return -1;
  }
  i = findBoundary(0);
  if (i < 0) return parts;
  i += needle.length;
  while (i < u8.length){
    // Skip \r\n after boundary
    if (u8[i] === 0x0D && u8[i+1] === 0x0A) i += 2;
    // After boundary may come "--" terminator
    if (u8[i] === 0x2D && u8[i+1] === 0x2D) break;
    // Headers end at \r\n\r\n
    let hdrEnd = i;
    while (hdrEnd < u8.length - 3){
      if (u8[hdrEnd] === 0x0D && u8[hdrEnd+1] === 0x0A &&
          u8[hdrEnd+2] === 0x0D && u8[hdrEnd+3] === 0x0A) break;
      hdrEnd++;
    }
    const headerText = new TextDecoder().decode(u8.subarray(i, hdrEnd));
    const headers = {};
    headerText.split(/\r\n/).forEach(line => {
      const idx = line.indexOf(':');
      if (idx > 0) headers[line.slice(0, idx).trim().toLowerCase()] = line.slice(idx+1).trim();
    });
    const bodyStart = hdrEnd + 4;
    const next = findBoundary(bodyStart);
    if (next < 0) break;
    // Body ends at next boundary minus the trailing \r\n we inserted.
    let bodyEnd = next;
    if (bodyEnd >= 2 && u8[bodyEnd-2] === 0x0D && u8[bodyEnd-1] === 0x0A) bodyEnd -= 2;
    parts.push({
      headers,
      body: u8.slice(bodyStart, bodyEnd),
    });
    i = next + needle.length;
  }
  return parts;
}

async function downloadArchive(indices){
  if (!await okToSaveFiles()) return;
  dlShow(indices.length > 1 ? `File 1 of ${indices.length}` : 'Flight ' + String(indices[0]).padStart(2,'0'),
         indices.length > 1 ? `Reading ${indices.length} flights…` : 'Reading the flight…');
  dlAbort = new AbortController();
  try{
    // Parallel `dates` / `nn` arrays carry each flight's own date and flight
    // of the day (from FlightList, set by the scan) for the file names.
    const picked = indices.map(i => FlightList.find(fl => fl.index === i) || null);
    const dates = picked.map(f => (f && f.date) ? f.date : '');
    const nn = picked.map(f => flightOfDay(f));
    const r = await fetch(withPage('/api/archive'), {
      method: 'POST',
      headers: {'Content-Type': 'application/json'},
      body: JSON.stringify({indices, dates, nn}),
      signal: dlAbort.signal,
    });
    if (!r.ok) throw new Error('HTTP '+r.status);
    const ct = r.headers.get('content-type') || '';
    const m = ct.match(/boundary=([^;\s]+)/);
    if (!m) throw new Error('missing multipart boundary');
    const buf = await r.arrayBuffer();
    const parts = await parseMultipart(buf, m[1]);
    const files = [];
    const seen = new Set();
    parts.forEach(p => {
      if (!p.body || p.body.length === 0) return;
      const disp = p.headers['content-disposition'] || '';
      const fnameMatch = disp.match(/filename="([^"]+)"/);
      const base = fnameMatch ? fnameMatch[1] : `flight_${files.length + 1}.igc`;
      // Names go into one zip, so they must be unique there.
      let fname = base;
      for (let k = 2; seen.has(fname); k++) fname = base.replace(/(\.igc)?$/i, `_${k}$1`);
      seen.add(fname);
      files.push({name: fname, bytes: p.body});
    });
    dlUpdate(100);
    dlHide();
    sessionActive(true);
    if (!files.length) { say('No flight could be read', 'err'); return; }
    // One flight asked, one flight read: a browser lets one download through
    // without a fresh tap, so save it straight away as before.
    if (indices.length === 1 && files.length === 1) {
      saveBlob(new Blob([files[0].bytes], {type: 'application/octet-stream'}), files[0].name);
      say('Saved ' + files[0].name, 'ok');
      return;
    }
    if (files.length < indices.length)
      say(`Read ${files.length} of ${indices.length} flights`, 'err');
    openSavesModal(files, indices.length);
  }catch(e){
    if (e.name === 'AbortError') say('Archive cancelled','err');
    else say('Archive failed','err');
    dlHide();
  } finally {
    dlAbort = null;
  }
}

/* TASK waypoints */
let pilots = [], waypoints = [], aircraft = {reg:'',type:'',compid:'',cls:''};
let tasks = [];          // task library — loaded from /api/tasks (Phase 6d)
let recentTask = null;   // {name, waypoints} or null — from /api/recent-task
// Default to empty so the editor renders its empty-state hint until the
// pilot adds a row or picks a saved task. The previous seed referenced
// MOCK_STATE waypoint IDs (w1..w3) that don't exist on real devices,
// which made the first row appear blank after every Remove.
let taskWPs = [];

function libraryName(id){ const w = waypoints.find(x=>x.id===id); return w?w.name:''; }

// Resolve a taskWP row's coordinates against the current waypoints[] for
// distance maths. Library rows look up by name (id is unstable across
// devices); manual rows use whatever the pilot typed. Falls through to
// {ok:false} for under-filled rows so the caller can show "—" instead of
// nonsense numbers.
function rowCoords(w){
  if (!w) return { ok: false };
  if (w.mode === 'library'){
    const lib = wpByName(w.name);
    if (lib) return { lat: lib.lat, lon: lib.lon, ok: true };
    if (Number.isFinite(w.lat) && Number.isFinite(w.lon))
      return { lat: w.lat, lon: w.lon, ok: true };
    return { ok: false };
  }
  if (!w.name || !Number.isFinite(w.lat) || !Number.isFinite(w.lon))
    return { ok: false };
  return { lat: w.lat, lon: w.lon, ok: true };
}

function refreshTaskTotal(){
  const el = $('#task-total');
  if (!el) return;
  const n = taskWPs.length;
  if (n < 2) { el.textContent = n ? '1 point' : '—'; return; }
  let total = 0;
  for (let i = 1; i < n; ++i) {
    const a = rowCoords(taskWPs[i-1]);
    const b = rowCoords(taskWPs[i]);
    if (!a.ok || !b.ok) continue;
    total += haversineKm(a.lat, a.lon, b.lat, b.lon);
  }
  const legs = n - 1;
  el.textContent = `${Math.round(total)} km · ${legs} leg${legs === 1 ? '' : 's'}`;
}

function renderWPRows(){
  const host = $('#wp-rows'); host.innerHTML = '';
  if (!taskWPs.length){
    host.innerHTML = '<div class="stl-empty">No waypoints yet. Pick a saved task above or tap + Waypoint.</div>';
    refreshTaskTotal();
    return;
  }
  taskWPs.forEach((w,i)=>{
    const role = i===0?'Start':(i===taskWPs.length-1?'Finish':'Turnpoint '+i);
    // Per-row leg display: distance to the next row, or a "closes loop"
    // hint on the last row when it matches the first.
    let legHtml = '';
    const isLast = (i === taskWPs.length - 1);
    if (!isLast){
      const here = rowCoords(w);
      const next = rowCoords(taskWPs[i+1]);
      const km   = (here.ok && next.ok) ? Math.round(haversineKm(here.lat, here.lon, next.lat, next.lon)) : null;
      legHtml = `<div class="wp-leg">${km != null ? km + ' km' : '—'} to the next point</div>`;
    } else if (taskWPs.length >= 3 && taskWPs[0].name && w.name === taskWPs[0].name){
      const here  = rowCoords(w);
      const start = rowCoords(taskWPs[0]);
      const km    = (here.ok && start.ok) ? Math.round(haversineKm(here.lat, here.lon, start.lat, start.lon)) : null;
      legHtml = `<div class="wp-leg">${km != null ? km + ' km' : '—'} closes the loop</div>`;
    }
    const row = document.createElement('div');
    row.className = 'wp-row';
    row.innerHTML = `
      <div class="wp-head">
        <div class="wp-tag"><span class="idx">${String(i+1).padStart(2,'0')}</span>${role}</div>
        <div class="wp-mode" role="tablist">
          <button type="button" aria-pressed="${w.mode==='library'}" data-m="library">From library</button>
          <button type="button" aria-pressed="${w.mode==='manual'}" data-m="manual">Manual</button>
        </div>
      </div>
      ${ w.mode==='library' ? `
        <div class="typeahead">
          <input type="search" class="wp-ta" autocomplete="off" placeholder="Search waypoints" aria-label="Waypoint ${i+1}" value="${esc(w.name || libraryName(w.id))}">
          <ul class="typeahead-menu" hidden></ul>
        </div>
      ` : `
        <div class="grid cols-3 tight">
          <label class="field"><span class="lab">Name</span><input type="text" class="wp-name" value="${esc(w.name||'')}"></label>
          <label class="field"><span class="lab">Latitude</span><input type="number" class="wp-lat" step="0.00001" inputmode="decimal" value="${w.lat??''}"></label>
          <label class="field"><span class="lab">Longitude</span><input type="number" class="wp-lon" step="0.00001" inputmode="decimal" value="${w.lon??''}"></label>
        </div>
      `}
      ${legHtml}
      <div class="wp-actions">
        <button type="button" class="btn tiny wp-up" aria-label="Move up">↑</button>
        <button type="button" class="btn tiny wp-dn" aria-label="Move down">↓</button>
        <button type="button" class="btn tiny wp-rm">Remove</button>
      </div>`;
    row.querySelectorAll('.wp-mode button').forEach(b=>{
      b.addEventListener('click',()=>{
        w.mode = b.dataset.m;
        if (w.mode==='manual' && !w.name && w.id){
          const lib = waypoints.find(x=>x.id===w.id);
          if (lib){ w.name=lib.name; w.lat=lib.lat; w.lon=lib.lon; }
        }
        renderWPRows();
      });
    });
    if (w.mode==='library'){
      const input = row.querySelector('.wp-ta');
      const menu = row.querySelector('.typeahead-menu');
      attachTypeahead(input, menu, ()=>waypoints, pick=>{
        w.id=pick.id; w.name=pick.name; w.lat=pick.lat; w.lon=pick.lon;
        input.value=pick.name;
        renderWPRows();  // refresh leg distances + total now that this row resolves
      }, it=>`<span>${esc(it.name)}</span><small>${fmtLat(it.lat)}, ${fmtLon(it.lon)}</small>`);
      // Keep w in sync with typed text. Without this, the user can edit
      // the visible text after a previous library pick and the state
      // (id/lat/lon) silently keeps the old entry — Send/Preview then
      // emit the previous waypoint while the input shows the new name.
      // On exact case-insensitive name match: snap state to that library
      // entry. Otherwise: clear lat/lon so the row is "unresolved" and
      // pre-flight validation refuses the send with a clear message.
      input.addEventListener('input', () => {
        const typed = input.value.trim();
        const match = waypoints.find(x => x.name.toLowerCase() === typed.toLowerCase());
        if (match){
          w.id = match.id; w.name = match.name; w.lat = match.lat; w.lon = match.lon;
        } else {
          w.id = null; w.name = typed; w.lat = NaN; w.lon = NaN;
        }
      });
    } else {
      row.querySelector('.wp-name').addEventListener('input',e=>{ w.name=e.target.value;});
      row.querySelector('.wp-lat').addEventListener('input',e=>{ w.lat=parseFloat(e.target.value)||0; refreshTaskTotal(); });
      row.querySelector('.wp-lon').addEventListener('input',e=>{ w.lon=parseFloat(e.target.value)||0; refreshTaskTotal(); });
    }
    row.querySelector('.wp-up').addEventListener('click',()=>{ if(i>0){const t=taskWPs[i-1];taskWPs[i-1]=taskWPs[i];taskWPs[i]=t;renderWPRows();}});
    row.querySelector('.wp-dn').addEventListener('click',()=>{ if(i<taskWPs.length-1){const t=taskWPs[i+1];taskWPs[i+1]=taskWPs[i];taskWPs[i]=t;renderWPRows();}});
    row.querySelector('.wp-rm').addEventListener('click',()=>{taskWPs.splice(i,1); renderWPRows();});
    host.appendChild(row);
  });
  refreshTaskTotal();
}

function attachTypeahead(input, menu, source, onPick, renderItem, matchAgainst){
  // matchAgainst(item) -> string is optional. When provided we filter on
  // its return value instead of `item.name`; tasks pass `name + waypoint
  // chain` so typing a waypoint name surfaces every task that contains it.
  let items=[], sel=-1;
  function haystack(it){
    return (matchAgainst ? matchAgainst(it) : it.name || '').toLowerCase();
  }
  function render(q){
    const all = source();
    const lower = q.trim().toLowerCase();
    items = !lower ? all.slice(0,20) : all.filter(x=>haystack(x).includes(lower)).slice(0,20);
    if (!items.length){ menu.hidden=true; return; }
    menu.innerHTML = items.map((it,i)=>`<li data-i="${i}" aria-selected="${i===sel}">${renderItem(it)}</li>`).join('');
    menu.hidden = false;
  }
  input.addEventListener('focus',()=>{ sel=-1; render(input.value);});
  input.addEventListener('input',()=>{ sel=-1; render(input.value);});
  input.addEventListener('keydown',e=>{
    if (menu.hidden) return;
    if (e.key==='ArrowDown'){ sel=Math.min(items.length-1,sel+1); render(input.value); e.preventDefault();}
    else if (e.key==='ArrowUp'){ sel=Math.max(0,sel-1); render(input.value); e.preventDefault();}
    else if (e.key==='Enter' && sel>=0){ onPick(items[sel]); menu.hidden=true; e.preventDefault();}
    else if (e.key==='Escape'){ menu.hidden=true;}
  });
  input.addEventListener('blur',()=>{ setTimeout(()=>{menu.hidden=true;},140);});
  menu.addEventListener('mousedown',e=>{
    const li = e.target.closest('li'); if (!li) return;
    onPick(items[+li.dataset.i]); menu.hidden=true; e.preventDefault();
  });
}

function wirePilotTypeahead(){
  // Attach the library typeahead directly to the PIC + Co-pilot inputs.
  // Picking a name fills only that field; the other input is independent.
  const renderRow = p => `<span>${esc(p.name)}</span>`;
  const pic = $('#f-pilot');
  if (pic) attachTypeahead(pic, $('#pilot-menu'), ()=>pilots, p => {
    pic.value = p.name;
  }, renderRow);
  const copil = $('#f-copil');
  if (copil) attachTypeahead(copil, $('#copil-menu'), ()=>pilots, p => {
    copil.value = p.name;
  }, renderRow);
}

function nmeaSum(line){
  let c=0; for (let i=1;i<line.length;i++) c ^= line.charCodeAt(i);
  return c.toString(16).toUpperCase().padStart(2,'0');
}
function buildPFLAC(){
  const out = [];
  const put = (k,v)=>{ if (capabilities && capabilities[k] && !capabilities[k].supported) return; out.push(`$PFLAC,S,${k},${v}`);};
  put('PILOT', $('#f-pilot').value);
  put('COPIL', $('#f-copil').value);
  put('GLIDERTYPE', $('#f-gtype').value);
  put('GLIDERID', $('#f-greg').value);
  put('COMPID', $('#f-compid').value);
  put('COMPCLASS', $('#f-compclass').value);
  out.push('$PFLAC,S,NEWTASK,'+($('#f-taskname').value||'TASK'));
  // Trust the row's resolved coords + name. Library entries don't reliably
  // carry stable `id` fields (the .cup importer drops them), so the old
  // `find(x => x.id === w.id)` path was returning null whenever a library
  // entry had `id===undefined` — which silently coincided with whichever
  // entry the find happened to return first. Both library and manual rows
  // now go through the same code: if the row has valid name + lat + lon,
  // it ships; otherwise it's skipped (and pre-flight surfaced the gap to
  // the pilot before getting here).
  taskWPs.forEach(w=>{
    if (!w.name || !Number.isFinite(w.lat) || !Number.isFinite(w.lon)) return;
    out.push(`$PFLAC,S,ADDWP,${dmsLat(w.lat)},${dmsLon(w.lon)},${w.name}`);
  });
  return out.map(line=>line+'*'+nmeaSum(line)).join('\r\n');
}

/* PILOTS */
let plFilter = '';
function renderPilots(){
  const host = $('#pilots-rows'); host.innerHTML = '';
  $('#pilots-n').textContent = pilots.length;
  const pidx = $('#pilots-n-idx'); if (pidx) pidx.textContent = pilots.length;
  const q = plFilter.trim().toLowerCase();
  const list = !q ? pilots : pilots.filter(p => (p.name||'').toLowerCase().includes(q));
  if (!list.length){
    host.innerHTML = `<div class="empty">No pilots${q?` match “${esc(plFilter)}”`:''}.</div>`; return;
  }
  list.forEach(p => {
    const i = pilots.indexOf(p);
    const row = document.createElement('div');
    row.className = 'pilot-row';
    row.innerHTML = `
      <input type="text" value="${esc(p.name)}" placeholder="Pilot name" aria-label="Pilot name">
      <button class="pilot-rm" type="button" aria-label="Remove pilot" title="Remove">×</button>`;
    const input = row.querySelector('input');
    input.addEventListener('input', ()=>{ p.name = input.value; });
    row.querySelector('.pilot-rm').addEventListener('click', ()=>{ pilots.splice(i,1); renderPilots(); });
    host.appendChild(row);
  });
}

/* WAYPOINTS library */
let wpFilter='';
function renderWaypoints(){
  const host = $('#wp-rows-list'); host.innerHTML = '';
  $('#wp-n').textContent = waypoints.length;
  const widx = $('#wp-n-idx'); if (widx) widx.textContent = waypoints.length;
  const q = wpFilter.trim().toLowerCase();
  const list = !q ? waypoints : waypoints.filter(w=>(w.name||'').toLowerCase().includes(q));
  if (!list.length){
    host.innerHTML = `<div class="empty">No waypoints${q?` match “${esc(wpFilter)}”`:''}.</div>`; return;
  }
  list.forEach(w=>{
    const i = waypoints.indexOf(w);
    const rc = document.createElement('div'); rc.className='rc';
    rc.innerHTML = `
      <div class="rc-grid wp">
        <label><span class="rc-mobile-lab">Name</span><input type="text" value="${esc(w.name)}" data-k="name"></label>
        <label><span class="rc-mobile-lab">Lat</span><input type="number" step="0.00001" value="${w.lat}" data-k="lat"></label>
        <label><span class="rc-mobile-lab">Lon</span><input type="number" step="0.00001" value="${w.lon}" data-k="lon"></label>
        <label><span class="rc-mobile-lab">Elev m</span><input type="number" step="1" value="${w.elev??''}" data-k="elev"></label>
      </div>
      <div class="rc-foot"><button class="btn tiny" type="button" data-rm="${i}">Remove</button></div>`;
    rc.querySelectorAll('input').forEach(inp=>inp.addEventListener('input',()=>{
      const k=inp.dataset.k; w[k] = (k==='name') ? inp.value : parseFloat(inp.value);
    }));
    rc.querySelector('[data-rm]').addEventListener('click',()=>{ waypoints.splice(i,1); renderWaypoints();});
    host.appendChild(rc);
  });
}

/* IMPORT parsers */
let importStaged = null;
function parseImport(fmt, text){
  const items=[], errors=[]; let skipped=0;
  try{
    if (fmt==='csv'){
      text.split(/\r?\n/).forEach((line,i)=>{
        line=line.trim(); if (!line||line.startsWith('#')) return;
        const parts = splitCSV(line);
        if (parts.length<3){ errors.push(`L${i+1}: too few columns`); return; }
        const [name,lat,lon,elev]=parts;
        const la=parseFloat(lat), lo=parseFloat(lon);
        if (isNaN(la)||isNaN(lo)){ errors.push(`L${i+1}: bad coords`); return;}
        items.push({id:'n'+(items.length+Date.now()), name, lat:la, lon:lo, elev: elev?parseFloat(elev):undefined});
      });
    } else if (fmt==='gpx'){
      const doc = new DOMParser().parseFromString(text,'application/xml');
      if (doc.getElementsByTagName('parsererror').length) throw new Error('XML parse error');
      for (const w of doc.getElementsByTagName('wpt')){
        const la=parseFloat(w.getAttribute('lat')), lo=parseFloat(w.getAttribute('lon'));
        const name = w.getElementsByTagName('name')[0]?.textContent?.trim() || 'WPT';
        const ele = parseFloat(w.getElementsByTagName('ele')[0]?.textContent);
        if (isNaN(la)||isNaN(lo)){ skipped++; continue;}
        items.push({id:'g'+(items.length+Date.now()), name, lat:la, lon:lo, elev: isNaN(ele)?undefined:ele});
      }
    } else if (fmt==='cup'){
      const lines=text.split(/\r?\n/); let started=false;
      lines.forEach((raw,i)=>{
        const line=raw.trim(); if (!line||line.startsWith('*')) return;
        if (!started){ started=true; if (/^name\b/i.test(line)) return;}
        if (/^-+related|^-+tasks/i.test(line)){ started=false; return;}
        const parts=splitCSV(line);
        if (parts.length<5){ skipped++; return;}
        const name = parts[0].replace(/^"|"$/g,'');
        const la = cupLat(parts[3]), lo = cupLon(parts[4]);
        if (la==null||lo==null){ errors.push(`L${i+1}: bad lat/lon`); return;}
        const elev = parseFloat(parts[5]);
        items.push({id:'c'+(items.length+Date.now()), name, lat:la, lon:lo, elev:isNaN(elev)?undefined:elev});
      });
    }
  }catch(e){ errors.push('Parse error: '+e.message);}
  return { items, errors, skipped };
}
function splitCSV(line){
  const out=[]; let cur='', q=false;
  for (const c of line){
    if (c==='"'){ q=!q; continue;}
    if (c===',' && !q){ out.push(cur); cur=''; continue;}
    cur+=c;
  }
  out.push(cur);
  return out.map(s=>s.trim());
}
function cupLat(s){ const m=s.match(/^(\d{2})(\d{2}\.\d+)([NS])$/i); if(!m) return null; let v=parseInt(m[1])+parseFloat(m[2])/60; if (m[3].toUpperCase()==='S') v=-v; return v;}
function cupLon(s){ const m=s.match(/^(\d{3})(\d{2}\.\d+)([EW])$/i); if(!m) return null; let v=parseInt(m[1])+parseFloat(m[2])/60; if (m[3].toUpperCase()==='W') v=-v; return v;}

// The class list is fixed, but the FLARM may hold another text ("18m"). Such a
// value is added as a choice, so a declaration never changes it unasked.
function setCompClass(v){
  const el = $('#f-compclass');
  if (!el || !v) return;
  if (![...el.options].some(o => o.value === v)) {
    const o = document.createElement('option');
    o.textContent = v;
    el.appendChild(o);
  }
  el.value = v;
}

function applyAircraft(){
  const set = (id, v) => { const el = $(id); if (el && v != null) el.value = v; };
  // Primary source: bridge NVS aircraft cache (last value we PUT). Auto-
  // saves on blur via wireAircraft, so a previously-typed registration
  // sticks across reboots.
  set('#f-gtype', aircraft.type);
  set('#f-greg', aircraft.reg);
  set('#f-compid', aircraft.compid);
  setCompClass(aircraft.cls);
  // Fallback: if any field is still empty AND the FLARM has its own value
  // (PFLAC GLIDERTYPE / GLIDERID / COMPID / COMPCLASS), pre-fill from
  // there. Covers two cases: (1) fresh bridge factory reset, NVS cache
  // empty but FLARM still has settings; (2) hot-swap to a different
  // FLARM whose values we want to surface immediately.
  if (capabilities) {
    const v = (k) => (capabilities[k] && capabilities[k].supported) ? (capabilities[k].value || '') : '';
    const fillIfEmpty = (id, key) => {
      const el = $(id);
      if (!el || el.value) return;  // user-typed or cached value wins
      const fv = v(key);
      if (fv) el.value = fv;
    };
    fillIfEmpty('#f-gtype',     'GLIDERTYPE');
    fillIfEmpty('#f-greg',      'GLIDERID');
    fillIfEmpty('#f-compid',    'COMPID');
    // A select is never empty, so "nothing chosen yet" is: no stored class.
    if (!aircraft.cls) setCompClass(v('COMPCLASS'));
  }
  renderAircraftSummary();
}
// The folded aircraft line on Task: "ASW 27" over "F-CMSG · MSG · 15-Metre".
function renderAircraftSummary(){
  const a = readAircraftFromDeclare();
  setText('ac-sum-type', a.type || 'Glider');
  setText('ac-sum-sub', [a.reg, a.compid, a.cls].filter(Boolean).join(' · ') || 'Type, registration, competition ID');
}
function readAircraftFromDeclare(){
  return {
    type: $('#f-gtype').value.trim(),
    reg:  $('#f-greg').value.trim(),
    compid: $('#f-compid').value.trim(),
    cls:  $('#f-compclass').value,
  };
}
async function saveAircraft(next, {silent}={}){
  const changed = ['type','reg','compid','cls'].some(k => (aircraft[k]||'') !== (next[k]||''));
  if (!changed) return false;
  aircraft = {...aircraft, ...next};
  applyAircraft();
  try {
    await api('PUT','/api/aircraft', aircraft);
    if (!silent) say('Aircraft saved','ok');
    return true;
  } catch(e){
    if (!silent) say('Aircraft save failed','err');
    return false;
  }
}
function wireAircraft(){
  // Declare inline fields save on blur
  ['#f-gtype','#f-greg','#f-compid','#f-compclass'].forEach(sel => {
    const el = $(sel); if (!el) return;
    el.addEventListener('input', renderAircraftSummary);
    el.addEventListener('change', () => saveAircraft(readAircraftFromDeclare(), {silent:true}));
  });
}

/* TASK LIBRARY + RECENT TASK (Phase 6d) — pickable saved tasks for the
   Declare view, plus a single-tap "Reuse last" chip backed by the
   /api/recent-task NVS slot. */

async function loadTasks(){
  try { tasks = await api('GET','/api/tasks') || []; }
  catch(e){ tasks = []; }
}

// /api/recent-task answers 204 No Content when nothing is stored. The
// shared api() helper would treat the empty body as a JSON parse error,
// so go through fetch() directly. Mock branch reads the in-memory slot.
async function loadRecentTask(){
  if (MOCK){ recentTask = MOCK_STATE.recent_task ? {...MOCK_STATE.recent_task} : null; return; }
  try {
    const r = await fetch('/api/recent-task');
    if (r.status === 204) { recentTask = null; return; }
    if (!r.ok) { recentTask = null; return; }
    recentTask = await r.json();
  } catch(_){ recentTask = null; }
}

// Great-circle distance in km between two decimal-degree points. Mean-Earth
// radius (6371 km) — accurate enough for picker labels.
function haversineKm(lat1, lon1, lat2, lon2){
  const toRad = d => d * Math.PI / 180;
  const R = 6371;
  const dLat = toRad(lat2 - lat1);
  const dLon = toRad(lon2 - lon1);
  const a = Math.sin(dLat/2)**2 +
            Math.cos(toRad(lat1)) * Math.cos(toRad(lat2)) * Math.sin(dLon/2)**2;
  return 2 * R * Math.asin(Math.min(1, Math.sqrt(a)));
}

function wpByName(name){
  if (!name) return null;
  return waypoints.find(w => w.name === name) || null;
}

// "KILA-VIVA-DALG-KILA"  with "(?)" placeholders for missing waypoints so
// pilots can spot a broken reference at a glance.
function taskChainString(task){
  if (!task || !Array.isArray(task.waypoints)) return '';
  return task.waypoints.map(n => wpByName(n) ? n : '(?)').join('-');
}

function taskDistanceKm(task){
  if (!task || !Array.isArray(task.waypoints)) return 0;
  let total = 0;
  for (let i = 1; i < task.waypoints.length; ++i){
    const a = wpByName(task.waypoints[i-1]);
    const b = wpByName(task.waypoints[i]);
    if (!a || !b) continue;  // skip orphan legs; (?) tokens flag the gap
    total += haversineKm(a.lat, a.lon, b.lat, b.lon);
  }
  return total;
}

function fmtKm(km){ return km > 0 ? Math.round(km) + ' km' : '—'; }

// Generate a sensible task name from the waypoint chain when the pilot
// leaves the field blank. LXNAV / SeeYou pattern: "Start-Finish · NN km".
// Falls back to "Start-Finish" when distance can't be computed (orphan
// waypoints), then to "Task" as a last resort.
function defaultTaskName(wpNames){
  if (!Array.isArray(wpNames) || wpNames.length < 2) return 'Task';
  const first = wpNames[0];
  const last  = wpNames[wpNames.length - 1];
  if (!first || !last) return 'Task';
  const km = taskDistanceKm({ waypoints: wpNames });
  return km > 0 ? `${first}-${last} · ${Math.round(km)} km`
                : `${first}-${last}`;
}

// Replace the Declare task fields with `task`'s contents and re-render.
// Library waypoints are resolved against the current waypoints[] so
// renames in the wp library propagate; a deletion lands as a Manual row
// with empty coords for the pilot to either fix or remove.
function applyTaskToDeclare(task){
  if (!task) return;
  $('#f-taskname').value = task.name || '';
  taskWPs = (task.waypoints || []).map(name => {
    const w = wpByName(name);
    return w ? { mode:'library', id:w.id, name:w.name, lat:w.lat, lon:w.lon }
             : { mode:'manual',  name, lat:0, lon:0 };
  });
  renderWPRows();
}

// Bump a saved task's last_used_us to "now" and persist the new ordering.
// Fire-and-forget — UX is instant; if the PUT fails the next reload loses
// the order update, which is a non-issue.
async function bumpTaskUsage(name){
  const now = Date.now() * 1000;  // microseconds (server-side int64)
  let touched = false;
  tasks = tasks.map(t => {
    if (t.name !== name) return t;
    touched = true;
    return { ...t, last_used_us: now };
  });
  if (!touched) return;
  renderSavedTasksList();
  try { await api('PUT','/api/tasks', tasks); }
  catch(_){ /* non-blocking — order recovers on next user action */ }
}

function refreshTasksCount(){
  const n = (tasks || []).length;
  const a = $('#tasks-n');     if (a) a.textContent = String(n);
  const b = $('#tasks-n-idx'); if (b) b.textContent = String(n);
}

// Sort tasks for display: never-used (last_used_us == 0) drop to the bottom
// alphabetically; previously-used tasks order recents-first. Filter by the
// current search query against name + waypoint chain.
function sortedFilteredTasks(query){
  const q = (query || '').trim().toLowerCase();
  const list = (tasks || []).filter(t => {
    if (!q) return true;
    const hay = (t.name + ' ' + (t.waypoints || []).join(' ')).toLowerCase();
    return hay.includes(q);
  });
  return list.slice().sort((a, b) => {
    const au = a.last_used_us || 0, bu = b.last_used_us || 0;
    if (au !== bu) return bu - au;  // recents-first
    return (a.name || '').localeCompare(b.name || '');
  });
}

// Build a saved-task row element with the supplied action buttons. Used by
// both the Declare-side picker and the Tasks management view so the visual
// styling stays consistent.
function buildTaskRow(t, actionsHtml){
  const km    = fmtKm(taskDistanceKm(t));
  const chain = taskChainString(t) || '(no waypoints)';
  const row = document.createElement('div');
  row.className = 'stl-row';
  row.dataset.taskName = t.name;
  row.innerHTML = `
    <div class="stl-text">
      <div class="stl-name">${esc(t.name)} <span class="row-sub">· ${esc(km)}</span></div>
      <div class="stl-meta">${esc(chain)}</div>
    </div>
    <div class="stl-actions">${actionsHtml}</div>
  `;
  return row;
}

// Declare-side picker: always-visible, recents-first, filtered by the
// search box. Whole row is clickable → Use; trailing → button is purely
// visual affordance (its click bubbles to the row).
function renderSavedTasksList(){
  const host = $('#saved-tasks-list');
  if (!host) return;
  host.innerHTML = '';
  const query = ($('#saved-tasks-search')?.value) || '';
  const list = sortedFilteredTasks(query);
  if (list.length === 0) {
    const empty = document.createElement('div');
    empty.className = 'stl-empty';
    empty.textContent = query ? 'No saved task matches.' : 'No saved tasks yet. Build one below and tap Save as task.';
    host.appendChild(empty);
    return;
  }
  list.forEach(t => {
    const row = buildTaskRow(t, '<span class="chev" aria-hidden="true">›</span>');
    row.addEventListener('click', async () => {
      applyTaskToDeclare(t);
      bumpTaskUsage(t.name);  // fire-and-forget reorder
      say(`Loaded: ${t.name}`, 'ok');
    });
    host.appendChild(row);
  });
}

// Tasks management view (More → Tasks): Use → Reverse → Delete per row.
function renderTasks(){
  refreshTasksCount();
  const host  = $('#tasks-rows');
  const empty = $('#tasks-empty');
  if (!host) return;
  host.innerHTML = '';
  const list = sortedFilteredTasks('');
  if (list.length === 0) {
    if (empty) empty.hidden = false;
    return;
  }
  if (empty) empty.hidden = true;
  list.forEach(t => {
    const actions = `
      <button class="btn tiny" type="button" data-act="use" data-task="${esc(t.name)}">Use</button>
      <button class="btn tiny" type="button" data-act="reverse" data-task="${esc(t.name)}">Reverse</button>
      <button class="btn tiny danger" type="button" data-act="delete" data-task="${esc(t.name)}" aria-label="Delete ${esc(t.name)}">Delete</button>
    `;
    const row = buildTaskRow(t, actions);
    host.appendChild(row);
  });

  // One delegated handler per action — keeps the per-row markup simple.
  host.querySelectorAll('[data-act]').forEach(btn => {
    btn.addEventListener('click', async (ev) => {
      ev.stopPropagation();  // don't trigger any future row-click handler
      const name = btn.dataset.task;
      const t    = tasks.find(x => x.name === name);
      if (!t) return;
      const act = btn.dataset.act;

      if (act === 'use') {
        applyTaskToDeclare(t);
        bumpTaskUsage(name);
        await switchTab('task');
        setTaskPane('decl');
        say(`Loaded: ${name}`, 'ok');
        return;
      }

      if (act === 'reverse') {
        // Build a unique name "X (reverse)" / "X (reverse 2)" / ...
        let revName = `${name} (reverse)`;
        if (tasks.some(x => x.name === revName)) {
          let i = 2;
          while (tasks.some(x => x.name === `${name} (reverse ${i})`)) ++i;
          revName = `${name} (reverse ${i})`;
        }
        const entry = {
          name: revName,
          waypoints: [...t.waypoints].reverse(),
          last_used_us: Date.now() * 1000,
        };
        const next = [...tasks, entry];
        try {
          await api('PUT','/api/tasks', next);
          tasks = next;
          refreshTasksCount();
          renderTasks();
          renderSavedTasksList();
          say(`Reversed → ${revName}`, 'ok');
        } catch(e){ say('Reverse failed', 'err'); }
        return;
      }

      if (act === 'delete') {
        if (!await openConfirm({title:'Delete task?', body:`Delete task "${name}" from the library?`, okLabel:'Delete', danger:true})) return;
        const next = tasks.filter(x => x.name !== name);
        try {
          await api('PUT','/api/tasks', next);
          tasks = next;
          renderTasks();
          renderSavedTasksList();
          say('Task deleted', 'ok');
        } catch(e){ say('Delete failed', 'err'); }
        return;
      }
    });
  });
}

// ─── Tasks import: file or SD. Hoisted to top-level so both wireTasks
// (export-SD handler) and boot() (initial SD probe) can reach them; nesting
// inside wireTasks made refreshSdTasks invisible to boot() and crashed the
// page on load. Backend (PUT /api/tasks) accepts both JSON body and ?sd=<file>.
function tkImpSource(){
  const r = document.querySelector('input[name="tk-imp-source"]:checked');
  return r ? r.value : 'file';
}
function syncTkImpEnable(){
  const src = tkImpSource();
  const f   = document.getElementById('tk-imp-file');
  const sel = document.getElementById('tk-imp-sd-file');
  const btn = document.getElementById('btn-tk-imp-sd-refresh');
  if (f)   f.disabled   = src !== 'file';
  if (sel) sel.disabled = src !== 'sd' || sel.options.length <= 1;
  if (btn) btn.disabled = src !== 'sd';
}
async function refreshSdTasks(){
  const sel = document.getElementById('tk-imp-sd-file');
  if (!sel) return;
  sel.innerHTML = '<option value="">Pick a file</option>';
  const status = document.getElementById('tk-imp-sd-status');
  try {
    const files = await api('GET','/api/sd/tasks');
    if (Array.isArray(files) && files.length){
      for (const f of files){
        const o = document.createElement('option'); o.value = f; o.textContent = f;
        sel.appendChild(o);
      }
      if (status) status.textContent = `(${files.length} file${files.length===1?'':'s'})`;
    } else if (status) {
      status.textContent = '(no task files on SD)';
    }
  } catch(e){
    if (status) status.textContent = '(no SD card)';
  }
  syncTkImpEnable();
}
async function putTasksJson(path, jsonBody){
  if (typeof MOCK !== 'undefined' && MOCK) return mockAPI('PUT', path, jsonBody);
  const opts = { method:'PUT' };
  if (jsonBody !== undefined){
    opts.headers = {'Content-Type':'application/json'};
    opts.body = JSON.stringify(jsonBody);
  }
  const r = await fetch(path, opts);
  if (!r.ok){
    const j = await r.json().catch(()=>({error:'request failed', status:r.status}));
    throw j;
  }
  return r.json();
}

function wireTasks(){
  // Saved-tasks search → re-render the Declare-side list inline. No
  // dropdown, no menu, no focus/blur dance — typing just filters.
  $('#saved-tasks-search')?.addEventListener('input', () => renderSavedTasksList());

  // "Save as task" — adds the current Declare form to the library. When
  // the pilot leaves the name blank we autogen "First-Last · NN km" so a
  // missing name never blocks save.
  $('#btn-save-as-task')?.addEventListener('click', async () => {
    const wpNames = taskWPs.map(w => {
      if (w.mode === 'library') return wpByName(w.name) ? w.name : '';
      return (w.name || '').trim();
    }).filter(n => n);
    if (wpNames.length < 2){ say('Need at least 2 waypoints','err'); return; }
    let name = $('#f-taskname').value.trim();
    if (!name) {
      name = defaultTaskName(wpNames);
      $('#f-taskname').value = name;  // surface the autogen so the pilot sees it
    }
    const exists = tasks.find(t => t.name === name);
    if (exists && !await openConfirm({title:'Overwrite task?', body:`A task named "${name}" is already in the library. Overwrite it?`, okLabel:'Overwrite'})) return;
    const now = Date.now() * 1000;  // microseconds, matches server-side int64
    const entry = { name, waypoints: wpNames, last_used_us: now };
    const next = exists
      ? tasks.map(t => t.name === name ? entry : t)
      : [...tasks, entry];
    try {
      await api('PUT','/api/tasks', next);
      tasks = next;
      refreshTasksCount();
      renderTasks();             // refresh Tasks management view
      renderSavedTasksList();    // refresh the Declare-side list (added in v2)
      say(exists ? 'Task updated' : 'Task saved','ok');
    } catch(e){ saySaveFailed(e); }
  });

  $('#btn-tk-export-pc')?.addEventListener('click', () => {
    window.location.href = '/api/tasks/export';
  });
  $('#btn-tk-export-sd')?.addEventListener('click', async () => {
    try {
      const r = await api('POST','/api/tasks/export?sd=1');
      if (r.ok) {
        say('Exported to SD','ok');
        // Same refresh-after-export pattern as Pilots/Waypoints so the
        // freshly-written file shows up in the import dropdown.
        refreshSdTasks();
      } else {
        say('SD export failed','err');
      }
    } catch(e){ say('SD export failed','err'); }
  });
  $('#btn-tk-export-sd-as')?.addEventListener('click', () =>
    exportSdAs('/api/tasks/export', 'Tasks', refreshSdTasks));

  // Source-radio listener can stay scoped — it only fires inside this view.
  document.querySelectorAll('input[name="tk-imp-source"]').forEach(r =>
    r.addEventListener('change', syncTkImpEnable));
  $('#btn-tk-imp-sd-refresh')?.addEventListener('click', refreshSdTasks);

  $('#btn-tk-import')?.addEventListener('click', async ()=>{
    try {
      let r;
      if (tkImpSource() === 'file'){
        const file = $('#tk-imp-file').files[0];
        if (!file){ say('Pick a file first','err'); return; }
        const text = await file.text();
        let parsed;
        try { parsed = JSON.parse(text); }
        catch(e){ say('Not valid JSON','err'); return; }
        if (!Array.isArray(parsed)){ say('JSON must be an array','err'); return; }
        r = await putTasksJson('/api/tasks', parsed);
      } else {
        const f = $('#tk-imp-sd-file').value;
        if (!f){ say('Pick an SD file','err'); return; }
        r = await putTasksJson('/api/tasks?sd=' + encodeURIComponent(f));
      }
      tasks = await api('GET','/api/tasks');
      renderTasks();
      renderSavedTasksList();
      const n   = r && r.count!=null ? r.count : tasks.length;
      const was = r && r.replaced!=null ? ` (was ${r.replaced})` : '';
      say(`Imported ${n} task${n===1?'':'s'}${was}`,'ok');
      $('#tk-imp-file').value = '';
    } catch(j){
      say(j && j.reason ? `${j.error||'error'}${j.line?` line ${j.line}`:''}: ${j.reason}`
                        : (j && j.error) || 'Import failed','err');
    }
  });
}

/* BOOT */
/* ——— Save bar ———
   One bar for the settings page on screen. A page lists its fields; the bar
   counts those that differ from the values last loaded from the bridge,
   offers Undo, and Apply runs the page's own save. Leaving a page with
   changes asks first (leaveOk). Fields are '#id' or 'radio:<name>'. */
const SaveBar = {
  pages: {},
  define(key, {fields, apply, applyLabel = 'Apply'}){
    const p = this.pages[key] = { fields, apply, applyLabel, base: new Map() };
    for (const f of fields) {
      const els = this._els(f);
      els.forEach(el => {
        el.addEventListener('input',  () => this.update());
        el.addEventListener('change', () => this.update());
      });
    }
    this.rebase(key);
    return p;
  },
  _els(f){
    return f.startsWith('radio:') ? $$(`input[type=radio][name="${f.slice(6)}"]`) : [$(f)].filter(Boolean);
  },
  value(f){
    const els = this._els(f);
    if (!els.length) return undefined;
    if (f.startsWith('radio:')) { const on = els.find(e => e.checked); return on ? on.value : ''; }
    const el = els[0];
    return el.type === 'checkbox' ? el.checked : el.value;
  },
  set(f, v){
    const els = this._els(f);
    if (f.startsWith('radio:')) { els.forEach(e => { e.checked = (e.value === v); }); return els.find(e => e.checked); }
    const el = els[0]; if (!el) return null;
    if (el.type === 'checkbox') el.checked = !!v; else el.value = v;
    return el;
  },
  // Take the current field values as "what the bridge has". Loaders call this
  // after filling a page; Apply calls it after a successful save.
  rebase(key){
    const p = this.pages[key]; if (!p) return;
    p.fields.forEach(f => p.base.set(f, this.value(f)));
    this.update();
  },
  dirty(key){
    const p = this.pages[key]; if (!p) return [];
    return p.fields.filter(f => this.value(f) !== p.base.get(f));
  },
  undo(key){
    const p = this.pages[key]; if (!p) return;
    for (const f of p.fields) {
      if (this.value(f) === p.base.get(f)) continue;
      const el = this.set(f, p.base.get(f));
      // Dependent UI (port role, Goto mode, Bluetooth row) follows 'change'.
      if (el) el.dispatchEvent(new Event('change', {bubbles: true}));
    }
    this.update();
  },
  update(){
    const bar = $('#savebar'); if (!bar) return;
    const key = currentPageKey();
    const p = this.pages[key];
    const n = p ? this.dirty(key).length : 0;
    bar.hidden = n === 0;
    document.body.classList.toggle('has-savebar', n > 0);
    if (!n) return;
    $('#sb-count').textContent = `${n} change${n === 1 ? '' : 's'}`;
    $('#sb-apply').textContent = p.applyLabel;
  },
  async apply(){
    const key = currentPageKey();
    const p = this.pages[key]; if (!p) return;
    const changed = this.dirty(key);
    if (!changed.length) return;
    const btn = $('#sb-apply');
    let ok = false;
    await withLoading(btn, async () => { ok = await p.apply(changed); });
    if (ok) this.rebase(key);
    this.update();
  },
};

/* ——— Portal colours: Phone (follows the phone), Day or Night ———
   Stored per phone. The <head> applies the stored choice before first paint;
   this keeps it in sync and repaints the radar, whose colours come from CSS. */
const Theme = {
  key: 'osb.theme',
  get(){ try { const t = localStorage.getItem(this.key); return t === 'day' || t === 'night' ? t : 'auto'; } catch(_) { return 'auto'; } },
  set(t){
    try { localStorage.setItem(this.key, t); } catch(_){}
    this.apply();
  },
  apply(){
    const t = this.get();
    if (t === 'auto') delete document.documentElement.dataset.theme;
    else document.documentElement.dataset.theme = t;
    RadarColors.stale = true;
    FlarmTraffic.dirty = true;
  },
  label(){ return {auto: 'Phone', day: 'Day', night: 'Night'}[this.get()]; },
};
// Canvas colours, read from the CSS custom properties of the current theme.
const RadarColors = {
  stale: true, c: {},
  get(){
    if (this.stale) {
      const cs = getComputedStyle(document.documentElement);
      const v = n => cs.getPropertyValue(n).trim();
      this.c = {
        bg: v('--surface'), ring: v('--radar-ring'), axis: v('--radar-axis'),
        label: v('--text-2'), ink: v('--text'), ink2: v('--text-2'), stale: v('--text-3'),
        above: v('--t-above'), below: v('--t-below'), level: v('--t-level'),
        warn: v('--a-warn'), alarm: v('--a-alarm'), urgent: v('--a-urgent'),
      };
      this.stale = false;
    }
    return this.c;
  },
};
try {
  matchMedia('(prefers-color-scheme: dark)').addEventListener('change', () => {
    RadarColors.stale = true; FlarmTraffic.dirty = true;
  });
} catch(_){}

/* ——— Radar canvas size ———
   The canvas backing store follows its CSS size times the screen's pixel
   ratio, so lines and labels stay sharp on a phone. Drawing works in CSS px. */
function sizeRadar(){
  const box = document.getElementById('ft-radar-box');
  const c = document.getElementById('ft-radar');
  if (!box || !c) return;
  const css = Math.floor(box.clientWidth);
  if (!css) return;                      // page hidden: sized when shown
  const dpr = Math.min(3, window.devicePixelRatio || 1);
  if (FlarmTraffic.css !== css || FlarmTraffic.dpr !== dpr) {
    c.width = Math.round(css * dpr);
    c.height = Math.round(css * dpr);
    c.style.width = css + 'px';
    c.style.height = css + 'px';
    FlarmTraffic.css = css;
    FlarmTraffic.dpr = dpr;
    FlarmTraffic.dirty = true;
  }
}

/* ——— Nearby list (Traffic) ———
   Every target the radar holds, nearest first, so a pilot can read distances
   and heights without hitting a small symbol. Tapping a row opens the same
   detail sheet as tapping the target. Redrawn at most once a second. */
let _nearbyAt = 0;
function renderNearby(force){
  const now = performance.now();
  if (!force && now - _nearbyAt < 1000) return;
  _nearbyAt = now;
  const ul = document.getElementById('ft-nearby');
  if (!ul) return;
  const rows = [...FlarmTraffic.targets.entries()]
    .map(([id, t]) => ({id, t, d: Math.hypot(t.north, t.east)}))
    .sort((a, b) => a.d - b.d);
  const cnt = document.getElementById('ft-stat');
  if (cnt) cnt.textContent = String(rows.length);
  if (!rows.length) { ul.innerHTML = '<li class="empty-row">No traffic received.</li>'; return; }
  const fresh = t => (now - t.ts) <= FlarmTraffic.freshMs;
  ul.innerHTML = rows.slice(0, 12).map(({id, t, d}) => {
    const ddb = ddbLookup(id);
    const name = (ddb && (ddb.cn || ddb.reg)) || ('ID ' + id);
    const kind = ACFT_TYPE_LABEL[String(t.type || '0').toUpperCase()] || '';
    const model = (ddb && ddb.model) || kind;
    const dist = d >= 1000 ? (d / 1000).toFixed(1) + ' km' : Math.round(d) + ' m';
    const v = t.vert | 0;
    const vTxt = (v > 0 ? '+' : v < 0 ? '−' : '') + Math.abs(v) + ' m';
    const vCls = v > 50 ? 'above' : v < -50 ? 'below' : 'level';
    const climb = Math.abs(t.climb || 0) >= 0.3 ? ` · ${t.climb > 0 ? '↑' : '↓'}${Math.abs(t.climb).toFixed(1)} m/s` : '';
    const lvl = t.alarm | 0;
    return `<li class="${fresh(t) ? '' : 'stale'}${lvl ? ' lvl-' + lvl : ''}" data-id="${esc(id)}" tabindex="0" role="button">
      <span class="row-main"><b>${esc(name)}</b><span class="row-sub">${esc(model)}${climb}</span></span>
      <span class="nb-val"><b>${dist}</b><span class="nb-v ${vCls}">${vTxt}</span></span>
    </li>`;
  }).join('');
}

/* ——— Alarm overlay ———
   While the FLARM reports an alarm, the FLARM display moves into a panel over
   the top of whatever page is open, framed in the alarm colour, with the
   target's name. It moves back to Traffic when the level returns to 0. It is
   a second warning only: it needs the portal open and the screen on, and it
   arrives over Wi-Fi a little after the FLARM's own buzzer. */
// FTD-012 levels: 1 = 15–20 s to impact, 2 = 10–15 s, 3 = 0–10 s.
const ALARM_WORDS = ['', 'Low alarm', 'Important alarm', 'Urgent alarm'];
// The alarm type comes with $PFLAU only. When the display's primary target is
// the same aircraft taken from $PFLAA, use the type its $PFLAU carries.
function alarmTypeOf(primary){
  if (!primary) return 0;
  if (primary.alarmType != null) return primary.alarmType | 0;
  const pf = FlarmTraffic.threat;
  const fresh = pf && performance.now() - pf.ts < 4000;
  return fresh && pf.id && pf.id === primary.id ? pf.alarmType | 0 : 0;
}
function alarmTitle(level, primary){
  const type = alarmTypeOf(primary);
  if (level === 1 && type === 4) return 'Traffic nearby';      // advisory, sent once
  if (type >= 0x10) return 'Alert zone';
  return ALARM_WORDS[level];
}
function alarmTargetName(primary){
  if (!primary) return '';
  const type = alarmTypeOf(primary);
  if (type >= 0x10) return '';
  if (type === 3) return 'Obstacle';
  const t = primary.id ? FlarmTraffic.targets.get(primary.id) : null;
  if (t && String(t.type).toUpperCase() === 'F') return 'Obstacle';
  const ddb = ddbLookup(primary.id);
  const parts = [];
  if (ddb && (ddb.cn || ddb.reg)) parts.push(ddb.cn || ddb.reg);
  if (ddb && ddb.model) parts.push(ddb.model);
  if (!parts.length && primary.id) parts.push('ID ' + primary.id);
  return parts.join(' · ');
}
function setAlarmOverlay(level, primary){
  const ov = document.getElementById('alarm-overlay');
  const banner = document.getElementById('ft-banner');
  if (!ov || !banner) return;
  const on = level >= 1;
  const slot = document.getElementById('ft-banner-slot');
  if (on && ov.hidden) {
    slot.style.minHeight = banner.offsetHeight + 'px';
    document.getElementById('ao-slot').appendChild(banner);
    ov.hidden = false;
    document.body.classList.add('alarm-on');
  } else if (!on && !ov.hidden) {
    slot.appendChild(banner);
    slot.style.minHeight = '';
    ov.hidden = true;
    document.body.classList.remove('alarm-on');
  }
  if (!on) return;
  ov.dataset.level = String(Math.min(3, level));
  document.getElementById('ao-level').textContent = alarmTitle(Math.min(3, level), primary);
  document.getElementById('ao-target').textContent = alarmTargetName(primary);
}

/* ——— Live link picture (Status page and the top-bar chip) ———
   Fed by the /ws status frames (twice a second), the /ws per-port monitor
   lines (for INSTR in/out rates) and the /api/status poll (apps per port). */
const Links = {
  ws: null,            // last /ws status data
  http: null,          // last /api/status body
  bridgeDown: false,   // /api/status failed
  linesPrev: null, ratePrev: 0, flarmRate: 0,
  mon: {0: {rx: [], tx: []}, 1: {rx: [], tx: []}, 2: {rx: [], tx: []}},
};
function noteMonLine(port, dir){
  const m = Links.mon[port]; if (!m) return;
  const a = dir === 'tx' ? m.tx : m.rx;
  const now = performance.now();
  a.push(now);
  while (a.length && now - a[0] > 5000) a.shift();
}
function monRate(port, dir){
  const m = Links.mon[port]; if (!m) return 0;
  const a = dir === 'tx' ? m.tx : m.rx;
  const now = performance.now();
  while (a.length && now - a[0] > 5000) a.shift();
  return a.length / 5;
}
function noteFlarmLines(total){
  const now = performance.now();
  if (Links.linesPrev && now - Links.linesPrev.t >= 1500) {
    const dl = total - Links.linesPrev.n;
    Links.flarmRate = dl >= 0 ? dl / ((now - Links.linesPrev.t) / 1000) : 0;
    Links.linesPrev = {n: total, t: now};
  } else if (!Links.linesPrev) {
    Links.linesPrev = {n: total, t: now};
  }
}
const fmtRate = r => r >= 10 ? Math.round(r) + '/s' : r > 0 ? r.toFixed(1).replace(/\.0$/, '') + '/s' : '0/s';
function linkPicture(){
  const d = (wsFresh() ? Links.ws : null) || Links.http || {};
  const link = Links.bridgeDown ? 'DOWN' : (d.link || 'OFFLINE');
  const out = {link, rows: {}, up: 0, total: 0, apps: 0};
  // FLARM
  const baud = d.flarm && d.flarm.baud > 0 ? d.flarm.baud : 19200;
  out.rows.flarm = {
    up: link === 'NMEA' || link === 'BINCOM',
    state: link === 'NMEA' ? 'Streaming' : link === 'BINCOM' ? 'Download' : link === 'DOWN' ? '—' : 'Offline',
    cls: link === 'NMEA' ? 'ok' : link === 'BINCOM' ? 'warn' : 'bad',
    sub: link === 'NMEA' ? `${baud} baud · ${fmtRate(Links.flarmRate)}` :
         link === 'BINCOM' ? 'Flight download session' : `${baud} baud · nothing received`,
  };
  // GPS (from the FLARM): PFLAU's GPS field when fresh, else the GGA fix.
  const st = FlarmTraffic.status;
  const pfFresh = st && performance.now() - st.ts < 5000;
  const g = d.gps || {};
  // PFLAU <GPS> (FTD-012): 0 no reception, 1 3D fix on the ground, 2 3D fix airborne.
  const fixWord = pfFresh ? (st.gps === 2 ? 'Fix, flying' : st.gps === 1 ? 'Fix' : 'No fix')
                          : (g.fix > 0 ? 'Fix' : 'No fix');
  const gpsUp = out.rows.flarm.up && link !== 'BINCOM' && fixWord !== 'No fix';
  out.rows.gps = {
    up: gpsUp, state: link === 'NMEA' ? fixWord : '—', cls: gpsUp ? 'ok' : link === 'NMEA' ? 'warn' : '',
    sub: link === 'NMEA' && g.sats ? `From the FLARM · ${g.sats} satellites` : 'From the FLARM',
  };
  out.total = 2;
  out.up = (out.rows.flarm.up ? 1 : 0) + (gpsUp ? 1 : 0);
  // Instrument ports
  [1, 2].forEach(i => {
    const p = Array.isArray(portsState) ? portsState[i] : null;
    const key = 'i' + i;
    if (!p || p.role === 0) { out.rows[key] = {up: false, state: 'Off', cls: '', sub: 'Not used', off: true}; return; }
    // Rates come from the /ws monitor lines; without a socket, fall back on
    // the bridge's own "heard in the last 3 s" flag from /api/ports.
    const rx = monRate(i, 'rx'), tx = monRate(i, 'tx');
    const talking = rx > 0 || (!LiveState.ws && !!p.link_live);
    const role = PORT_ROLE_LABELS[p.role] || 'Device';
    out.rows[key] = {
      up: talking, state: talking ? 'Talking' : 'Silent', cls: talking ? 'ok' : 'warn',
      sub: `${role} · ${p.baud || 4800} · in ${fmtRate(rx)} · out ${fmtRate(tx)}`,
    };
    // Too much for the wire: say so here, the advice is on the Ports page.
    if (portOverloaded(i)) {
      out.rows[key].state = 'Overloaded';
      out.rows[key].cls = 'warn';
      out.rows[key].sub = `${role} · ${p.baud || 4800} baud is too slow · some traffic left out`;
    }
    out.total++;
    if (talking) out.up++;
  });
  // Apps: TCP clients per port plus a subscribed Bluetooth app.
  const a = (Links.http && Links.http.apps) || null;
  if (a) {
    const ports = Array.isArray(portsState) ? portsState.map(p => p.tcp_port) : [2000, 8880, 8881];
    const parts = [];
    (a.tcp || []).forEach((n, i) => { if (n > 0) parts.push(`${n} on TCP ${ports[i] || '?'}`); });
    if (a.ble) parts.push('1 on Bluetooth');
    out.apps = (a.tcp || []).reduce((s, n) => s + n, 0) + (a.ble ? 1 : 0);
    out.rows.apps = {state: String(out.apps), cls: out.apps ? 'ok' : '', sub: parts.length ? parts.join(' · ') : 'No app connected'};
  } else {
    out.rows.apps = {state: '—', cls: '', sub: '—'};
  }
  return out;
}
const PORT_ROLE_LABELS = ['Not used', 'Instrument', 'ADS-B out', 'Logger', 'Auto'];

// An instrument port is overloaded when the bridge dropped a line for it in
// the last 20 s: the FLARM sends more than the port's baud rate can carry.
// The bridge keeps position and alarm lines and drops traffic first.
const PORT_OVERLOAD_WINDOW_S = 20;
function portOverloaded(i){
  const t = Links.http && Array.isArray(Links.http.instr_tx) ? Links.http.instr_tx[i - 1] : null;
  return !!t && t.age_s >= 0 && t.age_s <= PORT_OVERLOAD_WINDOW_S;
}
function renderPortOverload(){
  [1, 2].forEach(i => {
    const el = document.getElementById('port-over-' + i);
    if (!el) return;
    const p = Array.isArray(portsState) ? portsState[i] : null;
    const on = !!p && p.role !== 0 && portOverloaded(i);
    el.hidden = !on;
    if (on) {
      el.textContent = `This port cannot keep up at ${p.baud || 4800} baud, so some traffic is left out. `
        + 'Position and alarms still get through. Raise the baud rate if the instrument allows it, or send less to it.';
    }
  });
}

// Top-bar chip: one word for "is everything talking?"; tap opens Status.
function renderLinkChip(pic){
  const chip = $('#s-link'), dot = $('#s-led-link');
  if (!chip || !dot) return;
  let txt, cls;
  if (pic.link === 'DOWN')         { txt = 'No bridge';     cls = 'down'; }
  else if (pic.link === 'OFFLINE') { txt = 'FLARM offline'; cls = 'down'; }
  else if (pic.link === 'BINCOM')  { txt = 'Download';      cls = 'warn'; }
  else if (pic.up === pic.total)   { txt = 'Links OK';      cls = 'ok live'; }
  else                             { txt = `${pic.up} of ${pic.total} links`; cls = 'warn'; }
  chip.textContent = txt;
  dot.className = 'dot ' + cls;
}

function setState(id, row){
  const el = document.getElementById(id); if (!el) return;
  el.textContent = row.state;
  el.className = 'state' + (row.cls ? ' ' + row.cls : '');
}
function setText(id, v){ const el = document.getElementById(id); if (el) el.textContent = v; }

// Initial bearing from point 1 to point 2, degrees true.
function bearingDeg(lat1, lon1, lat2, lon2){
  const r = Math.PI / 180;
  const y = Math.sin((lon2 - lon1) * r) * Math.cos(lat2 * r);
  const x = Math.cos(lat1 * r) * Math.sin(lat2 * r) - Math.sin(lat1 * r) * Math.cos(lat2 * r) * Math.cos((lon2 - lon1) * r);
  return (Math.atan2(y, x) / r + 360) % 360;
}
// The bridge's own Goto, as last loaded or applied.
let navTarget = null;   // {name, lat, lon, active}

function renderStatusPage(){
  const pic = linkPicture();
  renderLinkChip(pic);
  renderPortOverload();
  if (currentView() !== 'status') return;
  const r = pic.rows;
  setState('st-flarm', r.flarm); setText('st-flarm-sub', r.flarm.sub);
  setState('st-gps', r.gps);     setText('st-gps-sub', r.gps.sub);
  setState('st-i1', r.i1);       setText('st-i1-sub', r.i1.sub);
  setState('st-i2', r.i2);       setText('st-i2-sub', r.i2.sub);
  setState('st-apps', r.apps);   setText('st-apps-sub', r.apps.sub);
  const appsTxt = pic.apps === 1 ? '1 app' : `${pic.apps} apps`;
  setText('st-summary', pic.link === 'DOWN' ? 'The bridge does not answer.'
    : `${pic.up} of ${pic.total} links up · ${appsTxt}`);
  // Goto
  const d = (wsFresh() ? Links.ws : null) || Links.http || {};
  const src = (d.rmb && d.rmb.source) || 'none';
  const fwd = Array.isArray(portsState)
    ? portsState.filter(p => p.role === 1 && p.forward_waypoint).map(p => p.name) : [];
  const fwdTxt = fwd.length ? 'sent to ' + fwd.join(' and ') : 'no port sends it';
  let name = 'Not set', sub = 'Nothing is sent', dist = '';
  if (src === 'bridge' && navTarget) {
    name = navTarget.name || 'Bridge waypoint';
    sub = (d.rmb.force_bridge ? 'From the bridge, always' : 'From the bridge') + ' · ' + fwdTxt;
    const g = d.gps || {};
    if (g.fix > 0 && (g.lat || g.lon)) {
      const km = haversineKm(g.lat, g.lon, navTarget.lat, navTarget.lon);
      dist = (km < 10 ? km.toFixed(1) : Math.round(km)) + ' km';
      sub = Math.round(bearingDeg(g.lat, g.lon, navTarget.lat, navTarget.lon)) + '° · ' + sub;
    }
  } else if (src.startsWith('tcp') || src === 'ble') {
    name = 'From an app';
    sub = (src === 'ble' ? 'Over Bluetooth' : 'Over Wi-Fi') + ' · ' + fwdTxt;
  }
  setText('st-goto-name', name); setText('st-goto-sub', sub); setText('st-goto-dist', dist);
  // Bridge
  const h = Links.http || {};
  const c = (Links.ws && Links.ws.charge) || h.charge;
  const row = $('#st-charge-row');
  if (row) row.hidden = !c;
  if (c) {
    const s = chargeState(c);
    setState('st-charge', {state: s.word, cls: s.cls});
    setText('st-charge-sub', 'USB-A' + (typeof c.vbus_v === 'number' ? ' · ' + c.vbus_v.toFixed(2) + ' V' : ''));
    setText('st-temp', typeof c.die_c === 'number' ? Math.round(c.die_c) + ' °C' : '');
  }
  const ver = h.version || '';
  setText('st-dev-sub', [ver, h.uptime_s != null ? 'up ' + upTxt(h.uptime_s) : '', h.wifi_clients != null ? `${h.wifi_clients} on Wi-Fi` : '']
    .filter(Boolean).join(' · '));
}
function upTxt(s){
  s = Math.max(0, s | 0);
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60);
  return h ? `${h} h ${m} min` : `${m} min`;
}
// Charge port in one word, for Status and the Settings list.
function chargeState(c){
  if (!c.control) return {word: 'On', cls: 'ok'};
  if (c.on && c.no_output) return {word: 'No output', cls: 'bad'};
  if (c.on) return {word: 'On', cls: 'ok'};
  if (c.host_off) return {word: 'Off (PROG)', cls: ''};
  if (c.brownout_off) return {word: 'Paused (supply)', cls: 'warn'};
  if (c.backoff) return {word: 'Paused', cls: 'warn'};
  if (c.thermal_off) return {word: 'Paused (hot)', cls: 'warn'};
  return {word: 'Off', cls: ''};
}

/* ——— Settings list summaries ——— */
let deviceConfig = null;  // last GET /api/config
function renderSettingsSummaries(){
  if (Array.isArray(portsState)) {
    setText('set-sum-ports', portsState.map((p, i) => i === 0 ? 'FLARM'
      : p.role === 0 ? `${p.name} off` : `${p.name} ${p.baud || ''}`.trim()).join(' · '));
  }
  const c = deviceConfig;
  if (c && c.wifi && c.wifi.ssid) setText('set-sum-wifi', c.wifi.ssid);
  if (c && c.ble) setText('set-sum-ble', c.ble.enabled ? 'On' + (c.ble.name ? ' · ' + c.ble.name : '') : 'Off');
  if (capabilities) {
    const v = k => (capabilities[k] && capabilities[k].supported) ? (capabilities[k].value || '') : '';
    const model = v('DEVTYPE') || (v('HWVER') ? 'FLARM ' + v('HWVER') : '');
    const parts = [model, v('SWVER') ? 'firmware ' + v('SWVER') : ''].filter(Boolean);
    if (parts.length) setText('set-sum-flarm', parts.join(' · '));
  }
  const s = _sdStatus;
  setText('set-sum-sd', !s.enabled ? 'Not in this build' : !s.present ? 'No card'
    : !s.mounted ? 'Cannot read the card' : `${(s.free_bytes / 1e9).toFixed(1)} GB free`);
  const ch = (Links.ws && Links.ws.charge) || (Links.http && Links.http.charge);
  if (ch) { const st = chargeState(ch); setText('set-sum-charge', st.word); }
  const led = (c && c.leds && c.leds.mode) || '';
  setText('set-sum-display', `${Theme.label()} colours` + (led ? ` · LEDs ${led}` : ''));
  const ver = (Links.http && Links.http.version) || (c && c.firmware && c.firmware.version) || '';
  if (ver) { setText('set-sum-fw', ver); setText('foot-ver', ver); }
}

/* ——— Flights tab dot ———
   After a landing, the Flights tab gets a dot until Flights is opened, so the
   pilot remembers to save the flight. Remembered per landing. */
const FlightsDot = {
  landedAt: 0,
  key: 'osb.flights.seen',
  set(landed, agoS){
    this.landedAt = landed ? Date.now() - (agoS | 0) * 1000 : 0;
    this.render();
  },
  seen(){
    try { localStorage.setItem(this.key, String(Date.now())); } catch(_){}
    this.render();
  },
  render(){
    const dot = $('#flights-dot'); if (!dot) return;
    let seenAt = 0;
    try { seenAt = +localStorage.getItem(this.key) || 0; } catch(_){}
    dot.hidden = !(this.landedAt && seenAt < this.landedAt);
  },
};

/* ——— Settings pages: what each save bar writes ———
   Bridge settings (Ports, Wi-Fi, Bluetooth) go through POST /api/config and
   restart the bridge; FLARM settings go to the FLARM with PFLAC and do not;
   the Goto applies at once. Each apply returns true when the bridge or the
   FLARM took the change, so the bar can forget it. */
const PORT_FIELDS = ['#port-tcp-0',
  ...[1, 2].flatMap(i => ['#port-role-'+i, '#port-baud-'+i, '#port-tcp-'+i, '#port-fw-'+i, '#port-filter-'+i,
                         ...PORT_PASS_KEYS.map(k => '#port-pass-' + k + '-' + i)])];
const FLARM_FIELDS = ['#p-priv','#p-notrack','#p-comp','#p-icao',
  '#p-pcas-range','#p-pcas-vrange','#p-adsb-range','#p-adsb-vrange',
  '#p-adsb-warn','#p-pcas-beep','#p-modes-alt','#p-own-modec',
  '#u1-baud','#u1-nmeaout','#u1-nmeaout-proto','#u1-pcas-pflau',
  '#u-baud','#u-nmeaout','#u-nmeaout-proto','#u-pcas-pflau2'];

const restartBody = 'The bridge restarts to apply this. Apps and this page reconnect after about 10 seconds.';

async function applyPorts(changed){
  const touched = i => changed.some(f => f.endsWith('-' + i));
  const ports = [];
  for (const i of [0, 1, 2]) {
    if (!touched(i)) { ports.push({}); continue; }
    if (i === 0) { ports.push({ index: 0, tcp_port: +$('#port-tcp-0').value }); continue; }
    const role   = +$('#port-role-'+i).value || 0;
    const baud   = +$('#port-baud-'+i).value || 0;
    const filter = +$('#port-filter-'+i).value || 0;
    // FLARM traffic does not fit through a 4800 baud line.
    if (role !== 0 && baud === 4800 && (portPassEffective(i) & PORT_PASS_HEAVY)) {
      say(`INSTR${i}: FLARM traffic needs 9600 baud or more`, 'err');
      return false;
    }
    ports.push({ index: i, role, baud, filter, pass: portPassRead(i),
                 forward_waypoint: !!$('#port-fw-'+i).checked,
                 tcp_port: +$('#port-tcp-'+i).value || 0 });
  }
  // Two ports on one TCP number would leave one of them unreachable.
  const tcp = [0, 1, 2].map(i => +$('#port-tcp-'+i).value).filter((v, i) => i === 0 || +$('#port-role-'+i).value !== 0);
  if (new Set(tcp).size !== tcp.length) { say('Two ports use the same TCP number', 'err'); return false; }
  while (ports.length && !Object.keys(ports[ports.length - 1]).length) ports.pop();
  if (!await openConfirm({title: 'Apply and restart?', body: restartBody, okLabel: 'Apply and restart'})) return false;
  try {
    const r = await api('POST', '/api/config', { ports });
    sayConfigSaved(r);
    reloadPortsAfterSave(r);
    return true;
  } catch(e) { saySaveFailed(e); return false; }
}

async function applyWifi(){
  const ssidEl = $('#d-ssid'), passEl = $('#d-pass');
  clearFieldErrors($('#view-wifi'));
  const ssid = ssidEl.value.trim(), pass = passEl.value;
  if (!ssid || ssid.length > 32) { setFieldError(ssidEl, '1 to 32 characters'); return false; }
  if (pass && (pass.length < 8 || pass.length > 63)) { setFieldError(passEl, '8 to 63 characters'); return false; }
  if (!await openConfirm({title: 'Apply and restart?',
        body: 'The bridge restarts with the new Wi-Fi settings. Join the new network to reach it again.',
        okLabel: 'Apply and restart'})) return false;
  const body = { wifi: { ssid } };
  if (pass) body.wifi.password = pass;   // empty = keep the stored password
  try {
    const r = await api('POST', '/api/config', body);
    sayConfigSaved(r);
    passEl.value = '';
    return true;
  } catch(e) { saySaveFailed(e); return false; }
}

async function applyBle(){
  if (!await openConfirm({title: 'Apply and restart?', body: restartBody, okLabel: 'Apply and restart'})) return false;
  try {
    const r = await api('POST', '/api/config', { ble: {
      enabled: !!$('#d-ble-enabled').checked, include_lx: !!$('#d-ble-include-lx').checked }});
    sayConfigSaved(r);
    return true;
  } catch(e) { saySaveFailed(e); return false; }
}

// FLARM device page: only the changed keys are written.
async function applyFlarm(changed){
  const has = f => changed.includes(f);
  const sup = k => capabilities && capabilities[k] && capabilities[k].supported;
  const composeNmeaOut = (msgs, proto) => String((parseInt(proto, 10) || 0) + (parseInt(msgs, 10) || 0));
  const body = {};
  if (has('#p-priv'))    body.PRIV    = $('#p-priv').checked ? 1 : 0;
  if (has('#p-notrack')) body.NOTRACK = $('#p-notrack').checked ? 1 : 0;
  // Synthetic key: the bridge does the CFLAGS read-modify-write so other bits survive.
  if (has('#p-comp'))    body.competition = !!$('#p-comp').checked;
  if (has('#p-icao')) {
    const id = $('#p-icao').value.trim().toUpperCase();
    if (id && !/^[0-9A-F]{6}$/.test(id)) { setFieldError($('#p-icao'), '6 hex digits, 0–9 and A–F'); return false; }
    if (id) body.ID = id;
    else { say('To remove the ID override, set it on the FLARM itself', 'err'); return false; }
  }
  const num = (f, key) => { if (has(f) && sup(key)) { const v = $(f).value.trim(); if (v !== '') body[key] = v; } };
  num('#p-pcas-range', 'PCASRANGE');   num('#p-pcas-vrange', 'PCASVRANGE');
  num('#p-adsb-range', 'ADSBRANGE');   num('#p-adsb-vrange', 'ADSBVRANGE');
  const sw = (f, key) => { if (has(f) && sup(key)) body[key] = $(f).checked ? 1 : 0; };
  sw('#p-adsb-warn', 'ADSBWARNINGS'); sw('#p-pcas-beep', 'PCASBEEP'); sw('#p-modes-alt', 'MODESALT');
  if (has('#p-own-modec') && sup('OWNMODEC')) body.OWNMODEC = $('#p-own-modec').value;
  // Data port 1: Classic uses NMEAOUT / BAUD, PowerFLARM NMEAOUT1 / BAUD1.
  const dp1 = changed.some(f => f.startsWith('#u1-'));
  if (dp1) {
    const sfx = sup('NMEAOUT1') ? '1' : '';
    body['BAUD' + sfx] = $('#u1-baud').value;
    body['NMEAOUT' + sfx] = composeNmeaOut($('#u1-nmeaout').value, $('#u1-nmeaout-proto').value);
    if (sup('PCASPFLAU' + sfx)) body['PCASPFLAU' + sfx] = $('#u1-pcas-pflau').checked ? 1 : 0;
  }
  if (changed.some(f => /^#u-/.test(f))) {
    body.BAUD2 = $('#u-baud').value;
    body.NMEAOUT2 = composeNmeaOut($('#u-nmeaout').value, $('#u-nmeaout-proto').value);
    if (sup('PCASPFLAU2')) body.PCASPFLAU2 = $('#u-pcas-pflau2').checked ? 1 : 0;
  }
  if (!Object.keys(body).length) { say('Nothing this FLARM supports was changed'); return true; }
  if (dp1 && !await openConfirm({title: 'Change the FLARM data port?',
        body: 'The bridge talks to the FLARM through this port. A baud or sentence setting the bridge cannot read cuts the link until you set it back on the FLARM.',
        okLabel: 'change the port', danger: true, hold: true})) return false;
  try {
    const res = await api('POST', '/api/flarm/settings', body);
    // FTD-014 3.1.1: the ID cannot be changed while moving, and a value in an
    // unassigned hex range returns an error.
    const why = (k, v) => (k === 'ID' && v.error === 'device error')
      ? 'not an assigned ICAO address, or the FLARM is moving' : (v.error || 'failed');
    const failed = Object.entries((res && res.fields) || {})
      .filter(([, v]) => v && v.ok === false).map(([k, v]) => `${k}: ${why(k, v)}`);
    if ((res && res.ok === false) || failed.length) {
      say('The FLARM refused ' + (failed.join('; ') || 'the change'), 'err');
      return false;
    }
    say('Sent to the FLARM', 'ok');
    return true;
  } catch(e) { saySaveFailed(e); return false; }
}

async function applyGoto(){
  const mode = SaveBar.value('radio:nt-mode') || 'auto';
  try {
    if (mode === 'off') {
      await api('POST', '/api/nav/target', { active: false });
      await api('POST', '/api/nav/source', { force_bridge: false });
      if (navTarget) navTarget.active = false;
      say('The bridge sends no Goto; apps do', 'ok');
      return true;
    }
    const name = ($('#nt-name').value || '').trim();
    const lat  = parseFloat($('#nt-lat').value);
    const lon  = parseFloat($('#nt-lon').value);
    if (!name) { say('Give the waypoint a name', 'err'); return false; }
    if (!Number.isFinite(lat) || lat < -90  || lat > 90)  { say('Latitude must be −90 to 90', 'err'); return false; }
    if (!Number.isFinite(lon) || lon < -180 || lon > 180) { say('Longitude must be −180 to 180', 'err'); return false; }
    await api('POST', '/api/nav/target', { name, lat, lon });
    await api('POST', '/api/nav/source', { force_bridge: mode === 'bridge' });
    navTarget = { name, lat, lon, active: true };
    say(mode === 'bridge' ? `Always sending ${name}` : `Goto ${name}; an app's waypoint wins while it sends one`, 'ok');
    renderStatusPage();
    return true;
  } catch(e) { say('Apply failed: ' + (e.detail || e.message || 'unknown'), 'err'); return false; }
}

const NT_HELP = {
  auto:   "An app's waypoint wins while it sends one. Otherwise the bridge sends its own.",
  bridge: 'The bridge always sends the waypoint below, even when an app sends one.',
  off:    'The bridge sends nothing; the Goto comes from your app.',
};

function wireSavePages(){
  SaveBar.define('ports',    { fields: PORT_FIELDS, apply: applyPorts, applyLabel: 'Apply and restart' });
  SaveBar.define('wifi',     { fields: ['#d-ssid', '#d-pass'], apply: applyWifi, applyLabel: 'Apply and restart' });
  SaveBar.define('ble',      { fields: ['#d-ble-enabled', '#d-ble-include-lx'], apply: applyBle, applyLabel: 'Apply and restart' });
  SaveBar.define('flarmcfg', { fields: FLARM_FIELDS, apply: applyFlarm, applyLabel: 'Send to FLARM' });
  SaveBar.define('task:goto',{ fields: ['radio:nt-mode', '#nt-name', '#nt-lat', '#nt-lon'], apply: applyGoto });
  $('#sb-apply').addEventListener('click', () => SaveBar.apply());
  $('#sb-undo').addEventListener('click', () => SaveBar.undo(currentPageKey()));

  // Display: portal colours (this phone) and the bridge's LEDs (applied live).
  $$('input[name="theme"]').forEach(r => {
    r.checked = r.value === Theme.get();
    r.addEventListener('change', () => { if (r.checked) { Theme.set(r.value); renderSettingsSummaries(); } });
  });
  $$('input[name="led-mode"]').forEach(r => r.addEventListener('change', async () => {
    if (!r.checked) return;
    try {
      await api('POST', '/api/config', { leds: { mode: r.value } });
      if (deviceConfig) deviceConfig.leds = { mode: r.value };
      say(`Status LEDs ${r.value}`, 'ok');
    } catch(e) { saySaveFailed(e); loadDeviceConfig(); }
    renderSettingsSummaries();
  }));

  $('#btn-restart').addEventListener('click', async () => {
    if (!await openConfirm({title: 'Restart the bridge?', body: restartBody, okLabel: 'Restart'})) return;
    try {
      await api('POST', '/api/restart');
      say('Restarting…', 'ok');
    } catch(e) {
      say(e.status === 409 ? 'Close the FLARM download session first' : 'Restart failed', 'err');
    }
  });
}

async function boot(){
  $('#foot-mode').textContent = MOCK ? 'preview with made-up data' : 'live';
  wirePorts();
  wireSavePages();

  // Kick off the live WebSocket BEFORE any data fetches. The httpd worker
  // is single-threaded: each /api/* GET serializes, and historically the
  // /ws upgrade queued behind them — pilots saw ~9 s of empty radar after
  // a refresh on the FLARM tab. WS handshake is independent of the data
  // bring-up, so do it first; status and PFLAA start streaming in the
  // background while pilots / waypoints / etc. load.
  wireLive();

  // Flights is the start tab: wire its buttons before the initial loads.
  // They used to be wired after them, and the capability read alone can take
  // ~20 s on a cold boot, so Scan did nothing for that long (bench 2026-11-11).
  $('#btn-scan-flights').addEventListener('click', scanFlights);
  $('#btn-session-close').addEventListener('click', sessionCloseClick);
  $('#dl-cancel').addEventListener('click', dlCancelClick);
  $('#btn-flights-selall').addEventListener('click', ()=>setAllFlightChecks(true));
  $('#btn-flights-selnone').addEventListener('click', ()=>setAllFlightChecks(false));
  $('#btn-flights-archive').addEventListener('click', ()=>{
    const sel = getSelectedFlightIndices();
    if (sel.length === 0) return;
    downloadArchive(sel);
  });

  await Promise.all([
    renderStatus(),
    loadCapabilities(),
    loadDeviceConfig(),
    loadPorts(),
    loadFirmwareInfo(),
    loadSdStatus(),
  ]);
  // /api/status every 3 s while Status is open (app counts, charging),
  // otherwise every 9 s. The /ws frames carry the fast-changing parts.
  let statusTick = 0;
  setInterval(() => {
    if (document.visibilityState === 'hidden') return;
    if (currentView() === 'status' || ++statusTick % 3 === 0) renderStatus();
  }, 3000);
  setInterval(loadSdStatus, 10000);

  try { pilots = await api('GET','/api/pilots'); } catch(e){ pilots = [];}
  try { waypoints = await api('GET','/api/waypoints'); } catch(e){ waypoints = [];}
  try { aircraft = await api('GET','/api/aircraft'); } catch(e){ aircraft = {reg:'',type:'',compid:'',cls:''};}
  await Promise.all([loadTasks(), loadRecentTask()]);
  renderPilots(); renderWaypoints(); renderWPRows();
  wirePilotTypeahead();
  applyAircraft();
  wireAircraft();
  wireTasks();
  renderTasks();
  renderSavedTasksList();
  // If the device has a recent-task NVS slot but the library doesn't
  // contain it (e.g. user declared once without ever tapping Save as
  // task), surface it as a synthetic top-of-list entry so they can
  // re-load it without retyping.
  if (recentTask && recentTask.name && !tasks.some(t => t.name === recentTask.name)) {
    tasks = [{ ...recentTask, last_used_us: Date.now() * 1000 }, ...tasks];
    renderSavedTasksList();
  }

  // Fire-and-forget close when the tab is hidden / user navigates away —
  // mirrors XCSoar closing its TCP on exit. sendBeacon is POST-only and
  // keyed to app/json so the handler matches the live POST route.
  window.addEventListener('pagehide', ()=>{
    try{
      if (navigator.sendBeacon) navigator.sendBeacon(withPage('/api/session/close'));
    }catch(_){}
  });
  $('#btn-add-wp').addEventListener('click',()=>{ taskWPs.push({mode:'library'}); renderWPRows();});
  $('#btn-preview-nmea').addEventListener('click',()=>{
    // Same unresolved-waypoint pre-flight as Send. Preview builds NMEA
    // from `taskWPs` state (not the visible input text), so without this
    // check the preview would silently drop or mis-show waypoints whose
    // typed text doesn't match a library entry.
    const unresolved = taskWPs
      .map((w, i) => ({ w, i }))
      .filter(({w}) => !w.name || !Number.isFinite(w.lat) || !Number.isFinite(w.lon));
    if (unresolved.length){
      const where = unresolved.map(({w, i}) =>
        `WP ${i+1}${w.name ? ` ('${w.name}')` : ''}`).join(', ');
      say(`Not in library: ${where}. Pick from the dropdown or switch to Manual.`, 'err');
      return;
    }
    $('#nmea-out').value = buildPFLAC() || '(nothing to send)';
  });
  $('#btn-readback-decl').addEventListener('click', async (ev)=>{
    const btn = ev.currentTarget;
    await withLoading(btn, async () => {
    // Gate the multi-line TASK readback on CAP containing IGC. Non-IGC
    // Classic FLARM doesn't respond to $PFLAC,R,TASK at all — issuing
    // it would just spend the 2 s collect window for nothing. The
    // existing #rb-task-note carries the fallback message there.
    const capStr = (capabilities && typeof capabilities.CAP === 'object' && capabilities.CAP.value) || '';
    const igcCapable = capStr.toUpperCase().includes('IGC');
    try {
      // Fire identity then task readback SEQUENTIALLY. Earlier code did
      // Promise.all, but both calls compete for the bridge's per-FLARM
      // request mutex — and the router maps "mutex acquisition timed out"
      // to Status::Busy, which surfaces here as a misleading "FLARM busy
      // (IGC download)" toast even when nothing of the sort is happening.
      const s = await api('GET','/api/flarm/settings');
      const decl = igcCapable ? await api('GET','/api/declaration') : null;
      const set = (id, v) => { const el = $('#'+id); if (el) el.textContent = (v == null || v === '') ? '—' : v; };
      // Highlight mismatches against the inputs the pilot sees right now.
      const cmp = (id, expected) => {
        const el = $('#'+id);
        const got = el ? el.textContent : '';
        if (!el) return;
        el.classList.toggle('mismatch', !!(expected && got && got !== expected));
      };
      set('rb-pilot',     s.PILOT);
      set('rb-copil',     s.COPIL);
      set('rb-gtype',     s.GLIDERTYPE);
      set('rb-greg',      s.GLIDERID);
      set('rb-compid',    s.COMPID);
      set('rb-compclass', s.COMPCLASS);
      cmp('rb-pilot',     $('#f-pilot').value.trim());
      cmp('rb-copil',     $('#f-copil').value.trim());
      cmp('rb-gtype',     $('#f-gtype').value.trim());
      cmp('rb-greg',      $('#f-greg').value.trim());
      cmp('rb-compid',    $('#f-compid').value.trim());
      cmp('rb-compclass', $('#f-compclass').value);
      // Render the declared-task block on IGC-capable devices, hide it
      // on non-IGC Classic. The #rb-task-note below handles both cases.
      const block = $('#rb-task-block');
      const list  = $('#rb-task-wps');
      const empty = $('#rb-task-empty');
      const errEl = $('#rb-task-error');
      const note  = $('#rb-task-note');
      if (igcCapable) {
        let cannotReport = false;
        block.hidden = false;
        list.innerHTML = '';
        empty.hidden = true;
        errEl.hidden = true;
        if (decl && decl.ok) {
          $('#rb-task-name').textContent = decl.name || '(unnamed)';
          if (!decl.waypoints || decl.waypoints.length === 0) {
            empty.hidden = false;
          } else {
            for (const wp of decl.waypoints) {
              const li = document.createElement('li');
              const lat = wp.lat.toFixed(5), lon = wp.lon.toFixed(5);
              li.textContent = `${wp.name || '(no name)'} — ${lat}°, ${lon}°`;
              list.appendChild(li);
            }
          }
        } else if (decl) {
          // ok:false branch — surface the underlying status so the pilot
          // knows whether the FLARM is busy, refused, or unreachable.
          $('#rb-task-name').textContent = '—';
          const reason =
            decl.status === 'busy'        ? 'Bridge or FLARM busy — try again in a moment.' :
            decl.status === 'error'       ? `FLARM rejected the read: ${decl.error || 'unknown'}.` :
            decl.status === 'send_failed' ? 'Bridge could not send the read (UART problem).' :
            decl.status === 'empty' || decl.status === 'timeout' ? '' :
            'Unknown read failure.';
          if (reason){ errEl.textContent = reason; errEl.hidden = false; }
          else { cannotReport = true; }
        }
        // No answer at all: a Classic FLARM. Only PowerFLARM can report its
        // task (FTD-014, TASK). Silence does not mean "no task declared".
        block.hidden = cannotReport;
        if (note) note.textContent = cannotReport
          ? 'This FLARM cannot report its task; only a PowerFLARM can. A declaration counts when the FLARM accepted it. Check it in the IGC file after the flight.'
          : 'The task as the FLARM reports it. The IGC file of the flight is the final proof.';
      } else {
        block.hidden = true;
        if (note) note.textContent = 'This FLARM does not report its task. Check it in the IGC file after the flight.';
      }
      $('#decl-readback').hidden = false;
      say('Read back complete', 'ok');
    } catch (e) {
      say('Read back failed: ' + (e.message || 'unknown'), 'err');
    }
    });  // withLoading
  });

  $('#btn-send-decl').addEventListener('click', async (ev)=>{
    const sendBtn = ev.currentTarget;
    await withLoading(sendBtn, async () => {
    // Persist any aircraft edits back to the device as the new default.
    await saveAircraft(readAircraftFromDeclare(), {silent:true});
    // Server expects flat keys (pilot, copilot, glider_type, glider_id,
    // comp_id, comp_class, task_name, waypoints[]). Resolve library
    // waypoints + drop any incomplete row so a half-typed task can't
    // 400 the whole declaration.
    const ac = readAircraftFromDeclare();
    // Pre-flight: list any rows that aren't fully resolved (no name, or
    // non-finite coords). Surface them by 1-based row index so the pilot
    // knows which one to fix. Library-mode rows that haven't been picked
    // yet land here with NaN coords — the row's `name` shows the typed
    // text (if any) so the message is "WP 3 ('Foo')" not just "WP 3".
    const unresolved = taskWPs
      .map((w, i) => ({ w, i }))
      .filter(({w}) => !w.name || !Number.isFinite(w.lat) || !Number.isFinite(w.lon));
    if (unresolved.length){
      const where = unresolved.map(({w, i}) =>
        `WP ${i+1}${w.name ? ` ('${w.name}')` : ''}`).join(', ');
      say(`Not in library: ${where}. Pick from the dropdown or switch to Manual.`, 'err');
      return;
    }
    const wps = taskWPs.map(w => ({ name: w.name, lat: w.lat, lon: w.lon }));
    if (wps.length === 0) {
      say('Pick at least one waypoint for the task','err');
      return;
    }
    // Auto-name when the pilot left the field blank — same logic as
    // Save-as-task. Saves a step for one-off declarations and ensures
    // the recent-task NVS slot has a meaningful label.
    let task_name = $('#f-taskname').value.trim();
    if (!task_name) task_name = defaultTaskName(wps.map(w => w.name));
    const body = {
      pilot:       $('#f-pilot').value.trim(),
      copilot:     $('#f-copil').value.trim(),
      glider_type: ac.type || '',
      glider_id:   ac.reg  || '',
      comp_id:     ac.compid || '',
      comp_class:  ac.cls || '',
      task_name,
      waypoints:   wps,
    };
    try {
      const r = await api('POST','/api/declaration', body);
      // Server returns {steps:[{key,ok,error?}...], ok:bool}. Older code
      // looked for `r.lines` and silently swallowed every per-step failure,
      // so a PILOT timeout would show "Declaration sent" while the FLARM
      // never received the value — the next Read back would then show an
      // empty PILOT. Surface the failing keys explicitly.
      const failed = (r && r.steps || []).filter(x => !x.ok);
      if (failed.length) {
        const where = failed.map(x => `${x.key}: ${x.error || 'unknown'}`).join('; ');
        say(`Sent with ${failed.length} FLARM error${failed.length>1?'s':''} — ${where}`, 'err');
      } else {
        say(r && r.restarted
              ? 'Task declared. The FLARM restarts now to use it; traffic is back in about a minute.'
              : 'Declaration sent', 'ok');
      }
      // Server-side recent-task NVS slot is updated when every PFLAC,S
      // ACKs. Mirror it locally so the saved-tasks list reflects the new
      // recency on the next render. If the declared task isn't in the
      // library yet, also splice it in as a synthetic entry so the pilot
      // can one-tap reuse it without taking the Save-as-task detour.
      const okSteps  = !failed.length;
      const minShape = body.task_name && Array.isArray(body.waypoints) && body.waypoints.length >= 2;
      if (okSteps && minShape) {
        recentTask = {
          name:      body.task_name,
          waypoints: body.waypoints.map(w => w.name),
        };
        if (MOCK) MOCK_STATE.recent_task = {...recentTask};
        const now = Date.now() * 1000;
        const existing = tasks.findIndex(t => t.name === recentTask.name);
        if (existing >= 0) {
          tasks[existing] = { ...tasks[existing], last_used_us: now };
        } else {
          tasks = [{ ...recentTask, last_used_us: now }, ...tasks];
        }
        refreshTasksCount();
        renderSavedTasksList();
      }
    } catch(e) {
      say('Send failed: ' + (e.message || 'unknown'), 'err');
    }
    });  // withLoading
  });

  // Maintenance buttons: each fires CLEAR* via /api/flarm/wipe with a
  // two-step confirm. The "all" variant warns explicitly about the reboot.
  const wireWipe = (btnId, target, title, body) => {
    const el = $('#'+btnId);
    if (!el) return;
    el.addEventListener('click', async () => {
      if (!await openConfirm({title, body: body + '\n\nThis cannot be undone.', okLabel:'Erase', danger:true, confirmWord:'ERASE'})) return;
      el.disabled = true;
      const orig = el.textContent;
      el.textContent = 'Erasing…';
      try {
        const r = await api('POST','/api/flarm/wipe', {target});
        if (r && r.ok) {
          say(r.reboots ? 'Erased — FLARM rebooting (~30 s)' : 'Erased', 'ok');
        } else {
          say('Wipe failed: ' + (r?.error || 'unknown'), 'err');
        }
      } catch (e) {
        say('Wipe failed: ' + (e.message || 'unknown'), 'err');
      } finally {
        el.disabled = false;
        el.textContent = orig;
      }
    });
  };
  wireWipe('btn-wipe-logs', 'logs',
           'Erase all IGC logs',
           'All flight recordings stored on the FLARM will be permanently deleted.');
  wireWipe('btn-wipe-obst', 'obst',
           'Erase obstacle database',
           'The obstacle database will be removed from the FLARM. You can re-flash one later.');
  wireWipe('btn-wipe-all',  'all',
           'Erase all FLARM data',
           'All IGC logs and the obstacle database will be deleted, and the FLARM will reboot (~30 s of silence). You will lose all flight history.');
  // Page-level refresh button in the FLARM view header. Refreshes both the
  // Device card (read-only items via /api/flarm/capabilities — cache-served,
  // fast) and the Privacy card (writable items via /api/flarm/settings —
  // live PFLAC,R per call). Replaces the old card-local "Read current"
  // button so pilots have a single, consistent way to ask "show me what's
  // really on the FLARM right now".
  $('#btn-flarm-refresh')?.addEventListener('click', async ()=>{
    const btn = $('#btn-flarm-refresh');
    if (SaveBar.dirty('flarmcfg').length && !await openConfirm({title: 'Discard changes?',
          body: 'Reading from the FLARM replaces the changes you have not sent yet.', okLabel: 'Read anyway', danger: true})) return;
    const orig = btn.textContent;
    btn.disabled = true; btn.textContent = 'Reading…';
    let okCaps = false, okSettings = false;
    try {
      // Re-pull capabilities with force=1 to bypass the bridge's RAM cache
      // and trigger a fresh PFLAC sweep (~10 s on Classic). Without force=1
      // the bridge would happily return its cached snapshot, which is the
      // *previous* FLARM if the pilot has hot-swapped.
      capabilities = await api('GET','/api/flarm/capabilities?force=1');
      applyCapabilities();
      okCaps = true;
    } catch(e) { /* fall through, surface in toast below */ }
    try {
      const s = await api('GET','/api/flarm/settings');
      if ('PRIV'    in s) $('#p-priv').checked    = (String(s.PRIV)    === '1');
      if ('NOTRACK' in s) $('#p-notrack').checked = (String(s.NOTRACK) === '1');
      const hint = $('#p-icao-hint');
      if ('ID' in s) {
        const id = String(s.ID || '').trim().replace(/^0x/i, '').toUpperCase();
        const unset = (id === '' || id === 'FFFFFF');
        $('#p-icao').value = unset ? '' : id;
        if (hint) hint.hidden = !unset;
      } else if (hint) {
        hint.hidden = true;
      }
      // CFLAGS: bit 1 = competition mode (FTD-014 §3.1.17). Other bits are
      // displayed read-only via the spec — we don't expose them in the UI.
      if ('CFLAGS' in s) {
        const cf = parseInt(String(s.CFLAGS), 10) || 0;
        const compEl = $('#p-comp');
        if (compEl) compEl.checked = !!(cf & 0x2);
      }
      // PCAS / ADS-B fields. Empty / unset values keep the placeholders.
      const setNum = (id, key) => { if (key in s && $('#'+id)) $('#'+id).value = String(s[key] ?? ''); };
      const setSw  = (id, key) => { if (key in s && $('#'+id)) $('#'+id).checked = (String(s[key]) === '1'); };
      const setSel = (id, key) => { if (key in s && $('#'+id)) $('#'+id).value = String(s[key] ?? ''); };
      setNum('p-pcas-range',  'PCASRANGE');
      setNum('p-pcas-vrange', 'PCASVRANGE');
      setNum('p-adsb-range',  'ADSBRANGE');
      setNum('p-adsb-vrange', 'ADSBVRANGE');
      setSw ('p-adsb-warn',   'ADSBWARNINGS');
      setSw ('p-pcas-beep',   'PCASBEEP');
      // PCASPFLAU is per-port (DP1/DP2 cards) — no general toggle to pre-fill.
      setSw ('p-modes-alt',   'MODESALT');
      setSel('p-own-modec',   'OWNMODEC');
      // NMEAOUT2: split spec-encoded value into messages (ones) + protocol
      // version (tens). Tens digit is one of {0,4,6,7,8,9} per §3.1.2.
      if ('NMEAOUT2' in s) {
        const n     = parseInt(String(s.NMEAOUT2), 10) || 0;
        const ones  = n % 10;
        const tens  = Math.floor(n / 10) * 10;     // snap to 0/40/60/...
        const m     = $('#u-nmeaout');
        const p     = $('#u-nmeaout-proto');
        if (m) m.value = String(ones);
        if (p) p.value = String(tens);
      }
      // BAUD/NMEAOUT round-trip — both ports. The select options use the
      // FTD-014 §3.1.3 enum values (0-7) so a direct value assignment is
      // safe. NMEAOUT splits into ones (msg type) + tens (protocol version).
      const splitNmeaOut = (raw) => {
        const n = parseInt(String(raw ?? ''), 10) || 0;
        return { ones: String(n % 10), tens: String(Math.floor(n / 10) * 10) };
      };
      const dp1Suffix = ('NMEAOUT1' in s) ? '1' : '';
      const dp1Nmea   = s['NMEAOUT' + dp1Suffix];
      const dp1Baud   = s['BAUD'    + dp1Suffix];
      const dp1Pflau  = s['PCASPFLAU' + dp1Suffix];
      if (dp1Nmea != null) {
        const split = splitNmeaOut(dp1Nmea);
        if ($('#u1-nmeaout'))       $('#u1-nmeaout').value       = split.ones;
        if ($('#u1-nmeaout-proto')) $('#u1-nmeaout-proto').value = split.tens;
      }
      if (dp1Baud != null && $('#u1-baud'))     $('#u1-baud').value     = String(dp1Baud);
      if (dp1Pflau != null && $('#u1-pcas-pflau')) $('#u1-pcas-pflau').checked = (String(dp1Pflau) === '1');
      if ('NMEAOUT2' in s) {
        const split = splitNmeaOut(s.NMEAOUT2);
        if ($('#u-nmeaout'))       $('#u-nmeaout').value       = split.ones;
        if ($('#u-nmeaout-proto')) $('#u-nmeaout-proto').value = split.tens;
      }
      if ('BAUD2' in s && $('#u-baud'))            $('#u-baud').value           = String(s.BAUD2);
      if ('PCASPFLAU2' in s && $('#u-pcas-pflau2')) $('#u-pcas-pflau2').checked = (String(s.PCASPFLAU2) === '1');
      okSettings = true;
      SaveBar.rebase('flarmcfg');
    } catch(e) { /* fall through */ }
    if (okCaps && okSettings)      say('Read from the FLARM','ok');
    else if (okCaps || okSettings) say('Partly read; some values may be old','warn');
    else                            say('The FLARM did not answer','err');
    btn.disabled = false; btn.textContent = orig;
  });
  wireFirmwareAndSd();

  $('#d-charge-enabled')?.addEventListener('change', async (e)=>{
    const want = !!e.target.checked;
    chargeSaving = true;
    try{
      await api('POST','/api/config', { charge: { enabled: want } });
      say(`Phone charging ${want ? 'on' : 'off'}`,'ok');
    }catch(err){
      e.target.checked = !want;
      say('Phone charging: not saved','err');
    }finally{
      chargeSaving = false;
      renderStatus();
    }
  });

  $('#rf-reset')?.addEventListener('click', async ()=>{
    try{
      onRf(await api('POST','/api/rf/reset'));
      say('RF counters reset','ok');
    }catch(err){ say('Reset failed','err'); }
  });
  $('#rf-stream')?.addEventListener('change', async (e)=>{
    const want = !!e.target.checked;
    RfState.streamSaving = true;
    try{
      const d = await api('POST','/api/rf/stream', { enabled: want });
      RfState.streamSaving = false;
      onRf(d);
      say(`Test stream ${want ? 'on' : 'off'}`,'ok');
    }catch(err){
      e.target.checked = !want;
      say(err.status === 409 ? 'Real FLARM data is arriving: test stream not started' : 'Test stream: failed','err');
    }finally{
      RfState.streamSaving = false;
    }
  });

  $('#d-ble-enabled')?.addEventListener('change', syncBleEnableUi);
  $('#pl-search').addEventListener('input', e=>{ plFilter = e.target.value; renderPilots();});
  $('#btn-add-pilot').addEventListener('click',()=>{
    pilots.push({name:''});
    plFilter = ''; const s = $('#pl-search'); if (s) s.value = '';
    renderPilots();
  });
  $('#btn-save-pilots').addEventListener('click', async ()=>{
    try{
      const r = await api('PUT','/api/pilots', pilots.map(p=>({name:(p.name||'').trim()})).filter(p=>p.name));
      say(`Pilots saved (${r && r.count!=null ? r.count : pilots.length})`,'ok');
    }catch(e){ saySaveFailed(e); }
  });

  // ─── Phase 6c pilot import: file or SD, server-side parse, single-step commit
  function plImpSource(){
    const r = document.querySelector('input[name="pl-imp-source"]:checked');
    return r ? r.value : 'file';
  }
  function syncPlImpEnable(){
    const src = plImpSource();
    $('#pl-imp-file').disabled = src !== 'file';
    $('#pl-imp-sd-file').disabled = src !== 'sd' || $('#pl-imp-sd-file').options.length <= 1;
    $('#btn-pl-imp-sd-refresh').disabled = src !== 'sd';
  }
  document.querySelectorAll('input[name="pl-imp-source"]').forEach(r =>
    r.addEventListener('change', syncPlImpEnable));

  async function refreshSdPilots(){
    const sel = $('#pl-imp-sd-file');
    sel.innerHTML = '<option value="">Pick a file</option>';
    try {
      const files = await api('GET','/api/sd/pilots');
      if (Array.isArray(files) && files.length){
        for (const f of files){
          const o = document.createElement('option'); o.value = f; o.textContent = f;
          sel.appendChild(o);
        }
        $('#pl-imp-sd-status').textContent = `(${files.length} file${files.length===1?'':'s'})`;
      } else {
        $('#pl-imp-sd-status').textContent = '(no pilot files on SD)';
      }
    } catch(e){
      $('#pl-imp-sd-status').textContent = '(no SD card)';
    }
    syncPlImpEnable();
    $('#btn-pl-export-sd').disabled = $('#pl-imp-sd-status').textContent === '(no SD card)';
  }
  $('#btn-pl-imp-sd-refresh').addEventListener('click', refreshSdPilots);

  // PUT that surfaces the server's JSON error body on failure (api() only
  // throws a generic Error). Used for Import where we want to show
  // {error,reason,line} from the parser.
  async function putPilotsJson(path, jsonBody){
    if (MOCK) return mockAPI('PUT', path, jsonBody);
    const opts = { method:'PUT' };
    if (jsonBody !== undefined){
      opts.headers = {'Content-Type':'application/json'};
      opts.body = JSON.stringify(jsonBody);
    }
    const r = await fetch(path, opts);
    if (!r.ok){
      const j = await r.json().catch(()=>({error:'request failed', status:r.status}));
      throw j;
    }
    return r.json();
  }

  $('#btn-pl-import').addEventListener('click', async ()=>{
    try {
      let r;
      if (plImpSource() === 'file'){
        const file = $('#pl-imp-file').files[0];
        if (!file){ say('Pick a file first','err'); return; }
        const text = await file.text();
        let parsed;
        try { parsed = JSON.parse(text); }
        catch(e){ say('Not valid JSON','err'); return; }
        if (!Array.isArray(parsed)){ say('JSON must be an array','err'); return; }
        r = await putPilotsJson('/api/pilots', parsed);
      } else {
        const f = $('#pl-imp-sd-file').value;
        if (!f){ say('Pick an SD file','err'); return; }
        r = await putPilotsJson('/api/pilots?sd=' + encodeURIComponent(f));
      }
      pilots = await api('GET','/api/pilots');
      renderPilots();
      const n = r && r.count!=null ? r.count : pilots.length;
      const was = r && r.replaced!=null ? ` (was ${r.replaced})` : '';
      say(`Imported ${n} pilots${was}`,'ok');
      $('#pl-imp-file').value = '';
    } catch(j){
      say(j && j.reason ? `${j.error||'error'}${j.line?` line ${j.line}`:''}: ${j.reason}`
                        : (j && j.error) || 'Import failed','err');
    }
  });

  $('#btn-pl-export-pc').addEventListener('click',()=>{
    window.location = '/api/pilots/export';
  });
  $('#btn-pl-export-sd').addEventListener('click', async ()=>{
    try {
      const r = await fetch('/api/pilots/export?sd=1', {method:'POST'});
      const j = await r.json();
      if (j.ok) {
        say('Pilot list written to SD','ok');
        // Refresh the SD-import dropdown so the freshly-exported file shows
        // up immediately — pilots commonly export-then-import on a different
        // bridge or after editing offline. Without this they'd have to
        // reload the page or hit the ↻ button to see their own export.
        refreshSdPilots();
      } else {
        say(j.error || 'Export failed','err');
      }
    } catch(e){ say('Export failed','err'); }
  });
  $('#btn-pl-export-sd-as')?.addEventListener('click', () =>
    exportSdAs('/api/pilots/export', 'Pilots', refreshSdPilots));
  $('#wp-search').addEventListener('input', e=>{ wpFilter = e.target.value; renderWaypoints();});
  $('#btn-add-wpl').addEventListener('click',()=>{ waypoints.push({id:'w'+Date.now(), name:'', lat:0, lon:0, elev:0}); renderWaypoints();});
  $('#btn-save-wp').addEventListener('click', async ()=>{ try{ await api('PUT','/api/waypoints', waypoints); say('Library saved','ok');}catch(e){ saySaveFailed(e); }});

  // ─── Phase 6b waypoint import: file or SD, server-side parse, preview-then-commit
  let pvBody = null;     // string: body to POST on commit (file mode)
  let pvSdFile = null;   // string: ?sd=<file> on commit (SD mode)

  function impSource(){
    const r = document.querySelector('input[name="imp-source"]:checked');
    return r ? r.value : 'file';
  }
  function syncImpEnable(){
    const src = impSource();
    $('#imp-file').disabled = src !== 'file';
    $('#imp-sd-file').disabled = src !== 'sd' || $('#imp-sd-file').options.length <= 1;
    $('#btn-imp-sd-refresh').disabled = src !== 'sd';
  }
  document.querySelectorAll('input[name="imp-source"]').forEach(r =>
    r.addEventListener('change', syncImpEnable));

  async function refreshSdWaypoints(){
    const sel = $('#imp-sd-file');
    sel.innerHTML = '<option value="">Pick a file</option>';
    try {
      const files = await api('GET','/api/sd/waypoints');
      if (Array.isArray(files) && files.length){
        for (const f of files){
          const o = document.createElement('option'); o.value = f; o.textContent = f;
          sel.appendChild(o);
        }
        $('#imp-sd-status').textContent = `(${files.length} file${files.length===1?'':'s'})`;
      } else {
        $('#imp-sd-status').textContent = '(no waypoint files on SD)';
      }
    } catch(e){
      $('#imp-sd-status').textContent = '(no SD card)';
    }
    syncImpEnable();
    $('#btn-export-sd').disabled = $('#imp-sd-file').options.length <= 1
                                  && $('#imp-sd-status').textContent === '(no SD card)';
  }
  $('#btn-imp-sd-refresh').addEventListener('click', refreshSdWaypoints);

  function showPreview(j){
    $('#wp-pv-summary').textContent =
      `Will replace ${waypoints.length} → ${j.count} waypoints (format: ${j.format}).`;
    const tb = $('#wp-pv-table tbody');
    tb.innerHTML = (j.sample||[]).map(it =>
      `<tr><td>${esc(it.name)}</td><td>${fmtLat(it.lat)}</td><td>${fmtLon(it.lon)}</td></tr>`
    ).join('') || `<tr><td colspan="3" class="empty-row">No waypoints found in the file.</td></tr>`;
    const w = $('#wp-pv-warnings');
    if (j.warnings && j.warnings.length){
      w.textContent = `${j.warnings.length} warning${j.warnings.length===1?'':'s'}: ` +
                      j.warnings.slice(0,3).join(' · ') +
                      (j.warnings.length>3 ? ' …' : '');
    } else { w.textContent = ''; }
    $('#btn-pv-commit').disabled = !j.count;
    $('#wp-preview-modal').hidden = false;
  }

  // Posts raw text body (or no body when bodyText is null) to `path`.
  // Routes through mockAPI when MOCK so dev-without-device works.
  async function postRaw(path, bodyText){
    if (MOCK) return mockAPI('POST', path, bodyText);
    const opts = (bodyText !== null && bodyText !== undefined)
      ? {method:'POST', headers:{'Content-Type':'text/plain'}, body: bodyText}
      : {method:'POST'};
    const r = await fetch(path, opts);
    if (!r.ok){
      const j = await r.json().catch(()=>({error:'request failed', status:r.status}));
      throw j;
    }
    return r.json();
  }

  $('#btn-preview-imp').addEventListener('click', async ()=>{
    pvBody = null; pvSdFile = null;
    try {
      let j;
      if (impSource() === 'file'){
        const file = $('#imp-file').files[0];
        if (!file){ say('Pick a file first','err'); return; }
        pvBody = await file.text();
        j = await postRaw('/api/waypoints/preview', pvBody);
      } else {
        const f = $('#imp-sd-file').value;
        if (!f){ say('Pick an SD file','err'); return; }
        pvSdFile = f;
        j = await postRaw('/api/waypoints/preview?sd=' + encodeURIComponent(f), null);
      }
      showPreview(j);
    } catch(j){
      say(j && j.reason ? `${j.error} line ${j.line}: ${j.reason}`
                        : (j && j.error) || 'Preview failed','err');
    }
  });

  $('#btn-pv-cancel').addEventListener('click',()=>{
    $('#wp-preview-modal').hidden = true; pvBody = null; pvSdFile = null;
  });
  $('#btn-pv-commit').addEventListener('click', async ()=>{
    try {
      if (pvSdFile){
        await postRaw('/api/waypoints/import?sd=' + encodeURIComponent(pvSdFile), null);
      } else if (pvBody !== null){
        await postRaw('/api/waypoints/import', pvBody);
      } else { return; }
      waypoints = await api('GET','/api/waypoints');
      renderWaypoints();
      say('Library replaced','ok');
    } catch(e){ say('Import failed','err'); }
    $('#wp-preview-modal').hidden = true; pvBody = null; pvSdFile = null;
    $('#imp-file').value = '';
  });

  $('#btn-export-pc').addEventListener('click',()=>{
    window.location = '/api/waypoints/export';
  });
  $('#btn-export-sd').addEventListener('click', async ()=>{
    try {
      const r = await fetch('/api/waypoints/export?sd=1', {method:'POST'});
      const j = await r.json();
      if (j.ok) {
        say('Library written to SD','ok');
        // Same rationale as pilots: surface the just-written file in the
        // import dropdown without forcing a page reload.
        refreshSdWaypoints();
      } else {
        say(j.error || 'Export failed','err');
      }
    } catch(e){ say('Export failed','err'); }
  });
  $('#btn-export-sd-as')?.addEventListener('click', () =>
    exportSdAs('/api/waypoints/export', 'Library', refreshSdWaypoints));

  // Initial SD probe to set the radio state and Export-to-SD buttons.
  refreshSdWaypoints();
  refreshSdPilots();
  refreshSdTasks();

  $('#btn-recover').addEventListener('click', async ()=>{
    if (!await openConfirm({title:'Restart the FLARM?', body:'The FLARM restarts. Collision warnings stop until it is back, which takes up to 2 minutes.', okLabel:'restart the FLARM', danger:true, hold:true})) return;
    try{ await api('POST','/api/recover'); say('FLARM restarting; traffic is back within 2 minutes','ok'); renderStatus();}catch(e){ say('Restart failed','err');}
  });

  $('#btn-recover-aggressive').addEventListener('click', async ()=>{
    if (!await openConfirm({title:'Restart the FLARM, up to 3 tries?', body:'For a FLARM that stays silent after one restart. Each try waits up to 2 minutes for the FLARM. Collision warnings stop the whole time.', okLabel:'restart (3 tries)', danger:true, hold:true})) return;
    try{
      const r = await fetch('/api/recover?aggressive=1', {method:'POST'});
      const j = await r.json();
      say(j.ok ? `FLARM back after try ${j.rounds}` : 'The FLARM did not come back. Switch its power off and on.', j.ok ? 'ok' : 'err');
      renderStatus();
    }catch(e){ say('Restart failed','err'); }
  });

  const frBtn = $('#btn-factory-reset');
  if (frBtn) frBtn.addEventListener('click', async ()=>{
    if (!await openConfirm({title:'Factory reset?', body:'Clears the bridge\'s Wi-Fi, port and Bluetooth settings and restarts it. Join the network OpenSoaringBridge-XXXX afterwards, with the password on the unit\'s label. Nothing on the FLARM changes.', okLabel:'factory reset', danger:true, hold:true})) return;
    try {
      await api('POST','/api/config/factory-reset');
      say('Factory reset; restarting…','ok');
    } catch(e) {
      say('Factory reset failed','err');
    }
  });

  $('#btn-flarm-backup').addEventListener('click', async ()=>{
    if (!await okToSaveFiles()) return;
    try{
      const r = await fetch('/api/flarm/settings/backup');
      if (!r.ok) throw new Error('HTTP '+r.status);
      const blob = await r.blob();
      const url = URL.createObjectURL(blob);
      const a = document.createElement('a');
      a.href = url;
      a.download = `flarm-backup-${new Date().toISOString().replace(/[:.]/g,'-')}.json`;
      document.body.appendChild(a); a.click(); a.remove();
      setTimeout(()=>URL.revokeObjectURL(url), 2000);
      say('Backup downloaded','ok');
    }catch(e){ say('Backup failed','err'); }
  });

  $('#flarm-restore-file').addEventListener('change', async (ev)=>{
    const file = ev.target.files && ev.target.files[0];
    ev.target.value = '';
    if (!file) return;
    if (!await openConfirm({title:'Restore FLARM settings?', body:`Apply settings from ${file.name} to the FLARM. Only writable keys are restored.`, okLabel:'Restore'})) return;
    try{
      const text = await file.text();
      const r = await fetch('/api/flarm/settings/restore', {
        method: 'POST', headers: {'Content-Type':'application/json'}, body: text,
      });
      if (!r.ok) throw new Error('HTTP '+r.status);
      const j = await r.json();
      const applied = (j.applied||[]).filter(x=>x.ok).length;
      const failed  = (j.applied||[]).filter(x=>!x.ok).length;
      say(`Restored ${applied} keys (${failed} failed)`, failed===0 ? 'ok' : 'err');
    }catch(e){ say('Restore failed','err'); }
  });
}

/* ——— LIVE VIEW + WEBSOCKET ——— */
/* Subscribes to /ws. Two topics:
 *   {topic:"status", ts, data:{link, gps:{...}, flarm:{...}, nmea_lines, ...}}
 *   {topic:"nmea",   ts, lines:[...]}
 * Reconnects automatically on close with 2 s backoff. */
const LiveState = {
  ws: null, paused: false, lastStatusTs: 0,
  maxLines: 200,
  // Diagnostic counter for the iPhone-Safari WS bug — surfaced in the
  // lv-wsstate badge so a brief reconnect mid-session is still visible
  // to the user 5 minutes later.
  reconnects: 0,
  // performance.now() of the last frame received on the WS — used by
  // the visibilitychange handler to spot a half-dead TCP that iOS
  // didn't bother to close when the page was suspended.
  lastFrameTs: 0,
};

function wireLive() {
  // UART1 byte-trace toggle (Tools › Live monitor). Sync from the bridge on first reach so a flag
  // set last session shows up checked. POST flips the runtime atomic; the
  // bridge persists to NVS best-effort. Revert UI on POST failure.
  const utChk = document.getElementById('d-uart-trace');
  if (utChk) {
    (async () => {
      if (MOCK) { utChk.checked = false; return; }
      try {
        const r = await fetch('/api/debug/uart-trace');
        if (r.ok) { const j = await r.json(); utChk.checked = !!j.enabled; }
      } catch(_){}
    })();
    utChk.addEventListener('change', async () => {
      const en = !!utChk.checked;
      if (MOCK) { say(`UART trace ${en ? 'on' : 'off'} (mock)`, 'ok'); return; }
      try {
        const r = await fetch('/api/debug/uart-trace', {
          method: 'POST',
          headers: {'Content-Type':'application/json'},
          body: JSON.stringify({enabled: en}),
        });
        if (!r.ok) throw new Error('HTTP '+r.status);
        const j = await r.json();
        utChk.checked = !!j.enabled;
        say(`UART trace ${j.enabled ? 'on' : 'off'}`, 'ok');
      } catch(e) {
        say('UART trace toggle failed', 'err');
        utChk.checked = !en;
      }
    });
  }
  const pauseBtn = document.getElementById('lv-pause');
  if (pauseBtn) pauseBtn.addEventListener('click', () => {
    LiveState.paused = !LiveState.paused;
    pauseBtn.textContent = LiveState.paused ? 'Resume' : 'Pause';
  });
  // iOS Safari aggressively suspends a page's JavaScript when the user
  // backgrounds the tab (locks the screen, switches apps, swipes Safari
  // away). On resume we sometimes get bfcache restore (pageshow with
  // e.persisted=true), but more often the page just unfreezes in place
  // — and the WebSocket is in one of three states:
  //   1. browser auto-closed it during suspend → readyState != OPEN
  //   2. still OPEN per readyState, but the underlying TCP went half-
  //      dead because iOS Wi-Fi power-save dropped packets without
  //      sending FIN/RST. Frames keep arriving server-side but never
  //      reach our onmessage. Detect via "no frame in last 3 s while
  //      visible" — bridge pushes status @ 2 Hz so true silence > 3 s
  //      under normal conditions is impossible.
  //   3. genuinely OPEN and recent — leave alone.
  // Single helper used by visibilitychange / pageshow. We DELIBERATELY
  // skip the recovery before the first successful WS open: the very
  // first pageshow fires before connectWS() returns, the freshly-
  // constructed socket is in CONNECTING (readyState 0), this helper
  // would otherwise see "not OPEN", race-close it, spawn a second
  // socket, and end up with a chain of zombie fds on the bridge that
  // exhaust async slots (observed: iPhone fetch returning 503, WS
  // showing ws=0.3s with all-dashes status/nmea). Only run after the
  // initial WS has reached OPEN once — bench timing's first-open
  // marker is the cleanest signal we have.
  const reconnectIfStale = (reason) => {
    const ws = LiveState.ws;
    if (!ws) { connectWS(); return; }          // dropped while hidden
    if (BenchTiming.tWsOpen == null) return;
    const now = performance.now();
    const stale = LiveState.lastFrameTs > 0 && (now - LiveState.lastFrameTs) > 3000;
    const broken = !ws || ws.readyState !== WebSocket.OPEN;
    if (broken || stale) {
      console.log('[ws] reconnectIfStale via', reason,
                  'broken=', broken, 'staleMs=', stale ? (now - LiveState.lastFrameTs).toFixed(0) : '0');
      connectWS();                             // drops the old socket first
    }
  };
  // A hidden page gives its /ws slot back (the bridge has 4) and reconnects
  // when shown. Before this, background tabs and the captive window kept
  // their sockets, and with more than 4 pages they evicted each other in an
  // endless loop (bench 2026-11-11: 40–60 replacements a minute).
  document.addEventListener('visibilitychange', () => {
    if (document.visibilityState === 'visible') reconnectIfStale('visible');
    else dropWS();
  });
  window.addEventListener('pageshow',  () => reconnectIfStale('pageshow'));
  connectWS();
}

// One socket per page. The old socket is detached before it is closed, so its
// onclose cannot schedule a second reconnect (that duplicated sockets on every
// stale-resume and is how one page came to hold several /ws slots).
function dropWS() {
  clearTimeout(LiveState.retryTimer);
  const old = LiveState.ws;
  LiveState.ws = null;
  if (old) {
    old.onopen = old.onclose = old.onerror = old.onmessage = null;
    try { old.close(); } catch (_) {}
  }
}

function connectWS() {
  dropWS();
  if (document.visibilityState === 'hidden') return;  // reconnect when shown
  let sock;
  try {
    const scheme = (location.protocol === 'https:') ? 'wss' : 'ws';
    sock = new WebSocket(`${scheme}://${location.host}/ws`);
  } catch (e) {
    LiveState.retryTimer = setTimeout(connectWS, 2000);
    return;
  }
  LiveState.ws = sock;
  const openedAt = performance.now();
  const lbl = document.getElementById('lv-wsstate');
  const tag = (s) => LiveState.reconnects > 0 ? `${s} (${LiveState.reconnects})` : s;
  sock.onopen    = () => {
    if (lbl) lbl.textContent = tag('connected');
    BenchTiming.markWsOpen();
  };
  sock.onclose   = () => {
    if (LiveState.ws !== sock) return;
    LiveState.reconnects++;
    BenchTiming.reconnects++;
    BenchTiming.render();
    if (lbl) lbl.textContent = tag('reconnecting…');
    // A socket that dies within 10 s was most likely replaced by another
    // page: back off 2, 4, 8 … 30 s so pages don't keep evicting each other.
    // A socket that lived longer resets the backoff.
    LiveState.backoff = (performance.now() - openedAt) < 10000
      ? Math.min((LiveState.backoff || 1000) * 2, 30000) : 2000;
    LiveState.retryTimer = setTimeout(connectWS, LiveState.backoff);
  };
  sock.onerror   = () => { if (lbl) lbl.textContent = tag('error'); };
  sock.onmessage = (ev) => {
    LiveState.lastFrameTs = performance.now();
    let msg;
    try { msg = JSON.parse(ev.data); } catch (e) { return; }
    if (msg.topic === 'status') { BenchTiming.markFirstStatus(); onStatus(msg.data); }
    else if (msg.topic === 'nmea') {
      BenchTiming.markFirstNmea();
      // Always feed traffic so the FLARM-tab radar keeps tracking even
      // while the live monitor is paused. Only the textarea append is
      // gated by paused.
      const lines = msg.lines || [];
      for (const l of lines) ingestTrafficLine(l);
      if (!LiveState.paused) onNmea(lines);
    }
    else if (msg.topic === 'archive') onArchiveProgress(msg.data);
    else if (msg.topic === 'ddb')     onDdbResolved(msg.data);
    else if (msg.topic === 'mon')     onMonitorLine(msg);
    else if (msg.topic === 'rf')      onRf(msg.data);
  };
}

// Bridge-side DDB lookup result. Replaces the old client-side 2 MB bulk
// fetch — bridge scans the SD-resident JSON on demand and pushes one
// entry per first-seen aircraft id (typically 30-50 per session, ~80
// bytes each). DdbState.map is the same in-memory cache the radar
// label code already consults via ddbLookup(); we just fill it from
// WS frames now instead of from a 2 MB JSON.parse on page load.
function onDdbResolved(d) {
  if (!d || !d.id) return;
  if (!DdbState.map) DdbState.map = new Map();
  DdbState.map.set(d.id.toUpperCase(), {
    cn:    d.cn    || '',
    reg:   d.reg   || '',
    model: d.model || '',
    type:  d.type  || '',
  });
  // Tell the radar to redraw so a freshly-named target picks up its CN
  // / registration label on the next frame.
  if (typeof FlarmTraffic === 'object') FlarmTraffic.dirty = true;
}

// Real 0-100% comes from FLARM's GETIGCDATA payload[2] byte and is pushed
// over /ws whenever the server's ArchiveProgress state changes. For a
// multi-file archive we also surface "file N of M" in the modal subtitle.
function onArchiveProgress(d) {
  if (!d) return;
  if (typeof d.percent === 'number' && d.active) {
    dlUpdate(d.percent);
    const total = d.total|0;
    if (total > 1) {
      const nth = Math.min(total, (d.completed|0) + 1);
      const sub = document.querySelector('#dl-modal .sub');
      if (sub) sub.textContent = `File ${nth} of ${total} · #${String(d.index).padStart(2,'0')}`;
    }
  }
  // When the server flips active→false (session ended), resolve the modal.
  // Success path: fetch()-caller also triggers dlHide; harmless double-hide.
  // Failure path: completed < total — the fetch-caller may still be stuck
  // waiting (e.g. connection reset mid-stream). Close the modal ourselves
  // and surface an error toast instead of leaving it wedged at N%.
  if (d.active === false && $('#dl-modal').classList.contains('on')) {
    const total = (d.total|0);
    const done  = (d.completed|0) >= total && total > 0;
    if (done) {
      dlUpdate(100);
      setTimeout(dlHide, 500);
    } else {
      dlHide();
      const msg = total > 1
        ? `Archive stopped: ${d.completed|0}/${total} files transferred`
        : 'Download failed';
      if (typeof say === 'function') say(msg, 'err');
    }
  }
}

function onStatus(d) {
  if (!d) return;
  Links.ws = d;
  Links.bridgeDown = false;
  if (typeof d.nmea_lines === 'number') noteFlarmLines(d.nmea_lines);
  hydrateGotoMode(d.rmb);
  // Keep the Flights-view session banner in sync with backend reality —
  // the user may have reloaded the page while a session was still held.
  if (typeof d.link === 'string') {
    sessionActive(d.link === 'BINCOM');
    // Sub-second update of FLARM-presence gating — the 10 s renderStatus
    // poll is the safety net; the WS path is what makes a hot-plug feel
    // instant when the Live view is open.
    applyFlarmGating(d.link);
  }
  const set = (id, v) => { const e = document.getElementById(id); if (e) e.textContent = v; };
  set('lv-link',  ({NMEA: 'Streaming', BINCOM: 'Download session', OFFLINE: 'Offline'})[d.link] || d.link || '—');
  // Telemetry zeroes these fields when nothing is known, so a dash has to
  // come from here: no FLARM means no FLARM values, no fix means no GPS values.
  const online = d.link !== 'OFFLINE';
  if (d.gps) {
    const fix = online && d.gps.fix > 0;
    set('lv-fix',  fix ? `valid (q=${d.gps.fix})` : online ? 'no fix' : '—');
    set('lv-sats', online ? d.gps.sats : '—');
    set('lv-hdop', fix && d.gps.hdop ? d.gps.hdop.toFixed(2) : '—');
    const hasPos = fix && (d.gps.lat !== 0 || d.gps.lon !== 0);
    set('lv-pos',  hasPos ? `${d.gps.lat.toFixed(5)}, ${d.gps.lon.toFixed(5)}` : '—');
    set('lv-alt',  fix && d.gps.alt_m != null ? d.gps.alt_m.toFixed(1) + ' m' : '—');
    set('lv-track', fix && d.gps.track != null ? d.gps.track.toFixed(0) + '°' : '—');
    set('lv-gs',   fix && d.gps.gs_kt  != null ? d.gps.gs_kt.toFixed(1) + ' kt' : '—');
    // Feed the FLARM-tab radar so heading-up rotation tracks GPS course.
    // Without a fix, ownTrack stays null and the radar falls back to
    // North-up (the cardinal labels become the truth).
    const newTrack = (d.gps.fix > 0 && d.gps.track != null) ? d.gps.track : null;
    updateCirclingDetector(newTrack, performance.now());
    if (newTrack !== FlarmTraffic.ownTrack) {
      FlarmTraffic.ownTrack = newTrack;
      FlarmTraffic.dirty = true;
    }
  }
  if (d.flarm) {
    set('lv-alarm', online ? `lvl ${d.flarm.alarm} (${d.flarm.rx} nearby)` : '—');
    set('lv-tx',    !online ? '—' : d.flarm.tx === 1 ? 'on' : 'off');
    set('lv-pwr',   !online ? '—' : d.flarm.power_ok === 1 ? 'ok' : 'low');
    if (typeof d.flarm.baud === 'number' && d.flarm.baud > 0) {
      const suffix = d.flarm.auto_changed ? ' (auto-detected)' : '';
      set('lv-flarm-baud', `${d.flarm.baud} Bd${suffix}`);
    } else {
      set('lv-flarm-baud', '—');
    }
  }
  set('lv-lines', d.nmea_lines);
  renderCharge(d.charge);
  renderGotoNow(d.rmb);
  renderStatusPage();
}
// Goto page header: what the instrument ports get right now.
function renderGotoNow(rmb){
  if (!rmb) return;
  const tag = rmb.source || 'none';
  setText('nt-status-strong',
    tag === 'bridge'      ? (rmb.force_bridge ? 'Bridge waypoint, always' : 'Bridge waypoint') + (navTarget && navTarget.name ? ': ' + navTarget.name : '') :
    tag.startsWith('tcp') ? 'Waypoint from an app (Wi-Fi)' :
    tag === 'ble'         ? 'Waypoint from an app (Bluetooth)' :
                            'No Goto sent');
  setText('nt-status-detail', tag === 'none'
    ? 'No bridge waypoint and no app sending one.'
    : 'Sent once a second.');
}

function onNmea(lines) {
  const el = document.getElementById('lv-nmea');
  if (!el || !lines.length) return;
  for (const l of lines) el.appendChild(document.createTextNode(l + '\n'));
  // Trim head so we never grow unbounded.
  const cap = LiveState.maxLines;
  if (el.childNodes.length > cap) {
    while (el.childNodes.length > cap) el.removeChild(el.firstChild);
  }
  // Always tail. The Pause button stops new lines from arriving so the
  // pilot can read history; while live, keep the latest in view.
  el.scrollTop = el.scrollHeight;
}

/* ——— FLARM traffic radar — parses PFLAA / PFLAU off the WS NMEA stream
 * and renders a bearing-up rose. Targets time out 10 s after the last
 * update so a vanished aircraft fades cleanly. The draw loop is rAF-paced
 * but only repaints when something changed (or once per second for the
 * TTL prune), so it costs nothing while idle. */
const FlarmTraffic = {
  targets: new Map(), // id -> {alarm, north, east, vert, track, climb, type, ts}
  alarmLevel: 0,
  rangeM: 5000,
  // Three-tier staleness. Targets fresher than `freshMs` drive the radar
  // halo, banner, and threat label; older-but-not-yet-removed targets
  // coast (rendered dim/grey) up to `ttlMs` so the pilot keeps a memory
  // of "they were here." Awareness tool — stale data must NOT pretend
  // to be a current alarm.
  freshMs: 3000,
  ttlMs: 30000,
  dirty: true,
  // Own-ship track in degrees (0-360, clockwise from true north). Set
  // from the WS status feed; null means "no GPS fix" → fall back to
  // North-up. Heading-up rotates the world by -ownTrack so the nose
  // is always at the top of the display.
  ownTrack: null,
  headingUp: true,
  // PFLAU-derived state (FTD-014 §B.1.3) — the FLARM's own most-
  // threatening-target summary, drives the warning-banner above the
  // radar. status holds RX / TX / GPS / Power flags.
  threat: null,
  status: null,
};

/* Auto north-up while own-ship is thermalling. Heading-up rotates the
 * world once per ~30 s circle, exactly when the pilot most wants
 * situational stability — same reason XCSoar's CirclingComputer flips
 * to North-up. Hysteresis: enter at >4°/s sustained 3 s, exit at <2°/s
 * sustained 3 s, so a single bumpy turn doesn't flip-flop the rose. */
const CirclingDetector = {
  samples: [],            // {t: ms, track: deg}
  circling: false,
  enterAt: 0,             // first ts where rate crossed enter threshold (0 = not crossing)
  exitAt: 0,
  ENTER_DPS: 4,
  EXIT_DPS: 2,
  SUSTAIN_MS: 3000,
  WINDOW_MS: 4000,
};
function angleDeltaDeg(a, b){
  let d = b - a;
  while (d >  180) d -= 360;
  while (d <= -180) d += 360;
  return d;
}
function updateCirclingDetector(track, nowMs){
  const D = CirclingDetector;
  if (track == null){
    D.samples.length = 0;
    D.enterAt = D.exitAt = 0;
    if (D.circling){ D.circling = false; FlarmTraffic.dirty = true; }
    return;
  }
  D.samples.push({t: nowMs, track});
  while (D.samples.length > 1 && nowMs - D.samples[0].t > D.WINDOW_MS) D.samples.shift();
  if (D.samples.length < 2) return;
  let total = 0;
  for (let i = 1; i < D.samples.length; i++){
    total += Math.abs(angleDeltaDeg(D.samples[i-1].track, D.samples[i].track));
  }
  const dt = (D.samples[D.samples.length-1].t - D.samples[0].t) / 1000;
  const rate = dt > 0 ? total / dt : 0;
  if (!D.circling){
    if (rate > D.ENTER_DPS){
      if (!D.enterAt) D.enterAt = nowMs;
      else if (nowMs - D.enterAt >= D.SUSTAIN_MS){
        D.circling = true; D.enterAt = 0;
        FlarmTraffic.dirty = true;
      }
    } else { D.enterAt = 0; }
  } else {
    if (rate < D.EXIT_DPS){
      if (!D.exitAt) D.exitAt = nowMs;
      else if (nowMs - D.exitAt >= D.SUSTAIN_MS){
        D.circling = false; D.exitAt = 0;
        FlarmTraffic.dirty = true;
      }
    } else { D.exitAt = 0; }
  }
}
// World→radar rotation. Returns the heading we rotate the world *by*
// (negated inside drawFlarmRadar). 0 = North-up (no rotation).
function radarRotationDeg(){
  if (!FlarmTraffic.headingUp) return 0;
  if (CirclingDetector.circling) return 0;
  return FlarmTraffic.ownTrack != null ? FlarmTraffic.ownTrack : 0;
}

// Decay tail for the banner alarm class + chip, so a one-frame PFLAU
// dropout doesn't visibly flicker the warning off when PFLAA still
// carries the threat (and vice versa). Refreshed each draw while the
// live primary level >= 1; held until `until` even after the live
// primary clears. The LED ring follows the live state — holding a
// bearing pip on a stale target would be misleading.
const bannerAlarmHold = { level: 0, until: 0 };

function ingestTrafficLine(line) {
  if (!line) return;
  if (line.startsWith('$PFLAA,')) {
    BenchTiming.markFirstPflaa();
    // Per FTD-014 §B.1.2:
    // $PFLAA,<AlarmLevel>,<RelativeNorth>,<RelativeEast>,<RelativeVertical>,
    //         <IDType>,<ID>,<Track>,<TurnRate>,<GroundSpeed>,<ClimbRate>,<AcftType>
    // AlarmLevel: 0=none, 1=warning, 2=alarm, 3=alarm+urgent.
    const f = line.split('*')[0].split(',');
    const id = (f[6] || '').trim();
    if (!id) return;
    FlarmTraffic.targets.set(id, {
      alarm: parseInt(f[1], 10) || 0,
      north: parseInt(f[2], 10) || 0,
      east:  parseInt(f[3], 10) || 0,
      vert:  parseInt(f[4], 10) || 0,
      track: parseInt(f[7], 10) || 0,
      climb: parseFloat(f[10]) || 0,
      type:  (f[11] || '').trim(),
      ts:    performance.now(),
    });
    FlarmTraffic.dirty = true;
  } else if (line.startsWith('$PFLAU,')) {
    // Per FTD-014 §B.1.3:
    // $PFLAU,<RX>,<TX>,<GPS>,<Power>,<AlarmLevel>,<RelativeBearing>,
    //         <AlarmType>,<RelativeVertical>,<RelativeDistance>,<ID>
    const f = line.split('*')[0].split(',');
    const a = parseInt(f[5], 10) || 0;
    if (a !== FlarmTraffic.alarmLevel) {
      FlarmTraffic.alarmLevel = a;
      FlarmTraffic.dirty = true;
    }
    const num = (s) => { const v = parseFloat(s); return Number.isFinite(v) ? v : null; };
    FlarmTraffic.status = {
      rx:    parseInt(f[1], 10) || 0,
      tx:    parseInt(f[2], 10) || 0,
      gps:   parseInt(f[3], 10) || 0,  // FTD-012: 0 no GPS, 1 3D fix on ground, 2 3D fix airborne
      power: parseInt(f[4], 10) || 0,
      ts:    performance.now(),
    };
    FlarmTraffic.threat = {
      alarmLevel:  a,
      alarmType:   parseInt(f[7], 16) || 0,   // FTD-012 (hex): 2 aircraft, 3 obstacle, 4 advisory, 0x10+ Alert Zone
      relBearing:  num(f[6]),    // already in heading-up frame per spec
      relVertical: num(f[8]),
      relDistance: num(f[9]),
      id:          (f[10] || '').trim(),
      ts:          performance.now(),
    };
    FlarmTraffic.dirty = true;
  }
}

function pruneTrafficTargets() {
  const now = performance.now();
  let pruned = false;
  for (const [id, t] of FlarmTraffic.targets) {
    if (now - t.ts > FlarmTraffic.ttlMs) {
      FlarmTraffic.targets.delete(id);
      pruned = true;
    }
  }
  // PFLAU summary decays separately from per-target PFLAA so the radar
  // halo + threat label clear when the FLARM goes offline mid-alarm
  // (otherwise alarmLevel sticks at the last received value forever).
  if (FlarmTraffic.threat && now - FlarmTraffic.threat.ts > 4000) {
    FlarmTraffic.threat = null;
    if (FlarmTraffic.alarmLevel !== 0) {
      FlarmTraffic.alarmLevel = 0;
      pruned = true;
    }
  }
  if (pruned) FlarmTraffic.dirty = true;
}

/* Colour mapping per FTD-014 §B.1.2 (PFLAA AlarmLevel) plus the
 * convention common to LX / SeeYou / Naviter displays:
 *   alarm 0 (none):     altitude-banded — red=above, grey=level, blue=below
 *   alarm 1 (warning):  yellow / amber
 *   alarm 2 (alarm):    orange
 *   alarm 3 (urgent):   red, larger marker
 * Above / below / level thresholds are ±50 m, matching XCSoar's defaults.
 * Shape indicates altitude band even for alarmed targets: ▲ above,
 * ▼ below, ● same level — so a colour-blind reader still gets the cue. */
function targetColorFor(t) {
  const C = RadarColors.get();
  const a = t.alarm | 0;
  if (a >= 3) return C.urgent;
  if (a === 2) return C.alarm;
  if (a === 1) return C.warn;
  if (t.vert >  50) return C.above;
  if (t.vert < -50) return C.below;
  return C.level;
}

// FTD-014 §B.1.2 aircraft-type codes. Field 11 of PFLAA arrives as a hex
// digit ('0'..'F'); we normalise to upper-case and look up here.
const ACFT_TYPE_LABEL = {
  '0': 'Unknown',
  '1': 'Glider / motor-glider',
  '2': 'Tow plane',
  '3': 'Helicopter / rotorcraft',
  '4': 'Skydiver / parachute',
  '5': 'Drop plane',
  '6': 'Hang-glider',
  '7': 'Paraglider',
  '8': 'Powered aircraft',
  '9': 'Jet aircraft',
  'A': 'UFO',
  'B': 'Balloon',
  'C': 'Airship',
  'D': 'UAV / drone',
  'E': 'Reserved',
  'F': 'Static obstacle',
};

/* Draw a target marker per AcftType. The shape codes the aircraft kind;
 * the colour codes alarm level / altitude band. Aircraft-style symbols
 * (glider / tow / drop / powered / jet) rotate to point along the
 * target's reported $PFLAA track. Other shapes (helicopter rotor cross,
 * balloon, parachute) are upright. Unknown / unrecognised → simple
 * circle, matching the pre-FTD-014 behaviour. */
function drawTargetSymbol(ctx, px, py, t, color) {
  const sz = (t.alarm >= 3) ? 8 : 6;
  const tCode = String(t.type || '0').toUpperCase();
  ctx.fillStyle = color;
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.lineCap = 'round';

  // Helpers for rotated aircraft body. Track is degrees clockwise from
  // north — the same frame we feed into the heading-up projection in
  // drawFlarmRadar, so on a heading-up display a target with track==0
  // (north) and own-track==0 points UP the screen.
  const trkDeg = (t.track | 0);
  const ownTrkDeg = radarRotationDeg();
  const symRad = (trkDeg - ownTrkDeg) * Math.PI / 180;

  const aircraft = (wingSpan, fuse) => {
    // Trailing-edge convention (matches the glider above): short nose stub
    // above the wings, long tail-boom below ending in a small tail-plane.
    // Rear is unambiguous so the symbol's rotation can't be misread at
    // small icon sizes.
    ctx.save();
    ctx.translate(px, py);
    ctx.rotate(symRad);
    ctx.lineWidth = 2.2;
    ctx.beginPath();
    ctx.moveTo(-wingSpan, 0);   ctx.lineTo( wingSpan, 0);   // wings
    ctx.moveTo(0, -fuse * 0.6); ctx.lineTo(0, fuse);        // short nose + long tail-boom
    ctx.moveTo(-wingSpan * 0.35, fuse); ctx.lineTo(wingSpan * 0.35, fuse); // tail-plane
    ctx.stroke();
    ctx.restore();
  };

  if (tCode === '1') {            // Glider — wings + short nose, long tail-boom + T-tail
    // Trailing-edge convention: short nose stub above the wings, long
    // tail-boom below ending in a small T-tail. Matches what the eye
    // expects from a real glider silhouette (boom + empennage are the
    // visually dominant rear), so the rotation isn't misread as the
    // aircraft pointing backward at small icon sizes.
    ctx.save();
    ctx.translate(px, py);
    ctx.rotate(symRad);
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(-sz - 2, 0);   ctx.lineTo(sz + 2, 0);     // narrow long wings
    ctx.moveTo(0, -sz * 0.5); ctx.lineTo(0, sz);         // short nose + long tail-boom
    ctx.moveTo(-sz * 0.35, sz); ctx.lineTo(sz * 0.35, sz); // T-tail
    ctx.stroke();
    ctx.restore();
  } else if (tCode === '2' || tCode === '5' || tCode === '8') {
    aircraft(sz, sz);             // Tow / drop plane / powered
  } else if (tCode === '9') {     // Jet — swept wings + nose + tail-plane
    // Swept-back wings differentiate the silhouette from straight-winged
    // tow/drop/powered. Same trailing-edge convention as glider/aircraft:
    // short nose stub + long tail-boom + small tail-plane.
    ctx.save();
    ctx.translate(px, py);
    ctx.rotate(symRad);
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(0, -sz);     ctx.lineTo(0, sz);                // fuselage (nose at top, boom past wings)
    ctx.moveTo(0, -sz * 0.2); ctx.lineTo( sz, sz * 0.7);       // right swept wing
    ctx.moveTo(0, -sz * 0.2); ctx.lineTo(-sz, sz * 0.7);       // left swept wing
    ctx.moveTo(-sz * 0.35, sz); ctx.lineTo(sz * 0.35, sz);     // tail-plane
    ctx.stroke();
    ctx.restore();
  } else if (tCode === '3') {     // Helicopter — outline rotor disc + hub + tail stub
    // Outline disc keeps the silhouette unmistakably non-winged against
    // the open wing+fuselage line-art icons drawn alongside, but stays
    // visually light at small sizes. Filled hub at the centre is the
    // focal point so the disc reads as a circle rather than a blob.
    // Short tail-boom stub to the rear gives heading.
    ctx.save();
    ctx.translate(px, py);
    ctx.rotate(symRad);
    ctx.lineWidth = 1.6;
    ctx.beginPath();
    ctx.arc(0, -2, sz - 1, 0, Math.PI * 2);             // rotor disc (outline)
    ctx.stroke();
    ctx.beginPath();
    ctx.arc(0, -2, 1.8, 0, Math.PI * 2);                // hub (filled)
    ctx.fill();
    ctx.lineWidth = 2;
    ctx.beginPath();
    ctx.moveTo(0, sz - 3); ctx.lineTo(0, sz + 2);       // tail-boom stub
    ctx.stroke();
    ctx.restore();
  } else if (tCode === '4') {     // Parachute — dome
    ctx.beginPath();
    ctx.arc(px, py - 1, sz, Math.PI, 0);
    ctx.lineTo(px - 1, py + sz);
    ctx.moveTo(px - sz, py - 1); ctx.lineTo(px + 1, py + sz);
    ctx.moveTo(px + sz, py - 1); ctx.lineTo(px + 3, py + sz);
    ctx.stroke();
  } else if (tCode === '6' || tCode === '7') { // Hang / paraglider — wing arc
    ctx.beginPath();
    ctx.arc(px, py, sz, Math.PI * 1.05, Math.PI * 1.95, false);
    ctx.stroke();
    ctx.fillRect(px - 1, py + 1, 2, sz * 0.6);
  } else if (tCode === 'B') {     // Balloon — circle with stem + basket
    ctx.beginPath();
    ctx.arc(px, py - 1, sz - 1, 0, Math.PI * 2);
    ctx.stroke();
    ctx.fillRect(px - 2, py + sz - 2, 4, 2);
  } else if (tCode === 'C') {     // Airship — long horizontal ellipse
    ctx.save();
    ctx.translate(px, py);
    ctx.rotate(symRad);
    ctx.beginPath();
    ctx.ellipse(0, 0, sz + 2, sz * 0.55, 0, 0, Math.PI * 2);
    ctx.fill();
    ctx.restore();
  } else if (tCode === 'D') {     // UAV / drone — diamond with diagonals
    ctx.beginPath();
    ctx.moveTo(px,      py - sz); ctx.lineTo(px + sz, py);
    ctx.lineTo(px,      py + sz); ctx.lineTo(px - sz, py);
    ctx.closePath();
    ctx.stroke();
    ctx.beginPath();
    ctx.arc(px, py, 1.5, 0, Math.PI * 2);
    ctx.fill();
  } else if (tCode === 'F') {     // Static obstacle — X
    ctx.beginPath();
    ctx.moveTo(px - sz, py - sz); ctx.lineTo(px + sz, py + sz);
    ctx.moveTo(px - sz, py + sz); ctx.lineTo(px + sz, py - sz);
    ctx.stroke();
  } else {                          // 0 / unknown — filled disc
    ctx.beginPath();
    ctx.arc(px, py, sz - 1, 0, Math.PI * 2);
    ctx.fill();
  }

  // Altitude-band indicator: a small filled triangle directly above or
  // below the symbol (centred on it). Much more readable at radar scale
  // than a side chevron. Same colour as the symbol so a colour-blind
  // viewer still gets a redundant cue (the triangle's pointing direction).
  if (t.vert > 50 || t.vert < -50) {
    const above = t.vert > 50;
    const cy = above ? py - sz - 5 : py + sz + 5;
    const half = 4;
    const tip  = 4;
    ctx.beginPath();
    if (above) {
      ctx.moveTo(px,        cy - tip);
      ctx.lineTo(px - half, cy);
      ctx.lineTo(px + half, cy);
    } else {
      ctx.moveTo(px,        cy + tip);
      ctx.lineTo(px - half, cy);
      ctx.lineTo(px + half, cy);
    }
    ctx.closePath();
    ctx.fill();
  }
}

/* ——— FLARM warning banner ———
 * The classic 12-LED clock-ring + 7-seg altitude + RX/TX/GPS panel,
 * digitised. Driven from FlarmTraffic.threat (set in ingestTrafficLine
 * when a $PFLAU arrives) with a PFLAA-derived fallback so the banner
 * still works on streams that emit only $PFLAA. Repainted from the
 * same rAF tick as the radar so the two stay in lockstep. */
function buildFlarmBannerRing() {
  const svg = document.getElementById('ft-banner-ring');
  if (!svg || svg.dataset.built) return;
  const ns = 'http://www.w3.org/2000/svg';
  const cx = 100, cy = 100, r = 78;
  for (let i = 0; i < 12; i++) {
    const ang = (i * 30 - 90) * Math.PI / 180;  // 0=12-o'clock=top
    const c = document.createElementNS(ns, 'circle');
    c.setAttribute('cx', cx + r * Math.cos(ang));
    c.setAttribute('cy', cy + r * Math.sin(ang));
    c.setAttribute('r', i % 3 === 0 ? 8 : 6);   // emphasise N/E/S/W
    c.setAttribute('class', 'led');
    c.dataset.pos = String(i);
    svg.appendChild(c);
  }
  svg.dataset.built = '1';
}
function deriveBannerThreat() {
  // Gather candidates from BOTH sources, pick the highest alarm level
  // (tie-broken by smallest distance). PFLAU's summary alarm field
  // can lag the per-target PFLAA alarm by one frame on some firmware,
  // and on Classic FLARM the spec lets PFLAU report 0 even when an
  // individual PFLAA target carries an in-band alarm. Taking the max
  // ensures the banner border + chip + LED ring all light up the
  // moment ANY source flags a threat.
  const candidates = [];
  const pf = FlarmTraffic.threat;
  const pfFresh = pf
    && pf.relBearing != null && pf.relDistance != null
    && (performance.now() - pf.ts) < 4000;
  if (pfFresh) {
    candidates.push({
      alarmType:   pf.alarmType | 0,
      alarmLevel:  pf.alarmLevel | 0,
      relBearing:  pf.relBearing,
      relVertical: pf.relVertical,
      relDistance: pf.relDistance,
      id:          pf.id,
      ts:          pf.ts,
    });
  }
  const trk = radarRotationDeg();
  const nowMs = performance.now();
  for (const [id, t] of FlarmTraffic.targets) {
    if (nowMs - t.ts > FlarmTraffic.freshMs) continue;  // coasting target — don't drive banner
    const dist = Math.hypot(t.north, t.east);
    if (dist === 0) continue;
    const worldBrg = (Math.atan2(t.east, t.north) * 180 / Math.PI + 360) % 360;
    candidates.push({
      alarmLevel:  t.alarm | 0,
      relBearing:  (worldBrg - trk + 360) % 360,
      relVertical: t.vert,
      relDistance: dist,
      id,
      ts: t.ts,
    });
  }
  if (!candidates.length) return { primary: null, secondaries: [], countAtPrimaryLevel: 0 };
  // Highest alarm wins; ties broken by closest distance.
  candidates.sort((a, b) => {
    if (b.alarmLevel !== a.alarmLevel) return b.alarmLevel - a.alarmLevel;
    return (a.relDistance ?? Infinity) - (b.relDistance ?? Infinity);
  });
  const primary = candidates[0];
  // Dedupe PFLAU echoes of a PFLAA target by id; the per-target PFLAAs
  // already cover those, so we don't want PFLAU inflating the count or
  // double-painting a pip.
  const seenIds = new Set();
  if (primary.id) seenIds.add(primary.id);
  const secondaries = [];
  let countAtPrimaryLevel = 1;
  for (let i = 1; i < candidates.length; i++) {
    const c = candidates[i];
    if (c.id && seenIds.has(c.id)) continue;
    if (c.id) seenIds.add(c.id);
    if (c.alarmLevel === primary.alarmLevel) countAtPrimaryLevel++;
    if (c.alarmLevel >= 2) secondaries.push(c);
  }
  return { primary, secondaries, countAtPrimaryLevel };
}
function drawFlarmBanner() {
  buildFlarmBannerRing();
  const { primary, secondaries, countAtPrimaryLevel } = deriveBannerThreat();
  const leds = document.querySelectorAll('#ft-banner-ring .led');
  const levelClass = (l) => l >= 3 ? 'urgent' : l === 2 ? 'alarm' : l === 1 ? 'warn' : 'on';
  // Decide the primary LED bearing-bucket + colour class.
  let activePos = -1;
  let cls = 'on';  // green for non-alarmed nearest target
  if (primary && primary.relBearing != null) {
    activePos = Math.round(((primary.relBearing % 360 + 360) % 360) / 30) % 12;
    cls = levelClass(primary.alarmLevel | 0);
  }
  // Refresh / consult the decay tail (1.5 s) so a one-frame PFLAU
  // dropout doesn't flicker the alarm class off the banner.
  const now = performance.now();
  const liveLevel = primary ? (primary.alarmLevel | 0) : 0;
  if (liveLevel >= 1) {
    bannerAlarmHold.level = liveLevel;
    bannerAlarmHold.until = now + 1500;
  }
  const heldLevel = (now < bannerAlarmHold.until) ? bannerAlarmHold.level : 0;
  const displayLevel = Math.max(liveLevel, heldLevel);
  setAlarmOverlay(displayLevel, primary);
  // Banner-wide alarm reinforcement (border tint + bg wash + corner
  // chip + pulse on level 3). Driven by the held level so brief
  // PFLAU/PFLAA frame-lag doesn't visibly toggle the alarm state.
  const banner = document.getElementById('ft-banner');
  if (banner) {
    banner.classList.remove('alarm-1','alarm-2','alarm-3');
    if (displayLevel >= 1 && displayLevel <= 3) banner.classList.add('alarm-' + displayLevel);
    const chip = document.getElementById('ft-banner-alarm-chip');
    if (chip) {
      const word = displayLevel >= 3 ? 'URGENT' : displayLevel === 2 ? 'ALARM' : displayLevel === 1 ? 'WARN' : '';
      // Append `×N` only when there are 2+ targets at the dominant level
      // AND the chip word reflects that live level (don't append a count
      // during the decay tail when liveLevel has already dropped).
      const count = (liveLevel === displayLevel && countAtPrimaryLevel > 1) ? countAtPrimaryLevel : 0;
      chip.textContent = word ? (count ? `${word} ×${count}` : word) : '';
    }
  }
  // Bucket the secondary pips, higher level wins on collisions, primary
  // bucket is reserved for the dominant pip.
  const secondaryBucket = new Map();  // pos -> alarmLevel
  for (const s of secondaries) {
    if (s.relBearing == null) continue;
    const pos = Math.round(((s.relBearing % 360 + 360) % 360) / 30) % 12;
    if (pos === activePos) continue;
    const prev = secondaryBucket.get(pos) ?? 0;
    if ((s.alarmLevel | 0) > prev) secondaryBucket.set(pos, s.alarmLevel | 0);
  }
  leds.forEach((el, i) => {
    el.classList.remove('on','warn','alarm','urgent','warn-2','alarm-2','urgent-2');
    if (i === activePos) {
      el.classList.add(cls);
      return;
    }
    const sl = secondaryBucket.get(i);
    if (sl) el.classList.add(levelClass(sl) + '-2');
  });
  // Side panel — relative altitude (sign + abs value, ▲/▼-tinted).
  const sign = document.getElementById('ft-banner-alt-sign');
  const val  = document.getElementById('ft-banner-alt-val');
  if (primary && primary.relVertical != null) {
    const v = primary.relVertical | 0;
    sign.textContent = v > 0 ? '+' : v < 0 ? '−' : ' ';
    val.textContent  = Math.abs(v).toString().padStart(2, '0');
  } else {
    sign.textContent = '·'; val.textContent = '—';
  }
  // Centre of the clock — distance to active threat, always X.X km.
  const distVal = document.getElementById('ft-banner-dist-val');
  if (distVal) {
    distVal.textContent = (primary && primary.relDistance != null)
      ? (primary.relDistance / 1000).toFixed(1)
      : '0.0';
  }
  // Vertical band chevrons (▲ ● ▼) — light the matching glyph and tint
  // the altitude readout the same colour so the cue is doubled.
  const bands = ['above','level','below'];
  let activeBand = null;
  if (primary && primary.relVertical != null) {
    activeBand = primary.relVertical >  50 ? 'above'
              : primary.relVertical < -50 ? 'below' : 'level';
  }
  for (const b of bands) {
    const el = document.getElementById('ft-band-' + b);
    if (el) el.classList.toggle('on', b === activeBand);
  }
  const altWrap = document.getElementById('ft-banner-alt');
  if (altWrap) {
    if (activeBand && activeBand !== 'level') altWrap.dataset.band = activeBand;
    else delete altWrap.dataset.band;
  }
  // Status pills — driven by PFLAU when fresh, otherwise inferred from
  // the WS status feed (ownTrack ≠ null implies a 2D+ GPS fix; presence
  // of PFLAA traffic implies RX is alive).
  const s = FlarmTraffic.status;
  const stale = !s || (performance.now() - s.ts) > 5000;
  const haveTraffic = FlarmTraffic.targets.size > 0;
  const rxOn  = !stale ? (s.rx > 0)   : haveTraffic;
  const txOn  = !stale ? (s.tx === 1) : false;
  const gpsOn = !stale ? (s.gps > 0)  : (FlarmTraffic.ownTrack != null);
  const setPill = (id, on) => {
    const el = document.getElementById(id);
    if (el) el.classList.toggle('on', !!on);
  };
  setPill('ft-banner-rx',  rxOn);
  setPill('ft-banner-tx',  txOn);
  setPill('ft-banner-gps', gpsOn);
}

function drawFlarmRadar() {
  const c = document.getElementById('ft-radar');
  if (!c) return;
  const ctx = c.getContext('2d');
  // Drawing is in CSS pixels; the backing store is css × devicePixelRatio
  // (sizeRadar), so the radar stays sharp on a phone.
  const w = FlarmTraffic.css || c.width, h = w;
  const dpr = FlarmTraffic.dpr || 1;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  const C = RadarColors.get();
  ctx.fillStyle = C.bg;
  ctx.fillRect(0, 0, w, h);
  const cx = w/2, cy = h/2;
  const r  = Math.min(cx, cy) - 10;
  // Heading-up rotation. PFLAA gives positions in the world North-East
  // frame; we rotate the world by -ownTrack so the nose is at the top.
  // No GPS fix → ownTrack=null → fall back to North-up (rot=0).
  // CirclingDetector also pins rot=0 while own-ship is thermalling so
  // the world doesn't spin under the pilot once per ~30 s circle.
  const trkDeg = radarRotationDeg();
  const trkRad = trkDeg * Math.PI / 180;
  const cosT = Math.cos(trkRad), sinT = Math.sin(trkRad);
  // Project a (north, east) vector in metres to canvas (x, y) under the
  // current rotation. Returns canvas-space coordinates.
  const project = (north, east, scale) => {
    const forward = north * cosT + east  * sinT;
    const right   = east  * cosT - north * sinT;
    return [cx + right * scale, cy - forward * scale];
  };
  // Range rings, always centred (no rotation needed).
  ctx.strokeStyle = C.ring;
  ctx.lineWidth = 1;
  for (let i = 1; i <= 4; i++) {
    ctx.beginPath();
    ctx.arc(cx, cy, r * i / 4, 0, Math.PI * 2);
    ctx.stroke();
  }
  // Cardinal axes & labels — rotate with the world so N points to true
  // north regardless of own heading.
  const cardScale = r / r; // r metres → r px exactly, used as a unit length
  // Axis lines: N↔S and E↔W in world frame, projected.
  ctx.strokeStyle = C.axis;
  ctx.beginPath();
  {
    const [nx, ny] = project( r, 0, 1);
    const [sx, sy] = project(-r, 0, 1);
    const [ex, ey] = project( 0, r, 1);
    const [wx, wy] = project( 0,-r, 1);
    ctx.moveTo(nx, ny); ctx.lineTo(sx, sy);
    ctx.moveTo(ex, ey); ctx.lineTo(wx, wy);
  }
  ctx.stroke();
  // Cardinal labels at world-frame edges. Text stays upright (drawn in
  // display frame) but its position rotates.
  ctx.fillStyle = C.label;
  ctx.font = '600 13px system-ui, sans-serif';
  ctx.textAlign = 'center';
  ctx.textBaseline = 'middle';
  {
    const inset = r - 8;
    const [nx, ny] = project( inset, 0, 1);
    const [sx, sy] = project(-inset, 0, 1);
    const [ex, ey] = project( 0, inset, 1);
    const [wx, wy] = project( 0,-inset, 1);
    ctx.fillText('N', nx, ny);
    ctx.fillText('S', sx, sy);
    ctx.fillText('E', ex, ey);
    ctx.fillText('W', wx, wy);
  }
  // Heading / circling badge — top-RIGHT corner so it doesn't compete
  // with the cardinal "N" label, full-black so it's actually readable
  // at a glance instead of fading into the background. Circling state
  // also goes bold + slightly larger to make the auto-lock visible
  // from across the cockpit instead of a 10 px grey whisper.
  if (FlarmTraffic.ownTrack != null) {
    const hdg = FlarmTraffic.ownTrack.toFixed(0).padStart(3,'0');
    const tag = CirclingDetector.circling ? `Circling · north up` : `Track ${hdg}°`;
    ctx.fillStyle = C.ink;
    ctx.font = CirclingDetector.circling ? '700 13px system-ui, sans-serif' : '13px system-ui, sans-serif';
    ctx.textAlign = 'right';
    ctx.fillText(tag, w - 8, 14);
  } else {
    ctx.fillStyle = C.ink2;
    ctx.font = '13px system-ui, sans-serif';
    ctx.textAlign = 'right';
    ctx.fillText('North up · no GPS', w - 8, 14);
  }
  // Range label (outermost ring)
  ctx.fillStyle = C.ink2;
  ctx.font = '12px system-ui, sans-serif';
  ctx.textAlign = 'left';
  const rangeKm = FlarmTraffic.rangeM / 1000;
  const rangeTxt = rangeKm >= 1 ? rangeKm.toFixed(rangeKm < 10 ? 1 : 0) + ' km'
                                : FlarmTraffic.rangeM + ' m';
  ctx.fillText(rangeTxt, cx + 4, cy - 6);
  // Own ship — solid filled triangle (dark). Screen-frame angle is
  // (ownTrack − rotation): 0 in heading-up (symbol IS the nose), but
  // when the rose is locked North-up while circling, the triangle
  // rotates with actual heading so its nose remains a true reference
  // for "where is that target relative to me right now?". Same applies
  // to manual North-up and to no-GPS-fix (where ownTrack is null and
  // we fall back to a static "pointing up" triangle).
  {
    const ownDeg = (FlarmTraffic.ownTrack != null)
      ? (FlarmTraffic.ownTrack - trkDeg) : 0;
    const ownRad = ownDeg * Math.PI / 180;
    ctx.save();
    ctx.translate(cx, cy);
    ctx.rotate(ownRad);
    ctx.fillStyle = C.ink;
    ctx.beginPath();
    ctx.moveTo(0, -8);
    ctx.lineTo(-6, 6);
    ctx.lineTo(6, 6);
    ctx.closePath();
    ctx.fill();
    ctx.restore();
  }
  // Threat-level halo: tint the outermost ring when an alarm is active.
  // Effective alarm level = max(PFLAU summary, highest per-target PFLAA)
  // — but only counts FRESH sources. Stale/coasting targets must not
  // drive a phantom alarm; their absence of a current heartbeat means
  // we don't actually know their state.
  const nowMs = performance.now();
  const isFresh = (t) => (nowMs - t.ts) <= FlarmTraffic.freshMs;
  let alarm = (FlarmTraffic.alarmLevel | 0);  // pruneTrafficTargets already zeroes this when PFLAU goes stale
  for (const [, t] of FlarmTraffic.targets) {
    if (isFresh(t) && (t.alarm | 0) > alarm) alarm = (t.alarm | 0);
  }
  if (alarm > 0) {
    ctx.strokeStyle = alarm >= 3 ? C.urgent : alarm === 2 ? C.alarm : C.warn;
    ctx.lineWidth = 3;
    ctx.beginPath();
    ctx.arc(cx, cy, r - 1, 0, Math.PI * 2);
    ctx.stroke();
    ctx.lineWidth = 1;
  }
  // Targets — projected through the heading-up transform so a target
  // at relative-north=1000/east=0 sits at "12 o'clock on the display"
  // when own track is 0°, and at "9 o'clock" when own track is 90°.
  // Stale targets render with a dimmed grey wash; the position is the
  // last-known one so the pilot remembers "they were here."
  const scale = r / FlarmTraffic.rangeM;
  for (const [id, t] of FlarmTraffic.targets) {
    const [px, py] = project(t.north, t.east, scale);
    if (px < 0 || px > w || py < 0 || py > h) continue;
    const fresh = isFresh(t);
    const color = fresh ? targetColorFor(t) : C.stale;
    ctx.save();
    if (!fresh) ctx.globalAlpha = 0.5;
    drawTargetSymbol(ctx, px, py, t, color);
    // Label — primary is CN (DDB hit), then registration tail, else hex tail.
    const ddb = ddbLookup(id);
    let primary = '';
    if (ddb && ddb.cn)        primary = ddb.cn;
    else if (ddb && ddb.reg)  primary = ddb.reg;
    else if (id)              primary = id.slice(-3);
    // Climb suffix: PFLAA ClimbRate (m/s, FTD-014 §B.1.2). Only show
    // when |climb| ≥ 0.3 m/s — XCSoar / LK8000 deliberately don't gate
    // a thermalling icon on this signal because PFLAA's 1 Hz TurnRate
    // is too noisy, but the climb *number* is the right cue: it tells
    // the pilot "this guy is going up, follow him to the lift" without
    // adding an icon they'd have to learn.
    const climb = (typeof t.climb === 'number' && Math.abs(t.climb) >= 0.3) ? t.climb : null;
    const climbTxt = climb != null
      ? `  ${climb > 0 ? '↑' : '↓'}${Math.abs(climb).toFixed(1)}`
      : '';
    const altTxt = (t.vert >= 0 ? '+' : '') + t.vert + ' m' + climbTxt;
    ctx.font = '12px system-ui, sans-serif';
    ctx.textAlign = 'left';
    ctx.textBaseline = 'middle';
    const labelOff = ((t.alarm | 0) >= 3 ? 8 : 6) + 4;
    if (primary) {
      ctx.fillStyle = fresh ? C.ink : C.stale;
      ctx.font = '600 12px system-ui, sans-serif';
      ctx.fillText(primary, px + labelOff, py - 7);
      ctx.fillStyle = fresh ? C.ink2 : C.stale;
      ctx.font = '12px system-ui, sans-serif';
      ctx.fillText(altTxt, px + labelOff, py + 7);
    } else {
      ctx.fillStyle = fresh ? C.ink2 : C.stale;
      ctx.fillText(altTxt, px + labelOff, py);
    }
    ctx.restore();
  }
}

let _flarmRadarLoopArmed = false;
function startFlarmRadarLoop() {
  if (_flarmRadarLoopArmed) return;
  _flarmRadarLoopArmed = true;
  let lastPrune = 0;
  function tick(ts) {
    if (ts - lastPrune > 1000) { pruneTrafficTargets(); lastPrune = ts; }
    if (FlarmTraffic.dirty) {
      // The display and the overlay follow every frame; the radar and the
      // list only matter while Traffic is on screen.
      if (currentView() === 'traffic') { drawFlarmRadar(); renderNearby(); }
      drawFlarmBanner();
      FlarmTraffic.dirty = false;
    }
    requestAnimationFrame(tick);
  }
  requestAnimationFrame(tick);
}

// FLARM-tab radar wiring: zoom controls, target tap, DDB lookup load.
const RADAR_ZOOM_STEPS_M = [1000, 2000, 3000, 5000, 7500, 10000, 15000, 20000, 30000, 50000];
function radarZoomLabel(m) {
  return m >= 1000 ? (m / 1000) + ' km' : m + ' m';
}
function applyRadarZoom() {
  FlarmTraffic.rangeM = RADAR_ZOOM_STEPS_M[FlarmTraffic.zoomIdx];
  FlarmTraffic.dirty  = true;
  const lbl = document.getElementById('ft-zoom-label');
  if (lbl) lbl.textContent = radarZoomLabel(FlarmTraffic.rangeM);
  // + (zoom in) is at smaller idx (smaller range, closer view); − (zoom out)
  // walks idx upward toward 50 km. Disable buttons at the ends.
  const inn = document.getElementById('ft-zoom-in');
  const out = document.getElementById('ft-zoom-out');
  if (inn) inn.disabled = FlarmTraffic.zoomIdx <= 0;
  if (out) out.disabled = FlarmTraffic.zoomIdx >= RADAR_ZOOM_STEPS_M.length - 1;
  try { localStorage.setItem('cfb.radar.zoom', String(FlarmTraffic.zoomIdx)); } catch(_){}
}

/* ——— OGN-DDB / FlarmNet lookup. The ~2 MB JSON lives on the SD card at
 * /sdcard/ddb/ddb.json. The portal pulls it at startup, parses once into
 * a Map keyed by upper-case 6-hex device_id, and uses it to enrich PFLAA
 * targets with registration / CN / aircraft model. As of 2026-05-03
 * the bridge does the lookup itself (see ddb_lookup.cpp): on each new
 * $PFLAA id it scans the SD-resident JSON and pushes one ws-topic
 * "ddb" frame back per aircraft, ~80 bytes each. We populate this
 * Map from those frames in onDdbResolved(). The 'ready'/'loading'/
 * 'error' states below are now only reached via the manual-reload
 * button (Library → Aircraft DB) which still uses the old bulk
 * fetch for an explicit refresh-and-display flow. Normal operation
 * uses 'live'. */
const DdbState = {
  map: new Map(),       // "ABC123" -> {reg, cn, model, type}
  status: 'unknown',    // 'unknown' | 'live' | 'absent'
  activeName: '',       // best-effort browser-side filename for UI display
};
function ddbLookup(idHex) {
  if (!idHex) return null;
  return DdbState.map.get(idHex.toUpperCase()) || null;
}
/* The previous client-side bulk-fetch DDB pipeline (Web-Worker JSON
 * parser, chunked-parser fallback, retry, error toast, ~200 lines of
 * plumbing) was removed on 2026-05-03 once the bridge took over name
 * resolution. The map is now populated entirely by `ddb` WS frames in
 * onDdbResolved(). To force a refresh after uploading a new DDB via
 * the Library pane, restart the bridge — ddb_lookup_init reads the
 * SD-resident JSON at ws_server::attach() time. */
// (~190 lines of bulk-fetch DDB pipeline removed 2026-05-03 — see the
// comment above ddbLookup. Resolution now lives on the bridge.)


function updateDdbUi() {
  const stat   = document.getElementById('ddb-status');
  const active = document.getElementById('ddb-active-name');
  const count  = document.getElementById('ddb-count');
  if (active) active.textContent = DdbState.activeName || '—';
  const liveCount = DdbState.map ? DdbState.map.size : 0;
  if (count) count.textContent = liveCount.toLocaleString();
  if (stat) {
    if (DdbState.status === 'absent')
      stat.textContent = 'No DDB on SD card.';
    else if (liveCount > 0)
      stat.textContent = `${liveCount.toLocaleString()} aircraft resolved this session`;
    else
      stat.textContent = 'Resolving aircraft as traffic appears…';
  }
  // Folder-browser count chip + list line. The active filename here is
  // best-effort from localStorage — the bridge picks the actual file
  // alphabetically at boot (see ddb_lookup_init), so for a definitive
  // view the user can list /api/sd/ddb.
  const c = document.getElementById('sd-c-ddb');
  const localActive = activeDdbName();
  if (c) c.textContent = DdbState.status === 'absent' ? '0 files'
                       : localActive ? '1 file' : '—';
  const ul = document.getElementById('sd-ddb-list');
  if (ul) {
    if (DdbState.status === 'absent')
      ul.innerHTML = '<li class="empty">(empty)</li>';
    else if (localActive)
      ul.innerHTML = `<li><span class="mono">${esc(localActive)}</span><span class="dim"> · active</span></li>`;
    else
      ul.innerHTML = '<li class="empty">…</li>';
  }
}

/* ——— Target tap / detail drawer ——— */
function openTargetDrawer(t, id) {
  const d  = document.getElementById('ft-target-drawer');
  const tt = document.getElementById('ft-tt-title');
  const kv = document.getElementById('ft-tt-kv');
  if (!d || !kv) return;
  const ddb = ddbLookup(id);
  const titleParts = [];
  if (ddb && ddb.cn)       titleParts.push(ddb.cn);
  if (ddb && ddb.reg)      titleParts.push(ddb.reg);
  if (ddb && ddb.model)    titleParts.push(ddb.model);
  if (!titleParts.length)  titleParts.push(id || 'Target');
  if (tt) tt.textContent = titleParts.join(' · ');
  const dist = Math.round(Math.sqrt(t.north * t.north + t.east * t.east));
  const bearing = (Math.round((Math.atan2(t.east, t.north) * 180 / Math.PI) + 360)) % 360;
  const tCode = String(t.type || '0').toUpperCase();
  const tLabel = ACFT_TYPE_LABEL[tCode] || ('Type ' + tCode);
  const rows = [
    ['ID', id || '—'],
    ['Registration', (ddb && ddb.reg) || '—'],
    ['Comp. ID',     (ddb && ddb.cn)  || '—'],
    ['Model',        (ddb && ddb.model) || '—'],
    ['Aircraft type',tLabel + ' (PFLAA ' + tCode + ')'],
    ['Distance',     dist >= 1000 ? (dist/1000).toFixed(2) + ' km' : dist + ' m'],
    ['Bearing',      bearing + '°'],
    ['Rel. altitude',(t.vert >= 0 ? '+' : '') + t.vert + ' m'],
    ['Climb rate',   (t.climb >= 0 ? '+' : '') + (t.climb || 0).toFixed(1) + ' m/s'],
    ['Track',        (t.track | 0) + '°'],
    ['Last seen',    Math.max(0, Math.round((performance.now() - t.ts) / 100) / 10) + ' s ago'],
  ];
  kv.innerHTML = rows.map(([k, v]) =>
    `<div><dt>${esc(k)}</dt><dd class="mono">${esc(String(v))}</dd></div>`
  ).join('');
  d.hidden = false;
}
function closeTargetDrawer() {
  const d = document.getElementById('ft-target-drawer');
  if (d) d.hidden = true;
}
function radarHitTest(canvas, x, y) {
  const w = FlarmTraffic.css || canvas.width, h = w;
  const cx = w / 2, cy = h / 2;
  const r  = Math.min(cx, cy) - 10;
  const scale = r / FlarmTraffic.rangeM;
  // Match drawFlarmRadar's heading-up rotation so a tap on a visible
  // target lands within the hit radius.
  const trkDeg = radarRotationDeg();
  const trkRad = trkDeg * Math.PI / 180;
  const cosT = Math.cos(trkRad), sinT = Math.sin(trkRad);
  let best = null, bestD = 22; // px tolerance
  for (const [id, t] of FlarmTraffic.targets) {
    const forward = t.north * cosT + t.east  * sinT;
    const right   = t.east  * cosT - t.north * sinT;
    const px = cx + right   * scale;
    const py = cy - forward * scale;
    const d  = Math.hypot(px - x, py - y);
    if (d < bestD) { best = {id, t}; bestD = d; }
  }
  return best;
}

function wireFlarmTab() {
  // Zoom controls: discrete steps so the canvas always shows clean
  // tick rings. Persist last zoom across reloads. Initial idx = "5 km".
  let savedIdx = 3;
  try {
    const v = parseInt(localStorage.getItem('cfb.radar.zoom'), 10);
    if (!isNaN(v) && v >= 0 && v < RADAR_ZOOM_STEPS_M.length) savedIdx = v;
  } catch(_){}
  FlarmTraffic.zoomIdx = savedIdx;
  applyRadarZoom();
  // Map convention: + zooms in (closer view, smaller range value); − zooms
  // out (wider view, larger range value).
  const zi = document.getElementById('ft-zoom-in');
  const zo = document.getElementById('ft-zoom-out');
  if (zi) zi.addEventListener('click', () => {
    if (FlarmTraffic.zoomIdx > 0) { FlarmTraffic.zoomIdx--; applyRadarZoom(); }
  });
  if (zo) zo.addEventListener('click', () => {
    if (FlarmTraffic.zoomIdx < RADAR_ZOOM_STEPS_M.length - 1) { FlarmTraffic.zoomIdx++; applyRadarZoom(); }
  });
  // Tap target → drawer.
  const cv = document.getElementById('ft-radar');
  if (cv) cv.addEventListener('click', (ev) => {
    const rect = cv.getBoundingClientRect();
    const x = ev.clientX - rect.left;   // drawing is in CSS px
    const y = ev.clientY - rect.top;
    const hit = radarHitTest(cv, x, y);
    if (hit) openTargetDrawer(hit.t, hit.id);
  });
  // Drawer close
  const xb = document.getElementById('ft-tt-close');
  if (xb) xb.addEventListener('click', closeTargetDrawer);
  // Full-screen radar toggle. Adds .full to #ft-card so the card pops
  // out over the viewport; ESC and a second tap on the toggle restore
  // the inline view. Mark the canvas dirty after toggling so it
  // repaints at the new size on the next rAF.
  const fsBtn = document.getElementById('ft-fullscreen-toggle');
  const ftCard = document.getElementById('ft-card');
  const setFullscreen = (on) => {
    if (!ftCard || !fsBtn) return;
    ftCard.classList.toggle('full', on);
    document.body.classList.toggle('radar-full', on);
    fsBtn.textContent = on ? '×' : '⤢';
    fsBtn.setAttribute('aria-label', on ? 'Close full-screen radar' : 'Full-screen radar');
    requestAnimationFrame(sizeRadar);
  };
  if (fsBtn && ftCard) fsBtn.addEventListener('click', () => {
    setFullscreen(!ftCard.classList.contains('full'));
  });
  document.addEventListener('keydown', (ev) => {
    if (ev.key === 'Escape' && ftCard && ftCard.classList.contains('full')) {
      setFullscreen(false);
    }
  });
  const dr = document.getElementById('ft-target-drawer');
  if (dr) dr.addEventListener('click', (ev) => { if (ev.target === dr) closeTargetDrawer(); });
  // Pinch-to-zoom on the canvas (touch).
  let pinchStartDist = 0, pinchStartIdx = savedIdx;
  if (cv) {
    cv.addEventListener('touchstart', (ev) => {
      if (ev.touches.length === 2) {
        const [a, b] = ev.touches;
        pinchStartDist = Math.hypot(a.clientX - b.clientX, a.clientY - b.clientY);
        pinchStartIdx  = FlarmTraffic.zoomIdx;
        ev.preventDefault();
      }
    }, {passive: false});
    cv.addEventListener('touchmove', (ev) => {
      if (ev.touches.length !== 2 || !pinchStartDist) return;
      const [a, b] = ev.touches;
      const d = Math.hypot(a.clientX - b.clientX, a.clientY - b.clientY);
      const ratio = d / pinchStartDist;
      // Each doubling shifts ~3 zoom steps (matches the geometric step ladder).
      const delta = -Math.round(Math.log2(ratio) * 3);
      const next  = Math.min(RADAR_ZOOM_STEPS_M.length - 1, Math.max(0, pinchStartIdx + delta));
      if (next !== FlarmTraffic.zoomIdx) { FlarmTraffic.zoomIdx = next; applyRadarZoom(); }
      ev.preventDefault();
    }, {passive: false});
    cv.addEventListener('touchend', () => { pinchStartDist = 0; });
  }
  // Nearby rows open the same detail sheet as a tap on the target.
  const nb = document.getElementById('ft-nearby');
  const openRow = (li) => {
    const id = li && li.dataset.id;
    const t = id && FlarmTraffic.targets.get(id);
    if (t) openTargetDrawer(t, id);
  };
  if (nb) {
    nb.addEventListener('click', ev => openRow(ev.target.closest('li[data-id]')));
    nb.addEventListener('keydown', ev => { if (ev.key === 'Enter') openRow(ev.target.closest('li[data-id]')); });
  }
  // Size the canvas to its box now and whenever the box changes.
  if (window.ResizeObserver) new ResizeObserver(sizeRadar).observe(document.getElementById('ft-radar-box'));
  window.addEventListener('resize', sizeRadar);
  sizeRadar();
  startFlarmRadarLoop();
  // Bridge-side DDB resolution: ws_server emits one `{topic:"ddb",data:...}`
  // frame per first-seen aircraft id (see onDdbResolved). No bulk fetch
  // on page load anymore — the 2 MB transfer was fragile over weak iPhone
  // Wi-Fi and the failure toast was the headline FLARM-tab bug.
  if (!DdbState.map) DdbState.map = new Map();
  if (!DdbState.status || DdbState.status === 'unknown') {
    DdbState.status = 'live';   // fed incrementally by WS; never bulk-loads
    updateDdbUi();
  }
}

/* ——— PFLAC glossary — one-line plain-language gloss for each FLARM
 * configuration key from FTD-014. Drives `title=` tooltips on the .key
 * and .dim.mono chips inside the FLARM Settings push view, so a pilot
 * who hovers / long-presses a cryptic abbreviation gets the spec
 * description instead of having to open the PDF. The lookup is keyed
 * by the upper-case PFLAC keyword extracted from the chip text — the
 * surrounding "· " or "ones digit" decoration is stripped. */
const PFLAC_GLOSSARY = {
  PRIV:         'Stealth mode — reduces broadcast resolution. Consult club rules.',
  NOTRACK:      'Disables upload to live tracking networks (opt-out).',
  ID:           '24-bit ICAO aircraft address override. 0xFFFFFF (=FFFFFF) = unset.',
  CFLAGS:       'Configuration flags bitfield. Bit 1 = competition mode (reduced alarms).',
  ACFT:         'Aircraft type (1=glider, 2=tow plane, 3=heli, …).',
  RANGE:        'Maximum horizontal distance of received aircraft.',
  VRANGE:       'Maximum vertical distance of received aircraft.',
  THRE:         'Ground-speed threshold below which the aircraft is treated as on ground.',
  LOGINT:       'IGC flight recording interval, in seconds.',
  NMEAOUT:      'NMEA output for the (only) data port. Ones digit = sentence set, tens digit = protocol version.',
  NMEAOUT1:     'NMEA output for data port 1. Ones digit = sentence set, tens digit = protocol version.',
  NMEAOUT2:     'NMEA output for data port 2. Ones digit = sentence set, tens digit = protocol version.',
  BAUD:         'Data port baud rate enum (0=4800, 1=9600, 2=19200, …, 7=230400).',
  BAUD1:        'Data port 1 baud rate enum (0=4800, 1=9600, 2=19200, …, 7=230400).',
  BAUD2:        'Data port 2 baud rate enum (0=4800, 1=9600, 2=19200, …, 7=230400).',
  PILOT:        'Pilot name (IGC flight recording header).',
  COPIL:        'Co-pilot name (IGC flight recording header).',
  GLIDERID:     'Aircraft registration (IGC flight recording header).',
  GLIDERTYPE:   'Aircraft type (IGC flight recording header).',
  COMPID:       'Competition ID (IGC flight recording header).',
  COMPCLASS:    'Competition class (IGC flight recording header).',
  PCASRANGE:    'PCAS / Mode-S horizontal range setpoint, metres. 0 disables.',
  PCASVRANGE:   'PCAS / Mode-S vertical range setpoint, metres.',
  ADSBRANGE:    'ADS-B horizontal range setpoint, metres. 0 disables.',
  ADSBVRANGE:   'ADS-B vertical range setpoint, metres.',
  ADSBWARNINGS: 'PFLAU alerts for ADS-B traffic. Targets are still received either way.',
  PCASBEEP:     'Internal buzzer for non-directional (Mode-C / S) targets.',
  PCASPFLAU:    'Output PCAS / Mode-S targets on PFLAU of this data port.',
  PCASPFLAU1:   'Output PCAS / Mode-S targets on PFLAU of data port 1.',
  PCASPFLAU2:   'Output PCAS / Mode-S targets on PFLAU of data port 2.',
  MODESALT:     'Use altitude reported by the own Mode-S transponder rather than internal baro.',
  OWNMODEC:     'Own Mode-C suppression policy (aggressive vs. less-aggressive).',
  CLEARLOGS:    'Erases all on-board IGC logs. Cannot be undone.',
  CLEAROBST:    'Erases the on-board obstacle database. Reload via FLARM Tool.',
  CLEARMEM:     'Erases logs + obstacles + config. FLARM reboots.',
  HWVER:        'Hardware version of the FLARM device.',
  SWVER:        'Firmware version of the FLARM device.',
  SWEXP:        'Firmware expiration date (FLARM enforces an annual update cycle).',
  SER:          'Serial number of the FLARM device.',
  DEVTYPE:      'Hardware version (richer detail than HWVER).',
  DEVICEID:     'Internal device identifier.',
  REGION:       'Region code for the regulatory zone the FLARM may operate in.',
  RADIOID:      'Radio identifier currently being broadcast.',
  CAP:          'Comma-separated list of feature bits supported by this device.',
  OBSTDB:       'Obstacle subsystem status (loaded/missing/expired + version).',
  BUILD:        'Software build number.',
  LS:           'List of configuration files saved in the device memory.',
  TASK:         'Currently declared task. Multi-line response on read-back.',
};
function applyPflacGlossary() {
  const view = document.getElementById('view-flarmcfg');
  if (!view) return;
  view.querySelectorAll('.key, .dim.mono').forEach(chip => {
    if (chip.title) return;  // respect a hand-written tooltip
    const txt = (chip.textContent || '').trim();
    // Pull the first ALL-CAPS token (with optional digits, allowing names
    // like NMEAOUT2 / PCASPFLAU1) from anywhere in the chip — this skips
    // surrounding "· " decoration and "ones digit" suffixes.
    const m  = txt.match(/[A-Z][A-Z0-9_]{1,}/);
    const key = m && m[0];
    if (key && PFLAC_GLOSSARY[key]) chip.title = key + ' — ' + PFLAC_GLOSSARY[key];
  });
}

// Active DDB filename (under /sdcard/ddb/<name>) is remembered in
// localStorage. The portal pulls /api/sd/ddb to list available files,
// /api/sd/ddb/<name> to stream the chosen one.
const DDB_LS_ACTIVE = 'cfb.ddb.active';
function activeDdbName() {
  try { return localStorage.getItem(DDB_LS_ACTIVE) || ''; } catch(_) { return ''; }
}
function setActiveDdbName(name) {
  try { localStorage.setItem(DDB_LS_ACTIVE, name || ''); } catch(_) {}
}
async function refreshDdbSdPicker() {
  const sel = document.getElementById('ddb-imp-sd-file');
  const status = document.getElementById('ddb-imp-sd-status');
  if (!sel) return [];
  sel.innerHTML = '<option value="">Pick a file</option>';
  sel.disabled = true;
  if (MOCK) { if (status) status.textContent = 'No SD card (preview)'; return []; }
  try {
    const r = await fetch('/api/sd/ddb');
    if (!r.ok) throw new Error('HTTP ' + r.status);
    const j = await r.json();
    const files = (j && j.files) || [];
    if (!j.mounted) {
      if (status) status.textContent = '(no SD card)';
      return [];
    }
    if (!files.length) {
      if (status) status.textContent = '(no .json files in /sdcard/ddb/)';
      return [];
    }
    const active = activeDdbName();
    for (const f of files) {
      const o = document.createElement('option');
      o.value = f.name;
      o.textContent = `${f.name}  (${(f.size_bytes / 1024 / 1024).toFixed(2)} MB)` + (f.name === active ? '  · active' : '');
      sel.appendChild(o);
    }
    if (active && files.some(f => f.name === active)) sel.value = active;
    sel.disabled = false;
    if (status) status.textContent = `(${files.length} file${files.length === 1 ? '' : 's'})`;
    return files;
  } catch (e) {
    if (status) status.textContent = '(list failed)';
    return [];
  }
}
function wireDdbUi() {
  const fileInp   = document.getElementById('ddb-imp-file');
  const sdSel     = document.getElementById('ddb-imp-sd-file');
  const sdRefresh = document.getElementById('btn-ddb-imp-sd-refresh');
  const btnAct    = document.getElementById('btn-ddb-activate');
  const btnDelete = document.getElementById('btn-ddb-delete');
  const bar       = document.getElementById('ddb-bar');
  const fill      = document.getElementById('ddb-bar-fill');

  function pickedSource() {
    const r = document.querySelector('input[name="ddb-imp-source"]:checked');
    return r ? r.value : 'file';
  }
  function refreshActivateBtn() {
    if (!btnAct) return;
    const src = pickedSource();
    btnAct.disabled = src === 'file'
      ? !(fileInp && fileInp.files && fileInp.files.length)
      : !(sdSel && sdSel.value);
  }
  document.querySelectorAll('input[name="ddb-imp-source"]').forEach(r =>
    r.addEventListener('change', refreshActivateBtn));
  if (fileInp) fileInp.addEventListener('change', refreshActivateBtn);
  if (sdSel)   sdSel.addEventListener('change',   refreshActivateBtn);
  if (sdRefresh) sdRefresh.addEventListener('click', refreshDdbSdPicker);

  if (btnAct) btnAct.addEventListener('click', async () => {
    const src = pickedSource();
    btnAct.disabled = true;
    const origLbl = btnAct.textContent;
    try {
      if (src === 'file') {
        if (!fileInp || !fileInp.files.length) return;
        const f = fileInp.files[0];
        if (f.size > 8 * 1024 * 1024) { say('DDB > 8 MB — refuse', 'err'); return; }
        btnAct.textContent = 'Uploading…';
        if (bar)  bar.hidden = false;
        if (fill) fill.style.width  = '0%';
        await new Promise((resolve, reject) => {
          const xhr = new XMLHttpRequest();
          xhr.open('POST', '/api/sd/ddb/' + encodeURIComponent(f.name));
          xhr.setRequestHeader('Content-Type', 'application/json');
          xhr.upload.onprogress = (ev) => {
            if (ev.lengthComputable && fill) fill.style.width = Math.round(ev.loaded / ev.total * 100) + '%';
          };
          xhr.onload  = () => (xhr.status >= 200 && xhr.status < 300) ? resolve() : reject(new Error('HTTP ' + xhr.status));
          xhr.onerror = () => reject(new Error('network'));
          xhr.send(f);
        });
        setActiveDdbName(f.name);
        say(`Uploaded ${f.name} — re-parsing`, 'ok');
      } else {
        if (!sdSel || !sdSel.value) return;
        setActiveDdbName(sdSel.value);
        say(`Active DDB → ${sdSel.value}`, 'ok');
      }
      // Tell the bridge to re-scan the DDB dir and wipe its resolution
      // cache so the freshly-uploaded file takes effect immediately —
      // no reboot required. Failure is non-fatal: the user can always
      // power-cycle as a fallback.
      try {
        const r = await fetch('/api/sd/ddb', { method: 'POST' });
        if (r.ok) {
          const j = await r.json();
          // Also wipe the browser-side cache so stale CN/reg labels
          // disappear; new entries will arrive over the `ddb` topic
          // as PFLAA traffic flows.
          if (DdbState.map) DdbState.map.clear();
          FlarmTraffic.dirty = true;
          updateDdbUi();
          say(`Active DDB → ${j.active || activeDdbName()}`, 'ok');
        } else {
          say(`Active DDB set, but bridge reload failed (HTTP ${r.status}) — restart to apply`, 'err');
        }
      } catch (e) {
        say('Active DDB set, but bridge unreachable — restart to apply', 'err');
      }
      await refreshDdbSdPicker();
    } catch (e) {
      say('Activate failed', 'err');
    } finally {
      btnAct.textContent = origLbl;
      if (bar)  bar.hidden = true;
      if (fill) fill.style.width  = '0%';
      refreshActivateBtn();
    }
  });

  if (btnDelete) btnDelete.addEventListener('click', async () => {
    const name = activeDdbName();
    if (!name) { say('No active DDB', 'err'); return; }
    if (!await openConfirm({title:'Delete from SD?', body:`Delete ${name} from the SD card?`, okLabel:'Delete', danger:true})) return;
    try {
      const r = await fetch('/api/sd/ddb/' + encodeURIComponent(name), { method: 'DELETE' });
      if (!r.ok) throw new Error('HTTP ' + r.status);
      setActiveDdbName('');
      DdbState.map.clear();
      DdbState.status = 'absent';
      FlarmTraffic.dirty = true;
      // Tell the bridge to re-scan so it stops resolving against the
      // file we just deleted. Errors are non-fatal — at worst the
      // bridge keeps trying to scan a missing file (will silently
      // miss every lookup, no crash).
      try { await fetch('/api/sd/ddb', { method: 'POST' }); } catch(_){}
      updateDdbUi();
      await refreshDdbSdPicker();
      say('Deleted', 'ok');
    } catch (e) {
      say('Delete failed', 'err');
    }
  });
  refreshDdbSdPicker();
  updateDdbUi();
}

document.addEventListener('DOMContentLoaded', boot);
document.addEventListener('DOMContentLoaded', wireFlarmTab);
document.addEventListener('DOMContentLoaded', applyPflacGlossary);
document.addEventListener('DOMContentLoaded', wireDdbUi);

// ---- OFFLINE RF SITE SURVEY & AUDIT ENGINE (pure ESM, zero DOM dependencies) ----
// Collects passive RF survey telemetry (Wi-Fi, BLE, Sub-GHz, 433 MHz sensors, Intel anomalies,
// ephemeral ambient audio dB, and Black Box Watch archives) and computes deterministic interference & hygiene metrics.

export const AUDIT_SCHEMA = 'tengen-audit-v1';
export const BAND_LABELS = ['315 MHz', '433.92 MHz', '868 MHz', '915 MHz'];
export const BAND_FREQ_MHZ = [315.0, 433.92, 868.35, 915.0];
export const MAX_TIMELINE_POINTS = 360;
export const MAX_BURSTS = 250;
export const MAX_ANOMALIES = 250;
export const MAX_ZONES = 120;

const clamp = (v, a = 0, b = 1) => (v < a ? a : v > b ? b : v);
const num = (v, d = 0) => {
  const n = Number(v);
  return Number.isFinite(n) ? n : d;
};
const optNum = v => {
  if (v == null || v === '') return null;
  const n = Number(v);
  return Number.isFinite(n) ? n : null;
};

export function estimateBleDistanceM(rssi, txPower = null) {
  const r = num(rssi, -90);
  const ref = (txPower != null && txPower >= -40 && txPower <= 20)
    ? clamp(txPower - 58, -76, -44)
    : -59;
  const d = Math.pow(10, (ref - r) / 22.5);
  return Math.round(d * 10) / 10;
}

export function decimateTimeline(points, maxPts = MAX_TIMELINE_POINTS) {
  if (!Array.isArray(points) || points.length <= maxPts) return points || [];
  const step = Math.ceil(points.length / maxPts);
  const out = [];
  for (let i = 0; i < points.length; i += step) {
    const slice = points.slice(i, i + step);
    const first = slice[0];
    let maxThreat = 0;
    let maxBle = 0;
    let maxWifi = 0;
    let sumSubBursts = 0;
    let floorSum = 0;
    let floorN = 0;
    let audSum = 0;
    let audN = 0;
    let zone = first.zone || 'General';
    let zoneChange = false;
    let anomaly = false;
    for (const p of slice) {
      if (num(p.threat) > maxThreat) maxThreat = num(p.threat);
      if (num(p.ble) > maxBle) maxBle = num(p.ble);
      if (num(p.wifi) > maxWifi) maxWifi = num(p.wifi);
      sumSubBursts += num(p.subBursts);
      if (p.subFloor != null && p.subFloor > -125) { floorSum += p.subFloor; floorN++; }
      if (p.audioDb != null && p.audioDb > -99) { audSum += p.audioDb; audN++; }
      if (p.zoneChange) { zoneChange = true; zone = p.zone || zone; }
      if (p.anomaly) anomaly = true;
    }
    out.push({
      ts: first.ts,
      ble: maxBle,
      trk: Math.max(...slice.map(p => num(p.trk))),
      wifi: maxWifi,
      subFloor: floorN ? Math.round((floorSum / floorN) * 10) / 10 : null,
      subBursts: sumSubBursts,
      audioDb: audN ? Math.round((audSum / audN) * 10) / 10 : null,
      threat: maxThreat,
      zone,
      ...(zoneChange ? { zoneChange: true } : {}),
      ...(anomaly ? { anomaly: true } : {}),
    });
  }
  return out;
}

export function createAuditSession(opts = {}) {
  const nowMs = num(opts.nowMs, Date.now());
  const bandIdx = clamp(Math.round(num(opts.bandIdx, 1)), 0, 3);
  const zone0 = String(opts.initialZone || 'General').trim() || 'General';
  return {
    schema: AUDIT_SCHEMA,
    id: String(opts.id || ('AUD-' + Math.floor(nowMs / 1000).toString(36).toUpperCase())),
    title: String(opts.title || 'RF Site Survey').trim() || 'RF Site Survey',
    mode: opts.mode === 'watch' || opts.mode === 'blackbox' ? opts.mode : 'walkthrough',
    notes: String(opts.notes || '').trim(),
    bandIdx,
    status: opts.status || 'idle',
    startedAt: opts.startedAt != null ? num(opts.startedAt, nowMs) : 0,
    endedAt: opts.endedAt != null ? num(opts.endedAt, 0) : 0,
    pausedMs: num(opts.pausedMs, 0),
    currentZone: zone0,
    zones: [],
    wifi: {},
    ble: {},
    sub: {
      bandIdx,
      freqMhz: BAND_FREQ_MHZ[bandIdx],
      samples: 0,
      floorSum: 0,
      floorMin: null,
      floorMax: null,
      peakRssi: null,
      burstCount: 0,
      lastBurstMs: 0,
      lastBurstState: false,
      bursts: [],
    },
    sensors: {},
    audio: {
      samples: 0,
      sumDb: 0,
      minDb: null,
      maxDb: null,
    },
    intel: {
      places: [],
      currentPlace: '',
      peakActivity: 0,
      peakZ: { ble: 0, subFloor: 0, subBursts: 0, audio: 0 },
      anomalies: [],
    },
    bbEvents: [],
    timeline: [],
    device: {
      name: String(opts.deviceName || 'TENGEN'),
      ver: String(opts.ver || ''),
      batStart: optNum(opts.batStart),
      batEnd: optNum(opts.batEnd),
      theme: String(opts.theme || 'denko'),
      lang: String(opts.lang || 'en'),
    },
  };
}

export function startSession(opts = {}, nowMs = Date.now()) {
  const s = createAuditSession({ ...opts, status: 'running', startedAt: nowMs, nowMs });
  if (opts.autoTagInitial !== false) {
    tagZone(s, s.currentZone, opts.initialNote || '', opts.snap || {}, nowMs);
  }
  return s;
}

export function tagZone(session, zoneName, note = '', snap = {}, nowMs = Date.now()) {
  if (!session) return null;
  const clean = String(zoneName || '').trim().slice(0, 64) || 'Zone';
  session.currentZone = clean;
  if (session.zones.length >= MAX_ZONES) session.zones.shift();
  const cp = {
    idx: session.zones.length + 1,
    ts: nowMs,
    name: clean,
    note: String(note || '').trim().slice(0, 160),
    place: String(snap.place || session.intel.currentPlace || ''),
    wifiCount: num(snap.wifiCount, Object.keys(session.wifi).length),
    bestCh: optNum(snap.bestCh),
    bleCount: num(snap.bleCount, Object.keys(session.ble).length),
    trackers: num(snap.trackers, 0),
    subFloor: optNum(snap.subFloor),
    audioDb: optNum(snap.audioDb),
    lat: optNum(snap.lat),
    lon: optNum(snap.lon),
  };
  session.zones.push(cp);
  if (session.timeline.length) {
    session.timeline[session.timeline.length - 1].zoneChange = true;
    session.timeline[session.timeline.length - 1].zone = clean;
  }
  return cp;
}

function addZoneRef(arr, zone) {
  if (!zone) return;
  if (!arr.includes(zone)) arr.push(zone);
}

export function ingestWifi(session, apsArray, nowMs = Date.now()) {
  if (!session || !Array.isArray(apsArray)) return;
  const zone = session.currentZone || 'General';
  for (const a of apsArray) {
    if (!a) continue;
    const bssid = String(a.b || a.bssid || a.k || '').trim();
    const ssid = String(a.s != null ? a.s : (a.ssid != null ? a.ssid : '')).trim();
    const ch = num(a.c != null ? a.c : a.ch, 0) | 0;
    const key = bssid || (ssid + '@' + ch);
    if (!key) continue;
    const rssi = num(a.r != null ? a.r : a.rs, -100);
    const enc = String(a.e != null ? a.e : (a.enc != null ? a.enc : '')).trim() || 'unknown';
    const bw = num(a.w != null ? a.w : a.bw, 20) | 0;
    const hidden = !ssid;
    const lowEnc = enc.toLowerCase();
    const open = lowEnc === 'open' || lowEnc === 'none';
    const weak = !open && (lowEnc === 'wep' || lowEnc === 'wpa' || lowEnc === 'wpa1');

    let rec = session.wifi[key];
    if (!rec) {
      rec = {
        key,
        bssid: bssid || key,
        ssid,
        hidden,
        ch,
        bw: bw || 20,
        enc,
        open,
        weak,
        rssiMin: rssi,
        rssiMax: rssi,
        rssiSum: rssi,
        samples: 1,
        firstSeen: nowMs,
        lastSeen: nowMs,
        zones: [zone],
      };
      session.wifi[key] = rec;
    } else {
      if (ssid && !rec.ssid) { rec.ssid = ssid; rec.hidden = false; }
      if (ch > 0) rec.ch = ch;
      if (bw > 0) rec.bw = bw;
      if (enc !== 'unknown') { rec.enc = enc; rec.open = open; rec.weak = weak; }
      rec.rssiMin = Math.min(rec.rssiMin, rssi);
      rec.rssiMax = Math.max(rec.rssiMax, rssi);
      rec.rssiSum += rssi;
      rec.samples += 1;
      rec.lastSeen = nowMs;
      addZoneRef(rec.zones, zone);
    }
  }
}

export function ingestBle(session, devsArray, nowMs = Date.now()) {
  if (!session || !Array.isArray(devsArray)) return;
  const zone = session.currentZone || 'General';
  for (const d of devsArray) {
    if (!d) continue;
    const id = String(d.id != null ? d.id : '').trim();
    if (!id) continue;
    const rssi = num(d.r != null ? d.r : d.rs, -95);
    const type = String(d.type || d.t || 'unknown');
    const vendor = String(d.vend || d.v || '');
    const name = String(d.name || d.n || '');
    const label = String(d.label || '');
    const flags = num(d.flags != null ? d.flags : d.f, 0) | 0;
    const tx = optNum(d.tx);
    const bat = d.bat != null && d.bat >= 0 ? num(d.bat) : -1;
    const info = String(d.info || '');
    const tracker = type === 'tracker';
    const separated = !!(flags & 4);
    const active = !!(flags & 1);
    const moving = !!(flags & 2);
    const saved = !!label;
    const dist = estimateBleDistanceM(rssi, tx);

    let rec = session.ble[id];
    if (!rec) {
      rec = {
        id,
        name,
        label,
        type,
        vendor,
        tracker,
        separated,
        saved,
        active,
        moving,
        rssiMin: rssi,
        rssiMax: rssi,
        rssiSum: rssi,
        samples: 1,
        minDistM: dist,
        bat,
        info,
        tx,
        firstSeen: nowMs,
        lastSeen: nowMs,
        zones: [zone],
      };
      session.ble[id] = rec;
    } else {
      if (name && !rec.name) rec.name = name;
      if (label) { rec.label = label; rec.saved = true; }
      if (vendor && !rec.vendor) rec.vendor = vendor;
      if (type !== 'unknown') { rec.type = type; rec.tracker = rec.tracker || tracker; }
      rec.separated = rec.separated || separated;
      rec.active = rec.active || active;
      rec.moving = rec.moving || moving;
      if (bat >= 0) rec.bat = bat;
      if (info) rec.info = info;
      if (tx != null) rec.tx = tx;
      rec.rssiMin = Math.min(rec.rssiMin, rssi);
      rec.rssiMax = Math.max(rec.rssiMax, rssi);
      rec.rssiSum += rssi;
      rec.samples += 1;
      rec.minDistM = Math.min(rec.minDistM, dist);
      rec.lastSeen = nowMs;
      addZoneRef(rec.zones, zone);
    }
  }
}

export function ingestSub(session, subObj, nowMs = Date.now()) {
  if (!session || !subObj || subObj.ok === false) return;
  const sb = session.sub;
  if (subObj.band != null && subObj.band >= 0 && subObj.band <= 3) {
    sb.bandIdx = subObj.band;
    sb.freqMhz = optNum(subObj.mon) || BAND_FREQ_MHZ[subObj.band];
  } else if (subObj.mon != null) {
    sb.freqMhz = num(subObj.mon, sb.freqMhz);
  }
  let curFloor = optNum(subObj.floor);
  let curPeak = null;
  if (Array.isArray(subObj.rssi) && subObj.rssi.length) {
    curPeak = Math.max(...subObj.rssi.map(x => num(x, -120)));
  } else if (subObj.cur && subObj.cur.length) {
    let sum = 0;
    let mx = -120;
    for (let i = 0; i < subObj.cur.length; i++) {
      const v = num(subObj.cur[i], -120);
      sum += v;
      if (v > mx) mx = v;
    }
    if (curFloor == null) curFloor = sum / subObj.cur.length;
    curPeak = mx;
  }
  if (curFloor != null && curFloor > -130) {
    sb.samples += 1;
    sb.floorSum += curFloor;
    sb.floorMin = sb.floorMin == null ? curFloor : Math.min(sb.floorMin, curFloor);
    sb.floorMax = sb.floorMax == null ? curFloor : Math.max(sb.floorMax, curFloor);
  }
  if (curPeak != null && curPeak > -130) {
    sb.peakRssi = sb.peakRssi == null ? curPeak : Math.max(sb.peakRssi, curPeak);
  }
  const isBurst = !!subObj.burst;
  if (isBurst && (!sb.lastBurstState || nowMs - sb.lastBurstMs > 2000)) {
    sb.burstCount += 1;
    sb.lastBurstMs = nowMs;
    if (sb.bursts.length < MAX_BURSTS) {
      sb.bursts.push({
        ts: nowMs,
        freqMhz: optNum(subObj.mon) || sb.freqMhz,
        rssi: curPeak != null ? Math.round(curPeak) : (curFloor != null ? Math.round(curFloor) : -70),
        floor: curFloor != null ? Math.round(curFloor) : null,
        zone: session.currentZone || 'General',
      });
    }
  }
  sb.lastBurstState = isBurst;
}

export function ingestSens(session, sensObj, nowMs = Date.now()) {
  if (!session || !sensObj || !Array.isArray(sensObj.sensors)) return;
  const zone = session.currentZone || 'General';
  for (const s of sensObj.sensors) {
    if (!s || !s.id) continue;
    const id = String(s.id);
    let rec = session.sensors[id];
    if (!rec) {
      rec = {
        id,
        proto: String(s.p || ''),
        ch: num(s.ch, 0) | 0,
        kind: String(s.kind || 'th'),
        temp: optNum(s.t),
        hum: optNum(s.h),
        bat: optNum(s.bat),
        btn: optNum(s.btn),
        rssi: optNum(s.rssi),
        packets: num(s.n, 1),
        lastSeen: nowMs,
        zones: [zone],
      };
      session.sensors[id] = rec;
    } else {
      if (s.t != null) rec.temp = num(s.t);
      if (s.h != null) rec.hum = num(s.h);
      if (s.bat != null) rec.bat = num(s.bat);
      if (s.btn != null) rec.btn = num(s.btn);
      if (s.rssi != null) rec.rssi = num(s.rssi);
      rec.packets = Math.max(rec.packets, num(s.n, rec.packets));
      rec.lastSeen = nowMs;
      addZoneRef(rec.zones, zone);
    }
  }
}

export function ingestIntel(session, intelObj, nowMs = Date.now()) {
  if (!session || !intelObj || typeof intelObj !== 'object') return;
  const it = session.intel;
  const pName = String(intelObj.placeName || '').trim();
  if (pName && pName !== 'Unknown') {
    it.currentPlace = pName;
    if (!it.places.includes(pName)) it.places.push(pName);
  }
  const act = num(intelObj.activity, 0);
  if (act > it.peakActivity) it.peakActivity = Math.round(act * 1000) / 1000;
  const z = intelObj.zScores || {};
  it.peakZ.ble = Math.max(it.peakZ.ble, num(z.ble, 0));
  it.peakZ.subFloor = Math.max(it.peakZ.subFloor, num(z.subFloor, 0));
  it.peakZ.subBursts = Math.max(it.peakZ.subBursts, num(z.subBursts, 0));
  it.peakZ.audio = Math.max(it.peakZ.audio, num(z.audio, 0));

  for (const a of (intelObj.alerts || [])) {
    if (!a) continue;
    const kind = String(a.kind || a.reasonKey || 'intel_alert');
    const detail = String(a.detail || '');
    const dup = it.anomalies.find(x =>
      (a.id != null && x.id === a.id) ||
      (x.kind === kind && x.detail === detail && Math.abs(nowMs - x.ts) < 60000)
    );
    if (dup) continue;
    if (it.anomalies.length >= MAX_ANOMALIES) it.anomalies.shift();
    it.anomalies.push({
      id: a.id != null ? a.id : (it.anomalies.length + 1),
      ts: nowMs,
      kind,
      sev: num(a.sev, 1) | 0,
      detail,
      place: pName || it.currentPlace || '',
      zone: session.currentZone || 'General',
    });
    if (session.timeline.length) session.timeline[session.timeline.length - 1].anomaly = true;
  }
}

export function ingestAudio(session, levelDb) {
  if (!session || levelDb == null || !Number.isFinite(Number(levelDb))) return;
  const lv = Number(levelDb);
  if (lv <= -99) return;
  const au = session.audio;
  au.samples += 1;
  au.sumDb += lv;
  au.minDb = au.minDb == null ? lv : Math.min(au.minDb, lv);
  au.maxDb = au.maxDb == null ? lv : Math.max(au.maxDb, lv);
}

export function recordTimelinePoint(session, snap = {}, nowMs = Date.now()) {
  if (!session) return;
  session.timeline.push({
    ts: nowMs,
    ble: num(snap.ble, Object.keys(session.ble).length),
    trk: num(snap.trk, 0),
    wifi: num(snap.wifi, Object.keys(session.wifi).length),
    subFloor: optNum(snap.subFloor),
    subBursts: num(snap.subBursts, 0),
    audioDb: optNum(snap.audioDb),
    threat: num(snap.threat, 0),
    zone: session.currentZone || 'General',
  });
  if (session.timeline.length > MAX_TIMELINE_POINTS) {
    session.timeline = decimateTimeline(session.timeline, MAX_TIMELINE_POINTS);
  }
}

export function finalizeSession(session, nowMs = Date.now()) {
  if (!session) return session;
  session.status = 'done';
  session.endedAt = nowMs;
  return session;
}

const BB_KIND_NAMES = {
  1: 'cotravel_tracker',
  4: 'proximity_alert',
  5: 'subghz_burst',
  6: 'ir_probe',
  7: 'nfc_probe',
  8: 'peak_activity',
  11: 'intel_alert',
};

export function importBlackBoxToSession(payload = {}) {
  const info = payload.info || {};
  const rawFrames = Array.isArray(payload.frames) ? payload.frames : [];
  const rawEvents = Array.isArray(payload.events) ? payload.events : [];
  const frames = rawFrames.map(a => Array.isArray(a) ? ({
    ts: num(a[0]), flags: num(a[1]), threat: num(a[2]), ble: num(a[3]), trk: num(a[4]),
    known: num(a[5]), peak: num(a[6]), wifi: num(a[7]), pps: num(a[8]),
    sub: num(a[9]), floor: num(a[10]), aud: num(a[11]), bat: num(a[12]),
  }) : a).filter(Boolean);

  const dayStr = payload.day ? `${payload.day.slice(0, 4)}-${payload.day.slice(4, 6)}-${payload.day.slice(6, 8)}` : '';
  const t0 = frames.length ? ((frames[0].flags & 1) ? frames[0].ts * 1000 : Date.now() - frames.length * 10000) : Date.now();
  const t1 = frames.length ? ((frames[frames.length - 1].flags & 1) ? frames[frames.length - 1].ts * 1000 : Date.now()) : t0;

  const session = createAuditSession({
    title: payload.title || (dayStr ? `Overnight Watch Audit · ${dayStr}` : 'Black Box Watch Audit'),
    mode: 'blackbox',
    notes: payload.notes || `Imported from TENGEN Black Box (${info.backend || 'LittleFS'}, ${frames.length} frames, ${rawEvents.length} events).`,
    status: 'done',
    startedAt: t0,
    endedAt: Math.max(t0, t1),
    batStart: frames.length && frames[0].bat >= 0 ? frames[0].bat : null,
    batEnd: frames.length && frames[frames.length - 1].bat >= 0 ? frames[frames.length - 1].bat : null,
    autoTagInitial: false,
  });

  if (frames.length) {
    tagZone(session, payload.zoneName || 'Watch Station', 'Black Box Archive', {
      wifiCount: Math.max(...frames.map(f => f.wifi)),
      bleCount: Math.max(...frames.map(f => f.ble)),
      trackers: Math.max(...frames.map(f => f.trk)),
      subFloor: frames[0].floor > -125 ? frames[0].floor : null,
      audioDb: frames[0].aud > -99 ? frames[0].aud : null,
    }, t0);
  }

  for (const f of frames) {
    const tsMs = (f.flags & 1) ? f.ts * 1000 : t0 + f.ts * 1000;
    recordTimelinePoint(session, {
      ble: f.ble,
      trk: f.trk,
      wifi: f.wifi,
      subFloor: f.floor > -125 ? f.floor : null,
      subBursts: f.sub,
      audioDb: f.aud > -99 ? f.aud : null,
      threat: f.threat,
    }, tsMs);
    if (f.floor > -125) {
      session.sub.samples += 1;
      session.sub.floorSum += f.floor;
      session.sub.floorMin = session.sub.floorMin == null ? f.floor : Math.min(session.sub.floorMin, f.floor);
      session.sub.floorMax = session.sub.floorMax == null ? f.floor : Math.max(session.sub.floorMax, f.floor);
    }
    if (f.sub > 0) session.sub.burstCount += f.sub;
    if (f.aud > -99) ingestAudio(session, f.aud);
    session.intel.peakActivity = Math.max(session.intel.peakActivity, Math.round((f.threat / 100) * 1000) / 1000);
  }

  for (let i = 0; i < rawEvents.length; i++) {
    const e = rawEvents[i];
    if (!e) continue;
    const tsMs = (e.f & 1) ? e.t * 1000 : t0 + e.t * 1000;
    const rec = {
      id: i + 1,
      ts: tsMs,
      kindCode: num(e.k, 0),
      kind: BB_KIND_NAMES[e.k] || 'bb_event',
      sev: num(e.s, 0),
      detail: String(e.l || ''),
      rssi: optNum(e.r),
      zone: session.currentZone,
    };
    session.bbEvents.push(rec);
    if (e.s >= 2 || e.k === 1 || e.k === 8 || e.k === 11) {
      session.intel.anomalies.push({
        id: 1000 + i,
        ts: tsMs,
        kind: rec.kind,
        sev: rec.sev >= 2 ? 2 : 1,
        detail: rec.detail,
        place: session.intel.currentPlace || '',
        zone: session.currentZone,
      });
    }
  }

  if (Array.isArray(payload.wifi)) ingestWifi(session, payload.wifi, t1);
  if (Array.isArray(payload.ble)) ingestBle(session, payload.ble, t1);
  if (payload.sens) ingestSens(session, payload.sens, t1);
  if (payload.intel) ingestIntel(session, payload.intel, t1);
  return session;
}

export function analyzeAudit(session) {
  const s = session || createAuditSession();
  const wifiList = Object.values(s.wifi || {}).map(ap => ({
    ...ap,
    rssiAvg: ap.samples ? Math.round((ap.rssiSum / ap.samples) * 10) / 10 : ap.rssiMax,
  })).sort((a, b) => b.rssiMax - a.rssiMax);

  const channels = [];
  const chScores24 = {};
  for (let ch = 1; ch <= 13; ch++) {
    let score = 0;
    let directAps = 0;
    let overlapAps = 0;
    let maxRssi = -110;
    for (const ap of wifiList) {
      if (ap.ch < 1 || ap.ch > 13) continue;
      const dist = Math.abs(ap.ch - ch);
      if (dist === 0) directAps++;
      if (dist < 5) {
        overlapAps++;
        score += (5 - dist) * Math.max(0, ap.rssiMax + 100);
        if (dist === 0) maxRssi = Math.max(maxRssi, ap.rssiMax);
      }
    }
    const grade = score < 120 ? 'clear' : score < 320 ? 'moderate' : score < 600 ? 'congested' : 'severe';
    const row = { ch, directAps, overlapAps, maxRssi: maxRssi <= -105 ? null : maxRssi, score: Math.round(score), grade };
    channels.push(row);
    chScores24[ch] = row.score;
  }

  let bestCh = 1;
  for (const c of [1, 6, 11]) {
    if ((chScores24[c] ?? 99999) < (chScores24[bestCh] ?? 99999)) bestCh = c;
  }
  const channels5g = {};
  for (const ap of wifiList) {
    if (ap.ch > 14) channels5g[ap.ch] = (channels5g[ap.ch] || 0) + 1;
  }
  const maxChannelScore = channels.reduce((m, c) => Math.max(m, c.score), 0);
  const openAps = wifiList.filter(a => a.open);
  const weakAps = wifiList.filter(a => a.weak);
  const hiddenAps = wifiList.filter(a => a.hidden);

  const bleList = Object.values(s.ble || {}).map(d => ({
    ...d,
    rssiAvg: d.samples ? Math.round((d.rssiSum / d.samples) * 10) / 10 : d.rssiMax,
  })).sort((a, b) => (Number(b.tracker) - Number(a.tracker)) || (b.rssiMax - a.rssiMax));

  const trackers = bleList.filter(d => d.tracker);
  const separatedTrackers = trackers.filter(d => d.separated);
  const savedBle = bleList.filter(d => d.saved);
  const byTypeMap = {};
  for (const d of bleList) {
    const k = d.type || 'unknown';
    byTypeMap[k] = (byTypeMap[k] || 0) + 1;
  }
  const byType = Object.entries(byTypeMap).map(([type, count]) => ({ type, count })).sort((a, b) => b.count - a.count);

  const sensors = Object.values(s.sensors || {}).sort((a, b) => b.packets - a.packets);
  const sb = s.sub || {};
  const avgFloor = sb.samples ? Math.round((sb.floorSum / sb.samples) * 10) / 10 : null;
  const elevatedFloor = avgFloor != null && avgFloor > -85;

  const au = s.audio || {};
  const avgAudioDb = au.samples ? Math.round((au.sumDb / au.samples) * 10) / 10 : null;

  const anomalies = (s.intel && Array.isArray(s.intel.anomalies) ? s.intel.anomalies : []).slice().sort((a, b) => (b.sev - a.sev) || (b.ts - a.ts));
  const highAnomalies = anomalies.filter(a => a.sev >= 2);
  const medAnomalies = anomalies.filter(a => a.sev === 1);
  const peakThreat = (s.timeline || []).reduce((m, p) => Math.max(m, num(p.threat, 0)), Math.round((s.intel?.peakActivity || 0) * 100));

  // Deterministic RF Hygiene Score (0..100) + Findings
  let score = 100;
  const findings = [];

  if (highAnomalies.length > 0) {
    const pen = Math.min(45, highAnomalies.length * 20);
    score -= pen;
    findings.push({
      sev: 'high',
      code: 'intel_high_anomalies',
      count: highAnomalies.length,
      detail: highAnomalies.map(a => a.kind + (a.detail ? ` (${a.detail})` : '')).slice(0, 3).join('; '),
    });
  }
  if (separatedTrackers.length > 0) {
    score -= 15;
    findings.push({
      sev: 'high',
      code: 'ble_separated_trackers',
      count: separatedTrackers.length,
      detail: separatedTrackers.map(t => `${t.label || t.name || t.id} ${t.rssiMax} dBm`).slice(0, 3).join(', '),
    });
  } else if (trackers.length > 0) {
    score -= 6;
    findings.push({
      sev: 'med',
      code: 'ble_trackers_present',
      count: trackers.length,
      detail: trackers.map(t => `${t.label || t.name || t.id} (${t.minDistM} m)`).slice(0, 4).join(', '),
    });
  }
  if (openAps.length > 0) {
    score -= 12;
    findings.push({
      sev: 'high',
      code: 'wifi_open_aps',
      count: openAps.length,
      detail: openAps.map(a => a.ssid || '<hidden>').slice(0, 4).join(', '),
    });
  }
  if (weakAps.length > 0) {
    score -= 8;
    findings.push({
      sev: 'med',
      code: 'wifi_weak_aps',
      count: weakAps.length,
      detail: weakAps.map(a => `${a.ssid || '<hidden>'} [${a.enc}]`).slice(0, 4).join(', '),
    });
  }
  if (maxChannelScore >= 600) {
    score -= 10;
    findings.push({
      sev: 'med',
      code: 'wifi_severe_congestion',
      bestCh,
      maxScore: maxChannelScore,
    });
  } else if (wifiList.length > 0) {
    if (maxChannelScore >= 320) score -= 4;
    findings.push({
      sev: 'info',
      code: 'wifi_best_channel',
      bestCh,
      maxScore: maxChannelScore,
    });
  }
  if (elevatedFloor || num(sb.burstCount) >= 20) {
    score -= 8;
    findings.push({
      sev: 'med',
      code: 'subghz_elevated',
      avgFloor,
      burstCount: num(sb.burstCount),
    });
  }
  if (!findings.some(f => f.sev === 'high' || f.sev === 'med')) {
    findings.push({ sev: 'info', code: 'rf_clean' });
  }

  score = clamp(Math.round(score), 0, 100);
  const grade = score >= 90 ? 'A' : score >= 75 ? 'B' : score >= 60 ? 'C' : score >= 40 ? 'D' : 'F';
  const durationMs = s.startedAt ? Math.max(0, ((s.endedAt || Date.now()) - s.startedAt) - num(s.pausedMs, 0)) : 0;

  return {
    score,
    grade,
    durationMs,
    wifi: {
      total: wifiList.length,
      openCount: openAps.length,
      weakCount: weakAps.length,
      hiddenCount: hiddenAps.length,
      bestCh,
      maxChannelScore,
      channels,
      channels5g,
      list: wifiList,
    },
    ble: {
      total: bleList.length,
      trackerCount: trackers.length,
      separatedCount: separatedTrackers.length,
      savedCount: savedBle.length,
      byType,
      trackers,
      list: bleList,
    },
    sub: {
      bandIdx: sb.bandIdx ?? 1,
      bandLabel: BAND_LABELS[sb.bandIdx ?? 1] || '433.92 MHz',
      freqMhz: sb.freqMhz ?? 433.92,
      samples: num(sb.samples),
      avgFloor,
      floorMin: sb.floorMin,
      floorMax: sb.floorMax,
      peakRssi: sb.peakRssi,
      burstCount: num(sb.burstCount),
      elevatedFloor,
      bursts: sb.bursts || [],
      sensorCount: sensors.length,
      sensors,
    },
    audio: {
      samples: num(au.samples),
      avgDb: avgAudioDb,
      minDb: au.minDb,
      maxDb: au.maxDb,
    },
    intel: {
      places: (s.intel && s.intel.places) || [],
      currentPlace: (s.intel && s.intel.currentPlace) || '',
      peakThreat,
      peakZ: (s.intel && s.intel.peakZ) || { ble: 0, subFloor: 0, subBursts: 0, audio: 0 },
      anomalyCount: anomalies.length,
      highCount: highAnomalies.length,
      medCount: medAnomalies.length,
      anomalies,
    },
    findings,
  };
}

export function serializeSession(session) {
  return JSON.stringify(session, null, 2);
}

export function parseSessionJson(input) {
  const raw = typeof input === 'string' ? JSON.parse(input) : input;
  if (!raw || typeof raw !== 'object') throw new Error('Invalid audit JSON');
  if (raw.schema === AUDIT_SCHEMA) {
    const base = createAuditSession({
      id: raw.id,
      title: raw.title,
      mode: raw.mode,
      notes: raw.notes,
      bandIdx: raw.bandIdx,
      status: raw.status || 'done',
      startedAt: raw.startedAt,
      endedAt: raw.endedAt,
      pausedMs: raw.pausedMs,
      initialZone: raw.currentZone,
    });
    return {
      ...base,
      ...raw,
      sub: { ...base.sub, ...(raw.sub || {}) },
      audio: { ...base.audio, ...(raw.audio || {}) },
      intel: { ...base.intel, ...(raw.intel || {}) },
      device: { ...base.device, ...(raw.device || {}) },
      zones: Array.isArray(raw.zones) ? raw.zones : [],
      bbEvents: Array.isArray(raw.bbEvents) ? raw.bbEvents : [],
      timeline: Array.isArray(raw.timeline) ? raw.timeline : [],
    };
  }
  if (Array.isArray(raw.frames) || Array.isArray(raw.f)) {
    return importBlackBoxToSession({
      info: raw.info,
      frames: raw.frames || raw.f,
      events: raw.events || raw.e || [],
      day: raw.day,
      title: raw.title,
      notes: raw.notes,
    });
  }
  throw new Error('Unsupported audit schema');
}

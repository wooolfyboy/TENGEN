// ---- link to the stick: WebSocket /ws on port 80 (binary CBOR), ?sse= dev override, /api/* poll fallback ----
export const Stream = window.Stream = T.Stream = { es: null, ws: null, want: '', mode: 'off', lastMsg: 0, pollT: null, seq: 0 };
// the PC app (tools/desktop) sets window.TENGEN_DESKTOP; in USB mode data goes over the cable via the window.TengenUSB bridge (want / api / poll)
const USB = window.TENGEN_DESKTOP && window.TENGEN_DESKTOP.mode === 'usb' ? window.TengenUSB : null;
T.desktop = !!window.TENGEN_DESKTOP;
// stream events: same for Wi-Fi (WebSocket / SSE) and USB
const H = {
  st: d => { S.onSt(d); T.app && T.app.status(); },
  intel: d => { S.onIntel && S.onIntel(d); T.app && T.app.zenTick && T.app.zenTick(); },
  ble: d => S.onBle(d), wifi: d => S.onWifi(d), wdiag: d => S.onWdiag(d), snd: d => S.onSnd(d), sub: d => S.onSub(d), pc: d => S.onPc(d),
  sat: d => S.onSat(d), wx: d => S.onWx(d), ir: d => S.onIr(d), nfc: d => S.onNfc(d), sens: d => S.onSens(d), loc: d => S.onLoc(d),
};
if (USB) {
  // /api/... requests also go over the cable (plain fetch, the page does not notice)
  const of = window.fetch.bind(window);
  window.fetch = (u, o) => {
    const url = typeof u === 'string' ? u : (u && u.url) || '';
    const i = url.indexOf('/api/');
    if (i < 0) return of(u, o);
    return USB.api(url.slice(i)).then(t => new Response(t, { status: 200, headers: { 'Content-Type': 'application/json' } }));
  };
}
const host = () => T.stickHost();
const sseParam = () => { const p = new URLSearchParams(location.search).get('sse'); return p && /^\d{1,5}$/.test(p) ? p : ''; };
const wsHost = () => { const h = new URLSearchParams(location.search).get('host'); if (h && /^[A-Za-z0-9._-]+(:\d{1,5})?$/.test(h)) return h; return T.native ? T.STICK : (location.host || T.STICK); };
const apiBase = () => T.apiBase();

const TD = new TextDecoder(), TE = new TextEncoder();
const cborDec = u8 => {
  let p = 0;
  const u = n => { let v = 0; while (n--) v = v * 256 + u8[p++]; return v; };
  const hdr = () => { const b = u8[p++], m = b >> 5, a = b & 31; return [m, a < 24 ? a : a === 24 ? u8[p++] : a === 25 ? u(2) : a === 26 ? u(4) : a === 27 ? u(8) : a]; };
  const dec = () => {
    const [m, v] = hdr();
    if (m === 0) return v;
    if (m === 1) return -1 - v;
    if (m === 2) { const s = u8.subarray(p, p + v); p += v; return s; }
    if (m === 3) { const s = TD.decode(u8.subarray(p, p + v)); p += v; return s; }
    if (m === 4) { const r = []; for (let i = 0; i < v; i++) r.push(dec()); return r; }
    if (m === 5) { const r = {}; for (let i = 0; i < v; i++) r[dec()] = dec(); return r; }
    if (m === 6) return dec();
    return v === 20 ? false : v === 21 ? true : null;
  };
  return dec();
};
const cborEnc = v => {
  const o = [];
  const h = (m, n) => { if (n < 24) o.push((m << 5) | n); else if (n < 256) o.push((m << 5) | 24, n); else o.push((m << 5) | 25, n >> 8, n & 255); };
  const w = x => {
    if (typeof x === 'number') h(0, x);
    else if (typeof x === 'string') { const b = TE.encode(x); h(3, b.length); for (let i = 0; i < b.length; i++) o.push(b[i]); }
    else if (Array.isArray(x)) { h(4, x.length); x.forEach(w); }
  };
  w(v);
  return new Uint8Array(o);
};
const sendWsCtrl = (ws, obj) => {
  const pl = cborEnc(obj), out = new Uint8Array(4 + pl.length), sq = ++Stream.seq & 0xFFFF;
  out[0] = 5; out[1] = 0; out[2] = sq & 255; out[3] = sq >> 8; out.set(pl, 4);
  ws.send(out.buffer);
};

Stream.setLink = (mode) => {
  Stream.mode = mode;
  const d = document.getElementById('link'), t = document.getElementById('linkTxt');
  d.className = 'dot ' + (mode === 'live' || mode === 'usb' ? 'live' : mode === 'poll' || mode === 'usbwait' ? 'poll' : 'off');
  t.textContent = T.tr(mode === 'live' ? 'LIVE' : mode === 'poll' ? 'POLL' : mode === 'usb' ? 'USB' : mode === 'usbwait' ? 'USB · OPEN WEB ON TENGEN' : mode === 'usboff' ? 'USB · NO DEVICE' : 'NO LINK');
};
Stream.connect = (want) => {
  Stream.want = want;
  if (USB) { Stream.usb(want); return; }
  clearInterval(Stream.pollT); Stream.pollT = null;
  clearTimeout(Stream.retryT);
  const sseP = sseParam();
  if (sseP) {
    if (Stream.es) { Stream.es.close(); Stream.es = null; }
    clearTimeout(Stream.openT);
    let opened = false;
    const es = new EventSource(`http://${host()}:${sseP}/stream?want=${want}`);
    Stream.es = es;
    const on = (ev, fn) => es.addEventListener(ev, e => { Stream.lastMsg = performance.now(); if (Stream.mode !== 'live') Stream.setLink('live'); try { fn(JSON.parse(e.data)); } catch (x) {} });
    es.onopen = () => { opened = true; Stream.setLink('live'); };
    for (const k in H) on(k, H[k]);
    es.onerror = () => {
      if (Stream.mode === 'live') Stream.setLink('off');
      if (es.readyState === 2 && Stream.es === es) {
        es.close(); Stream.es = null;
        clearTimeout(Stream.retryT);
        Stream.retryT = setTimeout(() => { if (Stream.want === want) Stream.connect(want); }, 2500);
      }
    };
    Stream.openT = setTimeout(() => { if (!opened && Stream.es === es) { es.close(); Stream.es = null; Stream.poll(want); } }, 5000);
    return;
  }
  if (Stream.ws && Stream.ws.readyState === 1) { sendWsCtrl(Stream.ws, [2, 'want=' + want]); return; }
  if (Stream.ws && Stream.ws.readyState === 0) return;
  if (Stream.ws) { try { Stream.ws.close(); } catch (x) {} Stream.ws = null; }
  clearTimeout(Stream.openT);
  let opened = false;
  const openWant = want;
  const ws = new WebSocket(`ws://${wsHost()}/ws?want=${want}`);
  ws.binaryType = 'arraybuffer';
  Stream.ws = ws;
  ws.onopen = () => {
    opened = true;
    Stream.setLink('live');
    if (Stream.want && Stream.want !== openWant) sendWsCtrl(ws, [2, 'want=' + Stream.want]);
  };
  ws.onmessage = e => {
    if (!(e.data instanceof ArrayBuffer)) return;
    const u8 = new Uint8Array(e.data);
    if (u8.length < 5) return;
    Stream.lastMsg = performance.now();
    if (Stream.mode !== 'live') Stream.setLink('live');
    if (u8[0] !== 1) return;
    try {
      const a = cborDec(u8.subarray(4));
      if (!Array.isArray(a) || !a.length) return;
      if (a[0] === 0) { const f = H[a[1]]; if (f) f(JSON.parse(a[2])); }
      else if (a[0] === 1) {
        const w = a[7];
        H.snd({ en: a[1] & 1, ok: (a[1] >> 1) & 1, lv: a[2] / 10, pk: a[3] / 10, hz: a[4], e: a[5] / 100,
          b: a[6], w: new Int8Array(w.buffer, w.byteOffset, w.byteLength) });
      } else if (a[0] === 2) {
        const c = a[7], p = a[8];
        H.sub({ ok: !!a[1], mode: a[2], band: a[3], lo: a[4] / 100, hi: a[5] / 100, mon: a[6] / 100,
          cur: new Int8Array(c.buffer, c.byteOffset, c.byteLength), peak: new Int8Array(p.buffer, p.byteOffset, p.byteLength),
          busy: a.length >= 11 ? a[9] : undefined, wb: a.length >= 11 ? !!a[10] : false });
      }
    } catch (x) {}
  };
  ws.onclose = ws.onerror = () => {
    if (Stream.ws !== ws) return;
    Stream.ws = null;
    if (Stream.mode === 'live') Stream.setLink('off');
    if (!opened) return;
    clearTimeout(Stream.retryT);
    Stream.retryT = setTimeout(() => { if (Stream.want) Stream.connect(Stream.want); }, 2500);
  };
  Stream.openT = setTimeout(() => {
    if (!opened && Stream.ws === ws) {
      Stream.ws = null;
      try { ws.close(); } catch (x) {}
      Stream.poll(Stream.want || want);
    }
  }, 5000);
};
// fallback: same data via /api/* (slower but works)
Stream.poll = (want) => {
  Stream.setLink('poll');
  // the stick enables radios per tab: only what is viewed, the rest stays off
  const has = k => want.split(/[,&]/).includes(k);
  const tab = has('snd') ? 'snd' : has('sub') ? 'sub' : has('ble') && has('wifi') ? 'ov' : has('ble') ? 'ble' : has('wifi') ? 'wifi' : 'sys';
  const J = u => fetch(apiBase() + u + (u.includes('?') ? '&' : '?') + 'tab=' + tab, { cache: 'no-store' }).then(r => r.json());
  let n = 0, busy = false;
  const step = async () => {
    if (busy) return;                                    // the stick has not answered yet: do not flood it
    busy = true;
    try {
      n++;
      if (has('snd')) {
        const j = await J('/api/snd');
        S.onSnd({ en: j.en ? 1 : 0, ok: j.ok ? 1 : 0, lv: j.lv, pk: j.pk, hz: j.hz, e: j.e,
          b: (j.b || []).map(v => Math.round(v * 2.55).toString(16).padStart(2, '0')).join(''), w: '' });
      }
      if (has('ble') && n % 8 === 1) {
        const j = await J('/api/ble');
        S.onBle({ on: j.on ? 1 : 0, n: j.count, m: j.macs, d: j.dev.map(d => [d.id, d.r, d.t, d.v, d.n, d.age, d.m, '', d.f || 0, d.bat != null ? d.bat : -1, d.info || '', d.tx != null ? d.tx : 127]) });
      }
      if (has('wifi') && n % 40 === 1) S.onWifi(await J('/api/wifi'));
      if (has('wifi') && S.wdiag && S.wdiag.state === 'run' && n % 8 === 1) S.onWdiag(await J('/api/wifi/diag'));
      if (has('sub') && n % 2 === 1) {
        const m = /sm=(\d+)/.exec(want), b = /sb=(\d+)/.exec(want);
        S.onSub(await J('/api/sub?m=' + (m ? m[1] : 0) + '&b=' + (b ? b[1] : 1)));
      }
      if (has('loc') && n % 2 === 1) S.onLoc(await J('/api/loc2x'));
      if (n % 16 === 9 && S.onIntel) { try { S.onIntel(await J('/api/intel/state')); } catch (x) {} }
      if (n % 16 === 1) { const i = await J('/api/info'); S.onSt({ name: 'TENGEN', up: i.up, bat: i.bat.ok ? i.bat.soc : -1, usb: i.bat.usb ? 1 : 0, cli: i.cli }); T.app.status(); }
      Stream.lastMsg = performance.now();
    } catch (e) { Stream.setLink('off'); }
    busy = false;
  };
  Stream.pollT = setInterval(step, 125); step();
  // fallback is temporary: retry the normal stream after 8 s
  clearTimeout(Stream.retryT);
  Stream.retryT = setTimeout(() => { if (Stream.mode === 'poll' && Stream.want === want) Stream.connect(want); }, 8000);
};

// ---- USB (PC app): subscribe + long-poll the bridge ----
// The bridge returns a batch "[[event, data], ...]" at least every 0.25 s; "_x" is a service event from the app/stick.
Stream.usb = (want) => {
  USB.want('want=' + want).catch(() => {});
  if (Stream.usbLoop) return;
  Stream.usbLoop = true;
  if (Stream.mode !== 'usb') Stream.setLink('usbwait');
  (async () => {
    let errs = 0;
    for (;;) {
      let batch;
      try { batch = JSON.parse(await USB.poll()); errs = 0; }
      catch (e) { if (++errs >= 3) Stream.setLink('usboff'); await new Promise(r => setTimeout(r, 500)); continue; }
      for (const [ev, d] of batch) {
        if (ev === '_x') { Stream.setLink(d === 'web' ? 'usbwait' : d === 'nostick' ? 'usboff' : Stream.mode); continue; }
        Stream.lastMsg = performance.now();
        if (Stream.mode !== 'usb') Stream.setLink('usb');
        const f = H[ev]; if (f) try { f(d); } catch (x) {}
      }
    }
  })();
};

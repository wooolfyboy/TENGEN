// ---- HQ > ARCHIVE & TIME-MACHINE PLAYBACK (TENGEN Black Box) ----
// Reads /api/bb/info, /api/bb/frames, /api/bb/events from PSRAM + LittleFS on T-Embed.
(() => {
const KIND_META = {
  1:  { tag: 'TRK',   grp: 'trk',   col: '#ff2a1f' },
  2:  { tag: 'IN',    grp: 'known', col: '#69ff6e' },
  3:  { tag: 'OUT',   grp: 'known', col: '#5fe3ff' },
  4:  { tag: 'PROX',  grp: 'alert', col: '#ffb347' },
  5:  { tag: '433',   grp: 'rf',    col: '#ff8c1a' },
  6:  { tag: 'IR',    grp: 'probe', col: '#5fe3ff' },
  7:  { tag: 'NFC',   grp: 'probe', col: '#ffb347' },
  8:  { tag: 'PEAK',  grp: 'alert', col: '#ff2a1f' },
  9:  { tag: 'WATCH', grp: 'sys',   col: '#69ff6e' },
  10: { tag: 'END',   grp: 'sys',   col: '#8a8a8a' },
  11: { tag: 'INT',   grp: 'alert', col: '#ff2a1f' },
};

const pad2 = n => String(n).padStart(2, '0');
const fmtTs = (ts, flags) => {
  if (flags & 1) {
    const d = new Date(ts * 1000);
    return pad2(d.getHours()) + ':' + pad2(d.getMinutes()) + ':' + pad2(d.getSeconds());
  }
  const m = Math.floor(ts / 60), s = ts % 60;
  return '+' + pad2(Math.floor(m / 60)) + ':' + pad2(m % 60) + ':' + pad2(s);
};
const fmtDateTs = (ts, flags) => {
  if (flags & 1) {
    const d = new Date(ts * 1000);
    return pad2(d.getDate()) + '.' + pad2(d.getMonth() + 1) + ' ' + fmtTs(ts, flags);
  }
  return fmtTs(ts, flags);
};
const esc = x => String(x == null ? '' : x).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));

// Unpack compact array frame: [ts, flags, threat, bleTotal, bleTrackers, bleKnown, blePeakRssi, wifiNets, wifiPps, subBursts, subFloor, audioDb, batSoc]
const unpackFrame = a => ({
  ts: a[0], flags: a[1], threat: a[2], ble: a[3], trk: a[4], known: a[5],
  peak: a[6], wifi: a[7], pps: a[8], sub: a[9], floor: a[10], aud: a[11], bat: a[12],
});

T.hqBB = {
  hq: null,
  info: null,
  frames: [],
  events: [],
  loading: false,
  err: '',
  tmOn: false,
  playing: false,
  speed: 5,
  idx: 0,
  playAcc: 0,
  filter: 'all',
  selIdx: -1,
  selDay: '',
  clearArmed: false,

  init(hq) {
    this.hq = hq;
    const api = p => fetch(T.apiBase() + p, { cache: 'no-store' }).then(r => r.json());
    this._api = api;

    // 1. Time-Machine toggle button on HQ Command (next to Alerts gear)
    const tmBtn = T.el('button', 'hq-tm-btn', '⏱ ' + T.tr('ARCHIVE') + ' · <b class="kj">記録</b>');
    tmBtn.onclick = () => this.toggleTM(!this.tmOn);
    hq.root.appendChild(tmBtn);
    this.tmBtn = tmBtn;

    // 2. Time-Machine bottom scrubber bar (visible only when tmOn && hq.sub === 0)
    const bar = T.el('div', 'hq-tm-bar');
    bar.hidden = true;
    bar.innerHTML =
      `<span class="tm-badge">● ${T.tr('ARCHIVE')}</span>` +
      `<button class="tm-play" title="Play/Pause">▶</button>` +
      `<button class="tm-spd">5×</button>` +
      `<div class="tm-track"><input type="range" min="0" max="0" value="0"><div class="tm-pins"></div></div>` +
      `<span class="tm-time">--:--:--</span>` +
      `<button class="tm-live">${T.tr('LIVE')}</button>`;
    hq.root.appendChild(bar);
    this.tmBar = bar;
    this.tmPlayBtn = bar.querySelector('.tm-play');
    this.tmSpdBtn  = bar.querySelector('.tm-spd');
    this.tmRange   = bar.querySelector('input');
    this.tmPins    = bar.querySelector('.tm-pins');
    this.tmTime    = bar.querySelector('.tm-time');

    this.tmPlayBtn.onclick = () => {
      if (!this.frames.length) return;
      if (this.idx >= this.frames.length - 1) this.idx = 0;
      this.playing = !this.playing;
      this.tmPlayBtn.textContent = this.playing ? '⏸' : '▶';
    };
    this.tmSpdBtn.onclick = () => {
      this.speed = this.speed === 1 ? 5 : this.speed === 5 ? 20 : 1;
      this.tmSpdBtn.textContent = this.speed + '×';
    };
    this.tmRange.oninput = () => {
      this.idx = Math.max(0, Math.min(this.frames.length - 1, +this.tmRange.value));
      this.playing = false;
      this.tmPlayBtn.textContent = '▶';
      this.syncTMBar();
    };
    bar.querySelector('.tm-live').onclick = () => this.toggleTM(false);

    // 3. Full Archive View container (hq.sub === 3)
    const wrap = T.el('div', 'hq-bb-wrap');
    wrap.hidden = true;
    hq.root.appendChild(wrap);
    this.wrap = wrap;
    this.renderArchive();
  },

  onSub(i) {
    if (this.tmBtn) this.tmBtn.hidden = i !== 0;
    if (this.tmBar) this.tmBar.hidden = !(this.tmOn && i === 0);
    if (this.wrap)  this.wrap.hidden  = i !== 3;
    if (i === 3) this.load();
  },

  onLang() {
    if (this.tmBtn) this.tmBtn.innerHTML = '⏱ ' + T.tr('ARCHIVE') + ' · <b class="kj">記録</b>';
    if (this.tmBar) {
      const b = this.tmBar.querySelector('.tm-badge'); if (b) b.textContent = '● ' + T.tr('ARCHIVE');
      const l = this.tmBar.querySelector('.tm-live');  if (l) l.textContent = T.tr('LIVE');
    }
    if (this.hq && this.hq.sub === 3) this.renderArchive();
  },

  toggleTM(on) {
    this.tmOn = !!on;
    this.playing = false;
    if (this.tmPlayBtn) this.tmPlayBtn.textContent = '▶';
    if (this.tmBtn) this.tmBtn.classList.toggle('on', this.tmOn);
    if (this.tmBar) this.tmBar.hidden = !(this.tmOn && this.hq && this.hq.sub === 0);
    if (this.tmOn) this.load(true);
  },

  jumpToHQ(idx) {
    this.idx = Math.max(0, Math.min(this.frames.length - 1, idx));
    this.tmOn = true;
    this.playing = false;
    if (this.tmBtn) this.tmBtn.classList.add('on');
    if (this.tmPlayBtn) this.tmPlayBtn.textContent = '▶';
    if (T.app) T.app.go('hq', 0);
    this.syncTMBar();
  },

  load(jumpLatest = false) {
    if (this.loading) return;
    this.loading = true;
    this.err = '';
    Promise.all([
      this._api('/api/bb/info'),
      this._api('/api/bb/frames?limit=360'),
      this._api('/api/bb/events?limit=150'),
    ]).then(([info, fr, ev]) => {
      this.info = info && info.ok ? info : null;
      this.frames = (fr && Array.isArray(fr.f)) ? fr.f.map(unpackFrame) : [];
      this.events = (ev && Array.isArray(ev.e)) ? ev.e : [];
      if (jumpLatest || this.idx >= this.frames.length) this.idx = Math.max(0, this.frames.length - 1);
      if (this.selIdx >= this.frames.length) this.selIdx = this.frames.length - 1;
      this.syncTMBar();
      if (this.hq && this.hq.sub === 3) this.renderArchive();
    }).catch(e => {
      this.err = (e && e.message) || 'no link';
      if (this.hq && this.hq.sub === 3) this.renderArchive();
    }).finally(() => { this.loading = false; });
  },

  syncTMBar() {
    if (!this.tmRange) return;
    const n = this.frames.length;
    this.tmRange.max = Math.max(0, n - 1);
    this.tmRange.value = Math.min(this.idx, Math.max(0, n - 1));
    const fr = this.frames[this.idx];
    this.tmTime.textContent = fr ? fmtTs(fr.ts, fr.flags) + ` (${this.idx + 1}/${n})` : T.tr('NO DATA');
    if (this.tmPins && n > 1) {
      const t0 = this.frames[0].ts, t1 = this.frames[n - 1].ts, span = Math.max(1, t1 - t0);
      let html = '';
      for (const e of this.events) {
        if (e.t < t0 || e.t > t1) continue;
        const pct = ((e.t - t0) / span * 100).toFixed(2);
        const m = KIND_META[e.k] || { col: '#ff8c1a' };
        html += `<i style="left:${pct}%;background:${m.col}"></i>`;
      }
      this.tmPins.innerHTML = html;
    }
  },

  // Returns current historical frame when Time-Machine is active, else null
  activeFrame(dt) {
    if (!this.tmOn || !this.frames.length) return null;
    if (this.playing) {
      this.playAcc += dt * this.speed;
      if (this.playAcc >= 1) {
        const step = Math.floor(this.playAcc);
        this.playAcc -= step;
        this.idx = Math.min(this.frames.length - 1, this.idx + step);
        if (this.idx >= this.frames.length - 1) {
          this.playing = false;
          if (this.tmPlayBtn) this.tmPlayBtn.textContent = '▶';
        }
        this.syncTMBar();
      }
    }
    return this.frames[this.idx] || null;
  },

  // Events around the active Time-Machine frame for HQ ticker
  activeEvents(ts) {
    const out = [];
    for (const e of this.events) {
      if (e.t <= ts + 15) {
        const m = KIND_META[e.k] || { tag: 'EVT' };
        out.push({ t: (e.f & 1) ? e.t * 1000 : Date.now(), tag: m.tag, text: e.l || m.tag, alert: e.s >= 2, _ts: fmtTs(e.t, e.f) });
        if (out.length >= 8) break;
      }
    }
    return out;
  },

  // Draw Time-Machine banner on top of HQ Command canvas when tmOn
  drawOverlay(g, w, h, u, E, fr) {
    const bw = Math.min(w - u * 4, u * 54), bh = u * 3.1;
    const x = (w - bw) / 2, y = u * 6.4;
    g.save();
    g.fillStyle = 'rgba(18, 4, 0, 0.90)';
    g.strokeStyle = E.red;
    g.lineWidth = Math.max(1.5, u * 0.12);
    g.beginPath();
    g.moveTo(x, y); g.lineTo(x + bw - u * 0.8, y); g.lineTo(x + bw, y + u * 0.8);
    g.lineTo(x + bw, y + bh); g.lineTo(x + u * 0.8, y + bh); g.lineTo(x, y + bh - u * 0.8);
    g.closePath(); g.fill(); g.stroke();

    g.fillStyle = E.red;
    g.fillRect(x + u * 0.5, y + u * 0.55, u * 0.45, bh - u * 1.1);

    g.textBaseline = 'alphabetic';
    g.font = `600 ${u * 1.0}px 'Exo 2',sans-serif`;
    g.fillStyle = E.red; g.textAlign = 'left';
    g.fillText('⏱ ' + T.tr('ARCHIVE PLAYBACK') + ' · ' + fmtDateTs(fr.ts, fr.flags), x + u * 1.4, y + u * 1.35);

    g.font = `500 ${u * 0.84}px 'JetBrains Mono',monospace`;
    g.fillStyle = E.wht;
    const line = T.t('hq.threat_line', { th: fr.threat, ble: fr.ble, trk: fr.trk, sav: fr.known, wifi: fr.wifi, sub: fr.sub, bat: fr.bat });
    g.fillText(line, x + u * 1.4, y + u * 2.55);
    g.restore();
  },

  computeDigest() {
    const F = this.frames, E = this.events;
    if (!F.length) return null;
    let peakF = F[0], sumBle = 0, sumWifi = 0, subTot = 0;
    for (const f of F) {
      if (f.threat > peakF.threat) peakF = f;
      sumBle += f.ble; sumWifi += f.wifi; subTot += f.sub;
    }
    let trk = 0, kin = 0, kout = 0, prb = 0;
    for (const e of E) {
      if (e.k === 1) trk++;
      else if (e.k === 2) kin++;
      else if (e.k === 3) kout++;
      else if (e.k === 6 || e.k === 7) prb++;
    }
    return {
      peakTs: fmtDateTs(peakF.ts, peakF.flags),
      peakTh: peakF.threat,
      peakBle: peakF.ble,
      avgBle: (sumBle / F.length).toFixed(1),
      avgWifi: (sumWifi / F.length).toFixed(1),
      subTot, trk, kin, kout, prb,
    };
  },

  exportData(fmt) {
    const save = (frames, events, tag) => {
      if (!frames.length && !events.length) return;
      let text, mime, ext;
      if (fmt === 'csv') {
        const hdr = 'ts,time,threat,ble,trackers,known,peak_rssi,wifi,wifi_pps,sub_bursts,sub_floor,audio_db,bat\n';
        const rows = frames.map(f =>
          [f.ts, fmtDateTs(f.ts, f.flags), f.threat, f.ble, f.trk, f.known, f.peak, f.wifi, f.pps, f.sub, f.floor, f.aud, f.bat].join(',')
        ).join('\n');
        text = hdr + rows; mime = 'text/csv'; ext = 'csv';
      } else {
        text = JSON.stringify({ info: this.info, day: tag, frames, events }, null, 2);
        mime = 'application/json'; ext = 'json';
      }
      const a = document.createElement('a');
      a.href = URL.createObjectURL(new Blob([text], { type: mime }));
      a.download = `tengen_blackbox_${tag}.${ext}`;
      a.click();
      setTimeout(() => URL.revokeObjectURL(a.href), 2000);
    };
    if (this.selDay) {
      this._api(`/api/bb/export?day=${encodeURIComponent(this.selDay)}&fmt=json`).then(d => {
        if (!d || !d.ok) return;
        save((d.f || []).map(unpackFrame), d.e || [], this.selDay);
      }).catch(() => {});
      return;
    }
    save(this.frames, this.events, String(Date.now()));
  },

  renderArchive() {
    if (!this.wrap) return;
    const inf = this.info, dig = this.computeDigest();
    const fmtSize = b => b >= 1048576 ? (b / 1048576).toFixed(1) + ' MB' : Math.round(b / 1024) + ' KB';
    const pct   = (inf && inf.cap) ? Math.min(100, Math.round(inf.used * 100 / inf.cap)) : 0;
    const days  = (inf && Array.isArray(inf.days)) ? inf.days : [];
    const dayOpts = [`<option value="">${T.tr('CURRENT')}</option>`].concat(
      days.map(d => `<option value="${esc(d)}" ${this.selDay === d ? 'selected' : ''}>${esc(d.slice(0, 4) + '-' + d.slice(4, 6) + '-' + d.slice(6, 8))}</option>`)
    ).join('');

    let html = `<div class="bb-head">
      <div class="bb-title"><b>// ${T.tr('BLACK BOX · ARCHIVE')}</b> <span class="kj">記録保管庫</span>
        <i class="bb-sub">${inf ? `${esc(inf.backend || 'LittleFS')} · ${fmtSize(inf.used)}/${fmtSize(inf.cap)} (${pct}%) · ${inf.frames} ${T.tr('FRAMES')} · ${inf.events} ${T.tr('EVENTS')}` : (this.err ? T.tr('NO LINK') : T.tr('LOADING…'))}</i>
      </div>
      <div class="bb-acts">
        ${days.length ? `<select class="bb-day">${dayOpts}</select>` : ''}
        <button data-a="ref">↻ ${T.tr('REFRESH')}</button>
        <button data-a="flush">💾 ${T.tr('FLUSH')}</button>
        <button data-a="csv">⬇ CSV</button>
        <button data-a="json">⬇ JSON</button>
        <button data-a="audit">📋 ${T.tr('AUDIT')}</button>
        <button data-a="clr" class="danger">${this.clearArmed ? T.tr('CONFIRM WIPE') : T.tr('CLEAR')}</button>
      </div>
    </div>`;

    if (dig) {
      html += `<div class="bb-digest">
        <div class="bb-stat"><span>${T.tr('PEAK ACTIVITY')}</span><b>${dig.peakTh}%</b><i>${dig.peakTs} · BLE ${dig.peakBle}</i></div>
        <div class="bb-stat"><span>${T.tr('AVG ETHER')}</span><b>${dig.avgBle}</b><i>BLE · Wi-Fi ${dig.avgWifi}</i></div>
        <div class="bb-stat"><span>${T.tr('TRACKERS')}</span><b class="${dig.trk ? 'hot' : ''}">${dig.trk}</b><i>${T.tr('SPOTTED')}</i></div>
        <div class="bb-stat"><span>${T.tr('SAVED DEVICES')}</span><b>+${dig.kin} / -${dig.kout}</b><i>${T.tr('IN / OUT')}</i></div>
        <div class="bb-stat"><span>433 MHz · IR/NFC</span><b>${dig.subTot} / ${dig.prb}</b><i>${T.tr('BURSTS / PROBES')}</i></div>
      </div>`;
    }

    html += `<div class="bb-chart-box">
      <div class="bb-chart-top">
        <span>${T.tr('MULTI-TRACK TIMELINE')} · <i style="color:#ff8c1a">■ ${T.tr('THREAT')}</i> <i style="color:#5fe3ff">■ BLE</i> <i style="color:#69ff6e">■ WI-FI</i></span>
        <span class="bb-sel-info"></span>
        <button class="bb-jump" ${this.frames.length ? '' : 'disabled'}>▶ ${T.tr('REPLAY IN HQ')}</button>
      </div>
      <canvas class="bb-cv"></canvas>
    </div>`;

    const filters = [
      ['all', T.tr('ALL')], ['trk', T.tr('TRACKERS')], ['known', T.tr('SAVED')],
      ['rf', '433 MHz'], ['probe', 'IR·NFC'], ['alert', T.tr('ALERTS')],
    ];
    const filtered = this.events.filter(e => {
      if (this.filter === 'all') return true;
      const m = KIND_META[e.k] || {};
      return m.grp === this.filter || (this.filter === 'alert' && e.s >= 2);
    });

    html += `<div class="bb-ev-box">
      <div class="bb-filters">${filters.map(([k, n]) => `<button data-f="${k}" class="${this.filter === k ? 'on' : ''}">${n}</button>`).join('')}</div>
      <div class="bb-ev-list">`;
    if (!filtered.length) {
      html += `<div class="bb-empty">${T.tr('NO EVENTS IN ARCHIVE')}</div>`;
    } else {
      for (const e of filtered.slice(0, 120)) {
        const m = KIND_META[e.k] || { tag: 'EVT', col: '#ff8c1a' };
        html += `<div class="bb-ev-row ${e.s >= 2 ? 'sev2' : ''}">
          <span class="t">${fmtDateTs(e.t, e.f)}</span>
          <span class="tag" style="color:${m.col};border-color:${m.col}">${m.tag}</span>
          <span class="lbl">${esc(e.l || m.tag)}</span>
          <span class="rssi">${e.r > -127 ? e.r + ' dBm' : ''}</span>
        </div>`;
      }
    }
    html += `</div></div>`;

    this.wrap.innerHTML = html;

    const daySel = this.wrap.querySelector('.bb-day');
    if (daySel) daySel.onchange = () => { this.selDay = daySel.value; };
    this.wrap.querySelector('[data-a=ref]').onclick = () => this.load();
    this.wrap.querySelector('[data-a=flush]').onclick = () => this._api('/api/bb/flush').then(() => this.load());
    this.wrap.querySelector('[data-a=csv]').onclick = () => this.exportData('csv');
    this.wrap.querySelector('[data-a=json]').onclick = () => this.exportData('json');
    const auBtn = this.wrap.querySelector('[data-a=audit]');
    if (auBtn) auBtn.onclick = () => {
      if (!T.audit) return;
      if (this.selDay) {
        this._api(`/api/bb/export?day=${encodeURIComponent(this.selDay)}&fmt=json`).then(d => {
          if (!d || !d.ok) return;
          T.audit.importFromBlackBox({ info: d.info || this.info, frames: d.f || [], events: d.e || [], day: this.selDay });
          T.app && T.app.go('audit');
        }).catch(() => {});
        return;
      }
      T.audit.importFromBlackBox({
        info: this.info,
        frames: this.frames.map(f => [f.ts, f.flags, f.threat, f.ble, f.trk, f.known, f.peak, f.wifi, f.pps, f.sub, f.floor, f.aud, f.bat]),
        events: this.events,
        wifi: [...S.aps.values()],
        ble: [...S.dev.values()],
        sens: S.sens,
        intel: S.intel,
      });
      T.app && T.app.go('audit');
    };
    this.wrap.querySelector('[data-a=clr]').onclick = () => {
      if (!this.clearArmed) { this.clearArmed = true; this.renderArchive(); setTimeout(() => { this.clearArmed = false; if (this.hq && this.hq.sub === 3) this.renderArchive(); }, 4000); return; }
      this.clearArmed = false;
      this._api('/api/bb/clear').then(() => this.load());
    };
    this.wrap.querySelectorAll('[data-f]').forEach(b => b.onclick = () => { this.filter = b.dataset.f; this.renderArchive(); });
    const jBtn = this.wrap.querySelector('.bb-jump');
    if (jBtn) jBtn.onclick = () => this.jumpToHQ(this.selIdx >= 0 ? this.selIdx : Math.max(0, this.frames.length - 1));

    this.drawChart();
  },

  drawChart() {
    const cv = this.wrap && this.wrap.querySelector('.bb-cv');
    if (!cv) return;
    const rect = cv.getBoundingClientRect();
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const W = Math.max(300, Math.floor(rect.width || 800));
    const H = Math.max(150, Math.floor(rect.height || 180));
    cv.width = W * dpr; cv.height = H * dpr;
    const g = cv.getContext('2d');
    g.scale(dpr, dpr);

    const kurenai = T.theme === 'kurenai';
    g.fillStyle = kurenai ? '#0d0d0d' : '#080402';
    g.fillRect(0, 0, W, H);

    const F = this.frames;
    if (F.length < 2) {
      g.fillStyle = '#666'; g.font = "13px 'JetBrains Mono',monospace"; g.textAlign = 'center';
      g.fillText(T.tr('WAITING FOR RECORDED FRAMES (USE WATCH OR BROWSE SECTIONS)'), W / 2, H / 2);
      return;
    }

    const padL = 34, padR = 12, padT = 12, padB = 22;
    const cw = W - padL - padR, ch = H - padT - padB;
    const maxBle = Math.max(10, ...F.map(f => f.ble));
    const maxWifi = Math.max(10, ...F.map(f => f.wifi));

    // Grid lines
    g.strokeStyle = 'rgba(255,140,26,0.14)'; g.lineWidth = 1;
    for (let k = 0; k <= 4; k++) {
      const y = padT + ch * k / 4;
      g.beginPath(); g.moveTo(padL, y); g.lineTo(padL + cw, y); g.stroke();
      g.fillStyle = '#8a6b4a'; g.font = "10px 'JetBrains Mono',monospace"; g.textAlign = 'right';
      g.fillText((100 - k * 25) + '%', padL - 5, y + 3);
    }

    // Threat filled area
    g.beginPath();
    F.forEach((f, i) => {
      const x = padL + i * cw / (F.length - 1);
      const y = padT + ch - (f.threat / 100) * ch;
      i ? g.lineTo(x, y) : g.moveTo(x, y);
    });
    g.lineTo(padL + cw, padT + ch); g.lineTo(padL, padT + ch); g.closePath();
    g.fillStyle = kurenai ? 'rgba(229,38,47,0.22)' : 'rgba(255,140,26,0.22)';
    g.fill();

    g.beginPath();
    F.forEach((f, i) => {
      const x = padL + i * cw / (F.length - 1);
      const y = padT + ch - (f.threat / 100) * ch;
      i ? g.lineTo(x, y) : g.moveTo(x, y);
    });
    g.strokeStyle = kurenai ? '#e5262f' : '#ff8c1a'; g.lineWidth = 1.8; g.stroke();

    // BLE line
    g.beginPath();
    F.forEach((f, i) => {
      const x = padL + i * cw / (F.length - 1);
      const y = padT + ch - (f.ble / maxBle) * ch * 0.9;
      i ? g.lineTo(x, y) : g.moveTo(x, y);
    });
    g.strokeStyle = '#5fe3ff'; g.lineWidth = 1.3; g.stroke();

    // Wi-Fi dashed line
    g.save(); g.setLineDash([4, 3]);
    g.beginPath();
    F.forEach((f, i) => {
      const x = padL + i * cw / (F.length - 1);
      const y = padT + ch - (f.wifi / maxWifi) * ch * 0.85;
      i ? g.lineTo(x, y) : g.moveTo(x, y);
    });
    g.strokeStyle = '#69ff6e'; g.lineWidth = 1.1; g.stroke();
    g.restore();

    // Event pins along bottom
    const t0 = F[0].ts, t1 = F[F.length - 1].ts, span = Math.max(1, t1 - t0);
    for (const e of this.events) {
      if (e.t < t0 || e.t > t1) continue;
      const x = padL + ((e.t - t0) / span) * cw;
      const m = KIND_META[e.k] || { col: '#ff8c1a' };
      g.fillStyle = m.col;
      g.fillRect(x - 1, padT + ch - 7, 2, 7);
    }

    // Time labels
    g.fillStyle = '#a08468'; g.font = "10px 'JetBrains Mono',monospace"; g.textAlign = 'center';
    for (let k = 0; k <= 4; k++) {
      const idx = Math.floor(k * (F.length - 1) / 4);
      const x = padL + k * cw / 4;
      g.fillText(fmtTs(F[idx].ts, F[idx].flags), x, H - 5);
    }

    // Selected cursor
    const si = this.selIdx >= 0 ? Math.min(this.selIdx, F.length - 1) : F.length - 1;
    const sx = padL + si * cw / (F.length - 1);
    g.strokeStyle = '#ffffff'; g.lineWidth = 1;
    g.beginPath(); g.moveTo(sx, padT); g.lineTo(sx, padT + ch); g.stroke();

    const sf = F[si];
    const infoEl = this.wrap.querySelector('.bb-sel-info');
    if (infoEl && sf) infoEl.textContent = `${fmtDateTs(sf.ts, sf.flags)} · TH ${sf.threat}% · BLE ${sf.ble} · Wi-Fi ${sf.wifi} · 433 +${sf.sub}`;

    cv.onpointerdown = e => {
      const r = cv.getBoundingClientRect();
      const frac = Math.max(0, Math.min(1, (e.clientX - r.left - padL) / cw));
      this.selIdx = Math.round(frac * (F.length - 1));
      this.drawChart();
    };
  },
};
})();

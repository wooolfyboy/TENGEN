// ---- RF SITE AUDIT VIEW: Walkthrough / Watch survey collector + offline HTML/PDF report ----
import {
  BAND_LABELS,
  analyzeAudit,
  createAuditSession,
  finalizeSession,
  importBlackBoxToSession,
  ingestAudio,
  ingestBle,
  ingestIntel,
  ingestSens,
  ingestSub,
  ingestWifi,
  parseSessionJson,
  recordTimelinePoint,
  serializeSession,
  startSession,
  tagZone,
} from './audit_engine.js';
import {
  buildBleTypesSvg,
  buildTimelineSvg,
  buildWifiChannelSvg,
  escHtml,
  renderAuditReportHtml,
} from './audit_report.js';

const STORAGE_KEY = 'tengen_audit_v1';
const QUICK_ZONES = ['Entrance', 'Office', 'Living Room', 'Server Room', 'Bedroom', 'Balcony'];

function saveLocal(session) {
  try {
    if (!session) { localStorage.removeItem(STORAGE_KEY); return; }
    localStorage.setItem(STORAGE_KEY, JSON.stringify(session));
  } catch (e) {}
}

function loadLocal() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    return raw ? parseSessionJson(raw) : null;
  } catch (e) {
    return null;
  }
}

function fmtDur(ms) {
  const sec = Math.max(0, Math.round((ms || 0) / 1000));
  const h = Math.floor(sec / 3600);
  const m = Math.floor((sec % 3600) / 60);
  const s = sec % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}:${String(s).padStart(2, '0')}`;
}

function fmtTime(ms) {
  if (!ms) return '--:--:--';
  const d = new Date(ms);
  return `${String(d.getHours()).padStart(2, '0')}:${String(d.getMinutes()).padStart(2, '0')}:${String(d.getSeconds()).padStart(2, '0')}`;
}

function downloadBlob(filename, text, mime) {
  const a = document.createElement('a');
  a.href = URL.createObjectURL(new Blob([text], { type: mime }));
  a.download = filename;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 2000);
}

const A = T.audit = {
  session: loadLocal() || createAuditSession(),
  rptTheme: 'denko',
  rptLang: T.LANG === 'ru' ? 'ru' : 'en',
  tab: 'zones',
  bbDays: [],
  bbDay: '',
  view: null,
  _sampler: null,
  _sampleN: 0,
  _pauseAt: 0,

  ensureSampler() {
    if (this._sampler) return;
    this._sampler = setInterval(() => {
      if (!this.session || this.session.status !== 'running') return;
      this.sampleNow();
    }, 1000);
  },

  sampleNow() {
    const s = this.session;
    if (!s || s.status !== 'running') return;
    const now = Date.now();
    const aps = [...S.aps.values()].filter(a => a.alive || a.h > 0.1);
    const devs = [...S.dev.values()].filter(d => d.alive || d.h > 0.1);
    if (aps.length) ingestWifi(s, aps, now);
    if (devs.length) ingestBle(s, devs, now);
    if (S.sub && (performance.now() - S.subT < 4000)) ingestSub(s, S.sub, now);
    if (S.sens && (performance.now() - S.sensT < 6000)) ingestSens(s, S.sens, now);
    if (S.intelLive && S.intelLive()) ingestIntel(s, S.intel, now);
    if (S.snd && S.snd.ok && S.level > -99) ingestAudio(s, S.level);
    if (S.st) {
      if (S.st.bat >= 0) {
        if (s.device.batStart == null) s.device.batStart = S.st.bat;
        s.device.batEnd = S.st.bat;
      }
      if (S.st.ver) s.device.ver = S.st.ver;
    }

    this._sampleN++;
    if (this._sampleN % 5 === 1) {
      const act = S.activity ? S.activity() : { v: 0 };
      const trkCount = devs.filter(d => d.type === 'tracker').length;
      recordTimelinePoint(s, {
        ble: devs.length,
        trk: trkCount,
        wifi: aps.length,
        subFloor: S.sub && S.sub.floor != null ? S.sub.floor : null,
        subBursts: S.sub && S.sub.burst ? 1 : 0,
        audioDb: S.snd && S.snd.ok ? Math.round(S.level) : null,
        threat: Math.round((act.v || 0) * 100),
      }, now);
    }
    if (this._sampleN % 5 === 0) saveLocal(s);
    if (this.view && this.view.root && !this.view.root.hidden) {
      this.view.updateLive();
    }
  },

  startNew(opts) {
    const st = S.st || {};
    this.session = startSession({
      ...opts,
      deviceName: st.name || 'TENGEN',
      ver: st.ver || T.VERSION || '',
      batStart: st.bat >= 0 ? st.bat : null,
      theme: T.theme || 'denko',
      lang: T.LANG || 'en',
      snap: this.curSnap(),
    });
    this._sampleN = 0;
    this.ensureSampler();
    saveLocal(this.session);
    T.app && T.app.rewant && T.app.rewant();
  },

  curSnap() {
    const aps = [...S.aps.values()].filter(a => a.alive);
    const devs = [...S.dev.values()].filter(d => d.alive);
    const gps = T.gps && T.gps.last ? T.gps.last : {};
    return {
      place: S.intelLive && S.intelLive() ? S.intelPlaceLabel() : '',
      wifiCount: aps.length,
      bleCount: devs.length,
      trackers: devs.filter(d => d.type === 'tracker').length,
      subFloor: S.sub && S.sub.floor != null ? S.sub.floor : null,
      audioDb: S.snd && S.snd.ok ? Math.round(S.level) : null,
      lat: gps.lat,
      lon: gps.lon,
    };
  },

  pause() {
    if (!this.session || this.session.status !== 'running') return;
    this.session.status = 'paused';
    this._pauseAt = Date.now();
    saveLocal(this.session);
    T.app && T.app.rewant && T.app.rewant();
  },

  resume() {
    if (!this.session || this.session.status !== 'paused') return;
    if (this._pauseAt) this.session.pausedMs += Math.max(0, Date.now() - this._pauseAt);
    this._pauseAt = 0;
    this.session.status = 'running';
    this.ensureSampler();
    saveLocal(this.session);
    T.app && T.app.rewant && T.app.rewant();
  },

  stop() {
    if (!this.session || (this.session.status !== 'running' && this.session.status !== 'paused')) return;
    if (this.session.status === 'paused' && this._pauseAt) {
      this.session.pausedMs += Math.max(0, Date.now() - this._pauseAt);
      this._pauseAt = 0;
    }
    this.sampleNow();
    finalizeSession(this.session);
    saveLocal(this.session);
    T.app && T.app.rewant && T.app.rewant();
  },

  reset() {
    this.session = createAuditSession({
      title: this.session ? this.session.title : 'RF Site Survey',
      bandIdx: this.session ? this.session.bandIdx : 1,
    });
    saveLocal(this.session);
    T.app && T.app.rewant && T.app.rewant();
  },

  importFromBlackBox(payload) {
    this.session = importBlackBoxToSession(payload);
    saveLocal(this.session);
    if (this.view && this.view.root && !this.view.root.hidden) {
      this.view.render();
    }
  },

  buildReport() {
    const lang = this.rptLang === 'ru' ? 'ru' : 'en';
    const dict = (T.DICTS && T.DICTS[lang]) || null;
    return renderAuditReportHtml(this.session, {
      theme: this.rptTheme,
      lang,
      dict,
    });
  },
};

if (A.session && A.session.status === 'running') A.ensureSampler();

T.views.push({
  id: 'audit',
  title: 'Audit',
  want() {
    const s = A.session;
    if (s && s.status === 'running') return `ble,wifi,sub,sens,snd&sm=1&sb=${s.bandIdx ?? 1}`;
    return 'ble,wifi,sens';
  },
  mount(main) {
    A.view = this;
    this.root = T.el('div', 'view au-wrap');
    main.appendChild(this.root);
    this.render();
    this.fetchBbDays();
  },
  unmount() {
    if (A.view === this) A.view = null;
    if (this.root) this.root.remove();
  },
  onLang() {
    this.render();
  },
  frame() {},

  toast(msg, bad) {
    const t = this.root && this.root.querySelector('[data-el=toast]');
    if (!t) return;
    t.textContent = T.tr(msg);
    t.className = 'set-toast on' + (bad ? ' bad' : '');
    clearTimeout(this._toastT);
    this._toastT = setTimeout(() => { if (t) t.className = 'set-toast'; }, 2400);
  },

  fetchBbDays() {
    fetch(T.apiBase() + '/api/bb/info', { cache: 'no-store' })
      .then(r => r.json())
      .then(info => {
        if (info && Array.isArray(info.days)) {
          A.bbDays = info.days;
          const sel = this.root && this.root.querySelector('[data-el=bbDay]');
          if (sel) {
            sel.innerHTML = `<option value="">${escHtml(T.t('audit.bb_current'))}</option>` +
              A.bbDays.map(d => `<option value="${escHtml(d)}" ${A.bbDay === d ? 'selected' : ''}>${escHtml(d.slice(0, 4) + '-' + d.slice(4, 6) + '-' + d.slice(6, 8))}</option>`).join('');
          }
        }
      })
      .catch(() => {});
  },

  importBlackBox() {
    const day = A.bbDay;
    const p = day
      ? fetch(T.apiBase() + `/api/bb/export?day=${encodeURIComponent(day)}&fmt=json`, { cache: 'no-store' })
          .then(r => r.json())
          .then(d => ({ info: d.info || { backend: 'SD/LittleFS' }, frames: d.f || [], events: d.e || [], day }))
      : Promise.all([
          fetch(T.apiBase() + '/api/bb/info', { cache: 'no-store' }).then(r => r.json()),
          fetch(T.apiBase() + '/api/bb/frames?limit=360', { cache: 'no-store' }).then(r => r.json()),
          fetch(T.apiBase() + '/api/bb/events?limit=150', { cache: 'no-store' }).then(r => r.json()),
        ]).then(([info, fr, ev]) => ({ info, frames: fr.f || [], events: ev.e || [] }));

    p.then(bb => {
      A.importFromBlackBox({
        ...bb,
        wifi: [...S.aps.values()],
        ble: [...S.dev.values()],
        sens: S.sens,
        intel: S.intel,
      });
      this.toast('audit.bb_imported');
    }).catch(() => this.toast('NO LINK', true));
  },

  exportHtml() {
    const html = A.buildReport();
    const fname = `${(A.session.id || 'tengen_audit').toLowerCase()}_${A.rptTheme}_${A.rptLang}.html`;
    const py = window.pywebview && window.pywebview.api && window.pywebview.api.save_audit_report;
    if (py) {
      py(fname, html, 'html').then(res => {
        if (res && res.ok) this.toast(T.t('audit.saved_to', { p: res.path }));
        else downloadBlob(fname, html, 'text/html;charset=utf-8');
      }).catch(() => downloadBlob(fname, html, 'text/html;charset=utf-8'));
      return;
    }
    downloadBlob(fname, html, 'text/html;charset=utf-8');
    this.toast('audit.html_exported');
  },

  exportJson() {
    const txt = serializeSession(A.session);
    const fname = `${(A.session.id || 'tengen_audit').toLowerCase()}.json`;
    const py = window.pywebview && window.pywebview.api && window.pywebview.api.save_audit_report;
    if (py) {
      py(fname, txt, 'json').then(res => {
        if (res && res.ok) this.toast(T.t('audit.saved_to', { p: res.path }));
        else downloadBlob(fname, txt, 'application/json;charset=utf-8');
      }).catch(() => downloadBlob(fname, txt, 'application/json;charset=utf-8'));
      return;
    }
    downloadBlob(fname, txt, 'application/json;charset=utf-8');
    this.toast('audit.json_exported');
  },

  printPdf() {
    const html = A.buildReport();
    const fr = document.createElement('iframe');
    fr.style.cssText = 'position:fixed;right:0;bottom:0;width:0;height:0;border:0;opacity:0';
    fr.srcdoc = html;
    document.body.appendChild(fr);
    const cleanup = () => setTimeout(() => fr.remove(), 1200);
    fr.onload = () => {
      try {
        fr.contentWindow.onafterprint = cleanup;
        fr.contentWindow.focus();
        fr.contentWindow.print();
      } catch (e) {
        cleanup();
      }
    };
    setTimeout(cleanup, 15000);
  },

  previewReport() {
    const dlg = this.root && this.root.querySelector('[data-el=dlg]');
    const frame = this.root && this.root.querySelector('[data-el=dlgFrame]');
    if (!dlg || !frame) return;
    frame.srcdoc = A.buildReport();
    if (typeof dlg.showModal === 'function') dlg.showModal();
    else dlg.setAttribute('open', '');
  },

  updateLive() {
    if (!this.root) return;
    const s = A.session, an = analyzeAudit(s);
    const durEl = this.root.querySelector('[data-el=dur]');
    if (durEl) durEl.textContent = fmtDur(an.durationMs);
    const kpiEl = this.root.querySelector('[data-el=kpis]');
    if (kpiEl) kpiEl.innerHTML = this.kpisHtml(an);
    const chEl = this.root.querySelector('[data-el=charts]');
    if (chEl) chEl.innerHTML = this.chartsHtml(s, an);
    const tblEl = this.root.querySelector('[data-el=tabBody]');
    if (tblEl) tblEl.innerHTML = this.tabBodyHtml(s, an);
  },

  kpisHtml(an) {
    return `
      <div class="au-kpi"><span>${escHtml(T.t('audit.kpi_score'))}</span><b class="${an.score >= 75 ? 'ok' : an.score >= 60 ? 'warn' : 'bad'}">${an.grade} · ${an.score}/100</b><i>${escHtml(T.t('audit.findings_n', { n: an.findings.length }))}</i></div>
      <div class="au-kpi"><span>WI-FI AP</span><b>${an.wifi.total}</b><i>${escHtml(T.t('audit.best_ch'))}: ${an.wifi.bestCh} · ${escHtml(T.t('audit.open'))}: ${an.wifi.openCount}</i></div>
      <div class="au-kpi"><span>BLE</span><b>${an.ble.total}</b><i class="${an.ble.trackerCount ? 'bad' : ''}">${escHtml(T.t('audit.col_trk'))}: ${an.ble.trackerCount} (${an.ble.separatedCount} sep)</i></div>
      <div class="au-kpi"><span>${escHtml(an.sub.bandLabel)}</span><b>${an.sub.avgFloor != null ? an.sub.avgFloor + ' dBm' : '—'}</b><i>${escHtml(T.t('audit.bursts'))}: ${an.sub.burstCount} · ${escHtml(T.t('audit.sensors'))}: ${an.sub.sensorCount}</i></div>
      <div class="au-kpi"><span>${escHtml(T.t('audit.anomalies'))}</span><b class="${an.intel.highCount ? 'bad' : ''}">${an.intel.anomalyCount}</b><i>${escHtml(T.t('audit.peak_threat'))}: ${an.intel.peakThreat}%</i></div>
    `;
  },

  chartsHtml(s, an) {
    const th = T.theme === 'kurenai' ? 'kurenai' : 'denko';
    const tr = (k, p, fb) => T.t(k, p) || fb || k;
    return `
      <div class="au-chart">${buildWifiChannelSvg(an, th, tr, { webUi: true })}</div>
      <div class="au-chart">${buildTimelineSvg(s, an, th, tr, { webUi: true })}</div>
      <div class="au-chart au-chart-wide">${buildBleTypesSvg(an, th, tr, { webUi: true })}</div>
    `;
  },

  tabBodyHtml(s, an) {
    if (A.tab === 'zones') {
      if (!s.zones.length) return `<div class="au-empty">${escHtml(T.t('audit.empty_zones'))}</div>`;
      return `<div tabindex="0" role="region" aria-label="${escHtml(T.t('audit.sec_zones'))}" class="au-tbl-wrap"><table class="au-tbl">
        <thead><tr><th>#</th><th>${escHtml(T.t('audit.col_time'))}</th><th>${escHtml(T.t('audit.col_zone'))}</th><th>Wi-Fi</th><th>BLE</th><th>${escHtml(T.t('audit.col_trk'))}</th><th>433 dBm</th><th>${escHtml(T.t('audit.col_note'))}</th></tr></thead>
        <tbody>${s.zones.map(z => `<tr><td>${z.idx}</td><td>${escHtml(fmtTime(z.ts))}</td><th>${escHtml(z.name)}</th><td>${z.wifiCount}</td><td>${z.bleCount}</td><td>${z.trackers}</td><td>${z.subFloor != null ? z.subFloor : '—'}</td><td>${escHtml(z.note || z.place || '')}</td></tr>`).join('')}</tbody>
      </table></div>`;
    }
    if (A.tab === 'wifi') {
      if (!an.wifi.list.length) return `<div class="au-empty">${escHtml(T.t('audit.no_wifi'))}</div>`;
      return `<div tabindex="0" role="region" aria-label="Wi-Fi" class="au-tbl-wrap"><table class="au-tbl">
        <thead><tr><th>SSID</th><th>BSSID</th><th>CH</th><th>BW</th><th>SEC</th><th>RSSI</th><th>${escHtml(T.t('audit.col_zone'))}</th></tr></thead>
        <tbody>${an.wifi.list.slice(0, 80).map(ap => `<tr><th>${escHtml(ap.ssid || T.tr('<hidden>'))}</th><td>${escHtml(ap.bssid)}</td><td>${ap.ch}</td><td>${ap.bw}</td><td class="${ap.open ? 'bad' : ap.weak ? 'warn' : ''}">${escHtml(ap.enc)}</td><td>${ap.rssiMax} / ${ap.rssiAvg}</td><td>${escHtml((ap.zones || []).join(', '))}</td></tr>`).join('')}</tbody>
      </table></div>`;
    }
    if (A.tab === 'ble') {
      if (!an.ble.list.length) return `<div class="au-empty">${escHtml(T.t('audit.no_ble'))}</div>`;
      return `<div tabindex="0" role="region" aria-label="BLE" class="au-tbl-wrap"><table class="au-tbl">
        <thead><tr><th>${escHtml(T.t('audit.col_name'))}</th><th>${escHtml(T.t('audit.col_type'))}</th><th>${escHtml(T.t('audit.col_vendor'))}</th><th>RSSI</th><th>${escHtml(T.t('audit.col_dist'))}</th><th>${escHtml(T.t('audit.col_flags'))}</th><th>${escHtml(T.t('audit.col_zone'))}</th></tr></thead>
        <tbody>${an.ble.list.slice(0, 100).map(d => `<tr><th>${escHtml(d.label || d.name || d.type || 'device')}</th><td>${escHtml(d.type)}</td><td>${escHtml(d.vendor || '—')}</td><td>${d.rssiMax}</td><td>~${d.minDistM} m</td><td class="${d.tracker || d.separated ? 'bad' : ''}">${escHtml([d.tracker ? 'TRK' : '', d.separated ? 'SEP' : '', d.saved ? 'SAV' : ''].filter(Boolean).join(' ') || '—')}</td><td>${escHtml((d.zones || []).join(', '))}</td></tr>`).join('')}</tbody>
      </table></div>`;
    }
    if (A.tab === 'sub') {
      const bRows = an.sub.bursts.slice(0, 40).map(b => `<tr><td>${escHtml(fmtTime(b.ts))}</td><td>${Number(b.freqMhz || an.sub.freqMhz).toFixed(2)} MHz</td><td>${b.rssi} dBm</td><td>${b.floor != null ? b.floor + ' dBm' : '—'}</td><td>${escHtml(b.zone || '')}</td></tr>`).join('');
      const sRows = an.sub.sensors.slice(0, 40).map(x => `<tr><th>${escHtml(x.id)}</th><td>${escHtml(x.proto)}</td><td>${x.ch}</td><td>${x.temp != null ? x.temp.toFixed(1) + '°C' : '—'}</td><td>${x.hum != null ? x.hum + '%' : '—'}</td><td>${x.packets}</td></tr>`).join('');
      if (!bRows && !sRows) return `<div class="au-empty">${escHtml(T.t('audit.empty_sub'))}</div>`;
      return `${bRows ? `<div tabindex="0" role="region" aria-label="Bursts" class="au-tbl-wrap"><table class="au-tbl"><thead><tr><th>${escHtml(T.t('audit.col_time'))}</th><th>MHz</th><th>RSSI</th><th>Floor</th><th>${escHtml(T.t('audit.col_zone'))}</th></tr></thead><tbody>${bRows}</tbody></table></div>` : ''}
              ${sRows ? `<div tabindex="0" role="region" aria-label="Sensors" class="au-tbl-wrap"><table class="au-tbl"><thead><tr><th>ID</th><th>Proto</th><th>CH</th><th>Temp</th><th>Hum</th><th>PKT</th></tr></thead><tbody>${sRows}</tbody></table></div>` : ''}`;
    }
    if (!an.intel.anomalies.length) return `<div class="au-empty">${escHtml(T.t('audit.no_anomalies'))}</div>`;
    return `<div tabindex="0" role="region" aria-label="Anomalies" class="au-tbl-wrap"><table class="au-tbl">
      <thead><tr><th>${escHtml(T.t('audit.col_time'))}</th><th>SEV</th><th>${escHtml(T.t('audit.col_type'))}</th><th>${escHtml(T.t('audit.col_detail'))}</th><th>${escHtml(T.t('audit.col_zone'))}</th></tr></thead>
      <tbody>${an.intel.anomalies.slice(0, 60).map(a => `<tr><td>${escHtml(fmtTime(a.ts))}</td><td class="${a.sev >= 2 ? 'bad' : 'warn'}">${a.sev}</td><th>${escHtml(a.kind)}</th><td>${escHtml(a.detail || '—')}</td><td>${escHtml(a.zone || a.place || '')}</td></tr>`).join('')}</tbody>
    </table></div>`;
  },

  render() {
    if (!this.root) return;
    const s = A.session;
    const an = analyzeAudit(s);
    const active = s.status === 'running' || s.status === 'paused';
    const stLabel = s.status === 'running' ? T.t('audit.st_rec')
      : s.status === 'paused' ? T.t('audit.st_paused')
      : s.status === 'done' ? T.t('audit.st_done')
      : T.t('audit.st_idle');

    const tabs = [
      ['zones', `${T.t('audit.tab_zones')} (${s.zones.length})`],
      ['wifi', `Wi-Fi (${an.wifi.total})`],
      ['ble', `BLE (${an.ble.total})`],
      ['sub', `Sub-GHz (${an.sub.burstCount}/${an.sub.sensorCount})`],
      ['intel', `${T.t('audit.anomalies')} (${an.intel.anomalyCount})`],
    ];

    this.root.innerHTML = `
      <div class="au-head">
        <div class="au-title">
          <b>// ${escHtml(T.t('audit.title'))}</b> <span class="kj">電波監査</span>
          <span class="au-badge ${s.status === 'running' ? 'rec' : ''}">${escHtml(stLabel)}</span>
          <span class="au-dur" data-el="dur">${escHtml(fmtDur(an.durationMs))}</span>
          <span class="au-rx">${escHtml(T.t('audit.rx_only'))}</span>
        </div>
        <div class="au-ctl-btns">
          ${s.status === 'idle' || s.status === 'done' ? `<button class="au-btn pri" data-a="start">▶ ${escHtml(T.t('audit.start'))}</button>` : ''}
          ${s.status === 'running' ? `<button class="au-btn" data-a="pause">⏸ ${escHtml(T.t('audit.pause'))}</button>` : ''}
          ${s.status === 'paused' ? `<button class="au-btn pri" data-a="resume">▶ ${escHtml(T.t('audit.resume'))}</button>` : ''}
          ${active ? `<button class="au-btn danger" data-a="stop">■ ${escHtml(T.t('audit.finish'))}</button>` : ''}
          <button class="au-btn" data-a="reset">↺ ${escHtml(T.t('audit.reset'))}</button>
        </div>
      </div>

      <div class="au-cfg">
        <label><span>${escHtml(T.t('audit.lbl_title'))}</span><input type="text" data-el="title" value="${escHtml(s.title)}" maxlength="80"></label>
        <label><span>${escHtml(T.t('audit.meta_mode'))}</span>
          <select data-el="mode" ${active ? 'disabled' : ''}>
            <option value="walkthrough" ${s.mode === 'walkthrough' ? 'selected' : ''}>${escHtml(T.t('audit.mode_walk'))}</option>
            <option value="watch" ${s.mode === 'watch' ? 'selected' : ''}>${escHtml(T.t('audit.mode_watch'))}</option>
          </select>
        </label>
        <label><span>${escHtml(T.t('audit.lbl_band'))}</span>
          <select data-el="band" ${active ? 'disabled' : ''}>
            ${BAND_LABELS.map((b, i) => `<option value="${i}" ${s.bandIdx === i ? 'selected' : ''}>${escHtml(b)}</option>`).join('')}
          </select>
        </label>
        <label class="au-notes"><span>${escHtml(T.t('audit.col_note'))}</span><input type="text" data-el="notes" value="${escHtml(s.notes)}" maxlength="200" placeholder="${escHtml(T.t('audit.notes_ph'))}"></label>
      </div>

      ${active ? `<div class="au-zone-bar">
        <span class="au-zone-cur">${escHtml(T.t('audit.cur_zone'))}: <b>${escHtml(s.currentZone)}</b></span>
        <input type="text" data-el="zoneName" placeholder="${escHtml(T.t('audit.zone_ph'))}" maxlength="48">
        <input type="text" data-el="zoneNote" placeholder="${escHtml(T.t('audit.zone_note_ph'))}" maxlength="100">
        <button class="au-btn pri" data-a="tag">+ ${escHtml(T.t('audit.tag_zone'))}</button>
        <div class="au-qzones">${QUICK_ZONES.map(z => `<button class="au-chip" data-qz="${escHtml(z)}">${escHtml(T.tr(z))}</button>`).join('')}</div>
      </div>` : ''}

      <div class="au-io-bar">
        <div class="au-io-grp">
          <select data-el="bbDay" class="au-bb-sel"><option value="">${escHtml(T.t('audit.bb_current'))}</option>${A.bbDays.map(d => `<option value="${escHtml(d)}" ${A.bbDay === d ? 'selected' : ''}>${escHtml(d.slice(0, 4) + '-' + d.slice(4, 6) + '-' + d.slice(6, 8))}</option>`).join('')}</select>
          <button class="au-btn" data-a="bb">⏱ ${escHtml(T.t('audit.import_bb'))}</button>
          <button class="au-btn" data-a="impJson">⬆ ${escHtml(T.t('audit.import_json'))}</button>
          <input type="file" accept=".json,application/json" data-el="fileIn" hidden>
          <button class="au-btn" data-a="expJson">⬇ JSON</button>
        </div>
        <div class="au-io-grp">
          <span class="au-lbl">${escHtml(T.t('audit.theme'))}:</span>
          <button class="au-chip ${A.rptTheme === 'denko' ? 'on' : ''}" data-th="denko">DENKO</button>
          <button class="au-chip ${A.rptTheme === 'kurenai' ? 'on' : ''}" data-th="kurenai">KURENAI</button>
          <span class="au-lbl">${escHtml(T.t('audit.lang'))}:</span>
          <button class="au-chip ${A.rptLang === 'en' ? 'on' : ''}" data-lg="en">EN</button>
          <button class="au-chip ${A.rptLang === 'ru' ? 'on' : ''}" data-lg="ru">RU</button>
          <button class="au-btn" data-a="preview">👁 ${escHtml(T.t('audit.preview'))}</button>
          <button class="au-btn pri" data-a="expHtml">⬇ ${escHtml(T.t('audit.export_html'))}</button>
          <button class="au-btn" data-a="pdf">🖨 ${escHtml(T.t('audit.print_pdf'))}</button>
        </div>
      </div>

      <div class="au-kpis" data-el="kpis">${this.kpisHtml(an)}</div>

      <div class="au-charts" data-el="charts">${this.chartsHtml(s, an)}</div>

      <div class="au-tabs">
        ${tabs.map(([k, lbl]) => `<button class="au-chip ${A.tab === k ? 'on' : ''}" data-tab="${k}">${escHtml(lbl)}</button>`).join('')}
      </div>
      <div class="au-tab-body" data-el="tabBody">${this.tabBodyHtml(s, an)}</div>

      <dialog class="au-dlg" data-el="dlg" closedby="any">
        <div class="au-dlg-hdr">
          <span>// ${escHtml(T.t('audit.preview'))} · ${escHtml(A.rptTheme.toUpperCase())}</span>
          <div>
            <button class="au-btn pri" data-a="dlgPrint">🖨 ${escHtml(T.t('audit.print_pdf'))}</button>
            <button class="au-btn" data-a="dlgClose" aria-label="${escHtml(T.tr('close'))}">✕</button>
          </div>
        </div>
        <iframe class="au-dlg-fr" sandbox="allow-modals" data-el="dlgFrame" title="${escHtml(T.t('audit.preview'))}"></iframe>
      </dialog>
      <div class="set-toast" data-el="toast"></div>
    `;

    const q = sel => this.root.querySelector(sel);
    q('[data-el=title]').onchange = e => { A.session.title = e.target.value.trim() || 'RF Site Survey'; saveLocal(A.session); };
    q('[data-el=notes]').onchange = e => { A.session.notes = e.target.value.trim(); saveLocal(A.session); };
    const modeSel = q('[data-el=mode]');
    if (modeSel) modeSel.onchange = e => { A.session.mode = e.target.value; saveLocal(A.session); };
    const bandSel = q('[data-el=band]');
    if (bandSel) bandSel.onchange = e => { A.session.bandIdx = +e.target.value; saveLocal(A.session); };

    const btn = (act, fn) => { const el = q(`[data-a=${act}]`); if (el) el.onclick = fn; };
    btn('start', () => {
      A.startNew({
        title: q('[data-el=title]').value,
        mode: q('[data-el=mode]').value,
        bandIdx: +q('[data-el=band]').value,
        notes: q('[data-el=notes]').value,
      });
      this.render();
    });
    btn('pause', () => { A.pause(); this.render(); });
    btn('resume', () => { A.resume(); this.render(); });
    btn('stop', () => { A.stop(); this.render(); });
    btn('reset', () => { A.reset(); this.render(); });
    btn('tag', () => {
      const zn = q('[data-el=zoneName]'), znt = q('[data-el=zoneNote]');
      tagZone(A.session, (zn && zn.value) || A.session.currentZone, znt ? znt.value : '', A.curSnap());
      if (zn) zn.value = '';
      if (znt) znt.value = '';
      saveLocal(A.session);
      this.render();
    });
    this.root.querySelectorAll('[data-qz]').forEach(b => {
      b.onclick = () => {
        tagZone(A.session, b.dataset.qz, '', A.curSnap());
        saveLocal(A.session);
        this.render();
      };
    });

    const bbSel = q('[data-el=bbDay]');
    if (bbSel) bbSel.onchange = () => { A.bbDay = bbSel.value; };
    btn('bb', () => this.importBlackBox());
    btn('impJson', () => q('[data-el=fileIn]').click());
    q('[data-el=fileIn]').onchange = e => {
      const f = e.target.files && e.target.files[0];
      if (!f) return;
      const rd = new FileReader();
      rd.onload = () => {
        try {
          A.session = parseSessionJson(String(rd.result || ''));
          saveLocal(A.session);
          this.render();
          this.toast('audit.json_imported');
        } catch (err) {
          this.toast('audit.bad_json', true);
        }
      };
      rd.readAsText(f);
    };
    btn('expJson', () => this.exportJson());
    btn('preview', () => this.previewReport());
    btn('expHtml', () => this.exportHtml());
    btn('pdf', () => this.printPdf());

    const dlg = q('[data-el=dlg]');
    btn('dlgClose', () => { if (dlg && typeof dlg.close === 'function') dlg.close(); else if (dlg) dlg.removeAttribute('open'); });
    btn('dlgPrint', () => this.printPdf());

    this.root.querySelectorAll('[data-th]').forEach(b => b.onclick = () => { A.rptTheme = b.dataset.th; this.render(); });
    this.root.querySelectorAll('[data-lg]').forEach(b => b.onclick = () => { A.rptLang = b.dataset.lg; this.render(); });
    this.root.querySelectorAll('[data-tab]').forEach(b => b.onclick = () => { A.tab = b.dataset.tab; this.render(); });
  },
});

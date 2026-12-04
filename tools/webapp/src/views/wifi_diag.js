// ---- WI-FI NETWORK DIAGNOSTICS: view, controls, live progress & report ----
(() => {
  const esc = s => String(s == null ? '' : s).replace(/[&<>"]/g, c => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;' }[c]));
  const api = p => fetch(T.apiBase() + p, { cache: 'no-store' }).then(r => { if (!r.ok) throw new Error('HTTP ' + r.status); return r.json(); });

  function copyText(text) {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      return navigator.clipboard.writeText(text).catch(() => fallbackCopy(text));
    }
    return fallbackCopy(text);
  }
  function fallbackCopy(text) {
    return new Promise((resolve, reject) => {
      const ta = document.createElement('textarea');
      ta.value = text;
      ta.style.cssText = 'position:fixed;left:-9999px;top:0;opacity:0';
      document.body.appendChild(ta); ta.focus(); ta.select();
      try { const ok = document.execCommand('copy'); ta.remove(); ok ? resolve() : reject(new Error('copy failed')); }
      catch (e) { ta.remove(); reject(e); }
    });
  }

  T.wifiDiag = {
    el: null, selKey: '', lastGen: -1, lastRenderT: 0, busy: false, pollT: null,

    mount(root) {
      const wrap = T.el('div', 'wd-wrap');
      wrap.hidden = true;
      wrap.innerHTML = `
        <div class="wd-head">
          <div class="wd-title"><b data-t="hdr"></b><span data-t="sub"></span></div>
          <div class="wd-acts"><button class="wd-btn" data-a="copy" disabled></button></div>
        </div>
        <div class="wd-ctl">
          <select class="wd-sel" data-el="sel"></select>
          <button class="wd-btn pri" data-a="start"></button>
          <button class="wd-btn danger hide" data-a="stop"></button>
        </div>
        <div class="wd-note hide" data-el="hint"></div>
        <div class="wd-prog-box hide" data-el="prog">
          <div class="wd-prog-top"><b data-el="progTitle"></b><span data-el="progMeta"></span></div>
          <div class="wd-prog-bar"><i data-el="progFill"></i></div>
        </div>
        <div data-el="body"></div>
        <div class="set-toast" data-el="toast"></div>
      `;
      root.appendChild(wrap);
      this.el = wrap;
      const q = s => wrap.querySelector(s);
      this.selEl = q('[data-el=sel]'); this.btnStart = q('[data-a=start]');
      this.btnStop = q('[data-a=stop]'); this.btnCopy = q('[data-a=copy]');
      this.hintEl = q('[data-el=hint]'); this.progEl = q('[data-el=prog]');
      this.progTitle = q('[data-el=progTitle]'); this.progMeta = q('[data-el=progMeta]');
      this.progFill = q('[data-el=progFill]'); this.bodyEl = q('[data-el=body]');
      this.toastEl = q('[data-el=toast]');

      this.selEl.onchange = () => { this.selKey = this.selEl.value; this.updateHint(); };
      this.btnStart.onclick = () => this.start();
      this.btnStop.onclick = () => this.stop();
      this.btnCopy.onclick = () => this.copyReport();
      this.applyLabels();
    },

    unmount() {
      clearInterval(this.pollT); this.pollT = null;
      if (this.el) { this.el.remove(); this.el = null; }
    },

    show(on, preselectKey) {
      if (!this.el) return;
      this.el.hidden = !on;
      if (preselectKey) this.selKey = preselectKey;
      if (on) {
        this.applyLabels(); this.syncSelect(); this.fetchState(); this.render();
        if (!this.pollT) {
          this.pollT = setInterval(() => {
            if (this.el && !this.el.hidden && S.wdiag && S.wdiag.state === 'run' && performance.now() - S.wdiagT > 2200) this.fetchState();
          }, 2000);
        }
      } else { clearInterval(this.pollT); this.pollT = null; }
    },

    applyLabels() {
      if (!this.el) return;
      this.el.querySelector('[data-t=hdr]').textContent = '// ' + T.tr('Network Diagnostics');
      this.el.querySelector('[data-t=sub]').textContent = T.tr('60 s fixed-channel passive capture (ESP32-S3 Air activity)');
      this.btnStart.textContent = T.tr('Start diagnostics');
      this.btnStop.textContent = T.tr('Stop');
      this.btnCopy.textContent = T.tr('Copy report');
    },

    toast(msg, bad) {
      if (!this.toastEl) return;
      this.toastEl.textContent = T.tr(msg);
      this.toastEl.className = 'set-toast on' + (bad ? ' bad' : '');
      clearTimeout(this._toastT);
      this._toastT = setTimeout(() => { if (this.toastEl) this.toastEl.className = 'set-toast'; }, 2200);
    },

    fetchState() {
      api('/api/wifi/diag').then(d => { if (d && d.state) { S.onWdiag(d); this.render(); } }).catch(() => {});
    },

    syncSelect() {
      if (!this.selEl) return;
      const nets = [...S.aps.values()].filter(n => n.b || n.k).sort((a, b) => (b.rs ?? b.r ?? -100) - (a.rs ?? a.r ?? -100));
      const d = S.wdiag, running = !!(d && d.state === 'run');
      if (!this.selKey && d && d.b) this.selKey = d.b;
      if (!this.selKey && nets.length) this.selKey = nets[0].k;

      const opts = [], seen = new Set();
      for (const n of nets) {
        const key = n.b || n.k; seen.add(key);
        opts.push({ key, label: `${n.s || T.tr('<hidden>')} — CH ${n.c} · ${n.w === 40 ? '40' : '20'} MHz · ${Math.round(n.rs ?? n.r ?? -100)} dBm · ${key}` });
      }
      if (d && d.b && !seen.has(d.b)) {
        opts.unshift({ key: d.b, label: `${d.s || T.tr('<hidden>')} — CH ${d.ch} · ${d.bw || 20} MHz · ${d.b}` });
      }
      const sig = opts.map(o => o.key + o.label).join('|');
      if (this._optSig !== sig) {
        this._optSig = sig;
        this.selEl.innerHTML = opts.length
          ? opts.map(o => `<option value="${esc(o.key)}">${esc(o.label)}</option>`).join('')
          : `<option value="">${esc(T.tr('Scanning for Wi-Fi networks...'))}</option>`;
        if (opts.length) {
          if (!opts.some(o => o.key === this.selKey)) this.selKey = opts[0].key;
          this.selEl.value = this.selKey;
        }
      }
      this.selEl.disabled = running || !opts.length;
      this.btnStart.disabled = running || this.busy || !opts.length;
      this.btnStop.classList.toggle('hide', !running);
      this.updateHint();
    },

    updateHint() {
      if (!this.hintEl) return;
      const n = S.aps.get(this.selKey), apCh = (S.st && S.st.apCh) || 6;
      const isUsb = T.Stream && T.Stream.mode === 'usb';
      if (n && !isUsb && n.c && n.c !== apCh) {
        this.hintEl.className = 'wd-note warn';
        this.hintEl.textContent = T.L(
          `SoftAP is on CH ${apCh}. Starting diagnostics will lock the radio to CH ${n.c}; Wi-Fi link may reconnect for ~2–4 s while TENGEN records all 60 s.`,
          `SoftAP сейчас на канале ${apCh}. Запуск диагностики зафиксирует радио на канале ${n.c}; Wi-Fi связь может переподключиться на ~2–4 с, при этом запись 60 с не прервётся.`
        );
      } else if (isUsb) {
        this.hintEl.className = 'wd-note';
        this.hintEl.textContent = T.L(
          'USB link active: SoftAP will pause during the 60 s capture for 100% passive fixed-channel monitoring.',
          'Подключение по USB: на время 60-секундной диагностики SoftAP приостановится для полностью пассивного захвата канала.'
        );
      } else this.hintEl.className = 'wd-note hide';
    },

    start() {
      const n = S.aps.get(this.selKey), d = S.wdiag;
      const b = (n && (n.b || n.k)) || (d && d.b), s = (n && n.s) || (d && d.s) || '';
      const c = (n && n.c) || (d && d.ch) || 0, w = (n && n.w === 40) ? 40 : 20;
      if (!b || !c) { this.toast('Select a network first', true); return; }
      this.busy = true; this.btnStart.disabled = true;
      api(`/api/wifi/diag/start?b=${encodeURIComponent(b)}&s=${encodeURIComponent(s)}&c=${c}&w=${w}`)
        .then(res => { if (res && res.ok === false) throw new Error(res.err || 'failed'); S.onWdiag(res); this.toast('Diagnostics started'); this.render(); })
        .catch(e => this.toast(T.tr('failed') + ': ' + (e.message || 'no link'), true))
        .finally(() => { this.busy = false; this.syncSelect(); });
    },

    stop() {
      api('/api/wifi/diag/stop')
        .then(res => { if (res && res.state) S.onWdiag(res); this.toast('Diagnostics stopped'); this.render(); })
        .catch(() => this.toast('failed', true));
    },

    copyReport() {
      const d = S.wdiag;
      if (!d || d.state === 'idle' || !T.wifiDiagUtil) return;
      copyText(T.wifiDiagUtil.buildReport(d)).then(() => this.toast('Report copied')).catch(() => this.toast('Copy failed', true));
    },

    tick() {
      if (!this.el || this.el.hidden) return;
      const now = performance.now();
      if (now - this.lastRenderT > 500) { this.syncSelect(); this.lastRenderT = now; }
      if (S.wdiagT !== this.lastGen) { this.lastGen = S.wdiagT; this.render(); }
    },

    render() {
      if (!this.el || !T.wifiDiagUtil) return;
      const U = T.wifiDiagUtil;
      this.syncSelect();
      const d = S.wdiag, hasData = !!(d && d.state && d.state !== 'idle');
      this.btnCopy.disabled = !hasData || (d.elapsed || 0) === 0;
      if (!hasData) {
        this.progEl.classList.add('hide');
        this.bodyEl.innerHTML = `<div class="wd-empty"><b>${esc(T.tr('READY FOR DIAGNOSTICS'))}</b><span>${esc(T.tr('Select a Wi-Fi network above and click Start diagnostics to lock the radio on its channel for 60 seconds.'))}</span></div>`;
        return;
      }

      const running = d.state === 'run', dur = Math.max(1, d.dur || 60), el = d.elapsed || 0, secs = Math.max(1, el);
      const pctDone = Math.min(100, Math.round(100 * el / dur));
      this.progEl.classList.remove('hide');
      const stLbl = running ? T.tr('ANALYZING CHANNEL') : d.state === 'done' ? T.tr('DIAGNOSTIC REPORT READY') : T.tr('DIAGNOSTICS STOPPED');
      this.progTitle.textContent = `${stLbl} · CH ${d.ch} (${d.bw || 20} MHz) · ${d.s || T.tr('<hidden>')}`;
      this.progMeta.textContent = `${el} / ${dur} s (${pctDone}%) · ${d.softap ? T.tr('SoftAP CH') + ' ' + d.ch : T.tr('USB Passive')}`;
      this.progFill.style.width = pctDone + '%';

      const cp = d.chPkt || {}, tp = d.tPkt || {}, others = d.other || [];
      const chTot = (cp.mgmt || 0) + (cp.data || 0), tTot = (tp.mgmt || 0) + (tp.data || 0), otherTot = Math.max(0, chTot - tTot);
      const card = (k, v, s, cls = '') => `<div class="wd-card"><span class="k">${esc(T.tr(k))}</span><b class="v ${cls}">${esc(v)}</b><span class="s">${esc(s)}</span></div>`;
      const retWarn = cp.data > 20 && (cp.dRet / cp.data) > 0.15 ? 'warn' : '';

      const otherRows = others.length ? others.map(o => {
        const ot = (o.m || 0) + (o.d || 0);
        return `<tr><td>${esc(U.lookupSsid(o.b, o.s) || T.tr('<hidden>'))}</td><td class="dim">${esc(o.b)}</td><td class="dim">${esc(o.v || '—')}</td><td class="num">${o.ch || '—'}</td><td class="num">${o.r != null ? U.fmt1(o.r) + ' dBm' : '—'}</td><td class="num">${U.fmt1((o.m || 0) / secs)}</td><td class="num">${U.fmt1((o.d || 0) / secs)}</td><td class="num">${U.pct(o.rt || 0, ot)}</td><td class="num">${U.pct(ot, chTot)}</td></tr>`;
      }).join('') : `<tr><td colspan="9" class="dim">${esc(T.tr('No other active APs detected on this channel'))}</td></tr>`;

      this.bodyEl.innerHTML = `
        <div class="wd-grid">
          ${card('Selected AP RSSI', d.rssi ? `${U.fmt1(d.rssi.avg)} dBm` : '—', d.rssi ? `${T.tr('min')} ${d.rssi.min} / ${T.tr('max')} ${d.rssi.max} dBm · n=${d.rssi.n}` : T.tr('no frames from selected AP yet'), 'acc')}
          ${card('SNR & Noise Floor', d.snr != null ? `${U.fmt1(d.snr)} dB` : '—', d.noise ? `${T.tr('PHY noise')}: ${U.fmt1(d.noise.avg)} dBm (${d.noise.min}..${d.noise.max})` : T.tr('PHY noise unavailable'))}
          ${card('Management frames/s', `${U.fmt1(cp.mgmtPs)} /s`, `${T.tr('peak')} ${cp.mgmtPk || 0} /s · ${T.tr('target AP')}: ${tp.mgmt || 0} (${T.tr('beacons')} ${tp.bcn || 0})`)}
          ${card('Data frames/s', `${U.fmt1(cp.dataPs)} /s`, `${T.tr('peak')} ${cp.dataPk || 0} /s · ${T.tr('target AP')}: ${tp.data || 0} (${U.pct(tp.data || 0, cp.data || 0)})`)}
          ${card('Retry rate (DATA)', U.pct(cp.dRet || 0, cp.data || 0), `${T.tr('target DATA')}: ${U.pct(tp.dRet || 0, tp.data || 0)} · ${T.tr('all frames')}: ${U.pct((cp.mRet || 0) + (cp.dRet || 0), chTot)}`, retWarn)}
          ${card('Other APs on channel', `${others.length}${d.otherMore ? '+' : ''} AP`, `${U.fmt1(otherTot / secs)} /s · ${U.pct(otherTot, chTot)} ${T.tr('of channel frames')}`)}
        </div>
        <div class="wd-charts">
          <div class="wd-chart-box"><div class="wd-chart-h"><b>// ${esc(T.tr('RSSI & PHY Noise (dBm)'))}</b><div class="wd-legend"><span><i style="background:var(--acc)"></i>RSSI</span><span><i style="background:var(--alert)"></i>${esc(T.tr('Noise'))}</span></div></div><canvas class="wd-cv" data-cv="rssi"></canvas></div>
          <div class="wd-chart-box"><div class="wd-chart-h"><b>// ${esc(T.tr('Channel Frames / sec'))}</b><div class="wd-legend"><span><i style="background:var(--acc)"></i>DATA</span><span><i style="background:rgba(var(--accrgb),.42)"></i>MGMT</span><span><i style="background:var(--alert)"></i>RETRY</span></div></div><canvas class="wd-cv" data-cv="pkt"></canvas></div>
        </div>
        <div class="wd-sec">
          <div class="wd-sec-h"><span>// ${esc(T.tr('Other APs activity on channel'))} ${d.ch}</span><span>${others.length} AP${d.otherMore ? ' (+' + d.otherMore + ')' : ''}</span></div>
          <div class="wd-tbl-wrap"><table class="wd-tbl"><thead><tr><th>SSID</th><th>BSSID</th><th>${esc(T.tr('Vendor'))}</th><th class="num">${esc(T.tr('CH'))}</th><th class="num">RSSI</th><th class="num">MGMT/s</th><th class="num">DATA/s</th><th class="num">RETRY</th><th class="num">${esc(T.tr('Share'))}</th></tr></thead><tbody>${otherRows}</tbody></table></div>
        </div>
        <div class="wd-limits">
          <b>// ${esc(T.tr('ESP32-S3 Measurement Limitations'))}</b>
          <ul>
            <li>${esc(T.L('Actual Channel Utilization / Airtime % (CCA / QBSS) cannot be reliably measured via ESP32-S3 promiscuous API. Frame rate (pkt/s) is not airtime %, and modeled channel load is never substituted for actual airtime.', 'Фактическая занятость эфира (Channel Utilization / Airtime % / CCA) на ESP32-S3 через promiscuous API недоступна. Число кадров/с не равно проценту занятости эфира; расчётная загрузка канала не подменяет фактическую.'))}</li>
            <li>${esc(T.L('Noise floor and SNR come from ESP32-S3 internal PHY noise_floor sampled on received Wi-Fi packets (indicative estimate, not a calibrated spectrum analyzer; non-Wi-Fi interference is not directly measured).', 'Уровень шума и SNR получены из внутренней оценки PHY ESP32-S3 при приёме Wi-Fi пакетов (ориентировочное значение, не калиброванный анализатор спектра; не-Wi-Fi помехи напрямую не измеряются).'))}</li>
            <li>${esc(T.L('Retry % (802.11 Retry flag) and frame counts reflect only 2.4 GHz MGMT+DATA frames (excluding Control frames ACK/RTS/CTS) demodulated by ESP32-S3; high-MCS, 40 MHz, 5 GHz, or collided frames may be missed.', 'Доля повторов (флаг 802.11 Retry) и счётчики кадров отражают только декодированные ESP32-S3 кадры 2.4 ГГц (MGMT+DATA, без Control-кадров ACK/RTS/CTS); часть высокоскоростных MCS, 40 МГц, 5 ГГц или повреждённых коллизиями кадров может не попасть в захват.'))}</li>
            <li>${esc(d.softap ? T.L('Wi-Fi SoftAP mode: TENGEN own MAC frames are filtered out, but SoftAP still transmits beacons and web traffic on this channel.', 'Режим Wi-Fi SoftAP: собственные кадры TENGEN отфильтрованы, но SoftAP периодически излучает маяки и веб-трафик на этом канале.') : T.L('USB mode: SoftAP was paused during capture, so the 2.4 GHz radio operated 100% passively.', 'Режим USB: на время замера SoftAP был приостановлен, радиомодуль работал полностью пассивно.'))}</li>
          </ul>
        </div>
      `;

      const cvR = this.bodyEl.querySelector('[data-cv=rssi]'), cvP = this.bodyEl.querySelector('[data-cv=pkt]');
      if (cvR) U.drawRssi(cvR, d);
      if (cvP) U.drawPkt(cvP, d);
    },
  };
})();

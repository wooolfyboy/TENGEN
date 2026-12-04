// ---- WI-FI DIAGNOSTICS: Canvas 2D charts & AI-ready Markdown report builder ----
(() => {
  const fmt1 = v => (v == null || isNaN(v)) ? '—' : Number(v).toFixed(1);
  const pct = (a, b) => b > 0 ? (100 * a / b).toFixed(1) + '%' : '—';
  const lookupSsid = (bssid, fb) => fb || (S.aps.get(bssid) && S.aps.get(bssid).s) || '';

  function setupCanvas(cv) {
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    const W = Math.max(260, cv.clientWidth | 0), H = Math.max(140, cv.clientHeight | 0);
    if (cv.width !== W * dpr || cv.height !== H * dpr) { cv.width = W * dpr; cv.height = H * dpr; }
    const g = cv.getContext('2d');
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.clearRect(0, 0, W, H);
    return { g, W, H, padL: 38, padR: 12, padT: 12, padB: 22, pw: W - 50, ph: H - 34 };
  }

  function drawRssi(cv, d) {
    const { g, W, padL, padR, padT, pw, ph } = setupCanvas(cv);
    const dur = Math.max(1, d.dur || 60);
    const X = i => padL + (i / Math.max(1, dur - 1)) * pw;
    const Y = db => padT + (1 - T.clamp((db + 100) / 70)) * ph;

    g.font = `10px ${T.FM}`; g.textBaseline = 'middle';
    for (const db of [-30, -50, -70, -90, -100]) {
      const y = Math.round(Y(db)) + 0.5;
      g.strokeStyle = `rgba(${T.RGB.acc},.14)`; g.lineWidth = 1;
      g.beginPath(); g.moveTo(padL, y); g.lineTo(W - padR, y); g.stroke();
      g.fillStyle = T.C.dim; g.textAlign = 'right'; g.fillText(db, padL - 5, y);
    }
    g.textAlign = 'center'; g.textBaseline = 'top';
    for (const s of [0, 15, 30, 45, 60]) {
      if (s > dur) continue;
      const x = X(Math.min(dur - 1, s));
      g.strokeStyle = `rgba(${T.RGB.acc},.10)`;
      g.beginPath(); g.moveTo(x, padT); g.lineTo(x, padT + ph); g.stroke();
      g.fillStyle = T.C.dim; g.fillText(s + 's', x, padT + ph + 5);
    }

    const R = (d.ts && d.ts.r) || [], N = (d.ts && d.ts.n) || [];
    g.fillStyle = `rgba(${T.RGB.acc},.10)`;
    for (let i = 0; i < R.length - 1; i++) {
      if (R[i] != null && R[i + 1] != null && N[i] != null && N[i + 1] != null) {
        g.beginPath();
        g.moveTo(X(i), Y(R[i])); g.lineTo(X(i + 1), Y(R[i + 1]));
        g.lineTo(X(i + 1), Y(N[i + 1])); g.lineTo(X(i), Y(N[i]));
        g.closePath(); g.fill();
      }
    }

    const line = (arr, col, lw, dash) => {
      g.strokeStyle = col; g.lineWidth = lw; g.setLineDash(dash || []);
      g.beginPath(); let open = false;
      for (let i = 0; i < arr.length; i++) {
        if (arr[i] == null) { open = false; continue; }
        open ? g.lineTo(X(i), Y(arr[i])) : g.moveTo(X(i), Y(arr[i]));
        open = true;
      }
      g.stroke(); g.setLineDash([]);
    };
    line(N, T.C.alert, 1.5, [4, 3]);
    line(R, T.C.acc, 2);

    g.fillStyle = T.C.hot;
    for (let i = 0; i < R.length; i++) {
      if (R[i] != null && (i === 0 || R[i - 1] == null) && (i === R.length - 1 || R[i + 1] == null)) {
        g.beginPath(); g.arc(X(i), Y(R[i]), 2.5, 0, Math.PI * 2); g.fill();
      }
    }
  }

  function drawPkt(cv, d) {
    const { g, W, padL, padR, padT, pw, ph } = setupCanvas(cv);
    const dur = Math.max(1, d.dur || 60);
    const ts = d.ts || {}, M = ts.m || [], D = ts.d || [], RT = ts.rt || [];
    let mx = 10;
    for (let i = 0; i < M.length; i++) mx = Math.max(mx, (M[i] || 0) + (D[i] || 0));
    mx = Math.ceil(mx / 10) * 10;

    g.font = `10px ${T.FM}`; g.textBaseline = 'middle';
    for (let k = 0; k <= 4; k++) {
      const y = Math.round(padT + ph * (1 - k / 4)) + 0.5;
      g.strokeStyle = `rgba(${T.RGB.acc},.14)`; g.lineWidth = 1;
      g.beginPath(); g.moveTo(padL, y); g.lineTo(W - padR, y); g.stroke();
      g.fillStyle = T.C.dim; g.textAlign = 'right'; g.fillText(Math.round(mx * k / 4), padL - 5, y);
    }
    const bw = pw / dur;
    g.textAlign = 'center'; g.textBaseline = 'top';
    for (const s of [0, 15, 30, 45, 60]) {
      if (s <= dur) { g.fillStyle = T.C.dim; g.fillText(s + 's', padL + (s / dur) * pw, padT + ph + 5); }
    }

    for (let i = 0; i < M.length; i++) {
      const m = M[i] || 0, dt = D[i] || 0, x = padL + i * bw + 0.5, w = Math.max(1.5, bw - 1.2);
      const hd = (dt / mx) * ph, hm = (m / mx) * ph;
      if (dt > 0) { g.fillStyle = T.C.acc; g.fillRect(x, padT + ph - hd, w, hd); }
      if (m > 0) { g.fillStyle = `rgba(${T.RGB.acc},.38)`; g.fillRect(x, padT + ph - hd - hm, w, hm); }
    }
    if (RT.length) {
      g.strokeStyle = T.C.alert; g.lineWidth = 1.8; g.beginPath();
      for (let i = 0; i < RT.length; i++) {
        const x = padL + (i + 0.5) * bw, y = padT + ph * (1 - T.clamp((RT[i] || 0) / mx));
        i ? g.lineTo(x, y) : g.moveTo(x, y);
      }
      g.stroke();
    }
  }

  function buildReport(d) {
    const ru = T.LANG === 'ru', secs = Math.max(1, d.elapsed || 0);
    const cp = d.chPkt || {}, tp = d.tPkt || {};
    const chTot = (cp.mgmt || 0) + (cp.data || 0), tTot = (tp.mgmt || 0) + (tp.data || 0);
    const otherTot = Math.max(0, chTot - tTot), others = d.other || [];
    const ssid = d.s || (ru ? '(скрытая сеть)' : '(hidden)');
    const modeStr = d.softap
      ? (ru ? `Wi-Fi SoftAP на канале ${d.ch} (MAC TENGEN отфильтрован, но SoftAP излучает маяки/HTTP)` : `Wi-Fi SoftAP on ch ${d.ch} (TENGEN MAC filtered, though SoftAP emits beacons/HTTP)`)
      : (ru ? 'USB — радио полностью пассивно (SoftAP приостановлен)' : 'USB — radio fully passive (SoftAP paused)');
    const stStr = d.state === 'done' ? `${ru ? 'Завершено' : 'Completed'} (${d.elapsed}/${d.dur} s)`
      : d.state === 'run' ? `${ru ? 'В процессе' : 'In progress'} (${d.elapsed}/${d.dur} s)`
      : `${ru ? 'Остановлено' : 'Stopped'} (${d.elapsed}/${d.dur} s)`;

    const L = [
      ru ? '# Отчёт диагностики Wi-Fi сети (TENGEN · ESP32-S3)' : '# Wi-Fi Network Diagnostics Report (TENGEN · ESP32-S3)', '',
      ru ? '## 1. Параметры замера' : '## 1. Capture Parameters',
      `- SSID: ${ssid}`, `- BSSID: ${d.b || '—'}`,
      `- ${ru ? 'Канал / ширина' : 'Channel / width'}: CH ${d.ch} · ${d.bw || 20} MHz (2.4 GHz)`,
      `- ${ru ? 'Статус' : 'Status'}: ${stStr}`,
      `- ${ru ? 'Режим' : 'Mode'}: ${modeStr}`, '',
      ru ? '## 2. Сигнал и шум' : '## 2. Signal & Noise',
      d.rssi ? `- RSSI AP (avg/min/max): ${fmt1(d.rssi.avg)} / ${d.rssi.min} / ${d.rssi.max} dBm (spread ${d.rssi.max - d.rssi.min} dB, n=${d.rssi.n})`
             : `- RSSI AP: ${ru ? 'нет данных' : 'no data'}`,
      d.noise ? `- PHY Noise (avg/min/max): ${fmt1(d.noise.avg)} / ${d.noise.min} / ${d.noise.max} dBm (n=${d.noise.n})`
              : `- PHY Noise: ${ru ? 'недоступно' : 'unavailable'}`,
      `- SNR (PHY): ${d.snr != null ? fmt1(d.snr) + ' dB' : (ru ? 'недоступно' : 'unavailable')}`, '',
      ru ? '## 3. Активность кадров и повторы (802.11 Retry)' : '## 3. Channel Frame Activity & Retries',
      `- MGMT (${ru ? 'канал' : 'channel'}): ${fmt1(cp.mgmtPs)} /s (peak ${cp.mgmtPk || 0} /s, total ${cp.mgmt || 0})`,
      `- DATA (${ru ? 'канал' : 'channel'}): ${fmt1(cp.dataPs)} /s (peak ${cp.dataPk || 0} /s, total ${cp.data || 0})`,
      `- ${ru ? 'Выбранная сеть' : 'Target AP'}: MGMT ${fmt1((tp.mgmt || 0) / secs)} /s (${tp.mgmt || 0}, beacons ${tp.bcn || 0}), DATA ${fmt1((tp.data || 0) / secs)} /s (${tp.data || 0}) — ${pct(tTot, chTot)}`,
      `- ${ru ? 'Прочие AP' : 'Other APs'}: ${others.length}${d.otherMore ? '+' + d.otherMore : ''} AP, ${fmt1(otherTot / secs)} /s (${otherTot}, ${pct(otherTot, chTot)})`,
      `- Retry DATA (${ru ? 'канал / сеть' : 'channel / target'}): ${pct(cp.dRet || 0, cp.data || 0)} (${cp.dRet || 0}/${cp.data || 0}) / ${pct(tp.dRet || 0, tp.data || 0)} (${tp.dRet || 0}/${tp.data || 0})`,
      `- Retry MGMT+DATA (${ru ? 'канал / сеть' : 'channel / target'}): ${pct((cp.mRet || 0) + (cp.dRet || 0), chTot)} / ${pct((tp.mRet || 0) + (tp.dRet || 0), tTot)}`, '',
      ru ? '## 4. Другие AP на канале' : '## 4. Other APs on Channel',
    ];
    if (!others.length) {
      L.push(ru ? '- Других активных AP не зафиксировано.' : '- No other active APs detected.');
    } else {
      L.push('| SSID | BSSID | Vendor | CH | RSSI | MGMT/s | DATA/s | Retry | Share |');
      L.push('|---|---|---|---:|---:|---:|---:|---:|---:|');
      for (const o of others) {
        const ot = (o.m || 0) + (o.d || 0);
        L.push(`| ${(lookupSsid(o.b, o.s) || '(hidden)').replace(/\|/g, '/')} | ${o.b} | ${o.v || '—'} | ${o.ch || '—'} | ${o.r != null ? fmt1(o.r) + ' dBm' : '—'} | ${fmt1((o.m || 0) / secs)} | ${fmt1((o.d || 0) / secs)} | ${pct(o.rt || 0, ot)} | ${pct(ot, chTot)} |`);
      }
    }
    L.push('', ru ? '## 5. Ограничения измерений (ESP32-S3)' : '## 5. Measurement Limitations (ESP32-S3)');
    L.push(ru
      ? '- Фактическая занятость эфира (Airtime % / CCA / QBSS) на ESP32-S3 недоступна; pkt/s != % эфира, расчётная загрузка не подставляется.\n- noise_floor и SNR — внутренняя оценка PHY при приёме Wi-Fi кадров (не анализатор спектра; не-Wi-Fi помехи не измеряются).\n- Retry % и счётчики кадров отражают только декодированные 2.4 ГГц кадры MGMT+DATA (без ACK/RTS/CTS); часть high-MCS / 40 МГц / коллизий может быть пропущена.'
      : '- Actual Channel Utilization / Airtime % (CCA / QBSS) is unavailable on ESP32-S3; pkt/s != airtime %, modeled load is never substituted.\n- noise_floor & SNR are internal ESP32-S3 PHY estimates on received Wi-Fi packets (not a spectrum analyzer; non-Wi-Fi interference is not directly measured).\n- Retry % & counts reflect only demodulated 2.4 GHz MGMT+DATA frames (excluding ACK/RTS/CTS); some high-MCS / 40 MHz / collided frames may be missed.');
    return L.join('\n');
  }

  T.wifiDiagUtil = { fmt1, pct, lookupSsid, drawRssi, drawPkt, buildReport };
})();

// ---- OFFLINE RF SITE SURVEY REPORT GENERATOR (pure ESM, zero external URLs) ----
import { analyzeAudit, createAuditSession } from './audit_engine.js';

export function escHtml(v) {
  return String(v == null ? '' : v).replace(/[&<>"']/g, c => ({
    '&': '&amp;',
    '<': '&lt;',
    '>': '&gt;',
    '"': '&quot;',
    "'": '&#39;',
  }[c]));
}

function fmtDur(ms) {
  const sec = Math.max(0, Math.round((ms || 0) / 1000));
  const h = Math.floor(sec / 3600);
  const m = Math.floor((sec % 3600) / 60);
  const s = sec % 60;
  return h > 0
    ? `${h}h ${String(m).padStart(2, '0')}m ${String(s).padStart(2, '0')}s`
    : `${m}m ${String(s).padStart(2, '0')}s`;
}

function fmtDateTime(ms, lang) {
  if (!ms) return '—';
  const d = new Date(ms);
  const p2 = n => String(n).padStart(2, '0');
  const date = `${d.getFullYear()}-${p2(d.getMonth() + 1)}-${p2(d.getDate())}`;
  const time = `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}`;
  return lang === 'ru'
    ? `${p2(d.getDate())}.${p2(d.getMonth() + 1)}.${d.getFullYear()} ${time}`
    : `${date} ${time}`;
}

function fmtTime(ms) {
  if (!ms) return '--:--:--';
  const d = new Date(ms);
  const p2 = n => String(n).padStart(2, '0');
  return `${p2(d.getHours())}:${p2(d.getMinutes())}:${p2(d.getSeconds())}`;
}

function makeTranslator(lang, dict) {
  const d = dict || {};
  return (key, params, fallback) => {
    let txt = d[key] != null ? String(d[key]) : (fallback != null ? String(fallback) : key);
    if (params) {
      for (const k in params) {
        txt = txt.split('{' + k + '}').join(String(params[k]));
      }
    }
    return txt;
  };
}

function themeTokens(theme, forWebUi = false) {
  if (theme === 'kurenai') {
    return forWebUi
      ? { bg: '#0b0b0b', card: '#151515', ink: '#f4f1ea', mut: '#bdb9b0', line: '#3a3a3a', acc: '#e5262f', warn: '#f4f1ea', ok: '#f4f1ea', bad: '#ff3b30', barHi: '#e5262f' }
      : { bg: '#ffffff', card: '#f7f7f7', ink: '#0b0b0b', mut: '#525252', line: '#171717', acc: '#d91e28', warn: '#b81d24', ok: '#161616', bad: '#d91e28', barHi: '#d91e28' };
  }
  return forWebUi
    ? { bg: '#05080d', card: '#0e2a34', ink: '#ebfaff', mut: '#96afc0', line: '#203240', acc: '#3ee6ff', warn: '#ff8c1a', ok: '#69ff6e', bad: '#ff2a1f', barHi: '#ff8c1a' }
    : { bg: '#ffffff', card: '#f4f8fb', ink: '#0f1923', mut: '#4a6070', line: '#c9d9e3', acc: '#0b7285', warn: '#d96b00', ok: '#1f7a3e', bad: '#c92a2a', barHi: '#d96b00' };
}

export function buildSealSvg(theme = 'denko') {
  const fill = theme === 'kurenai' ? '#d91e28' : '#0b7285';
  const ink = '#ffffff';
  return `<svg viewBox="0 0 40 68" width="32" height="54" role="img" aria-label="TENGEN Seal">` +
    `<title>TENGEN 天眼</title>` +
    `<polygon points="0,0 34,0 40,6 40,68 6,68 0,62" fill="${fill}"/>` +
    `<polygon points="3,3 33,3 37,7 37,65 7,65 3,61" fill="none" stroke="${ink}" stroke-width="1.4"/>` +
    `<text x="20" y="25" text-anchor="middle" fill="${ink}" font-family="sans-serif" font-size="18" font-weight="700">天</text>` +
    `<text x="20" y="53" text-anchor="middle" fill="${ink}" font-family="sans-serif" font-size="18" font-weight="700">眼</text>` +
    `</svg>`;
}

export function buildWifiChannelSvg(analysis, theme = 'denko', tr = k => k, opts = {}) {
  const P = themeTokens(theme, !!opts.webUi);
  const chs = (analysis && analysis.wifi && analysis.wifi.channels) || [];
  const bestCh = (analysis && analysis.wifi && analysis.wifi.bestCh) || 1;
  const maxSc = Math.max(150, ...chs.map(c => c.score || 0));
  const W = 720, H = 200, padL = 42, padR = 16, padT = 28, padB = 34;
  const cw = W - padL - padR, ch = H - padT - padB;
  const slotW = cw / 13;

  let out = `<svg viewBox="0 0 ${W} ${H}" class="au-svg" role="img" aria-label="${escHtml(tr('audit.wifi_map_title', null, 'Wi-Fi 2.4 GHz Channel Interference Map'))}">`;
  out += `<title>${escHtml(tr('audit.wifi_map_title', null, 'Wi-Fi 2.4 GHz Channel Interference Map'))}</title>`;
  out += `<rect x="0" y="0" width="${W}" height="${H}" fill="${P.card}" stroke="${P.line}" stroke-width="1"/>`;

  for (let i = 0; i <= 3; i++) {
    const y = padT + (ch * i) / 3;
    const val = Math.round(maxSc * (1 - i / 3));
    out += `<line x1="${padL}" y1="${y.toFixed(1)}" x2="${W - padR}" y2="${y.toFixed(1)}" stroke="${P.line}" stroke-dasharray="3 3" stroke-width="0.8"/>`;
    out += `<text x="${padL - 6}" y="${(y + 3).toFixed(1)}" text-anchor="end" fill="${P.mut}" font-family="monospace" font-size="10">${val}</text>`;
  }

  for (const row of chs) {
    const idx = row.ch - 1;
    const bx = padL + idx * slotW + slotW * 0.16;
    const bw = slotW * 0.68;
    const frac = Math.min(1, (row.score || 0) / maxSc);
    const bh = Math.max(row.score > 0 ? 4 : 1, frac * ch);
    const by = padT + ch - bh;
    const isBest = row.ch === bestCh;
    const isMain = row.ch === 1 || row.ch === 6 || row.ch === 11;
    const fill = row.grade === 'severe' ? P.bad
      : row.grade === 'congested' ? P.warn
      : isBest ? P.ok : P.acc;

    if (isBest) {
      out += `<rect x="${(padL + idx * slotW + 2).toFixed(1)}" y="${padT - 4}" width="${(slotW - 4).toFixed(1)}" height="${ch + 8}" fill="none" stroke="${P.ok}" stroke-width="1.5" stroke-dasharray="3 2"/>`;
    }
    out += `<rect x="${bx.toFixed(1)}" y="${by.toFixed(1)}" width="${bw.toFixed(1)}" height="${bh.toFixed(1)}" fill="${fill}" opacity="${row.score > 0 ? '0.88' : '0.25'}"/>`;
    if (row.directAps > 0) {
      out += `<text x="${(bx + bw / 2).toFixed(1)}" y="${(by - 4).toFixed(1)}" text-anchor="middle" fill="${P.ink}" font-family="monospace" font-size="10" font-weight="700">${row.directAps} AP</text>`;
    }
    out += `<text x="${(bx + bw / 2).toFixed(1)}" y="${H - 14}" text-anchor="middle" fill="${isMain ? P.ink : P.mut}" font-family="monospace" font-size="11" font-weight="${isMain ? '700' : '400'}">${row.ch}</text>`;
  }

  const bestLbl = `${tr('audit.best_ch', null, 'BEST CH')}: ${bestCh}`;
  out += `<text x="${padL}" y="17" fill="${P.ink}" font-family="sans-serif" font-size="11" font-weight="700">${escHtml(tr('audit.wifi_map_title', null, '2.4 GHz CHANNEL INTERFERENCE'))}</text>`;
  out += `<text x="${W - padR}" y="17" text-anchor="end" fill="${P.ok}" font-family="monospace" font-size="11" font-weight="700">★ ${escHtml(bestLbl)}</text>`;
  out += `</svg>`;
  return out;
}

export function buildTimelineSvg(session, analysis, theme = 'denko', tr = k => k, opts = {}) {
  const P = themeTokens(theme, !!opts.webUi);
  const pts = (session && Array.isArray(session.timeline)) ? session.timeline : [];
  const W = 720, H = 200, padL = 42, padR = 16, padT = 28, padB = 30;
  const cw = W - padL - padR, ch = H - padT - padB;

  let out = `<svg viewBox="0 0 ${W} ${H}" class="au-svg" role="img" aria-label="${escHtml(tr('audit.timeline_title', null, 'RF Activity & Threat Timeline'))}">`;
  out += `<title>${escHtml(tr('audit.timeline_title', null, 'RF Activity & Threat Timeline'))}</title>`;
  out += `<rect x="0" y="0" width="${W}" height="${H}" fill="${P.card}" stroke="${P.line}" stroke-width="1"/>`;
  out += `<text x="${padL}" y="17" fill="${P.ink}" font-family="sans-serif" font-size="11" font-weight="700">${escHtml(tr('audit.timeline_title', null, 'TIMELINE · THREAT / BLE / WI-FI'))}</text>`;

  if (pts.length < 2) {
    out += `<text x="${W / 2}" y="${H / 2 + 4}" text-anchor="middle" fill="${P.mut}" font-family="monospace" font-size="12">${escHtml(tr('audit.no_timeline', null, 'Insufficient timeline samples'))}</text>`;
    out += `</svg>`;
    return out;
  }

  for (let i = 0; i <= 4; i++) {
    const y = padT + (ch * i) / 4;
    out += `<line x1="${padL}" y1="${y.toFixed(1)}" x2="${W - padR}" y2="${y.toFixed(1)}" stroke="${P.line}" stroke-width="0.7"/>`;
    out += `<text x="${padL - 6}" y="${(y + 3).toFixed(1)}" text-anchor="end" fill="${P.mut}" font-family="monospace" font-size="10">${100 - i * 25}%</text>`;
  }

  const maxBle = Math.max(10, ...pts.map(p => p.ble || 0));
  const maxWifi = Math.max(10, ...pts.map(p => p.wifi || 0));
  const xAt = i => padL + (i * cw) / (pts.length - 1);

  const thPts = pts.map((p, i) => `${xAt(i).toFixed(1)},${(padT + ch - Math.min(100, Math.max(0, p.threat || 0)) / 100 * ch).toFixed(1)}`);
  const areaD = `M${xAt(0).toFixed(1)},${(padT + ch).toFixed(1)} L${thPts.join(' L')} L${xAt(pts.length - 1).toFixed(1)},${(padT + ch).toFixed(1)} Z`;
  out += `<path d="${areaD}" fill="${P.warn}" opacity="0.18"/>`;
  out += `<polyline fill="none" stroke="${P.warn}" stroke-width="2" points="${thPts.join(' ')}"/>`;

  const blePts = pts.map((p, i) => `${xAt(i).toFixed(1)},${(padT + ch - Math.min(1, (p.ble || 0) / maxBle) * ch * 0.9).toFixed(1)}`);
  out += `<polyline fill="none" stroke="${P.acc}" stroke-width="1.5" points="${blePts.join(' ')}"/>`;

  const wifiPts = pts.map((p, i) => `${xAt(i).toFixed(1)},${(padT + ch - Math.min(1, (p.wifi || 0) / maxWifi) * ch * 0.85).toFixed(1)}`);
  out += `<polyline fill="none" stroke="${P.ok}" stroke-width="1.3" stroke-dasharray="4 3" points="${wifiPts.join(' ')}"/>`;

  for (let i = 0; i < pts.length; i++) {
    const p = pts[i];
    const x = xAt(i).toFixed(1);
    if (p.zoneChange) {
      out += `<line x1="${x}" y1="${padT}" x2="${x}" y2="${padT + ch}" stroke="${P.ink}" stroke-width="1" stroke-dasharray="2 2" opacity="0.55"/>`;
      out += `<text x="${Number(x) + 3}" y="${padT + 10}" fill="${P.ink}" font-family="monospace" font-size="9">${escHtml(String(p.zone || '').slice(0, 14))}</text>`;
    }
    if (p.anomaly) {
      out += `<circle cx="${x}" cy="${padT + ch - 4}" r="3.5" fill="${P.bad}"/>`;
    }
  }

  for (let k = 0; k <= 4; k++) {
    const idx = Math.floor((k * (pts.length - 1)) / 4);
    const x = padL + (k * cw) / 4;
    out += `<text x="${x.toFixed(1)}" y="${H - 9}" text-anchor="middle" fill="${P.mut}" font-family="monospace" font-size="10">${escHtml(fmtTime(pts[idx].ts))}</text>`;
  }

  out += `<text x="${W - padR}" y="17" text-anchor="end" font-family="monospace" font-size="10">` +
    `<tspan fill="${P.warn}">■ ${escHtml(tr('THREAT', null, 'THREAT'))}</tspan>  ` +
    `<tspan fill="${P.acc}">■ BLE</tspan>  ` +
    `<tspan fill="${P.ok}">■ WI-FI</tspan></text>`;
  out += `</svg>`;
  return out;
}

export function buildBleTypesSvg(analysis, theme = 'denko', tr = k => k, opts = {}) {
  const P = themeTokens(theme, !!opts.webUi);
  const byType = (analysis && analysis.ble && analysis.ble.byType) || [];
  const total = byType.reduce((s, r) => s + r.count, 0);
  const W = 720, H = 64;
  const cols = [P.acc, P.warn, P.ok, P.bad, P.mut, '#7c5cff', '#00a896'];
  let out = `<svg viewBox="0 0 ${W} ${H}" class="au-svg" role="img" aria-label="${escHtml(tr('audit.ble_types', null, 'BLE Device Categories'))}">`;
  out += `<title>${escHtml(tr('audit.ble_types', null, 'BLE Device Categories'))}</title>`;
  out += `<rect x="0" y="0" width="${W}" height="${H}" fill="${P.card}" stroke="${P.line}" stroke-width="1"/>`;
  if (!total) {
    out += `<text x="${W / 2}" y="36" text-anchor="middle" fill="${P.mut}" font-family="monospace" font-size="11">${escHtml(tr('audit.no_ble', null, 'No BLE devices recorded'))}</text></svg>`;
    return out;
  }
  let x = 12;
  const bw = W - 24;
  byType.forEach((item, i) => {
    const segW = Math.max(4, (item.count / total) * bw);
    const col = item.type === 'tracker' ? P.bad : cols[i % cols.length];
    out += `<rect x="${x.toFixed(1)}" y="12" width="${segW.toFixed(1)}" height="18" fill="${col}"/>`;
    x += segW;
  });
  let lx = 12;
  byType.slice(0, 7).forEach((item, i) => {
    const col = item.type === 'tracker' ? P.bad : cols[i % cols.length];
    const label = `${item.type} (${item.count})`;
    out += `<rect x="${lx}" y="40" width="9" height="9" fill="${col}"/>`;
    out += `<text x="${lx + 13}" y="48" fill="${P.ink}" font-family="monospace" font-size="10">${escHtml(label)}</text>`;
    lx += Math.max(76, label.length * 6.8 + 22);
  });
  out += `</svg>`;
  return out;
}

function findingText(f, tr) {
  switch (f.code) {
    case 'intel_high_anomalies':
      return {
        title: tr('audit.f_intel_t', { n: f.count }, `${f.count} high-severity intelligence anomalies detected`),
        desc: f.detail || '',
      };
    case 'ble_separated_trackers':
      return {
        title: tr('audit.f_sep_trk_t', { n: f.count }, `${f.count} separated BLE tracker(s) detected`),
        desc: f.detail || '',
      };
    case 'ble_trackers_present':
      return {
        title: tr('audit.f_trk_t', { n: f.count }, `${f.count} BLE tracker tag(s) observed`),
        desc: f.detail || '',
      };
    case 'wifi_open_aps':
      return {
        title: tr('audit.f_open_wifi_t', { n: f.count }, `${f.count} unencrypted (open) Wi-Fi AP(s) in survey area`),
        desc: f.detail || '',
      };
    case 'wifi_weak_aps':
      return {
        title: tr('audit.f_weak_wifi_t', { n: f.count }, `${f.count} legacy/weak Wi-Fi AP(s) (WEP/WPA)`),
        desc: f.detail || '',
      };
    case 'wifi_severe_congestion':
      return {
        title: tr('audit.f_wifi_cong_t', { ch: f.bestCh }, `Severe 2.4 GHz congestion — recommend channel ${f.bestCh}`),
        desc: tr('audit.f_wifi_cong_d', { sc: f.maxScore, ch: f.bestCh }, `Peak interference score ${f.maxScore}; channel ${f.bestCh} has lowest overlap.`),
      };
    case 'wifi_best_channel':
      return {
        title: tr('audit.f_wifi_best_t', { ch: f.bestCh }, `Optimal 2.4 GHz channel: ${f.bestCh}`),
        desc: tr('audit.f_wifi_best_d', { ch: f.bestCh }, `Channel ${f.bestCh} exhibits lowest neighbor interference across surveyed APs.`),
      };
    case 'subghz_elevated':
      return {
        title: tr('audit.f_sub_elev_t', null, 'Elevated Sub-GHz noise floor or burst rate'),
        desc: tr('audit.f_sub_elev_d', { fl: f.avgFloor != null ? f.avgFloor : '—', b: f.burstCount }, `Avg floor ${f.avgFloor != null ? f.avgFloor : '—'} dBm, ${f.burstCount} bursts.`),
      };
    default:
      return {
        title: tr('audit.f_clean_t', null, 'Clean passive RF environment'),
        desc: tr('audit.f_clean_d', null, 'No separated trackers, open APs, or high-severity RF anomalies observed.'),
      };
  }
}

export function renderAuditReportHtml(rawSession, opts = {}) {
  const session = rawSession || createAuditSession();
  const theme = opts.theme === 'kurenai' ? 'kurenai' : 'denko';
  const lang = opts.lang === 'ru' ? 'ru' : 'en';
  const tr = makeTranslator(lang, opts.dict || null);
  const A = opts.analysis || analyzeAudit(session);
  const P = themeTokens(theme, false);

  const modeLabel = session.mode === 'blackbox'
    ? tr('audit.mode_bb', null, 'Black Box Watch Archive')
    : session.mode === 'watch'
      ? tr('audit.mode_watch', null, 'Overnight Watch')
      : tr('audit.mode_walk', null, 'Walkthrough Survey');

  const placesStr = A.intel.places.length ? A.intel.places.join(', ') : (A.intel.currentPlace || '—');
  const generatedStr = fmtDateTime(Date.now(), lang);

  const findingsHtml = A.findings.map(f => {
    const t = findingText(f, tr);
    const badgeCol = f.sev === 'high' ? P.bad : f.sev === 'med' ? P.warn : P.ok;
    const sevTxt = f.sev === 'high' ? tr('audit.sev_high', null, 'HIGH') : f.sev === 'med' ? tr('audit.sev_med', null, 'MEDIUM') : tr('audit.sev_info', null, 'INFO');
    return `<li class="finding sev-${escHtml(f.sev)}"><span class="sev" style="border-color:${badgeCol};color:${badgeCol}">${escHtml(sevTxt)}</span><div><strong>${escHtml(t.title)}</strong>${t.desc ? `<div class="f-desc">${escHtml(t.desc)}</div>` : ''}</div></li>`;
  }).join('');

  const zonesHtml = session.zones && session.zones.length
    ? `<section><h2>${escHtml(tr('audit.sec_zones', null, 'Walkthrough Zone Checkpoints'))}</h2>
       <div tabindex="0" role="region" aria-label="${escHtml(tr('audit.sec_zones', null, 'Walkthrough Zone Checkpoints'))}" class="tbl-wrap">
       <table><thead><tr><th>#</th><th>${escHtml(tr('audit.col_time', null, 'Time'))}</th><th>${escHtml(tr('audit.col_zone', null, 'Zone'))}</th><th>Wi-Fi</th><th>BLE</th><th>${escHtml(tr('audit.col_trk', null, 'Trackers'))}</th><th>433 dBm</th><th>${escHtml(tr('audit.col_note', null, 'Notes'))}</th></tr></thead><tbody>
       ${session.zones.map(z => `<tr><td>${z.idx}</td><td>${escHtml(fmtTime(z.ts))}</td><th>${escHtml(z.name)}</th><td>${z.wifiCount}</td><td>${z.bleCount}</td><td>${z.trackers}</td><td>${z.subFloor != null ? z.subFloor : '—'}</td><td>${escHtml(z.note || z.place || '')}</td></tr>`).join('')}
       </tbody></table></div></section>`
    : '';

  const wifiRows = A.wifi.list.slice(0, 120).map(ap => {
    const flag = ap.open ? `<span class="tag bad">${escHtml(tr('audit.open', null, 'OPEN'))}</span>` : ap.weak ? `<span class="tag warn">${escHtml(ap.enc)}</span>` : escHtml(ap.enc);
    return `<tr><th>${escHtml(ap.ssid || tr('<hidden>', null, '<hidden>'))}</th><td class="mono">${escHtml(ap.bssid)}</td><td>${ap.ch}</td><td>${ap.bw} MHz</td><td>${flag}</td><td>${ap.rssiMax} / ${ap.rssiAvg} dBm</td><td>${escHtml((ap.zones || []).join(', '))}</td></tr>`;
  }).join('');

  const bleRows = A.ble.list.slice(0, 140).map(d => {
    const name = d.label || d.name || d.type || 'device';
    const flags = [
      d.tracker ? `<span class="tag bad">${escHtml(tr('audit.tracker', null, 'TRACKER'))}</span>` : '',
      d.separated ? `<span class="tag bad">${escHtml(tr('SEPARATED', null, 'SEPARATED'))}</span>` : '',
      d.saved ? `<span class="tag ok">${escHtml(tr('SAVED', null, 'SAVED'))}</span>` : '',
    ].filter(Boolean).join(' ');
    return `<tr><th>${escHtml(name)}</th><td>${escHtml(d.type)}</td><td>${escHtml(d.vendor || '—')}</td><td>${d.rssiMax} dBm</td><td>~${d.minDistM} m</td><td>${flags || '—'}</td><td>${escHtml((d.zones || []).join(', '))}</td></tr>`;
  }).join('');

  const burstRows = (A.sub.bursts || []).slice(0, 60).map(b =>
    `<tr><td>${escHtml(fmtTime(b.ts))}</td><td>${Number(b.freqMhz || A.sub.freqMhz).toFixed(2)} MHz</td><td>${b.rssi} dBm</td><td>${b.floor != null ? b.floor + ' dBm' : '—'}</td><td>${escHtml(b.zone || '')}</td></tr>`
  ).join('');

  const sensRows = (A.sub.sensors || []).slice(0, 60).map(s =>
    `<tr><th class="mono">${escHtml(s.id)}</th><td>${escHtml(s.proto || '—')}</td><td>${s.ch}</td><td>${s.temp != null ? s.temp.toFixed(1) + ' °C' : '—'}</td><td>${s.hum != null ? s.hum + '%' : '—'}</td><td>${s.rssi != null ? s.rssi + ' dBm' : '—'}</td><td>${s.packets}</td></tr>`
  ).join('');

  const anomRows = (A.intel.anomalies || []).slice(0, 80).map(a =>
    `<tr><td>${escHtml(fmtTime(a.ts))}</td><td><span class="tag ${a.sev >= 2 ? 'bad' : 'warn'}">SEV ${a.sev}</span></td><th>${escHtml(a.kind)}</th><td>${escHtml(a.detail || '—')}</td><td>${escHtml(a.zone || a.place || '')}</td></tr>`
  ).join('');

  return `<!DOCTYPE html>
<html lang="${lang}">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1.0">
<title>${escHtml(session.title)} — TENGEN RF Audit</title>
<style>
  @page { size: A4; margin: 12mm; }
  * { box-sizing: border-box; }
  html, body {
    margin: 0; padding: 0;
    background: ${P.bg}; color: ${P.ink};
    font: 12.5px/1.45 -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, Arial, sans-serif;
    print-color-adjust: exact; -webkit-print-color-adjust: exact;
  }
  .mono { font-family: ui-monospace, "Cascadia Mono", "Consolas", monospace; }
  .no-print {
    position: sticky; top: 0; z-index: 10;
    display: flex; justify-content: space-between; align-items: center; gap: 12px;
    padding: 10px 18px; background: ${P.ink}; color: ${P.bg}; border-bottom: 3px solid ${P.acc};
  }
  .no-print button {
    background: ${P.acc}; color: #fff; border: 0; padding: 8px 16px;
    font: 700 13px/1 sans-serif; letter-spacing: .06em; cursor: pointer; text-transform: uppercase;
  }
  .page { max-width: 960px; margin: 0 auto; padding: 20px 22px 32px; }
  header.rpt-hdr {
    display: grid; grid-template-columns: auto 1fr auto; gap: 16px; align-items: center;
    padding-bottom: 14px; border-bottom: 3px solid ${theme === 'kurenai' ? '#0b0b0b' : P.acc};
    margin-bottom: 16px;
  }
  .hdr-title h1 { margin: 0 0 4px; font-size: 22px; line-height: 1.15; letter-spacing: .02em; text-transform: uppercase; }
  .rx-pill {
    display: inline-block; padding: 2px 8px; font-size: 10px; font-weight: 700; letter-spacing: .08em;
    border: 1.5px solid ${P.acc}; color: ${P.acc}; text-transform: uppercase;
  }
  .grade-box {
    text-align: center; padding: 8px 14px; border: 2px solid ${P.ink}; background: ${P.card};
    min-width: 92px;
  }
  .grade-box .g { font-size: 30px; font-weight: 800; line-height: 1; color: ${A.score >= 75 ? P.ok : A.score >= 60 ? P.warn : P.bad}; }
  .grade-box .s { font-size: 11px; color: ${P.mut}; margin-top: 2px; }
  .meta-grid {
    display: grid; grid-template-columns: repeat(auto-fit, minmax(170px, 1fr)); gap: 8px;
    margin-bottom: 16px;
  }
  .meta-item { background: ${P.card}; border: 1px solid ${P.line}; padding: 7px 10px; }
  .meta-item span { display: block; font-size: 10px; text-transform: uppercase; letter-spacing: .07em; color: ${P.mut}; }
  .meta-item strong { font-size: 12.5px; }
  .kpi-grid { display: grid; grid-template-columns: repeat(auto-fit, minmax(150px, 1fr)); gap: 8px; margin-bottom: 14px; }
  .kpi { background: ${P.card}; border: 1px solid ${P.line}; border-top: 3px solid ${P.acc}; padding: 8px 10px; }
  .kpi span { display: block; font-size: 10px; color: ${P.mut}; text-transform: uppercase; letter-spacing: .06em; }
  .kpi b { font-size: 20px; display: block; margin: 2px 0; }
  .kpi small { font-size: 11px; color: ${P.mut}; }
  section { margin-bottom: 18px; break-inside: avoid-page; }
  h2 {
    margin: 0 0 8px; padding: 5px 10px; font-size: 13.5px; letter-spacing: .07em; text-transform: uppercase;
    background: ${theme === 'kurenai' ? '#0b0b0b' : P.card};
    color: ${theme === 'kurenai' ? '#ffffff' : P.acc};
    border-left: 4px solid ${P.acc};
  }
  .findings { list-style: none; margin: 0; padding: 0; display: flex; flex-direction: column; gap: 6px; }
  .finding { display: flex; align-items: flex-start; gap: 10px; padding: 8px 10px; background: ${P.card}; border: 1px solid ${P.line}; }
  .finding .sev { flex: none; padding: 2px 6px; font-size: 10px; font-weight: 700; border: 1.5px solid; letter-spacing: .05em; }
  .f-desc { font-size: 11.5px; color: ${P.mut}; margin-top: 2px; }
  .au-svg { width: 100%; height: auto; display: block; margin: 8px 0 10px; }
  .tbl-wrap { overflow-x: auto; border: 1px solid ${P.line}; }
  table { width: 100%; border-collapse: collapse; font-size: 11.5px; }
  th, td { text-align: left; padding: 5px 8px; border-bottom: 1px solid ${P.line}; vertical-align: top; }
  thead th { background: ${P.card}; font-size: 10.5px; text-transform: uppercase; letter-spacing: .05em; color: ${P.mut}; }
  tbody th { font-weight: 600; }
  .tag { display: inline-block; padding: 1px 5px; font-size: 10px; font-weight: 700; border: 1px solid; }
  .tag.bad { color: ${P.bad}; border-color: ${P.bad}; }
  .tag.warn { color: ${P.warn}; border-color: ${P.warn}; }
  .tag.ok { color: ${P.ok}; border-color: ${P.ok}; }
  .notes-box { padding: 8px 10px; background: ${P.card}; border-left: 3px solid ${P.line}; margin-bottom: 14px; font-size: 12px; }
  footer.rpt-ftr {
    margin-top: 20px; padding-top: 10px; border-top: 1px solid ${P.line};
    display: flex; flex-wrap: wrap; justify-content: space-between; gap: 8px;
    font-size: 10.5px; color: ${P.mut};
  }
  @media print {
    .no-print { display: none !important; }
    .page { max-width: none; padding: 0; }
    .tbl-wrap { overflow: visible; }
  }
</style>
</head>
<body>
<div class="no-print">
  <span class="mono">TENGEN 天眼 · ${escHtml(session.id)} · ${escHtml(theme.toUpperCase())}</span>
  <button type="button" onclick="window.print()">${escHtml(tr('audit.print_pdf', null, 'Print / Save PDF'))}</button>
</div>
<div class="page">
  <header class="rpt-hdr">
    <div>${buildSealSvg(theme)}</div>
    <div class="hdr-title">
      <h1>${escHtml(session.title)}</h1>
      <span class="rx-pill">${escHtml(tr('audit.rx_attest', null, 'PASSIVE RX-ONLY · ZERO RF TX · 100% OFFLINE'))}</span>
    </div>
    <div class="grade-box">
      <div class="g">${escHtml(A.grade)}</div>
      <div class="s">${A.score} / 100</div>
    </div>
  </header>

  <div class="meta-grid">
    <div class="meta-item"><span>${escHtml(tr('audit.meta_mode', null, 'Survey Mode'))}</span><strong>${escHtml(modeLabel)}</strong></div>
    <div class="meta-item"><span>${escHtml(tr('audit.meta_window', null, 'Window'))}</span><strong>${escHtml(fmtDateTime(session.startedAt, lang))} (${escHtml(fmtDur(A.durationMs))})</strong></div>
    <div class="meta-item"><span>${escHtml(tr('audit.meta_place', null, 'Place / Zones'))}</span><strong>${escHtml(placesStr)} (${session.zones.length})</strong></div>
    <div class="meta-item"><span>${escHtml(tr('audit.meta_device', null, 'Device / Firmware'))}</span><strong>${escHtml((session.device && session.device.name) || 'TENGEN')} ${escHtml((session.device && session.device.ver) || '')}</strong></div>
  </div>

  ${session.notes ? `<div class="notes-box"><strong>${escHtml(tr('audit.col_note', null, 'Notes'))}:</strong> ${escHtml(session.notes)}</div>` : ''}

  <div class="kpi-grid">
    <div class="kpi"><span>Wi-Fi AP</span><b>${A.wifi.total}</b><small>${escHtml(tr('audit.best_ch', null, 'BEST CH'))}: ${A.wifi.bestCh} · ${escHtml(tr('audit.open', null, 'OPEN'))}: ${A.wifi.openCount}</small></div>
    <div class="kpi"><span>BLE</span><b>${A.ble.total}</b><small>${escHtml(tr('audit.col_trk', null, 'Trackers'))}: ${A.ble.trackerCount} (${A.ble.separatedCount} sep)</small></div>
    <div class="kpi"><span>${escHtml(A.sub.bandLabel)}</span><b>${A.sub.avgFloor != null ? A.sub.avgFloor + ' dBm' : '—'}</b><small>${escHtml(tr('audit.bursts', null, 'Bursts'))}: ${A.sub.burstCount} · ${escHtml(tr('audit.sensors', null, 'Sensors'))}: ${A.sub.sensorCount}</small></div>
    <div class="kpi"><span>${escHtml(tr('audit.anomalies', null, 'Anomalies'))}</span><b>${A.intel.anomalyCount}</b><small>${escHtml(tr('audit.peak_threat', null, 'Peak threat'))}: ${A.intel.peakThreat}%</small></div>
  </div>

  <section>
    <h2>${escHtml(tr('audit.sec_findings', null, 'Key Findings & Recommendations'))}</h2>
    <ul class="findings">${findingsHtml}</ul>
  </section>

  ${zonesHtml}

  <section>
    <h2>${escHtml(tr('audit.sec_wifi', null, 'Wi-Fi Channel Interference & Inventory'))}</h2>
    ${buildWifiChannelSvg(A, theme, tr)}
    ${A.wifi.list.length ? `<div tabindex="0" role="region" aria-label="Wi-Fi Inventory" class="tbl-wrap"><table><thead><tr><th>SSID</th><th>BSSID</th><th>CH</th><th>BW</th><th>SEC</th><th>RSSI (Max/Avg)</th><th>${escHtml(tr('audit.col_zone', null, 'Zone'))}</th></tr></thead><tbody>${wifiRows}</tbody></table></div>` : `<p>${escHtml(tr('audit.no_wifi', null, 'No Wi-Fi APs recorded in this session.'))}</p>`}
  </section>

  <section>
    <h2>${escHtml(tr('audit.sec_ble', null, 'BLE Inventory & Tracker Assessment'))}</h2>
    ${buildBleTypesSvg(A, theme, tr)}
    ${A.ble.list.length ? `<div tabindex="0" role="region" aria-label="BLE Inventory" class="tbl-wrap"><table><thead><tr><th>${escHtml(tr('audit.col_name', null, 'Device'))}</th><th>${escHtml(tr('audit.col_type', null, 'Type'))}</th><th>${escHtml(tr('audit.col_vendor', null, 'Vendor'))}</th><th>RSSI</th><th>${escHtml(tr('audit.col_dist', null, 'Min Dist'))}</th><th>${escHtml(tr('audit.col_flags', null, 'Flags'))}</th><th>${escHtml(tr('audit.col_zone', null, 'Zone'))}</th></tr></thead><tbody>${bleRows}</tbody></table></div>` : `<p>${escHtml(tr('audit.no_ble', null, 'No BLE devices recorded.'))}</p>`}
  </section>

  <section>
    <h2>${escHtml(tr('audit.sec_sub', null, 'Sub-GHz Spectrum, Timeline & 433 MHz Sensors'))}</h2>
    ${buildTimelineSvg(session, A, theme, tr)}
    ${burstRows ? `<div tabindex="0" role="region" aria-label="Sub-GHz Bursts" class="tbl-wrap" style="margin-bottom:10px"><table><thead><tr><th>${escHtml(tr('audit.col_time', null, 'Time'))}</th><th>Freq</th><th>RSSI</th><th>Floor</th><th>${escHtml(tr('audit.col_zone', null, 'Zone'))}</th></tr></thead><tbody>${burstRows}</tbody></table></div>` : ''}
    ${sensRows ? `<div tabindex="0" role="region" aria-label="433 Sensors" class="tbl-wrap"><table><thead><tr><th>ID</th><th>Proto</th><th>CH</th><th>Temp</th><th>Hum</th><th>RSSI</th><th>PKT</th></tr></thead><tbody>${sensRows}</tbody></table></div>` : ''}
  </section>

  <section>
    <h2>${escHtml(tr('audit.sec_intel', null, 'Intelligence Anomalies & Event Log'))}</h2>
    ${anomRows ? `<div tabindex="0" role="region" aria-label="Anomalies" class="tbl-wrap"><table><thead><tr><th>${escHtml(tr('audit.col_time', null, 'Time'))}</th><th>SEV</th><th>${escHtml(tr('audit.col_type', null, 'Kind'))}</th><th>${escHtml(tr('audit.col_detail', null, 'Detail'))}</th><th>${escHtml(tr('audit.col_zone', null, 'Zone'))}</th></tr></thead><tbody>${anomRows}</tbody></table></div>` : `<p>${escHtml(tr('audit.no_anomalies', null, 'No intelligence anomalies recorded.'))}</p>`}
  </section>

  <footer class="rpt-ftr">
    <span>TENGEN 天眼 · ${escHtml(session.id)}</span>
    <span>${escHtml(tr('audit.generated_at', null, 'Generated'))}: ${escHtml(generatedStr)}</span>
    <span>${escHtml(tr('audit.rx_attest', null, 'PASSIVE RX-ONLY · ZERO RF TX · 100% OFFLINE'))}</span>
  </footer>
</div>
</body>
</html>`;
}

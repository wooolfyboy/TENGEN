import assert from 'node:assert/strict';
import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

import {
  AUDIT_SCHEMA,
  analyzeAudit,
  decimateTimeline,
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
  finalizeSession,
} from './src/views/audit_engine.js';
import { renderAuditReportHtml } from './src/views/audit_report.js';

const HERE = path.dirname(fileURLToPath(import.meta.url));
const EN_DICT = JSON.parse(fs.readFileSync(path.join(HERE, 'i18n', 'en.json'), 'utf8'));
const RU_DICT = JSON.parse(fs.readFileSync(path.join(HERE, 'i18n', 'ru.json'), 'utf8'));

function assertNoExternalUrls(html) {
  assert.equal(/\b(?:src|href)\s*=\s*["']https?:\/\//i.test(html), false, 'external src/href URL found');
  assert.equal(/url\(\s*["']?https?:\/\//i.test(html), false, 'external CSS url() found');
}

function testWalkthroughCollectionAndAnalysis() {
  const t0 = 1700000000000;
  const s = startSession({ title: 'HQ Office Audit', mode: 'walkthrough', bandIdx: 1, notes: 'Note <script>alert(1)</script>' }, t0);
  assert.equal(s.schema, AUDIT_SCHEMA);
  assert.equal(s.status, 'running');
  assert.equal(s.zones.length, 1);

  tagZone(s, 'Server Room "A" <img src=x>', 'Rack 1', { wifiCount: 3, bleCount: 2, trackers: 1, subFloor: -82 }, t0 + 15000);
  assert.equal(s.zones.length, 2);

  ingestWifi(s, [
    { b: 'AA:BB:CC:11:22:01', s: 'Corp-5G', c: 36, w: 40, e: 'WPA3', r: -52 },
    { b: 'AA:BB:CC:11:22:02', s: '<script>alert("xss")</script>', c: 6, w: 20, e: 'open', r: -48 },
    { b: 'AA:BB:CC:11:22:03', s: 'Neighbor-6', c: 6, w: 20, e: 'WPA2', r: -60 },
    { b: 'AA:BB:CC:11:22:04', s: 'Legacy-1', c: 1, w: 20, e: 'WEP', r: -72 },
  ], t0 + 20000);

  ingestBle(s, [
    { id: '101', name: '"><img src=x onerror=alert(1)>', type: 'tracker', vend: 'Apple', r: -54, flags: 4, tx: -59 },
    { id: '102', name: 'Workstation', label: 'Desk Mac', type: 'computer', vend: 'Apple', r: -65, flags: 1 },
  ], t0 + 22000);

  ingestSub(s, { ok: true, mode: 1, band: 1, mon: 433.92, floor: -81, burst: true, rssi: [-81, -55] }, t0 + 25000);
  ingestSens(s, { on: 1, pk: 3, sensors: [{ id: 'OS-1', p: 'Oregon', ch: 1, kind: 'th', t: 22.4, h: 45, rssi: -63, n: 3 }] }, t0 + 26000);
  ingestIntel(s, {
    placeName: 'HQ Office',
    activity: 0.78,
    zScores: { ble: 2.1, subFloor: 3.4, subBursts: 1.5, audio: 0.4 },
    alerts: [{ id: 7, kind: 'subghz_jamming', sev: 2, detail: 'Floor +20 dB' }],
  }, t0 + 28000);
  ingestAudio(s, -44.2);

  for (let i = 0; i < 420; i++) {
    recordTimelinePoint(s, { ble: 2 + (i % 4), trk: 1, wifi: 4, subFloor: -82, subBursts: i === 10 ? 1 : 0, threat: i % 85 }, t0 + i * 5000);
  }
  assert.ok(s.timeline.length <= 360, 'timeline must decimate to <= 360');
  finalizeSession(s, t0 + 2100000);
  assert.equal(s.status, 'done');

  const dec = decimateTimeline(
    Array.from({ length: 100 }, (_, i) => ({ ts: t0 + i * 1000, threat: i, ble: 1, wifi: 1, subBursts: 0, zoneChange: i === 50, zone: i === 50 ? 'Vault' : 'Hall' })),
    20
  );
  assert.ok(dec.length <= 20);
  assert.ok(dec.some(p => p.zoneChange && p.zone === 'Vault'), 'decimateTimeline must preserve zoneChange marker');

  const an = analyzeAudit(s);
  assert.equal(an.wifi.total, 4);
  assert.equal(an.wifi.openCount, 1);
  assert.equal(an.wifi.weakCount, 1);
  assert.equal(an.wifi.bestCh, 11, 'channel 11 should beat congested 6 and 1');
  assert.equal(an.ble.trackerCount, 1);
  assert.equal(an.ble.separatedCount, 1);
  assert.equal(an.sub.elevatedFloor, true);
  assert.equal(an.sub.burstCount, 1);
  assert.equal(an.sub.sensorCount, 1);
  assert.equal(an.intel.highCount, 1);
  assert.ok(an.score < 60, 'multiple high findings must reduce hygiene score');

  const jsonStr = serializeSession(s);
  const round = parseSessionJson(jsonStr);
  assert.equal(round.id, s.id);
  assert.equal(Object.keys(round.wifi).length, 4);

  for (const [theme, lang, dict] of [
    ['denko', 'en', EN_DICT],
    ['kurenai', 'en', EN_DICT],
    ['denko', 'ru', RU_DICT],
    ['kurenai', 'ru', RU_DICT],
  ]) {
    const html = renderAuditReportHtml(s, { theme, lang, dict });
    assert.ok(html.startsWith('<!DOCTYPE html>'));
    assert.ok(html.includes(`<html lang="${lang}">`));
    assert.ok(html.includes('@media print'));
    assert.ok(html.includes('@page'));
    assert.ok(html.includes('<svg'));
    assertNoExternalUrls(html);
    assert.equal(html.includes('<script>alert('), false, 'raw script tag must be escaped');
    assert.equal(html.includes('<img src=x onerror='), false, 'raw img XSS payload must be escaped');
    assert.ok(html.includes('&lt;script&gt;alert('), 'escaped payload should appear');
  }
}

function testBlackBoxImport() {
  const bb = importBlackBoxToSession({
    day: '20261204',
    info: { backend: 'SD' },
    frames: [
      [1700000000, 1, 15, 6, 0, 2, -62, 5, 12, 0, -98, -56, 88],
      [1700000300, 1, 82, 9, 1, 2, -51, 6, 30, 3, -79, -45, 85],
    ],
    events: [
      { t: 1700000300, f: 1, k: 1, s: 2, l: 'AirTag co-travel', r: -55 },
    ],
  });
  assert.equal(bb.mode, 'blackbox');
  assert.equal(bb.sub.burstCount, 3);
  assert.equal(bb.intel.anomalies.length, 1);
  const an = analyzeAudit(bb);
  assert.equal(an.intel.peakThreat, 82);
  const html = renderAuditReportHtml(bb, { theme: 'kurenai', lang: 'ru', dict: RU_DICT });
  assertNoExternalUrls(html);
  assert.ok(html.includes('2026-12-04'));
}

testWalkthroughCollectionAndAnalysis();
testBlackBoxImport();
console.log('test_audit.mjs OK');

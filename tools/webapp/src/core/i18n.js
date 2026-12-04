// ---- page language EN / RU, follows the device (st.lang), switches live ----
// Compile-time validated key dictionaries (i18n/en.json, i18n/ru.json).
// No regex scanning and no prototype monkey-patching.
import EN_DICT from '../../i18n/en.json';
import RU_DICT from '../../i18n/ru.json';
import { T } from './util.js';

const DEFAULT_LANG = typeof __TENGEN_LANG__ !== 'undefined' ? __TENGEN_LANG__ : 'en';
let lang0 = DEFAULT_LANG;
try {
  lang0 = new URLSearchParams(location.search).get('lang') || localStorage.getItem('lang') || lang0;
} catch (e) {}

T.LANG = lang0 === 'ru' && RU_DICT ? 'ru' : 'en';
T.DICTS = { en: EN_DICT, ru: RU_DICT };
T.L = (en, ru) => (T.LANG === 'ru' && ru != null ? ru : en);

const low = new Map();
for (const k in RU_DICT) {
  low.set(k.toLowerCase(), RU_DICT[k]);
  const trimmed = k.trim();
  if (trimmed !== k && !low.has(trimmed.toLowerCase())) {
    low.set(trimmed.toLowerCase(), RU_DICT[k].trim());
  }
}

const isUp = s => s === s.toUpperCase() && s !== s.toLowerCase();
const isCap = s => s.length > 0 && s[0] === s[0].toUpperCase() && s.slice(1) === s.slice(1).toLowerCase() && s !== s.toLowerCase();
const fit = (src, dst) => (isUp(src) ? dst.toUpperCase() : isCap(src) ? dst[0].toUpperCase() + dst.slice(1) : dst);
const cache = new Map();

const lookupOne = s => {
  const exact = RU_DICT[s];
  if (exact != null) return exact;
  const ci = low.get(s.toLowerCase());
  return ci != null ? fit(s, ci) : null;
};

const ru = s => {
  if (typeof s !== 'string' || !s) return s;
  let r = cache.get(s);
  if (r !== undefined) return r;

  const direct = lookupOne(s);
  if (direct != null) {
    r = direct;
  } else if (s.startsWith('// ')) {
    const inner = lookupOne(s.slice(3));
    r = inner != null ? '// ' + inner : s;
  } else if (s.includes('·')) {
    const parts = s.split('·');
    let changed = false;
    const out = parts.map(part => {
      const lead = part.length - part.trimStart().length;
      const trail = part.length - part.trimEnd().length;
      const core = part.trim();
      if (!core) return part;
      const tr = lookupOne(core);
      if (tr == null) return part;
      changed = true;
      return part.slice(0, lead) + tr + (trail > 0 ? part.slice(part.length - trail) : '');
    });
    r = changed ? out.join('·') : s;
  } else {
    r = s;
  }

  if (cache.size > 4000) cache.clear();
  cache.set(s, r);
  return r;
};

T.t = (key, params) => {
  const dict = T.LANG === 'ru' ? RU_DICT : EN_DICT;
  let s = dict[key];
  if (s == null) s = EN_DICT[key] != null ? EN_DICT[key] : key;
  if (params) {
    for (const k in params) {
      s = s.split('{' + k + '}').join(String(params[k]));
    }
  }
  return s;
};

T.tr = s => (T.LANG === 'ru' ? ru(String(s)) : s);

T.onLang = [];
T.setLang = code => {
  code = code === 'ru' && RU_DICT ? 'ru' : 'en';
  if (code === T.LANG) return;
  T.LANG = code;
  document.documentElement.lang = code;
  try { localStorage.setItem('lang', code); } catch (e) {}
  if (T._fitC) T._fitC.clear();
  for (const f of T.onLang) {
    try { f(code); } catch (e) {}
  }
};
document.documentElement.lang = T.LANG;

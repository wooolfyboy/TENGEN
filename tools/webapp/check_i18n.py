#!/usr/bin/env python3
"""Compile-time i18n validator for TENGEN WebApp.

Checks:
1. i18n/en.json and i18n/ru.json have identical key sets, non-empty values,
   and matching {placeholder} variables.
2. Every T.t('key') and T.tr('literal') call across src/**/*.js exists in
   both en.json and ru.json (exact or case-insensitive for T.tr).
3. src/core/i18n.js contains zero CanvasRenderingContext2D prototype patches
   and zero RegExp constructions.
"""
import glob
import json
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
SRC_DIR = os.path.join(HERE, "src")
EN_PATH = os.path.join(HERE, "i18n", "en.json")
RU_PATH = os.path.join(HERE, "i18n", "ru.json")


def load_dict(path):
    with open(path, encoding="utf-8") as fh:
        data = json.load(fh)
    if not isinstance(data, dict):
        raise ValueError(f"{path} must be a JSON object")
    return data


def placeholders(text):
    return set(re.findall(r"\{([A-Za-z0-9_]+)\}", text))


def unescape_js(s):
    return s.replace("\\'", "'").replace('\\"', '"').replace("\\n", "\n").replace("\\t", "\t").replace("\\\\", "\\")


def main():
    errors = []
    en = load_dict(EN_PATH)
    ru = load_dict(RU_PATH)

    en_keys = set(en.keys())
    ru_keys = set(ru.keys())

    missing_ru = sorted(en_keys - ru_keys)
    missing_en = sorted(ru_keys - en_keys)
    if missing_ru:
        errors.append(f"Keys in en.json missing from ru.json ({len(missing_ru)}): {missing_ru[:20]}")
    if missing_en:
        errors.append(f"Keys in ru.json missing from en.json ({len(missing_en)}): {missing_en[:20]}")

    for k in sorted(en_keys & ru_keys):
        ev, rv = en[k], ru[k]
        if not isinstance(ev, str) or not ev:
            errors.append(f"Empty/non-string EN value for key {k!r}")
        if not isinstance(rv, str) or not rv:
            errors.append(f"Empty/non-string RU value for key {k!r}")
        if isinstance(ev, str) and isinstance(rv, str):
            ep, rp = placeholders(ev), placeholders(rv)
            if ep != rp:
                errors.append(f"Placeholder mismatch for {k!r}: EN={sorted(ep)} RU={sorted(rp)}")

    # Verify i18n.js has zero prototype monkey-patching and zero RegExp
    i18n_js = os.path.join(SRC_DIR, "core", "i18n.js")
    with open(i18n_js, encoding="utf-8") as fh:
        i18n_src = fh.read()
    if "CanvasRenderingContext2D" in i18n_src:
        errors.append("src/core/i18n.js must not patch CanvasRenderingContext2D")
    if "new RegExp" in i18n_src:
        errors.append("src/core/i18n.js must not construct RegExp")

    low_en = {k.lower().strip() for k in en_keys}
    low_ru = {k.lower().strip() for k in ru_keys}

    t_calls = 0
    tr_calls = 0
    t_pat = re.compile(r"""\bT\.t\(\s*(['"])((?:\\.|(?!\1).)*)\1""")
    tr_pat = re.compile(r"""\bT\.tr\(\s*(['"])((?:\\.|(?!\1).)*)\1\s*\)""")

    for path in sorted(glob.glob(os.path.join(SRC_DIR, "**", "*.js"), recursive=True)):
        rel = os.path.relpath(path, HERE)
        with open(path, encoding="utf-8") as fh:
            txt = fh.read()
        for m in t_pat.finditer(txt):
            t_calls += 1
            key = unescape_js(m.group(2))
            if key not in en_keys:
                errors.append(f"{rel}: T.t({key!r}) missing from en.json")
            if key not in ru_keys:
                errors.append(f"{rel}: T.t({key!r}) missing from ru.json")
        for m in tr_pat.finditer(txt):
            tr_calls += 1
            lit = unescape_js(m.group(2))
            if not re.search(r"[A-Za-z]", lit):
                continue
            ci = lit.lower().strip()
            if lit not in en_keys and ci not in low_en:
                errors.append(f"{rel}: T.tr({lit!r}) missing from en.json")
            if lit not in ru_keys and ci not in low_ru:
                errors.append(f"{rel}: T.tr({lit!r}) missing from ru.json")

    if errors:
        for e in errors:
            sys.stderr.write("i18n ERROR: " + e + "\n")
        return 1

    print(f"i18n OK: {len(en_keys)} EN/RU keys in parity ({t_calls} T.t, {tr_calls} T.tr literals checked)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

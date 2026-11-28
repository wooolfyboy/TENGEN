# TENGEN version — single source: the VERSION file in the repo root.
# PlatformIO runs this before the build: writes src/core/version.h (only if changed).
# build.py uses the same version for the tablet page, and the app for its versionName.
import os
try:
    Import("env")  # noqa: F821  (defined when run by PlatformIO)
    ROOT = env["PROJECT_DIR"]  # noqa: F821
except Exception:
    ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(ROOT, "VERSION"), encoding="utf-8") as f:
    ver = f.read().strip()
out = os.path.join(ROOT, "src", "core", "version.h")
text = ('// АВТОМАТИЧЕСКИ СГЕНЕРИРОВАНО tools/version.py из файла VERSION — не править руками.\n'
        '#pragma once\n#define FW_VERSION "%s"\n' % ver)
existing = None
if os.path.exists(out):
    with open(out, encoding="utf-8") as f:
        existing = f.read()
if existing != text:
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)

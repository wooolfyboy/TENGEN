#!/usr/bin/env python3
"""Host C++ test runner for TENGEN Intelligence Engine (src/intel/).
Zero Arduino dependencies: compiles and executes natively on Linux/macOS/Windows.
"""
import os
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
BIN = os.path.join(HERE, ".test_intel.exe" if os.name == "nt" else ".test_intel")
BIN_RS = os.path.join(HERE, ".test_radio_sched.exe" if os.name == "nt" else ".test_radio_sched")
BIN_FR = os.path.join(HERE, ".test_frame.exe" if os.name == "nt" else ".test_frame")
BIN_TR = os.path.join(HERE, ".test_trilat.exe" if os.name == "nt" else ".test_trilat")
BIN_NR = os.path.join(HERE, ".test_nrf24.exe" if os.name == "nt" else ".test_nrf24")
BIN_WU = os.path.join(HERE, ".test_webui.exe" if os.name == "nt" else ".test_webui")
BIN_DC = os.path.join(HERE, ".test_decoders.exe" if os.name == "nt" else ".test_decoders")

SRCS = [
    os.path.join(HERE, "test_intel.cpp"),
    os.path.join(ROOT, "src", "intel", "place_profile.cpp"),
    os.path.join(ROOT, "src", "intel", "cotravel.cpp"),
    os.path.join(ROOT, "src", "intel", "intel_engine.cpp"),
]

SRCS_RS = [
    os.path.join(HERE, "test_radio_sched.cpp"),
    os.path.join(ROOT, "src", "core", "radio_sched.cpp"),
]

SRCS_FR = [
    os.path.join(HERE, "test_frame.cpp"),
    os.path.join(ROOT, "src", "link", "frame.cpp"),
]

SRCS_TR = [
    os.path.join(HERE, "test_trilat.cpp"),
    os.path.join(ROOT, "src", "swarm", "trilateration.cpp"),
]

SRCS_NR = [
    os.path.join(HERE, "test_nrf24.cpp"),
    os.path.join(ROOT, "src", "subghz", "nrf24_scan.cpp"),
    os.path.join(ROOT, "src", "core", "radio_sched.cpp"),
]

SRCS_WU = [
    os.path.join(HERE, "test_webui.cpp"),
]

SRCS_DC = [
    os.path.join(HERE, "test_decoders.cpp"),
    os.path.join(ROOT, "src", "subghz", "ook.cpp"),
    os.path.join(ROOT, "src", "subghz", "ook_declarative.cpp"),
    os.path.join(ROOT, "src", "probe", "ir_declarative.cpp"),
    os.path.join(ROOT, "src", "ble", "ble_declarative.cpp"),
]


def find_compiler():
    for cc in ("g++", "clang++"):
        path = shutil.which(cc)
        if path:
            return [path]
    zig = shutil.which("zig")
    if zig:
        return [zig, "c++"]
    try:
        res = subprocess.run(
            [sys.executable, "-m", "ziglang", "version"],
            capture_output=True, text=True, check=False,
        )
        if res.returncode == 0:
            return [sys.executable, "-m", "ziglang", "c++"]
    except Exception:
        pass
    return None


def main():
    cc = find_compiler()
    if not cc:
        sys.stderr.write(
            "No host C++ compiler found (tried g++, clang++, zig, python -m ziglang).\n"
        )
        return 2

    cmd = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS,
        "-lm",
        "-o", BIN,
    ]
    subprocess.check_call(cmd)
    rc = subprocess.call([BIN])
    if rc != 0:
        return rc

    cmd_rs = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_RS,
        "-o", BIN_RS,
    ]
    subprocess.check_call(cmd_rs)
    rc = subprocess.call([BIN_RS])
    if rc != 0:
        return rc

    cmd_fr = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_FR,
        "-o", BIN_FR,
    ]
    subprocess.check_call(cmd_fr)
    rc = subprocess.call([BIN_FR])
    if rc != 0:
        return rc

    cmd_tr = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_TR,
        "-lm",
        "-o", BIN_TR,
    ]
    subprocess.check_call(cmd_tr)
    rc = subprocess.call([BIN_TR])
    if rc != 0:
        return rc

    cmd_nr = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_NR,
        "-lm",
        "-o", BIN_NR,
    ]
    subprocess.check_call(cmd_nr)
    rc = subprocess.call([BIN_NR])
    if rc != 0:
        return rc

    cmd_wu = cc + [
        "-O1", "-std=c++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_WU,
        "-o", BIN_WU,
    ]
    subprocess.check_call(cmd_wu)
    rc = subprocess.call([BIN_WU])
    if rc != 0:
        return rc

    cmd_dc = cc + [
        "-O1", "-std=gnu++17", "-UNDEBUG", "-Wall", "-Wextra",
        "-I" + os.path.join(ROOT, "src"),
        *SRCS_DC,
        "-lm",
        "-o", BIN_DC,
    ]
    subprocess.check_call(cmd_dc)
    return subprocess.call([BIN_DC])


if __name__ == "__main__":
    sys.exit(main())

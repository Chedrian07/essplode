#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# drv/cd/setup.cmd: CRLF throughout, HiberbootEnabled first and unconditional, sleep button = hibernate (2) on every stock scheme, AC and DC, no pointer acceleration for this user, the sign-in screen and new users.
set -eu
cd "$(dirname "$0")/.."
python3 - <<'PY'
b = open("drv/cd/setup.cmd", "rb").read()
assert b"\r\n" in b, "setup.cmd: no CRLF"
assert b"\n" not in b.replace(b"\r\n", b""), "setup.cmd: bare LF"
lines = b.decode().split("\r\n")
hib = [i for i, l in enumerate(lines) if "HiberbootEnabled" in l and l.strip().startswith("reg add")]
assert len(hib) >= 1, "setup.cmd: HiberbootEnabled reg add missing"
assert all("||" not in lines[i] and "/d 0" in lines[i] for i in hib), "setup.cmd: every HiberbootEnabled is an unconditional 0"
assert "||" not in lines[hib[0]], "setup.cmd: HiberbootEnabled must be unconditional"
powcfg = [i for i, l in enumerate(lines) if "powercfg" in l]
assert hib[0] < min(powcfg), "setup.cmd: HiberbootEnabled must come before every powercfg line"
assert "/d 0" in lines[hib[0]], "setup.cmd: HiberbootEnabled must be 0"
for scheme in ("SCHEME_BALANCED", "SCHEME_MIN", "SCHEME_MAX", "SCHEME_CURRENT"):
    for mode in ("setacvalueindex", "setdcvalueindex"):
        want = "powercfg /%s %s SUB_BUTTONS %%sleepbutton%% 2" % (mode, scheme)
        loop = any(scheme in l and l.strip().startswith("for %%s in") for l in lines) and \
            any(("powercfg /%s %%%%s SUB_BUTTONS %%sleepbutton%% 2" % mode) in l for l in lines)
        assert any(want in l for l in lines) or loop, "setup.cmd: missing %s" % want
load = next(i for i, l in enumerate(lines) if "reg load HKU\\SfDefault" in l)
unload = next(i for i, l in enumerate(lines) if "reg unload HKU\\SfDefault" in l)
block = lines[load:unload]
for v, d in (("MouseSpeed", "0"), ("MouseThreshold1", "0"), ("MouseThreshold2", "0"), ("MouseSensitivity", "10")):
    assert any(v in l and "/d %s" % d in l for l in block), "setup.cmd: SfDefault block missing %s=%s" % (v, d)
print("setup.cmd OK")
PY

import json
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pandas as pd
import pytest
from typer.testing import CliRunner

from chillwatch.cli import app
from chillwatch.demo.logger import make_logger_demo
from chillwatch.interop import decode, get_node, load_nodes
from chillwatch.interop.bridge import append_jsonl
from chillwatch.interop.calibration import compare

ROOT = Path(__file__).resolve().parents[1]
SKETCH = ROOT / "firmware" / "chill_logger"


def _frames(offset_c, noise=0.05, n=600):
    t = pd.date_range("2026-12-01 08:00:30", periods=n, freq="60s", tz="UTC")
    rng = np.random.default_rng(0)
    ref = 2 + 6 * np.sin(np.arange(n) / 90)
    lg = pd.DataFrame({"received_at": t + pd.Timedelta(seconds=7), "temp_c": np.round(ref + offset_c + rng.normal(0, noise, n), 1),
                       "status": "ok"})
    return lg, pd.DataFrame({"received_at": t, "temp_c": ref})


def test_calibration_pass_and_fail():
    ok = compare(*_frames(0.05))
    assert ok["passed"] is True and ok["pairs"] > 100 and ok["range_c"] == [0.0, 10.0]
    biased = compare(*_frames(0.6))
    assert biased["passed"] is False and biased["bias_c"] == pytest.approx(0.6, abs=0.05)
    assert biased["bias_corrected_share_within"] > 0.95       # a fixed offset could be calibrated out
    assert biased["suggested_calibration_offset_c"] == pytest.approx(0.6, abs=0.05)


def test_registry_example_loads():
    nodes = load_nodes(ROOT / "config" / "nodes.example.yaml")
    n = get_node("orchard-1", ROOT / "config" / "nodes.example.yaml")
    assert nodes["orchard-1"] == n and n.shield == "monkey" and n.sample_interval_s == 60
    assert n.calibration_offset_c == 0.0
    with pytest.raises(KeyError):
        get_node("nope", ROOT / "config" / "nodes.example.yaml")


def test_cli_validate_without_reference(tmp_path):
    d = make_logger_demo(start="2025-11-01 09:00", end="2025-11-08 08:00", faults={})
    cap = tmp_path / "cap.jsonl"
    append_jsonl(d.entries, cap)
    reg = tmp_path / "nodes.yaml"
    reg.write_text(json.dumps({"nodes": [{"node_id": "orchard-1", "lat": d.node.lat, "lon": d.node.lon,
                                          "elevation_ft": d.node.elevation_ft, "sample_interval_s": 300}]}))
    out_json, out_html = tmp_path / "r.json", tmp_path / "r.html"
    res = CliRunner().invoke(app, ["logger", "validate", str(cap), "--node", "orchard-1", "--registry", str(reg),
                                   "--no-reference", "--json-out", str(out_json), "--html-out", str(out_html)])
    assert res.exit_code == 0, res.output
    assert "chill portions" in res.output
    p = json.loads(out_json.read_text())
    assert p["reference"] is None and p["chill"]["hours"]["coverage_observed"] > 0.99
    assert "Chill report" in out_html.read_text()


needs_gpp = pytest.mark.skipif(shutil.which("g++") is None, reason="needs g++ to build the sketch against host stubs")
BUILDS = {"tmp36-uno-r3": [], "tmp36-uno-r4": ["-DARDUINO_ARCH_RENESAS"], "dht22": ["-DUSE_DHT22=1"]}


def _build(tmp_path, flags):
    exe = tmp_path / "chill_host"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", *flags, "-I", str(SKETCH / "host_test"),
                    str(SKETCH / "host_test" / "main.cpp"), "-o", str(exe)], check=True)
    return exe


@needs_gpp
@pytest.mark.parametrize("build", BUILDS)
def test_firmware_speaks_wire_v1(tmp_path, build):
    exe = _build(tmp_path, BUILDS[build])
    # 2 cold hours, 1 warm hour, then 4 failed reads (error beeps after the 3rd)
    temps = ["3.0"] * 120 + ["12.0"] * 60 + ["nan"] * 4
    out = subprocess.run([str(exe)], input="\n".join(temps), capture_output=True, text=True, check=True).stdout
    lines = [x for x in out.splitlines() if x.startswith("$")]
    recs = [decode(x) for x in lines]                      # every line passes the backend's checksum
    assert [r.seq for r in recs] == list(range(1, len(temps) + 1))
    assert all(r.node_id == "orchard-1" for r in recs)
    assert recs[0].temp_c == 3.0 and recs[150].temp_c == 12.0
    assert recs[-1].device_status == "ERR_READ" and np.isnan(recs[-1].temp_c)
    if build == "dht22":
        assert recs[0].rh_pct == 80.0
    else:
        assert np.isnan(recs[0].rh_pct)                    # the TMP36 has no humidity
    assert np.all(np.diff([r.uptime_ms for r in recs]) >= 59_000)
    assert recs[-1].device_chill_hours == 2.0              # two 0-7.2 C hours, the warm hour not counted
    state = out.splitlines()[-1]
    assert "chill_h=2.0" in state and "lcd1=[Chill hours 2" in state
    assert int(state.split("tones=")[1].split()[0]) >= 1 + 3 * 2   # start chirp + two rounds of 3 beeps
    assert ("lcd0=[SENSOR ERR READ" if build == "dht22" else "lcd0=[SENSOR ERR 0V") in state
    assert out.count("# sensor fault") == 4


def _run(exe, tokens):
    return subprocess.run([str(exe)], input="\n".join(tokens), capture_output=True, text=True, check=True).stdout


@needs_gpp
@pytest.mark.parametrize("build", ["tmp36-uno-r3", "tmp36-uno-r4"])
def test_tmp36_faults_and_fallback(tmp_path, build):
    exe = _build(tmp_path, BUILDS[build])
    # a stray full-scale reading in each burst neither fails nor skews the sample
    out = _run(exe, ["g21.3"] * 3)
    assert [decode(x).temp_c for x in out.splitlines() if x.startswith("$")] == [21.3] * 3
    # A0 really high (old pull-up / reversed sensor): HIGH, with the voltage measured against 5 V
    out = _run(exe, ["20.0", "200.0"])
    assert "lcd0=[SENSOR ERR HIGH" in out.splitlines()[-1]
    assert "Against 5 V, A0 is 2500 mV" in out and "switched" not in out
    # the internal reference reads full scale but A0 is a plausible TMP36: switch to 5 V and keep going
    out = _run(exe, ["b21.3"] * 3)
    assert "switched to the 5 V reference" in out
    assert [decode(x).temp_c for x in out.splitlines() if x.startswith("$")] == [21.3] * 3


@needs_gpp
@pytest.mark.parametrize("build", ["tmp36-uno-r3", "tmp36-uno-r4"])
def test_demo_mode_shows_but_never_records(tmp_path, build):
    exe = _build(tmp_path, [*BUILDS[build], "-DDEMO_MODE=1"])
    out = _run(exe, [])
    assert not [x for x in out.splitlines() if x.startswith("$")]      # no data records at all
    assert "DEMO" not in out.upper()                                    # nothing on serial says demo
    state = out.splitlines()[-1]
    t = float(state.split("lcd0=[Temp")[1].split(" C")[0])
    assert 19.6 <= t <= 20.4
    assert "lcd1=[Chill hours 0 " in state and "eeprom_writes=1 " in state   # 20 C adds no chill


@needs_gpp
@pytest.mark.parametrize("build, tol", [("tmp36-uno-r3", 0.11), ("tmp36-uno-r4", 0.06)])
def test_tmp36_conversion_resolution(tmp_path, build, tol):
    exe = _build(tmp_path, BUILDS[build])
    temps = np.round(np.arange(-10.0, 35.0, 0.37), 2)
    out = subprocess.run([str(exe)], input="\n".join(map(str, temps)), capture_output=True, text=True,
                         check=True).stdout
    got = [decode(x).temp_c for x in out.splitlines() if x.startswith("$")]
    # R3: ~0.1 C per ADC step; R4: 0.01 C per step, so only the one-decimal record rounds
    assert np.max(np.abs(np.array(got) - temps)) <= tol
    assert "lcd0=[Temp" in out.splitlines()[-1]

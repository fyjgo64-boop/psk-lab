"""Independently check exported samples and their correspondence to the displayed views."""

import argparse
import cmath
from datetime import datetime, timedelta
import json
import math
from pathlib import Path


def read(path):
    return json.loads(Path(path).read_text(encoding="utf-8"))


def iq(pair):
    return complex(*pair)


def fft_bin(samples, index):
    return sum(value * cmath.exp(-2j * math.pi * index * i / len(samples))
               for i, value in enumerate(samples))


def evm(points, gain):
    reference = [iq(point["tx_iq"]) * gain for point in points]
    error = sum(abs(iq(point["decision_iq"]) - ideal) ** 2
                for point, ideal in zip(points, reference))
    return 100 * math.sqrt(error / sum(abs(ideal) ** 2 for ideal in reference))


def check_eye(data, view):
    signals = {row["node"]: row for row in data["signals"]}
    raw = signals[view["source_node"]]
    samples = list(map(iq, raw["iq"]))
    points = {row["symbol"]: row for row in data["decisions"]}
    axis = 0 if view["component"] == "I" else 1
    centers = view["centers"]
    assert centers and len(centers) <= 1024
    assert len({(p["capture_id"], p["symbol"]) for p in centers}) == len(centers)
    current = [p for p in centers if p["capture_id"] == data["capture_id"]]
    assert current
    for p in current:
        d = points[p["symbol"]]
        at = p["sample_index"] - raw["first_sample"]
        i = math.floor(at)
        z = samples[i] + (samples[min(i+1, len(samples)-1)]-samples[i]) * (at-i)
        if view["stage"] == "decision":
            z *= iq(d["correction_iq"])
            assert abs(z - iq(d["decision_iq"])) < 1e-9
            relative = z * iq(d["tx_iq"]).conjugate()
            angle = math.pi/data["modulation_order"]
            margin = relative.real*math.sin(angle) - abs(relative.imag)*math.cos(angle)
            assert abs(p["decision_margin"]-margin) < 1e-9
        assert abs(p["value"] - (z.imag if axis else z.real)) < 1e-9
    r = view["points_per_symbol"]
    for line in view["traces"]:
        assert len(line["xy"]) == 2*r+1
        assert line["xy"][r][0] == 0 and abs(line["xy"][r][1]-line["value"]) < 1e-9
    pos = [p["value"] for p in centers if p["reference"] > 1e-10]
    neg = [p["value"] for p in centers if p["reference"] < -1e-10]
    m = view["measurements"]
    assert m["windows"] == len(view["traces"])
    if view["stage"] == "decision":
        assert abs(m["psk_margin"] - min(p["decision_margin"] for p in centers)) < 1e-9
    if pos and neg:
        assert abs(m["height"] - (min(pos)-max(neg))) < 1e-9
        assert abs(m["zero_margin"] - min(min(pos),-max(neg))) < 1e-9
    else:
        assert m["height"] is None
    if "before_carrier" in view:
        before = view["before_carrier"]
        assert before["stage"] == "before-carrier"
        assert [(p["capture_id"], p["sample_index"]) for p in centers] == [
            (p["capture_id"], p["sample_index"]) for p in before["centers"]]
        check_eye(data, before)


def check_snapshot(data, business, mode, sample_rate, frames=None, valid=True):
    if "vector" in data.get("view", {}):
        check_vector(data)
    assert data["schema"] == "psklab-signal-snapshot-v1"
    assert (data["business"], data["mode"], data["sample_rate_hz"]) == (business, mode, sample_rate)
    assert datetime.fromisoformat(data["captured_at_utc"].replace("Z", "+00:00")).utcoffset() == timedelta(0)
    assert data["capture_id"] > 0 and data["source_captures"] > 0
    assert 0 <= data["bit_errors"] <= data["wire_bits"]
    assert 0 <= data["mobile_margin_db"] <= 60
    if mode != "adaptive-ofdm":
        assert data["mobile_margin_db"] == 0
    if frames is not None:
        assert 0 <= data["sequence"] < frames
        assert data["frame_valid"] is valid
    else:
        assert data["frame_valid"] is None
    waveforms = {item["node"]: item for item in data["signals"]}
    for trace in waveforms.values():
        assert 0 < len(trace["iq"]) <= 2048 and trace["first_sample"] >= 0
        assert all(math.isfinite(coordinate) for pair in trace["iq"] for coordinate in pair)
    assert waveforms["tx"]["iq"] != waveforms["channel"]["iq"]
    decisions = data["decisions"]
    assert 0 < len(decisions) <= 512
    computed = evm(decisions, iq(data["evm_reference_gain_iq"]))
    assert math.isclose(data["evm_percent"], computed, abs_tol=1e-9)
    if not mode.endswith("ofdm"):
        node = "rx-low-pass" if mode == "passband-psk" else "rx-matched"
        assert node in waveforms and data["eye_available"] and not data["data_tones"]
        if data.get("view", {}).get("kind") == "eye":
            check_eye(data, data["view"])
        if mode == "single-carrier" and data["carrier"]["settings"]["mode"] == "ideal":
            trace = waveforms[node]
            observed = [iq(trace["iq"][int(point["sample_index"]) - trace["first_sample"]]) for point in decisions]
            gain = observed[0] / iq(decisions[0]["decision_iq"])
            assert all(abs(iq(point["decision_iq"]) * gain - actual) < 1e-10
                       for point, actual in zip(decisions, observed))
        return

    assert not data["eye_available"] and data["eye_unavailable_reason"]
    assert data["fft_size"] == 64 and data["cyclic_prefix_samples"] == 16
    tones = {tone["index"]: tone for tone in data["data_tones"]}
    assert set(tones) == set(range(-20, 21)) - {-17, -7, 0, 7, 17}
    assert len(decisions) % 36 == 0 and len(decisions) <= 12 * 36
    receiver = waveforms["rx-fft-input"]
    assert receiver["first_sample"] == 16
    received = list(map(iq, receiver["iq"]))
    raw = list(map(iq, waveforms["channel"]["iq"][16:80]))
    assert len(raw) == len(received) == 64
    if data["carrier"]["settings"]["mode"] == "closed":
        # The NCO starts at the first CP sample. Compare the de-rotated
        # time samples before any per-tone equalizer or pilot correction.
        first = next(p for p in data["carrier"]["points"] if p["symbol"] == 1)
        angle = math.radians(first["nco_deg"])
        step = 2 * math.pi * first["estimate_hz"] / sample_rate
        raw = [z * cmath.exp(-1j * (angle + step*n)) for n, z in enumerate(raw, 16)]
        assert all(abs(a-b) < 1e-10 for a, b in zip(raw, received))
    else:
        assert received == raw
    sent = list(map(iq, waveforms["tx"]["iq"][16:80]))
    factor = math.sqrt(40) / 64
    for point in (item for item in decisions if item["symbol"] == 0):
        tone = point["tone"]
        assert point["sample_index"] == receiver["first_sample"]
        assert abs(fft_bin(sent, tone) * factor - iq(point["tx_iq"])) < 1e-10
        assert abs(fft_bin(received, tone) * factor - iq(point["fft_before_iq"])) < 1e-10
        assert 0 <= point["decision_word"] < tones[tone]["modulation_order"]
    for tone, stats in tones.items():
        assert math.isclose(stats["center_hz"], tone * sample_rate / 64, abs_tol=1e-9)
        assert math.isclose(stats["evm_percent"], evm([point for point in decisions if point["tone"] == tone], 1), abs_tol=1e-9)
        if mode == "adaptive-ofdm":
            expected = next(order for threshold, order in ((37, 256), (30, 64), (23, 16), (18, 8), (13, 4), (-math.inf, 2))
                            if stats["snr_db"] - data["mobile_margin_db"] >= threshold)
        else:
            expected = data["modulation_order"]
        assert stats["modulation_order"] == expected


def check_constellation(data):
    view, decisions = data["view"], data["decisions"]
    assert view["kind"] == "constellation" and view["equal_iq_scale"]
    x0, x1, y0, y1 = view["visible_domain"]
    assert -x0 == x1 == -y0 == y1 and x1 >= 1.25
    node, order = view["node"], view["order_filter"]
    allocation = {tone["index"]: tone["modulation_order"] for tone in data["data_tones"]}
    groups = {}
    for i, d in enumerate(decisions):
        m = allocation.get(d["tone"], data["modulation_order"])
        if not order or m == order:
            groups.setdefault(m, []).append(i)
    traces = [t for t in view["traces"] if t["role"] == "observed"]
    assert [t["modulation_order"] for t in traces] == sorted(groups)
    measured, references = [], []
    if "sample_source" in view:
        raw = next(s for s in data["signals"] if s["node"] == view["sample_source"])
        samples = list(map(iq, raw["iq"]))
    for trace in traces:
        m = trace["modulation_order"]
        assert trace["decision_indices"] == groups[m] and len(trace["xy"]) == len(groups[m])
        for index, xy in zip(trace["decision_indices"], trace["xy"]):
            d = decisions[index]
            if "sample_source" in view:
                at = d["sample_index" if node == "timed-before-carrier" else "nominal_sample"] - raw["first_sample"]
                assert 0 <= at <= len(samples)-1
                j = math.floor(at)
                expected = samples[j] + (at-j)*(samples[min(j+1, len(samples)-1)]-samples[j])
            else:
                expected = iq(d["fft_before_iq" if node == "fft-before" else "decision_iq"])
            assert abs(iq(xy)-expected) < 1e-10 and max(map(abs, xy)) < x1
            measured.append(d)
        if node == "fft-before":
            continue
        if m == 2:
            references.extend([-1, 1])
        elif m <= 8:
            references.extend(cmath.exp(1j*math.pi*(2*k+1)/m) for k in range(m))
        else:
            axis = range(1-math.isqrt(m), math.isqrt(m), 2)
            references.extend(complex(x, y)/math.sqrt(2*(m-1)/3) for x in axis for y in axis)
    actual = [iq(z) for t in view["traces"] if t["role"] == "nominal" for z in t["xy"]]
    assert len(measured) == view["observed_count"] and len(actual) == len(references)
    assert all(min(abs(z-a) for a in actual) < 1e-10 for z in references)
    if measured and node in ("decision", "fft-after"):
        assert math.isclose(view["nominal_evm_percent"], evm(measured, 1), abs_tol=1e-10)
    else:
        assert view["nominal_evm_percent"] is None


def check_vector(data):
    v = data["view"]["vector"]
    assert v["available"] and v["points"]
    nodes = {t["node"]: t for t in data["signals"]}
    cursor = v["linked"]
    trace = nodes[cursor["tap"]]
    start = cursor["first"] - trace["first_sample"]
    raw = cursor["iq"]
    assert start >= 0 and len(raw) >= 2 and raw == trace["iq"][start:start + len(raw)]
    bins = cursor["local_fft_hz_amplitude"]
    n = 1 << (len(raw)-1).bit_length()
    assert len(bins) == n
    padded = list(map(iq, raw)) + [0j] * (n-len(raw))
    for i, (hz, amplitude) in enumerate(bins):
        k = i - n//2
        assert math.isclose(hz, k*data["sample_rate_hz"]/n, abs_tol=1e-9)
        assert math.isclose(amplitude, abs(fft_bin(padded, k))/len(raw), abs_tol=1e-9)
    selected = data["decisions"][cursor["decision"]]
    assert (selected["symbol"], selected["tone"]) == (cursor["symbol"], cursor["tone"])
    if data["fft_size"]:
        assert len(raw) == 64 and cursor["first"] == selected["sample_index"]
        assert math.isclose(cursor["fft_hz"], data["sample_rate_hz"] * selected["tone"] / 64)
        if data["carrier"]["settings"]["mode"] != "closed" and cursor["tap"] == "rx-ofdm-time":
            z = fft_bin(list(map(iq, raw)), selected["tone"]) * math.sqrt(40) / 64
            assert abs(z - iq(selected["fft_before_iq"])) < 1e-9
    else:
        assert cursor["first"] <= selected["sample_index"] < cursor["first"] + len(raw)
        if "eye_center" in cursor:
            assert cursor["eye_center"] == selected["decision_iq"][cursor["eye_axis"]]
    if data["carrier"]["settings"]["mode"] != "ideal":
        assert cursor["pll_symbol"] == selected["symbol"] + 1
    measured = [data["decisions"][p["index"]] for p in v["points"]]
    assert math.isclose(evm(measured, 1), v["rms_pct"], abs_tol=1e-9)
    scale = 100 / math.sqrt(sum(abs(iq(d["tx_iq"])) ** 2 for d in measured) / len(measured))
    hist = [0] * 24
    mag, phase, errors = [], [], []
    orders = {t["index"]: t["modulation_order"] for t in data["data_tones"]}
    for p, d in zip(v["points"], measured):
        ref, z = iq(d["tx_iq"]), iq(d["decision_iq"])
        m = orders.get(d["tone"], data["modulation_order"])
        assert p["order"] == m and len(p["tx"]) == len(p["rx"]) == int(math.log2(m))
        if d.get("decision_word") is not None:
            assert int(p["rx"], 2) == d["decision_word"]
        assert p["wrong"] == (p["tx"] != p["rx"])
        if abs(p["margin"]) > 1e-10:
            assert p["wrong"] == (p["margin"] < 0)
        assert p["valid_bits"] == max(0, min(len(p["tx"]), data["wire_bits"] - p["bit"]))
        errors.append(abs(z - ref) * scale)
        mag.append((abs(z) - abs(ref)) * scale)
        assert math.isclose(errors[-1], p["evm_pct"], abs_tol=1e-9)
        assert math.isclose(mag[-1], p["mag_pct"], abs_tol=1e-9)
        hist[min(23, int(errors[-1] / v["bin_width"]))] += 1
        if abs(z) > 1e-12:
            phase.append(math.degrees(cmath.phase(z * ref.conjugate())))
            assert math.isclose(phase[-1], p["phase_deg"], abs_tol=1e-9)
        else:
            assert p["phase_deg"] is None
    assert hist == v["histogram"] and sum(p["wrong"] for p in v["points"]) == v["wrong"]
    assert math.isclose(max(errors), v["peak_pct"], abs_tol=1e-9)
    for values, unit in ((mag, "mag_rms_pct"), (phase, "phase_rms_deg")):
        if values:
            assert math.isclose(math.sqrt(sum(x*x for x in values)/len(values)), v[unit], abs_tol=1e-9)


def check_ui(directory):
    def load(suffix):
        return read(directory / f"ui-{suffix}.json")

    psk = load("psk-time")
    for key in ("vector-single", "vector-ofdm", "vector-basic", "vector-pro"):
        check_vector(load(key))
    check_snapshot(psk, "basic-psk", "passband-psk", 8000)
    assert psk["view"]["node"] == "tx" and not psk["view"]["frozen"] and psk["wire_bits"] == 16
    spectrum = load("psk-spectrum")
    eye = load("psk-eye")
    held = load("psk-held")
    assert all(item["capture_id"] == psk["capture_id"] and item["view"]["frozen"] for item in (spectrum, eye, held))
    fft = spectrum["view"]
    assert fft["kind"] == "spectrum" and fft["node"] == "tx"
    assert fft["visible_domain"][1] - fft["visible_domain"][0] < 8000
    assert len(fft["traces"][0]["xy"]) == 1024
    assert eye["view"]["node"] == "decision" and len(eye["view"]["traces"]) == 14
    for case in ("psk-eye", "professional-q", "eye-90", "eye-tx", "eye-live", "eye-cleared", "eye-single", "eye-native"):
        item = load(case)
        check_eye(item, item["view"])
    a = load("eye-90")["view"]
    assert abs(a["before_carrier"]["measurements"]["height"]) < .05 and a["measurements"]["height"] > 2
    assert len(load("eye-live")["view"]["centers"]) >= 144
    assert load("eye-live")["view"]["traces"] == load("eye-frozen")["view"]["traces"]
    native = load("eye-native")["view"]["traces"]
    expanded = load("eye-single")["view"]["traces"]
    assert len(expanded) == len(native) > 32
    assert all(a["xy"][::16] == b["xy"] for a,b in zip(expanded,native))
    pro = load("professional")
    check_snapshot(pro, "professional-psk", "passband-psk", 8000)
    assert pro["view"]["node"] == "decision" and pro["modulation_order"] == 4
    assert pro["decisions"][0]["sample_index"] >= 64 * 40 and pro["bit_errors"] == 0
    check_evm_view(load("professional-evm"), pro)
    pll = load("pll-amplitude")
    assert pll["capture_id"] == pro["capture_id"] and pll["view"]["field"] == "相对幅度"
    points = [p for p in pll["carrier"]["points"] if p["symbol"]]
    assert len(points) == len(pro["decisions"]) == pll["carrier"]["observed_symbols"]
    assert pll["carrier"]["low_amplitude_symbols"] == sum(p["relative_amplitude"] < .5 for p in points)
    for point, decision in zip(points, pro["decisions"]):
        assert math.isclose(point["relative_amplitude"], abs(iq(decision["decision_iq"])), abs_tol=1e-10)

    before, after = load("ofdm-before"), load("ofdm-after")
    check_snapshot(after, "text-file", "adaptive-ofdm", 2e6, 1)
    assert before["capture_id"] == after["capture_id"]
    assert before["view"]["node"] == "fft-before" and after["view"]["node"] == "fft-after"
    assert before["view"]["traces"] != after["view"]["traces"]
    for data in (pro, before, after, load("iq-90-before"), load("iq-90-after"), load("iq-90-tx"), load("iq-90-rx"),
                 load("iq-single-before"), load("iq-single-after")):
        check_constellation(data)
    for order in (8, 16, 256):
        selected = load("iq-order-" + str(order))
        assert selected["capture_id"] == after["capture_id"] and selected["decisions"] == after["decisions"]
        assert selected["view"]["order_filter"] == order and selected["view"]["frozen"]
        check_constellation(selected)
    pre, post = load("iq-90-before"), load("iq-90-after")
    assert pre["capture_id"] == post["capture_id"] == load("eye-90")["capture_id"]
    before_i = [z[0] for z in pre["view"]["traces"][0]["xy"]]
    after_i = [z[0] for z in post["view"]["traces"][0]["xy"]]
    assert sum(map(abs, before_i))/len(before_i) < .05 and sum(map(abs, after_i))/len(after_i) > .95
    for kind, field in (("snr", "snr_db"), ("evm", "evm_percent"), ("modulation", "modulation_order")):
        data = load("ofdm-" + kind)
        assert data["capture_id"] == after["capture_id"] and data["view"]["node"] == "data-tones"
        assert data["view"]["traces"][0]["xy"] == [[tone["index"], tone[field]] for tone in data["data_tones"]]
    unavailable = load("ofdm-eye")
    assert unavailable["view"]["unavailable_reason"] and "traces" not in unavailable["view"]
    check_evm_view(load("ofdm-decision-evm"), after)
    assert load("ofdm-reopened")["capture_id"] == after["capture_id"]
    assert (directory / "instrument.png").stat().st_size > 1000


def check_evm_view(data, reference):
    assert data["capture_id"] == reference["capture_id"]
    assert data["view"]["kind"] == "decision-evm"
    for symbol, error in data["view"]["traces"][0]["xy"]:
        points = [point for point in reference["decisions"] if point["symbol"] == symbol]
        assert math.isclose(error, evm(points, iq(reference["evm_reference_gain_iq"])), abs_tol=1e-9)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    ui = sub.add_parser("ui")
    ui.add_argument("directory", type=Path)
    vector = sub.add_parser("vector")
    vector.add_argument("files", type=Path, nargs="+")
    snapshot = sub.add_parser("snapshot")
    snapshot.add_argument("file", type=Path)
    snapshot.add_argument("business")
    snapshot.add_argument("mode")
    snapshot.add_argument("sample_rate", type=float)
    snapshot.add_argument("frames", type=int)
    snapshot.add_argument("--rejected", action="store_true")
    args = parser.parse_args()
    if args.command == "ui":
        check_ui(args.directory)
    elif args.command == "vector":
        for path in args.files:
            check_vector(read(path))
    else:
        check_snapshot(read(args.file), args.business, args.mode, args.sample_rate, args.frames, not args.rejected)
    print(f"Signal {args.command} verified.")


if __name__ == "__main__":
    main()

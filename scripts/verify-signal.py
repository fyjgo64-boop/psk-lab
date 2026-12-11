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


def check_snapshot(data, business, mode, sample_rate, frames=None, valid=True):
    assert data["schema"] == "psklab-signal-snapshot-v1"
    assert (data["business"], data["mode"], data["sample_rate_hz"]) == (business, mode, sample_rate)
    assert datetime.fromisoformat(data["captured_at_utc"].replace("Z", "+00:00")).utcoffset() == timedelta(0)
    assert data["capture_id"] > 0 and data["source_captures"] > 0
    assert 0 <= data["bit_errors"] <= data["wire_bits"]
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
        if mode == "single-carrier":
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
    assert receiver["iq"] == waveforms["channel"]["iq"][16:80]
    received = list(map(iq, receiver["iq"]))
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
                            if stats["snr_db"] >= threshold)
        else:
            expected = data["modulation_order"]
        assert stats["modulation_order"] == expected


def check_ui(directory):
    def load(suffix):
        return read(directory / f"ui-{suffix}.json")

    psk = load("psk-time")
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
    assert eye["view"]["node"] == "rx-low-pass" and len(eye["view"]["traces"]) > 1
    pro = load("professional")
    check_snapshot(pro, "professional-psk", "passband-psk", 8000)
    assert pro["view"]["node"] == "decision" and pro["modulation_order"] == 4
    assert pro["decisions"][0]["sample_index"] >= 64 * 40 and pro["bit_errors"] == 0
    check_evm_view(load("professional-evm"), pro)

    before, after = load("ofdm-before"), load("ofdm-after")
    check_snapshot(after, "text-file", "adaptive-ofdm", 2e6, 1)
    assert before["capture_id"] == after["capture_id"]
    assert before["view"]["node"] == "fft-before" and after["view"]["node"] == "fft-after"
    assert before["view"]["traces"] != after["view"]["traces"]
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
    else:
        check_snapshot(read(args.file), args.business, args.mode, args.sample_rate, args.frames, not args.rejected)
    print(f"Signal {args.command} verified.")


if __name__ == "__main__":
    main()

"""Check the node exports produced by PSKLab --test-passband-dsp DIR."""
import csv
import json
import sys
import wave
from collections import defaultdict
from pathlib import Path

import numpy as np


def verify(path):
    signals = defaultdict(list)
    decisions = []
    with path.open(encoding="utf-8-sig", newline="") as fp:
        for row in csv.DictReader(fp):
            if row["domain"] not in ("time", "impulse", "decision"):
                continue
            value = complex(float(row["i"]), float(row["q"] or 0))
            if row["domain"] == "decision":
                decisions.append((float(row["x"]), value))
                continue
            if int(row["index"]) != len(signals[row["node"]]):
                raise ValueError("missing or repeated sample")
            signals[row["node"]].append(value)
    fs = int(row["fs_hz"])
    order = int(row["fir_order"])
    aligned = row["fir_path"] == "aligned"
    if fs != 8000 or row["filter_method"] != "0" or row["psk_order"] != "2":
        raise ValueError("wrong setup for the independent reference")
    if aligned and order % 2:
        raise ValueError("this reference uses an even-order aligned fixture")
    s = {key: np.array(values) for key, values in signals.items()}
    errors = {}

    def compare(key, a, b):
        if a.shape != b.shape:
            raise ValueError(f"{key} has {a.shape}, expected {b.shape}")
        diff = float(np.max(np.abs(a-b)))
        if not np.isfinite(diff) or diff > 1e-10:
            raise ValueError(f"{key} maximum discrepancy {diff}")
        errors[key] = diff

    # Evaluate the piecewise-linear design on signed bins, explicitly
    # applying the Type-II Nyquist constraint. No PSK Lab code is imported.
    w = 2*np.pi*1000/fs
    if path.stem != "telegram":
        bits = "".join(format(int(d), "04b") for d in "3199")
        compare("s", s["s"], np.repeat([2*int(b)-1 for b in bits], fs//200))
    for name, centre in (("LPF", 0), ("BPF", 1000)):
        f = np.fft.fftfreq(order+1, 1/fs)
        shape = np.clip((300-np.abs(np.abs(f)-centre))/200, 0, 1)
        shape[np.abs(f) == fs/2] = 0
        h = np.fft.ifft(shape*np.exp(-1j*np.pi*f*order/fs)).real
        compare(name, s[name], h)

    for node, name, dest in (("s", "LPF", "b"), ("d", "BPF", "e"), ("f", "LPF", "g")):
        y = np.convolve(s[node], s[name], mode="full")
        if aligned:
            y = y[order//2:order//2+len(s[node])]
        compare(dest, s[dest], y)
    compare("c", s["c"], (s["b"]*np.exp(1j*w*np.arange(len(s["b"])))).real)
    compare("d", s["d"], s["c"] + s["w"])
    gd = 0 if aligned else order/2
    compare("f", s["f"], 2*s["e"].real*np.exp(-1j*w*(np.arange(len(s["e"]))-gd)))
    if path.stem != "telegram":
        at = np.arange(16)*(fs//200) + (fs//200-1)/2 + 3*gd
        compare("sampling_in_samples", np.array([t for t,z in decisions])*fs/1000, at)
        compare("decision", np.array([z for t,z in decisions]), np.interp(at, np.arange(len(s["g"])), s["g"]))
    else:
        with wave.open(str(path.parent/"capture.wav"), "rb") as recording:
            if (recording.getframerate(),recording.getnchannels(),recording.getsampwidth()) != (fs,1,2):
                raise ValueError("wrong recording format")
            pcm = np.frombuffer(recording.readframes(recording.getnframes()), dtype="<i2")
            compare("pcm", pcm, np.rint(32000*s["d"].real/np.max(np.abs(s["d"].real))))
    return {"order": order, "mode": row["fir_path"], "lengths": {k:len(s[k]) for k in "sbcdefg"},
            "max_abs_error": errors}


if __name__ == "__main__":
    folder = Path(sys.argv[1])
    report = {name:verify(folder/f"{name}.csv") for name in ("aligned","blocked","telegram")}
    print(json.dumps(report, ensure_ascii=False, indent=2))

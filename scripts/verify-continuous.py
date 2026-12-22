"""Independent checks of psklab_continuous --evidence exports (NumPy only)."""
import csv
import json
import math
from pathlib import Path
import sys
import zlib
import numpy as np


def rows(path):
    with path.open(encoding="utf-8-sig", newline="") as fd:
        yield from csv.DictReader(fd)


def wire(text, seq):
    def encode(data):
        data += zlib.crc32(data).to_bytes(4, "little")
        a, b, c, d = np.unpackbits(np.frombuffer(data, dtype="u1")).reshape(-1, 4).T
        return np.stack((a ^ b ^ d, a ^ c ^ d, a, b ^ c ^ d, b, c, d)).ravel()
    return np.r_[encode(b"PB\x11" + bytes([seq, 2])), encode(bytes.fromhex(text))]


def spec(fs, order, width, band):
    f = np.fft.fftfreq(order+1, 1/fs)
    distance = np.abs(np.abs(f) - (1000 if band else 0))
    h = np.clip((300*width-distance)/(200*width), 0, 1)*np.exp(-1j*np.pi*f*order/fs)
    if order % 2:
        h[(order+1)//2] = 0   # Type II
    return h


def nearest(x):
    return np.sign(x)*np.floor(np.abs(x)+.5)


def quant(x, bits, scale):
    q = 1 << (bits-1)
    return np.clip(nearest(x*q/scale), -q, q-1).astype(np.int64)


def at(x, t):
    j = math.floor(t)
    phase = math.floor((t-j)*1024+.5)
    if phase in (0, 1024):
        return x[j+int(phase == 1024)]
    d = np.arange(-15, 17)-phase/1024
    w = np.sinc(d)*(.42+.5*np.cos(np.pi*d/16)+.08*np.cos(np.pi*d/8))
    return (x[j-15:j+17]@w)/sum(w)


def trace(folder, fixed):
    groups = {}
    for r in rows(folder/("fixed.csv" if fixed else "double.csv")):
        groups.setdefault(r["domain"], []).append(r)
    residual = {}

    def col(domain, key):
        return np.array([float(r[key]) for r in groups[domain]])

    def check(key, a, b, tol=2e-9):
        if np.shape(a) != np.shape(b):
            raise ValueError(key+" length")
        err = float(np.max(np.abs(a-b)))
        residual[key] = err
        if not 0 <= err <= tol:
            raise ValueError((key, err, tol))

    def fir(x, h):
        if fixed:
            products = np.convolve(quant(x, 16, 8), quant(h, 16, 1))
            return np.clip(nearest(products/32768), -32768, 32767)[:len(x)]/4096
        return np.convolve(x, h)[:len(x)]

    def convert(x):
        return quant(x, 12, 4)/512 if fixed else x

    for domain in ("tx", "rf", "bb"):
        n = np.arange(len(groups[domain]))
        check(domain+"_n", col(domain, "n"), n, 0)
        check(domain+"_seconds", col(domain, "seconds"), n/8000)
    h, bpf = [np.fft.ifft(spec(8000, 128, 1, k)).real for k in (False, True)]
    s = col("tx", "x_i")
    head = 117
    # Published 64-chip BPSK sync word. Do not copy it from the capture.
    sequence = "1101101011000001000000000100001001000111001111000011010000010110"
    pilot = np.array([1. if b=="1" else -1. for b in sequence])
    codes = [wire("3199", 0), wire("0039", 1)]
    expected = np.zeros_like(s)
    for code in codes:
        frame = np.repeat(np.r_[pilot, 2*code.astype(float)-1], 40)
        expected[head:head+len(frame)] = frame
        head += len(frame)
    check("bcd_header_crc_hamming", s, expected, 0)
    b = fir(s, h)
    check("tx_lpf", col("tx", "y_i"), b)
    phase = np.deg2rad(31)+2*np.pi*1005*np.arange(len(s))/8000
    check("tx_nco", np.exp(1j*col("tx", "phase_rad")), np.exp(1j*phase))
    c = convert(b*np.cos(phase))
    check("dac", col("tx", "aux"), c)
    n = len(groups["rf"])
    d = np.pad(c, (1, 0))[:n]+.15*np.pad(c, (4, 0))[:n]
    check("two_paths", col("rf", "x_i"), d)
    adc = convert(d)
    check("adc", col("rf", "y_i"), adc)
    e = fir(adc, bpf)
    check("rx_bpf", col("rf", "aux"), e)
    lo = np.deg2rad(-7)+2*np.pi*999*np.arange(n)/8000
    check("rx_nco", np.exp(1j*col("rf", "phase_rad")), np.exp(1j*lo))
    mix = 2*e*np.exp(-1j*(lo-2*np.pi*1000*64/8000))
    check("iq", col("bb", "x_i")+1j*col("bb", "x_q"), mix)
    g = fir(mix.real, h)+1j*fir(mix.imag, h)
    check("rx_lpf", col("bb", "y_i")+1j*col("bb", "y_q"), g)
    if [r["state"] for r in groups["event"]] != ["candidate", "tracking", "delivered"]*2:
        raise ValueError("events")
    # Find the first local peaks independently, including confirmation
    # timestamps. The receive clock starts at sample 0 in both recordings.
    scan = 63*40
    axis = np.arange(len(g))
    k = np.arange(4, 60)

    def candidates(origins):
        vectors = np.interp(np.asarray(origins)[:, None]+k*40, axis, g)*pilot[k]
        omega = np.angle((vectors[:, :-1].conj()*vectors[:, 1:]).sum(axis=1))
        omega += np.angle((vectors[:, :-8].conj()*vectors[:, 8:]).sum(axis=1)*np.exp(-8j*omega))/8
        power = (abs(vectors)**2).sum(axis=1)
        corr = abs((vectors*np.exp(-1j*omega[:, None]*k)).sum(axis=1))
        return np.where((power>56e-18) & (abs(omega)<=1.5), corr/np.sqrt(56*np.maximum(power, 1e-30)), 0)

    for ix in range(2):
        coarse = np.arange(scan, len(g), 10)
        scores = candidates(coarse-63*40)
        start = np.flatnonzero(scores>=.70)[0]
        confirm = coarse[start]+50
        best = start+scores[start:start+6].argmax()
        around = coarse[best]-63*40
        fine = around+np.arange(-20, 21)/2
        refined = candidates(fine)
        j = refined.argmax()
        if refined[j]<.75:
            raise ValueError("no local peak")
        event, locked = groups["event"][3*ix:3*ix+2]
        check("epoch_"+str(ix), np.array([coarse[start], confirm, fine[j], refined[j]]),
              np.array([float(event["n"]), float(locked["n"]), float(locked["x_i"]), float(locked["y_i"])]))
        scan = confirm+320
    times = col("decision", "n")
    raw = np.array([at(g, t) for t in times])
    check("slicer_input", col("decision", "x_i")+1j*col("decision", "x_q"), raw)
    check("wire_decisions", col("decision", "state"), np.concatenate(codes), 0)
    # Rebuild complex training gain and every subsequent PLL and timing
    # update from the detected first epoch. No payload bits enter the loops.
    for i, report in enumerate(groups["event"][1::3]):
        origin = float(report["x_i"])
        k = np.arange(4, 60)
        a = pilot[k]*np.interp(origin+k*40, np.arange(n), g)
        w = np.angle(a[:-1].conj()@a[1:])
        w += np.angle((a[:-8].conj()@a[8:])*np.exp(-8j*w))/8
        gain = np.mean(a*np.exp(-1j*k*w))
        phase = np.angle(gain)+64*w
        t = origin+64*40
        vel = 0
        series = []
        for _ in codes[i]:
            rot = np.exp(-1j*phase)
            y = at(g, t)*rot/abs(gain)
            series.append((t, y.real, y.imag, w*200/(2*np.pi)))
            sign = 1 if y.real > 0 else -1
            error = np.angle(y*sign)
            w = np.clip(w+.014*error, -1.48, 1.48)
            phase += w+.18*error
            ted = np.clip(((at(g, t+7.2)-at(g, t-7.2))*rot).real*sign/abs(gain), -1, 1)
            vel = np.clip(vel+.03*ted, -.12, .12)
            t += 40+vel+1.88*ted
        expected = np.stack([col("decision", colname) for colname in ("n", "y_i", "y_q", "aux")], axis=1)
        check("loop_"+str(i), np.array(series), expected[210*i:210*i+210], 5e-8)
    return residual


def freq(fs, order, method, width, band, h, H):
    """Off-grid measurements. Empty means that a crossing or a band is absent."""
    nfft = 32768
    f = np.fft.rfftfreq(nfft, 1/fs)
    w = 2*np.pi*f/fs
    A = np.fft.rfft(h, nfft)
    mag = np.abs(A)
    centre = 1000 if band else 0
    delta = abs(f-centre)
    rect = 1 <= method <= 3
    pb = delta <= width*(400 if rect else 100)
    sb = delta >= width*(400 if rect else 300)
    if rect:  # A discontinuous target cannot have a zero-width transition.
        sb &= ~pb
    # For the zero-phase response A, |A''(w)| <= sum |h[k]|(k-D)^2.
    # Between exact band endpoints and adjacent FFT samples the piecewise
    # linear interpolation error is bounded by M*(2*pi/nfft)^2/8.
    # Hence every absolute pass/stop extremum is bracketed even off-grid.
    centred = np.arange(len(h))-order/2
    bound = (abs(h) @ centred**2)*(2*np.pi/nfft)**2/8
    def edge(level):
        offsets = np.array([-level, level])*width+centre
        x = offsets[(offsets >= 0) & (offsets <= fs/2)]
        return abs(np.exp(-2j*np.pi*x[:, None]*centred/fs)@h)
    pass_values = np.r_[mag[pb], edge(400 if rect else 100)]
    stop_values = np.r_[mag[sb], edge(400 if rect else 300)]
    peak = np.max(pass_values)
    # The signed real zero-phase response may cross zero in the passband.
    signed = (A*np.exp(1j*w*order/2)).real[pb]
    lo = 0. if np.min(signed) < 0 < np.max(signed) else np.min(pass_values)
    hi = np.max(stop_values) if len(stop_values) else None
    idx = np.argmin(delta)
    delay = np.real(np.fft.rfft(np.arange(len(h))*h, nfft)[pb & (mag > 1e-6)] / A[pb & (mag > 1e-6)])
    if not len(delay) or np.max(abs(delay-order/2)) > 1e-6:
        raise ValueError("linear phase delay")
    linear = np.max(abs((A*np.exp(1j*w*order/2)).imag))
    if linear > 1e-9 or np.max(abs(h-h[::-1])) > 1e-11:
        raise ValueError("linear phase")
    if not method:
        obj = spec(fs, order, width, band)
        if max(np.max(abs(H-obj)), np.max(abs(H-np.fft.fft(h))),
               np.max(abs(H[1:]-np.conj(H[:0:-1]))), np.max(abs(np.fft.ifft(H)-h))) > 1e-10:
            raise ValueError("H[k] / IDFT / DFT mismatch")

    def transition(a):
        def crossing(th):
            loc = np.flatnonzero((a[:-1] >= th) & (a[1:] < th))
            if not len(loc):
                return None
            k = loc[0]
            return (k+(a[k]-th)/(a[k]-a[k+1]))*fs/nfft
        start, end = crossing(.9), crossing(.1)
        return end-start if start is not None and end is not None and end > start else None

    return [20*np.log10(peak/max(1e-15, lo)), -20*np.log10(max(1e-15, hi)) if hi is not None else None,
            transition(mag[idx::-1]) if band else None, transition(mag[idx:]), np.mean(delay), mag[-1], linear, bound]


def isi(fs, order, lpf, bpf):
    # One isolated symbol. Include the full TX and RX transients. No
    # normalization of the received waveform or Nyquist gain correction.
    s = fs//200
    b = np.convolve(np.ones(s), lpf)
    w = 2*np.pi*1000/fs
    e = np.convolve(b*np.cos(w*np.arange(len(b))), bpf)
    f = 2*e*np.exp(-1j*w*(np.arange(len(e))-order/2))
    g = np.convolve(f, lpf)
    mid = (s-1)/2+1.5*order
    vals = np.array([at(np.pad(g, 32), 32+mid+i*s).real for i in range(-int(mid/s), int(mid/s)+1)])
    main = vals[len(vals)//2]
    other = np.delete(vals, len(vals)//2)
    if abs(main) <= 1e-9:
        return [main, None, None]
    return [main, np.linalg.norm(other)/abs(main), np.sum(abs(other))/abs(main)]


def audit(folder):
    groups = {}
    for r in rows(folder/"coefficients.csv"):
        key = (int(r["fs"]), int(r["order"]), int(r["method"]), float(r["width"]), int(r["kind"]))
        groups.setdefault(key, []).append(r)
    if len(groups) != 1008:
        raise ValueError("missing FIRs")
    metrics, taps = {}, {}
    for key, group in groups.items():
        if [int(r["n"]) for r in group] != list(range(1+key[1])):
            raise ValueError("FIR index mismatch")
        h = np.array([float(r["h"]) for r in group])
        H = np.array([complex(float(r["H_real"]), float(r["H_imag"])) for r in group if r["H_real"]])
        taps[key] = h
        metrics[key] = freq(*key, h, H)
    output = list(rows(folder/"course.csv"))
    if len(output) != 528:
        raise ValueError("incomplete course experiment")
    names = ["ripple_db", "rejection_db", "lower_90_10_hz", "upper_90_10_hz", "delay_samples",
             "nyquist_gain", "phase_residual", "offgrid_abs_bound"]
    with (folder/"measurements.csv").open("w", newline="", encoding="utf-8") as fd:
        table = csv.writer(fd)
        table.writerow(list(output[0]) + [node+k for node in ("lp_", "bp_") for k in names] +
                       ["main", "isi_rms_ratio", "isi_worst_ratio", "nyquist_degenerate", "ideal_bpsk_awgn"])
        for r in output:
            key = (int(r["fs"]), int(r["order"]), int(r["method"]), float(r["width"]))
            for branch in ("linear", "sinc", "mean", "matched"):
                compared = int(r[branch+"_n"])
                errors = r[branch+"_errors"]
                if bool(compared) != bool(errors) or (errors and not 0 <= int(errors) <= compared):
                    raise ValueError("invalid erasure accounting")
            lp, bp = key+(0,), key+(1,)
            d = isi(*key[:2], taps[lp], taps[bp])
            ref = .5*math.erfc(math.sqrt(10**(float(r["eb_db"])/10)))
            table.writerow(list(r.values())+metrics[lp]+metrics[bp]+d+[int(key[0] == 2000), ref])
    trials = list(rows(folder/"trials.csv"))
    if len(trials) != 81:
        raise ValueError("incomplete Monte Carlo")
    for t in trials:
        n, b, m, e = (int(t[k] or 0) for k in ("frames", "decided", "missing", "bit_errors"))
        if bool(t["bit_errors"]) != bool(b):
            raise ValueError("an erased trial must have a blank error count")
        if b+m != n*210 or not 0 <= e <= b or bool(t["ber"]) != bool(b):
            raise ValueError("invalid BER denominator")
        if b and abs(float(t["ber"])-e/b) > 1e-12:
            raise ValueError("wrong BER")
        if bool(t["zero_upper95"]) != (bool(b) and e == 0):
            raise ValueError("undefined upper bound")
    # Interpolate a complex sinusoid at the half-sample grid and remove
    # the desired time shift before comparing gain and phase.
    with (folder/"interpolation.csv").open("w", newline="", encoding="utf-8") as fd:
        table = csv.writer(fd)
        table.writerow(["fs", "tone", "fraction", "linear_gain_db", "linear_phase_deg", "sinc_gain_db", "sinc_phase_deg"])
        for fs in (8000, 6400, 4000, 2000):
            for f in (100, 200, 300, 400):
                x = np.exp(2j*np.pi*f*np.arange(128)/fs)
                for a in (.25, .5, .75):
                    truth = np.exp(2j*np.pi*f*(64+a)/fs)
                    row = [fs, f, a]
                    for z in ((1-a)*x[64]+a*x[65], at(x, 64+a)):
                        row.extend([20*np.log10(abs(z/truth)), np.angle(z/truth, deg=True)])
                    table.writerow(row)
    return {"firs": len(groups), "course_rows": len(output), "trials": len(trials),
            "double": trace(folder, False), "fixed": trace(folder, True)}


if __name__ == "__main__":
    root = Path(sys.argv[1])
    result = audit(root)
    (root/"independent.json").write_text(json.dumps(result, indent=2)+"\n", encoding="utf8")
    print("Verified", result["firs"], "FIRs,", result["course_rows"], "course rows and", result["trials"], "trials")

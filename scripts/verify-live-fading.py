"""Audit 720p30 fading runs from PSK Lab --live without emitting URLs or media."""
import argparse
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading


def require(value, reason):
    if not value:
        raise ValueError(reason)


def check(movie, case):
    run = json.loads(Path(str(movie) + ".json").read_text(encoding="utf-8-sig"))
    radio, history, repair = (run[key] for key in ("radio", "carrier_history", "carrier_recovery"))
    errors = run["packet_errors"]
    require(run["source_kind"] == "live-url" and radio["model"] in ("rician", "rayleigh")
            and radio["speed_kmh"] > 0 and run["carrier"]["mode"] == "closed"
            and run["sample_rate_hz"] == 16e6 and run["fec"], "wrong radio profile")
    require(history["packets"] == run["packet_frames"] > 0 and history["rejected"] == errors
            and run["rf_without_rejections"] == (errors == 0)
            and 0 <= history["low_amplitude_symbols"] <= history["observed_symbols"], "RF counters")
    require(repair["deadline_ms"] == 250 and repair["retry_limit"] == 3, "recovery policy")
    if case == "exhausted":
        require(run["snr_db"] == -8 and repair["failure"] == "retry_limit"
                and repair["retries"] == 3 and repair["unrepaired_rejections"] == errors == 4
                and not (run["recovered"] or run["written"] or movie.exists() or run["playback_kept_up"])
                and run["decoded_frames"] == run["rx_bytes"] == 0, "incomplete stream accepted")
        return {"case": case, "rejections": errors, "retries": repair["retries"]}

    require(run["snr_db"] == 37 and run["written"] and run["recovered"]
            and run["playback_kept_up"] and not run["realtime_failures"], "stream or playback failed")
    require(not repair["failure"] and repair["unrepaired_rejections"] == 0
            and repair["retries"] == repair["repaired_rejections"] == errors
            and 0 <= repair["max_ms"] <= 250, "recovery mismatch")
    if case == "repaired":
        require(0 < repair["repaired_packets"] <= errors and repair["events"], "no repair exercised")
    for event in repair["events"]:
        require(1 <= event["retries"] == event["accepted"] - event["first_rejected"] <= 3
                and 0 < event["end_ms"] - event["start_ms"] <= repair["max_ms"] + 1e-6, "retry sequence")
    if case == "mobile":
        require(run["link"] == 2 and radio["model"] == "rayleigh" and radio["speed_kmh"] == 36
                and errors == 0 and 0 < run["peak_mobile_margin_db"] <= 60
                and run["radio_lookahead_packets"] == 0 and all(run["tone_counts"][4:])
                and sum(run["tone_counts"][:4]) > 0, "adaptive loading or raw delivery")
    frames = run["encoded_frames"]
    audio = run["audio"]
    require(run["requested_fps"] == 30 and run["requested_height"] == 720 and run["requested_seconds"] >= 15
            and frames >= (run["requested_seconds"] - .5) * 30
            and frames == run["decoded_frames"] == run["presented_frames"]
            and run["preview_dropped_frames"] == run["video_nonmonotonic_pts_count"] == 0, "picture delivery")
    require(audio["decoded_sample_frames"] == audio["played_sample_frames"] > 0
            and audio["decoded_pcm_sha256"] == audio["played_pcm_sha256"] != ""
            and audio["underruns"] == audio["dropped_sample_frames"] == 0, "PCM delivery")
    with movie.open("rb") as f:
        digest = hashlib.file_digest(f, "sha256").hexdigest()
    require(movie.stat().st_size == run["tx_bytes"] == run["rx_bytes"]
            and digest == run["tx_sha256"] == run["rx_sha256"], "media bytes")
    probe = subprocess.run(["ffprobe", "-v", "error", "-count_frames", "-show_streams", "-of", "json", str(movie)],
                           check=True, capture_output=True, timeout=60)
    streams = {s["codec_type"]: s for s in json.loads(probe.stdout)["streams"]}
    v = streams["video"]
    require(not probe.stderr and (v["width"], v["height"]) == (1280, 720) and int(v["nb_read_frames"]) == frames
            and streams["audio"]["codec_name"] == "opus" and int(streams["audio"]["nb_read_frames"]) > 0,
            "received Matroska decode")
    return dict(case=case, model=radio["model"], speed=radio["speed_kmh"], link=run["link"], frames=frames,
                samples=audio["played_sample_frames"], rejections=errors, repaired=repair["repaired_packets"],
                wait_ms=repair["max_ms"], p95_ms=run["packet_p95_ms"], sync_ms=audio["sync_absolute_p95_ms"],
                losses=history["losses"], low_amplitude=history["low_amplitude_symbols"])


def loopback(app, root):
    """Serve only a generated test card. No camera, room or user file is recorded."""
    app, root = app.resolve(strict=True), root.resolve()
    require(root.drive.upper() == "D:", "choose a new output folder on D:")
    root.mkdir(parents=True)
    env = dict(os.environ, TEMP=str(root), TMP=str(root), PSKLAB_LOG_DIR=str(root / "logs"),
               PSKLAB_EXPERIMENT_DIR=str(root), QT_QPA_PLATFORM="offscreen", CUDA_CACHE_DISABLE="1",
               QT_QPA_FONTDIR=str(Path(os.environ["WINDIR"]) / "Fonts"))
    fixture = root / "test.mkv"
    subprocess.run(["ffmpeg", "-v", "error", "-nostdin", "-n", "-f", "lavfi", "-i",
                    "testsrc2=size=1280x720:rate=30", "-f", "lavfi", "-i", "sine=frequency=700:sample_rate=48000",
                    "-t", "21", "-c:v", "libx264", "-preset", "ultrafast", "-b:v", "2400k",
                    "-c:a", "libopus", str(fixture)], check=True, env=env, timeout=90)

    class TestCard(BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path != "/test.mkv":
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header("Content-Type", "video/x-matroska")
            self.send_header("Content-Length", str(fixture.stat().st_size))
            self.end_headers()
            try:
                with fixture.open("rb") as stream:
                    shutil.copyfileobj(stream, self.wfile)
            except ConnectionError:
                pass  # The negative control terminates its input on purpose.

        def log_message(self, *args):
            pass

    def invoke(case, args, expected=0):
        with (root / (case + ".log")).open("xb") as log:
            proc = subprocess.run([str(app), *args], cwd=app.parent, env=env, stdout=log, stderr=log, timeout=90)
        require(proc.returncode == expected, f"{case} exited with {proc.returncode}")

    checks = []
    with ThreadingHTTPServer(("127.0.0.1", 0), TestCard) as server:
        url = f"http://127.0.0.1:{server.server_port}/test.mkv"
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            # Walking speed stretches the same fade across more coded bits,
            # exercising retransmission even with the Hamming interleaver.
            for case, speed, flags in (("exhausted", 3, ["single", "poor-channel"]),
                                       ("repaired", 1.8, ["single", "experiment", "record-private"]),
                                       ("mobile", 36, ["adaptive"])):
                out = root / (case + ".mkv")
                invoke(case, ["--live", url, str(out), "hevc", "720", "30", "20", "1400", "16",
                              "preview", "audio", "headless-audio", "psk=2", "sync=closed", "live-url",
                              "fading=rayleigh", "rf-mhz=2400", f"speed-kmh={speed}", *flags],
                       int(case == "exhausted"))
                recovery = json.loads(Path(str(out) + ".json").read_text("utf-8-sig"))["carrier_recovery"]
                if case == "exhausted":
                    # There is no control change to wake a retry early in this case.
                    require(22 <= recovery["backoff_ms"] <= 200 <= recovery["max_ms"] <= 250,
                            "last retry was not reserved for the end of the recovery window")
                elif case == "repaired":
                    events = recovery["events"]
                    require(events and all(2 <= e["backoff_ms"] <= e["end_ms"] - e["start_ms"] for e in events),
                            "missing mobile retry delay")
                else:
                    require(recovery["backoff_ms"] == 0, "unexpected idle time without rejection")
                checks.append((out, case))
            invoke("restart", ["--live-gap-ui", str(root / "restart"), url])
        finally:
            server.shutdown()
    return checks


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    test = sub.add_parser("loopback", help="run the HEVC/Opus and reconnection cases with a test card")
    test.add_argument("app", type=Path)
    test.add_argument("output", type=Path)
    evidence = sub.add_parser("verify", help="audit existing reports and receiver files")
    for name in ("repaired", "exhausted", "mobile"):
        evidence.add_argument("--" + name, required=True, type=Path, help="receiver MKV path, even if rejected")
    evidence.add_argument("other", type=Path, nargs="*")
    args = parser.parse_args()
    if args.command == "loopback":
        checks = loopback(args.app, args.output)
    else:
        checks = [(args.repaired, "repaired"), (args.exhausted, "exhausted"), (args.mobile, "mobile")]
        checks.extend((p, "other") for p in args.other)
    print(json.dumps([check(path, case) for path, case in checks], indent=2))

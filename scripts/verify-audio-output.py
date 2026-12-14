"""Exercise a real Qt audio endpoint with a synthetic source, one forced reopen and a carrier outage."""
import argparse
import json
import os
from pathlib import Path
import subprocess


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def verify(report, speaker):
    r = json.loads(report.read_text(encoding="utf-8-sig"))
    a = r["audio"]
    require(r["source_kind"] == "synthetic-capture" and not r["camera"] and r["metrics_only"]
            and not r["written"] and r["sink_muted"] and a["output_device"] == speaker
            and a["sink"] == "qt-audio-output", "Wrong source or endpoint")
    require(a["output_restarts"] == 1 and 0 < a["resubmitted_sample_frames"] <= a["sink_buffer_frames"]
            and not a["sink_error"], "No successful reopen with pending audio")
    require(a["decoded_sample_frames"] == a["played_sample_frames"] == a["sink_processed_sample_frames"]
            == 24 * 48000 and a["decoded_pcm_sha256"] == a["played_pcm_sha256"]
            and len(a["played_pcm_sha256"]) == 64 and a["sync_absolute_p95_ms"] <= 80
            and not a["silence_sample_frames"] and not a["dropped_sample_frames"], "PCM or AV mismatch")
    repair = r["carrier_recovery"]
    require(r["recovered"] and r["encoded_frames"] == r["decoded_frames"] == r["presented_frames"] == 2880
            and not r["preview_dropped_frames"] and r["packet_errors"] == repair["repaired_rejections"] > 0
            and not repair["unrepaired_rejections"] and r["carrier_history"]["state"] == "tracking",
            "120 fps preview or radio recovery failed")
    return {key: a[key] for key in ("output_device", "output_restarts", "resubmitted_sample_frames",
                                    "sink_processed_sample_frames", "sync_absolute_p95_ms", "underruns")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--speaker", required=True)
    parser.add_argument("--run", type=Path, metavar="PSKLab.exe")
    args = parser.parse_args()
    root = args.directory.resolve()
    target = root / "output.mkv"
    if args.run:
        app = args.run.resolve()
        require(app.is_file() and app.drive.upper() == "D:" and root.drive.upper() == "D:", "Use D: paths")
        require(args.speaker and not any(root.glob("output.mkv*")), "Specify a speaker and use a fresh directory")
        root.mkdir(exist_ok=True, parents=True)
        env = dict(os.environ, TMP=str(root), TEMP=str(root), QT_QPA_PLATFORM="windows",
                   PSKLAB_LOG_DIR=str(root), CUDA_CACHE_DISABLE="1")
        with (root / "output.mkv.err").open("xb") as log:
            subprocess.run([app, "--live", "synthetic", target, "hevc", "720", "120", "24", "8000", "24",
                            "adaptive", "test-capture", "test-reopen", "preview", "preview-native", "audio",
                            "av-timing", "carrier-trial", "sync=closed", "outage-ms=1500", f"speaker={args.speaker}"],
                           env=env, stderr=log, stdout=subprocess.DEVNULL, check=True, timeout=90)
    print(json.dumps(verify(root / "output.mkv.json", args.speaker), ensure_ascii=False))


if __name__ == "__main__":
    main()

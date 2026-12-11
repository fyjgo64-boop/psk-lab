"""Verify cold starts and sustained VFR on the synthetic camera and microphone path."""

import argparse
import csv
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


def expected_pts(cold):
    if cold:
        clock_us = [i * 7999600 // 241 - (14500 if i >= 32 and i % 8 == 0 else 0) for i in range(242)]
        return [min((us + 500) // 1000, 7999) for us in clock_us]
    # The existing jitter fixture admits its first picture at source frame 6.
    clock_us = [i * 1000000 // 30 - (18500 if (i + 6) % 12 == 7 else 0) for i in range(3600)]
    return [(us + 500) // 1000 for us in clock_us]


def verify_metrics(report, timing, pts, seconds, backend, cold, returncode):
    audio = report["audio"]
    stamps = report["capture_video_timestamps"]
    codec_io = report["codec_io"]
    packet_clocks = [stamps["mapped_pts"], stamps["received_pts"]]
    for stage in ("encoder_before_mux", "decoder_before_mux"):
        packet_clocks.extend((stamps[stage]["pts"], stamps[stage]["dts"]))
    sample_frames = seconds * 48000
    return {
        "passed_playback": (returncode == 0 and report["source_kind"] == "synthetic-capture"
                            and report["recovered"] and report["playback_kept_up"] and not report["stopped"]
                            and report["qt_platform"] == "offscreen" and report["backend"] == backend
                            and audio["sink"] == "paced-null"),
        "complete_pictures": all(report[key] == len(pts) for key in (
            "capture_input_frames", "capture_frames", "encoded_frames", "decoded_frames", "presented_frames")),
        "zero_picture_loss": all(report[key] == 0 for key in (
            "capture_rate_limited_frames", "capture_overwritten_frames", "capture_discarded_at_close_frames",
            "video_lost_frames", "preview_dropped_frames", "unpresented_frames")),
        "capture_window": (stamps["boundary_frames"] == 1 and not report["capture_sustained_overrate"]
                           and report["capture_video_timestamp_fallback_frames"] == 0
                           and stamps["boundary_rounded_frames"] == int(cold)
                           and abs(report["capture_input_fps"] - (30.3337 if cold else 30)) < 0.001),
        "picture_pts": (timing == pts and report["video_nonmonotonic_pts_count"] == 0
                        and all(clock["count"] == len(pts) and clock["first_us"] == pts[0] * 1000
                                and clock["last_us"] == pts[-1] * 1000
                                and all(clock[key] == 0 for key in ("missing", "backwards", "duplicates"))
                                for clock in packet_clocks)),
        "complete_pcm": all(audio[key] == sample_frames for key in (
            "capture_samples", "capture_target_samples", "decoded_sample_frames", "played_sample_frames",
            "sink_processed_sample_frames")),
        "continuous_pcm": (audio["first_pts_ms"] == 0 and audio["decoded_pcm_sha256"] == audio["played_pcm_sha256"]
                           and bool(audio["decoded_pcm_sha256"]) and not audio["sink_error"]
                           and all(audio[key] == 0 for key in (
                               "underruns", "silence_sample_frames", "dropped_sample_frames",
                               "missing_timestamp_samples", "overlap_timestamp_samples"))),
        "communication": (report["packet_errors"] == report["wire_errors"] == 0
                          and report["packet_frames"] == report["submitted_packet_frames"] > 0
                          and report["tx_sha256"] == report["rx_sha256"] and bool(report["tx_sha256"])
                          and report["packet_p95_ms"] <= 250 and audio["sync_absolute_p95_ms"] <= 80),
        "clean_pipe_close": (codec_io["capture_sealed"] and codec_io["encoder_input_close_requested"]
                             and codec_io["decoder_input_close_requested"]
                             and codec_io["encoder_exit_code"] == codec_io["decoder_exit_code"] == 0
                             and codec_io["encoder_input_pending_bytes"] == codec_io["decoder_input_pending_bytes"] == 0
                             and codec_io["encoder_input_accepted_bytes"] == codec_io["encoder_input_written_bytes"] > 0
                             and codec_io["decoder_input_written_bytes"] == report["rx_bytes"]),
    }


def verify_file(directory, target, seconds, codec, pts, pcm_frames, ffprobe, ffmpeg):
    validator = Path(__file__).with_name("verify-av.py")
    with (directory / "independent-verification.log").open("wb") as log:
        result = subprocess.run([sys.executable, str(validator), str(target), str(seconds), "640", "360", "30",
                                 codec, "capture", "--ffmpeg", ffmpeg, "--ffprobe", ffprobe],
                                stdout=log, stderr=log, timeout=60)
    probe = subprocess.run([ffprobe, "-v", "error", "-select_streams", "v:0", "-show_packets", "-show_entries",
                            "packet=pts,dts", "-of", "json", str(target)], capture_output=True, check=True, timeout=30)
    packets = json.loads(probe.stdout)["packets"]
    write_json(directory / "ffprobe-video-packets.json", packets)
    independent = json.loads(Path(str(target) + ".verify.json").read_text(encoding="utf-8"))
    return {"independent_av": result.returncode == 0 and independent.get("independent_pcm_samples") == pcm_frames,
            "packet_pts_and_dts": packets == [{"pts": t, "dts": t} for t in pts]}


def verify_microphone(audio, seconds, gap_ms):
    device, fifo = audio["capture_input"], audio["capture_fifo"]
    rate = audio["capture_rate_hz"]
    frames = seconds * rate
    source_format, channels = ("int16", 1) if gap_ms == 605 else ("float32", 2)
    bytes_per_sample = 2 if source_format == "int16" else 4
    # The first/last hardware period on either side of a service pause may be partial.
    burst_floor = rate * (gap_ms - 50) // 1000
    return {
        "microphone_replay": (device["source"] == "synthetic-microphone-device" and rate == 48000
                              and device["sample_format"] == source_format and audio["capture_channels"] == channels
                              and device["reads"]["max_step_us"] >= gap_ms * 1000 - 1000
                              and device["ready_read"]["max_step_us"] == device["reads"]["max_step_us"]
                              and device["buffer_frames"] >= device["peak_available_frames"] >= burst_floor
                              and device["max_read_frames"] >= burst_floor and fifo["peak_frames"] >= burst_floor),
        "capture_boundary_accounting": (not audio["capture_failure_reason"]
                                        and device["bytes_read"] == device["frames_read"] * channels * bytes_per_sample
                                        and device["frames_read"] == fifo["submitted_frames"]
                                        and fifo["submitted_frames"] == frames + audio["capture_warmup_discarded_samples"]
                                        + audio["capture_head_trimmed_samples"] + audio["capture_tail_trimmed_samples"]
                                        and all(fifo[key] == frames for key in (
                                            "admitted_frames", "dequeued_frames", "encoder_accepted_frames"))
                                        and fifo["peak_frames"] <= fifo["limit_frames"]
                                        and all(device[key] == 0 for key in (
                                            "overrun_events", "known_lost_frames", "partial_frame_bytes", "qt_error"))
                                        and fifo["rejected_frames"] == fifo["discarded_at_close_frames"] == 0
                                        and audio["first_pcm_queue_overflow_pts_ms"] == -1),
    }


def run_case(directory, app, backend, cold, env, ffprobe, ffmpeg, codec="hevc", gap_ms=0):
    print(f"Running {directory.name}", flush=True)
    directory.mkdir()
    target = directory / "capture.mkv"
    seconds = 8 if cold else 120
    pts = expected_pts(cold)
    command = ["--live", "synthetic", str(target), codec, "360", "30", str(seconds), "900", "4", "preview", "fixed",
               "test-capture", "audio", "headless-audio", "av-timing", "capture-cadence" if cold else "capture-jitter"]
    if backend == "CUDA":
        command.append("cuda")
    if cold:
        command.append("metrics-only")
    if gap_ms:
        command.append(f"capture-mic-gap={gap_ms}")
    case_env = {**env, "TEMP": str(directory), "TMP": str(directory)}
    record = {"case": directory.name, "backend": backend, "codec": codec, "duration_s": seconds,
              "expected_video_frames": len(pts), "expected_pcm_frames": seconds * 48000, "source_service_gap_ms": gap_ms,
              "app": str(app), "args": command}
    try:
        with app.open("rb") as binary:
            record["binary_sha256"] = hashlib.file_digest(binary, "sha256").hexdigest()
        with (directory / "stdout.txt").open("wb") as out, (directory / "stderr.txt").open("wb") as err:
            with tempfile.TemporaryDirectory(prefix="app-", dir=directory) as app_copy:
                executable = app
                if cold:
                    executable = Path(app_copy) / app.name
                    shutil.copyfile(app, executable)
                    cache = executable.parent / "results" / ".cuda-codec-cache"
                    record["cuda_cache_files_before"] = sum(p.is_file() for p in cache.rglob("*"))
                process = subprocess.run([str(executable), *command], cwd=directory, env=case_env,
                                         stdout=out, stderr=err, timeout=seconds + 35, creationflags=subprocess.CREATE_NO_WINDOW)
                record["exit_code"] = process.returncode
                if cold:
                    record["cuda_cache_files_after"] = sum(p.is_file() for p in cache.rglob("*"))
        report = json.loads(Path(str(target) + ".json").read_text(encoding="utf-8"))
        with Path(str(target) + ".av-timing.csv").open(newline="", encoding="utf-8") as source:
            timing = [int(row["video_pts_ms"]) for row in csv.DictReader(source)]
        checks = verify_metrics(report, timing, pts, seconds, backend, cold, process.returncode)
        if gap_ms:
            audio = report["audio"]
            checks.update(verify_microphone(audio, seconds, gap_ms))
            record.update(input_read_gap_us=audio["capture_input"]["reads"]["max_step_us"],
                          input_ring_peak_frames=audio["capture_input"]["peak_available_frames"],
                          input_fifo_peak_frames=audio["capture_fifo"]["peak_frames"])
        record.update(checks=checks, first_picture_ms=report["first_bytes_to_first_picture_ms"],
                      pcm_queue_peak_frames=report["audio"]["pcm_queue_peak_frames"], video_last_pts_ms=report["video_last_pts_ms"],
                      packet_p95_ms=report["packet_p95_ms"], audio_video_p95_ms=report["audio"]["sync_absolute_p95_ms"])
        checks["output_scope"] = ((report["metrics_only"] and not report["written"] and not target.exists()
                                   and not Path(str(target) + ".png").exists()) if cold else
                                  (report["written"] and target.is_file()))
        if cold:
            checks["cold_cache"] = record["cuda_cache_files_before"] == 0
        elif checks["output_scope"]:
            checks.update(verify_file(directory, target, seconds, codec, pts, seconds * 48000, ffprobe, ffmpeg))
        record["passed"] = all(checks.values())
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as error:
        record.update(passed=False, error=str(error))
    finally:
        target.unlink(missing_ok=True)
        Path(str(target) + ".png").unlink(missing_ok=True)
    write_json(directory / "verification.json", record)
    print(f"{directory.name} passed={record['passed']}", flush=True)
    return record


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cpu-app", type=Path, required=True)
    parser.add_argument("--cuda-app", type=Path, required=True)
    parser.add_argument("--qt-bin", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--phase", choices=("all", "cold", "sustained"), default="all")
    parser.add_argument("--microphone-stress", action="store_true", help="replay bounded microphone service pauses")
    args = parser.parse_args()
    apps = {"CPU": args.cpu_app.resolve(strict=True), "CUDA": args.cuda_app.resolve(strict=True)}
    ffprobe, ffmpeg = shutil.which("ffprobe.exe"), shutil.which("ffmpeg.exe")
    if not (ffprobe and ffmpeg):
        parser.error("ffprobe and ffmpeg must be on PATH")
    output = args.output.resolve()
    if output.drive.upper() != "D:":
        parser.error("Keep verification output on D:")
    output.mkdir(parents=True)
    env = {**os.environ, "PATH": str(args.qt_bin.resolve(strict=True)) + os.pathsep + os.environ["PATH"],
           "QT_QPA_PLATFORM": "offscreen", "QT_FORCE_STDERR_LOGGING": "1",
           "QT_QPA_FONTDIR": str(Path(os.environ["WINDIR"]) / "Fonts")}
    env.pop("FFREPORT", None)

    cases = []
    if args.microphone_stress:
        if args.phase != "sustained":
            for backend, app in apps.items():
                cases.extend((f"mic-{backend.lower()}-{gap}ms-cold", app, backend, True, "hevc", gap)
                             for gap in (605, 1094))
        if args.phase != "cold":
            for (backend, app), gap in zip(apps.items(), (1094, 605)):
                cases.append((f"mic-{backend.lower()}-{gap}ms-120s", app, backend, False, "hevc", gap))
    elif args.phase != "sustained":
        for backend, app in apps.items():
            cases.extend((f"cold-{backend.lower()}-{i}", app, backend, True, "hevc", 0) for i in range(1, 4))
        cases.append(("cold-cuda-av1", apps["CUDA"], "CUDA", True, "av1", 0))
    if not args.microphone_stress and args.phase != "cold":
        cases.extend((f"jitter-{backend.lower()}-120s", app, backend, False, "hevc", 0) for backend, app in apps.items())
    records = []
    for name, app, backend, cold, codec, gap in cases:
        records.append(run_case(output / name, app, backend, cold, env, ffprobe, ffmpeg, codec, gap))
        write_json(output / "summary.json", records)
    return 0 if all(record["passed"] for record in records) else 1


if __name__ == "__main__":
    raise SystemExit(main())

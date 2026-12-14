"""Run or audit physical camera PLL trials. No microphone samples or pictures in the summary."""
import argparse
import csv
import json
import os
from pathlib import Path
import subprocess
from datetime import datetime


PRESETS = {
    "360p30": (360, 30, 900, 4),
    "720p60": (720, 60, 1800, 8),
    "1080p60": (1080, 60, 3500, 8),
    "2160p60": (2160, 60, 6500, 16),
    "2160p120": (2160, 120, 8000, 24),
}
MODES = ("closed", "open", "ideal")


def require(condition, reason):
    if not condition:
        raise ValueError(reason)


def trial(app, target, camera, mic, speaker, preset, mode, duration, outage):
    require(app.is_file() and app.drive.upper() == "D:" and target.drive.upper() == "D:",
            "Use a D: build and output directory")
    require(camera and camera != "default" and mic, "Specify both devices explicitly")
    require(not any(target.parent.glob(target.name + "*")), "Use a fresh output path")
    height, fps, kbps, rate = PRESETS[preset]
    env = dict(os.environ, TMP=str(target.parent), TEMP=str(target.parent), QT_QPA_PLATFORM="windows",
               PSKLAB_LOG_DIR=str(target.parent), CUDA_CACHE_DISABLE="1")
    cmd = [app, "--live", camera, target, "hevc", height, fps, duration, kbps, rate, "adaptive",
           "camera", "preview", "preview-native", "audio", "av-timing", "carrier-trial",
           f"sync={mode}", f"outage-ms={outage}", f"mic={mic}", f"speaker={speaker}"]
    print(datetime.now().isoformat(timespec="seconds"), camera, target.stem, "starting", flush=True)
    with Path(str(target) + ".err").open("xb") as log:
        run = subprocess.run(list(map(str, cmd)), env=env, stderr=log, stdout=subprocess.DEVNULL,
                             timeout=duration + 90)
    require(run.returncode == 0, f"Application exit {run.returncode}, inspect local JSON and stderr")


def audit_timing(target, run, restored_ms):
    last_pts = last_submit = last_clock = -1
    count = 0
    worst = worst_near = 0
    with Path(str(target) + ".av-timing.csv").open(encoding="utf-8-sig", newline="") as stream:
        for row in csv.DictReader(stream):
            pts, submit, clock, skew = (int(row[key]) for key in
                                        ("video_pts_ms", "submit_elapsed_us", "audio_clock_us", "abs_skew_us"))
            require(pts > last_pts and submit >= last_submit and clock >= last_clock
                    and abs(pts * 1000 - clock) == skew, f"AV order or skew at frame {count}")
            if not count:
                origin = submit
                require(pts == run["video_first_pts_ms"], "Missing first picture")
            else:
                gap = submit - last_submit
                worst = max(worst, gap)
                # Intersect the entire display gap with the impairment and recovery window.
                if submit - origin >= (restored_ms - 2000) * 1000 and last_submit - origin <= (restored_ms + 2500) * 1000:
                    worst_near = max(worst_near, gap)
            last_pts, last_submit, last_clock = pts, submit, clock
            count += 1
    require(count == run["presented_frames"] and last_pts == run["video_last_pts_ms"], "Incomplete AV timeline")
    return round(worst / 1000, 1), round(worst_near / 1000, 1)


def audit(target, camera, mic, speaker, preset, mode, duration, outage):
    r = json.loads(Path(str(target) + ".json").read_text(encoding="utf-8-sig"))
    height, fps, kbps, rate = PRESETS[preset]
    a, hist, changes = r["audio"], r["carrier_history"], r["link_changes"]
    require(r["source_kind"] == "qt-camera" and r["camera"] and r["camera_name"] == camera
            and a["microphone"] == mic and a["output_device"] == speaker
            and a["sink"] == "qt-audio-output" and r["sink_muted"]
            and r["qt_platform"] == "windows" and r["metrics_only"] and not r["written"]
            and not target.exists(), "Device, audio output or privacy")
    require((r["camera_preset_height"], r["camera_preset_fps"], r["requested_video_kbps"]) == (height, fps, kbps)
            and r["requested_seconds"] == duration and r["wall_ms"] >= 1000 * duration
            and r["capture_device_window_ms"] >= 1000 * duration - 50
            and r["media_duration_us"] >= duration * 1000000 - 50000, "Wrong preset or short run")
    require(r["recovered"] and r["encoder_ok"] and r["decoder_ok"] and not r["stopped"]
            and r["tx_bytes"] == r["rx_bytes"] > 0 and len(r["tx_sha256"]) == 64
            and r["tx_sha256"] == r["rx_sha256"], "End-to-end integrity")
    native, renderer = r["preview_decoder"], r["preview_renderer"]
    require(r["preview_mode"] == "native" and not r["preview_error"] and not r["capture_error"]
            and not renderer["dxgi_occluded_calls"] and not renderer["frames_skipped_while_hidden"]
            and r["capture_input_width"] == native["native_width"] and r["capture_input_height"]
            == r["requested_height"] == native["native_height"], "Camera/native preview format or occlusion")
    frames = r["encoded_frames"]
    require(frames == r["capture_frames"] == r["capture_input_frames"] == r["decoded_frames"]
            == native["gpu_full_resolution_handoffs"] == r["presented_frames"]
            == renderer["dxgi_accepted_calls"] == a["sync_samples"] > 0 and not r["preview_dropped_frames"]
            and not r["capture_overwritten_frames"] and not r["capture_rate_limited_frames"]
            and not r["video_nonmonotonic_pts_count"], "Video loss or reorder")
    samples = a["decoded_sample_frames"]
    capture, fifo = a["capture_input"], a["capture_fifo"]
    require(capture["source"] == "qt-audio-source" and not capture["known_lost_frames"]
            and not capture["overrun_events"] and not capture["qt_error"] and not fifo["rejected_frames"]
            and fifo["admitted_frames"] == fifo["dequeued_frames"] == fifo["encoder_accepted_frames"]
            == a["capture_samples"], "Microphone overrun or capture loss")
    require(not a["sink_error"] and samples == a["played_sample_frames"] == a["sink_processed_sample_frames"]
            == duration * a["sample_rate_hz"] and a["capture_samples"] == a["capture_target_samples"]
            and a["decoded_pcm_sha256"] == a["played_pcm_sha256"] and len(a["played_pcm_sha256"]) == 64
            and not any(a[k] for k in ("silence_sample_frames", "dropped_sample_frames",
                                      "missing_timestamp_samples", "overlap_timestamp_samples"))
            and a["sync_absolute_p95_ms"] <= 80, "PCM count, digest, time gap or AV skew")
    require(r["packet_frames"] == hist["packets"] > 0 and r["packet_errors"] == hist["rejected"], "RF counters")
    is_open = mode == "open"
    phase = 0 if is_open else 35
    hz, jump = (1, .2) if is_open else (12000, 65)
    expected = [(0, 0, 0), (hz, phase, 0), (hz, phase, jump), (-1 if is_open else -6500, phase, -jump),
                (.75 * rate * 1e6 / 80, phase, 65), (0 if is_open else hz, phase, 0)]
    if not is_open:
        expected.append((0, 0, 0))
    require(len(changes) == len(expected) and changes[0]["first_packet"] == 0, "Missing radio updates")
    previous = -1
    for c, expected_values in zip(changes, expected):
        carrier = c["carrier"]
        require(previous < c["first_packet"] < hist["packets"] and c["sample_rate_hz"] == rate * 1e6
                and c["snr_db"] == 37 and c["fec"] and c["link"] == 2 and carrier["mode"] == mode
                and (carrier["offset_hz"], carrier["phase_deg"], carrier["step_deg"]) == expected_values,
                "Stimulus or modem mismatch")
        previous = c["first_packet"]
    timeline = r["carrier_trial"]
    require(sorted(set(s["stage"] for s in timeline)) == list(range(7)), "Missing trial stage")
    for before, after in zip(timeline, timeline[1:]):
        require(all(after[k] >= before[k] for k in ("ms", "stage", "video", "processed", "pcm", "nonzero")),
                "Playback counters went backwards")
    start = next(s for s in timeline if s["stage"] == 4)
    restore = next(s for s in timeline if s["stage"] == 5)
    require(abs(restore["ms"] - start["ms"] - outage) <= 100, "Stimulus duration")
    fix = r.get("carrier_recovery", {})
    bad, good = changes[4]["first_packet"], changes[5]["first_packet"]
    video_boundary = restore["video"]
    audio_boundary = restore["processed"]
    evidence = "ideal"
    if mode == "ideal":
        require(hist["state"] == "ideal" and not hist["rejected"] and not fix.get("retries", 0), "Ideal link errors")
    else:
        require(fix["repaired_packets"] > 0 and fix["repaired_rejections"] == fix["retries"]
                == hist["rejected"] > 0 and not fix["unrepaired_rejections"]
                and "crc" in r["realtime_failures"] and not r["playback_kept_up"], "Repair accounting")
        events = fix.get("cross_revision_events", fix["events"])
        event = next((e for e in events if e["first_rejected"] < good <= e["accepted"]), None)
        require(event and event["bytes"] > 0 and event["end_ms"] >= changes[5]["wall_ms"]
                and event["start_ms"] <= changes[5]["wall_ms"]
                and event["accepted"] - event["first_rejected"] <= hist["rejected"], "Missing repair boundary")
        if "cross_revision_events" in fix:
            require(event["rejected_revision"] < event["accepted_revision"], "No cross-revision ACK")
        video_boundary = max(video_boundary, event["decoded_frames"])
        audio_boundary = max(audio_boundary, event["decoded_pcm"])
        evidence = "cross-revision" if "cross_revision_events" in fix else "repair-event"
    if mode == "closed":
        events = [(e["state"], e["packet"]) for e in hist["events"]]
        require(hist["state"] == "tracking" and hist["losses"] == hist["relocks"] > 0
                and any(state == "lost" and bad <= packet < good for state, packet in events)
                and ("relocked", event["accepted"]) in events and ("tracking", event["accepted"]) in events,
                "No measured loss, reacquisition and tracking at the outage")
    else:
        require(not hist["locked_packets"] and not hist["losses"] and not hist["relocks"]
                and hist["state"] == mode, "Bypassed loop reported a lock")
    # The prefill may continue to play during a short fade. Cross the *decoder*
    # boundary and check newly written signal as well as hardware consumption.
    resumed = next((s for s in timeline if s["stage"] == 5 and s["packets"] > good
                    and s["decoded"] > video_boundary and s["video"] > video_boundary
                    and s["processed"] > audio_boundary and s["nonzero"] > restore["nonzero"]), None)
    require(resumed and resumed["ms"] - restore["ms"] < 2500
            and timeline[-1]["video"] == frames and timeline[-1]["processed"] == samples
            and timeline[-1]["nonzero"] > resumed["nonzero"], "No sustained post-repair AV")
    gap, near = audit_timing(target, r, restore["ms"])
    return dict(camera=camera, mode=mode, preset=preset, seconds=duration, outage_ms=outage,
                captured=f'{native["native_width"]}x{native["native_height"]}', fps=round(r["capture_input_fps"], 3),
                camera_gap_ms=round(r["capture_input_gap_max_ms"], 1), device_ms=r["capture_device_window_ms"],
                video_frames=frames, pcm_frames=samples, packets=hist["packets"], rejected=hist["rejected"],
                repaired_packets=fix.get("repaired_packets", 0), retried=fix.get("retries", 0),
                evidence=evidence, losses=hist["losses"], relocks=hist["relocks"], offset_hz=changes[4]["carrier"]["offset_hz"],
                offset_packet=bad, return_packet=good, observed_outage_ms=restore["ms"] - start["ms"],
                repaired_from=event["first_rejected"] if mode != "ideal" else None,
                accepted_at=event["accepted"] if mode != "ideal" else None,
                packet_p95_ms=r["packet_p95_ms"], rx_queue_peak_bytes=fix.get("receiver_queue_peak_bytes", 0),
                repair_ms=round(fix.get("max_ms", 0), 1), av_progress_ms=resumed["ms"] - restore["ms"],
                gap_near_ms=near, gap_full_ms=gap, underruns=a["underruns"],
                max_underrun_ms=round(a["max_underrun_ms"], 1), av_p95_ms=a["sync_absolute_p95_ms"],
                strict_realtime=r["playback_kept_up"], failures=r["realtime_failures"])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("--camera", required=True)
    parser.add_argument("--mic", required=True)
    parser.add_argument("--speaker", required=True, help="Pin the sink independently of OS default changes")
    parser.add_argument("--run", type=Path, metavar="PSKLab.exe", help="Also open these devices and run new tests")
    parser.add_argument("--stress", action="store_true", help="Additional prolonged interruption, short trial only")
    parser.add_argument("--preset", nargs="+", choices=PRESETS, default=list(PRESETS))
    parser.add_argument("--mode", nargs="+", choices=MODES)
    parser.add_argument("--summary", type=Path, help="Write sanitized JSON only when every selected case passes")
    args = parser.parse_args()
    modes = args.mode or (MODES[:2] if args.stress else MODES)
    duration, outage = (24, 1500) if args.stress else (305, 180)
    root = args.directory.resolve()
    if args.run:
        require(root.drive.upper() == "D:", "Live test output must be on D:")
        root.mkdir(exist_ok=True, parents=True)
    results = []
    failed = []
    for mode in modes:
        for preset in args.preset:
            target = root / f"{mode}-{preset}.mkv"
            try:
                if args.run:
                    trial(args.run.resolve(), target, args.camera, args.mic, args.speaker, preset, mode, duration, outage)
                row = audit(target, args.camera, args.mic, args.speaker, preset, mode, duration, outage)
                results.append(row)
                print(target.stem, "OK", row["captured"], row["fps"], row["video_frames"], row["pcm_frames"],
                      "rejections", row["rejected"], "AV progress ms", row["av_progress_ms"],
                      "underruns", row["underruns"], flush=True)
            except (ValueError, KeyError, OSError, subprocess.TimeoutExpired) as exc:
                print(target.stem, "FAILED", exc, flush=True)
                failed.append(target.stem)
    if failed:
        raise SystemExit("Failed cases " + ", ".join(failed))
    if args.summary:
        args.summary.write_text(json.dumps(results, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()

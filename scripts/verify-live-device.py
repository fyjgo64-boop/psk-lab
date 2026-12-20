"""Exercise real Windows playback and audit RF, decoder, DXGI and audio clocks."""
import argparse
import csv
from datetime import datetime
import itertools
import json
import os
from pathlib import Path
import subprocess
import time


PROFILES = tuple(itertools.product(("single", "adaptive"), ("rayleigh", "rician"), (3, 36)))


def require(ok, detail):
    if not ok:
        raise ValueError(detail)


def records(path):
    with path.open(encoding="utf-8-sig", newline="") as f:
        yield from csv.DictReader(f)


def video_clock(target, run, restored, boundary, presentmon=False, write=False):
    """Reconcile every submit with the decoder and the sound device, by index and PTS."""
    trace = target.with_suffix(".native.csv")
    frames = run["presented_frames"]
    renderer = run["preview_renderer"]
    frequency = renderer["qpc_frequency"]
    times = records(Path(str(target) + ".av-timing.csv"))
    decode = records(Path(str(trace) + ".decode.csv"))
    submit = list(records(trace))
    last_pts = last_clock = last_qpc = -1
    gaps, nearby = [], []
    counts = {}
    for i, (a, d, v) in enumerate(itertools.zip_longest(times, decode, submit)):
        require(a and d and v, "incomplete per-frame evidence")
        pts, clock, skew = (int(a[k]) for k in ("video_pts_ms", "audio_clock_us", "abs_skew_us"))
        require(int(v["video_index"]) == int(d["video_index"]) == i
                and int(v["video_pts_ms"]) == int(d["video_pts_ms"]) == pts > last_pts
                and clock >= last_clock and abs(pts * 1000 - clock) == skew, f"PTS or clock at {i}")
        mapped, handed, qpc = (int(v[k]) for k in ("nvdec_mapped_qpc", "gpu_handoff_qpc", "present_call_qpc"))
        count = int(v["present_count"])
        require(mapped == int(d["nvdec_mapped_qpc"]) and handed == int(d["gpu_handoff_qpc"])
                and 0 < mapped <= handed <= qpc <= int(v["present_return_qpc"])
                and qpc > last_qpc and int(v["dxgi_status"]) == 0 and count not in counts,
                f"GPU handoff or present at {i}")
        counts[count] = i + 1
        if i == 0:
            first = qpc
            require(pts == run["video_first_pts_ms"], "missing first picture")
        else:
            gap = (qpc - last_qpc) * 1000 / frequency
            gaps.append(gap)
            if (qpc - first) * 1000 / frequency >= restored - 2000 and (
                    last_qpc - first) * 1000 / frequency <= restored + 2500:
                nearby.append(gap)
        last_pts, last_clock, last_qpc = pts, clock, qpc
    require(len(counts) == frames and last_pts == run["video_last_pts_ms"] and nearby, "incomplete trace")
    # DWM statistics can skip intermediate presents. Never equate their count to physical scans.
    seen = {int(row["present_count"]) for row in records(Path(str(trace) + ".dxgi.csv"))}
    require(seen <= counts.keys(), "invalid DXGI presentation statistics")
    observed, extra = seen, {}
    if presentmon:
        from live_presentmon import evidence
        require(renderer.get("desktop_stamp"), "missing diagnostic desktop stamp")
        extra, observed = evidence(target, submit, seen, frequency, write)
    first_new = min((counts[c] for c in observed if counts[c] > boundary), default=None)
    require(first_new is not None, "no post-repair present observed")
    return (dict(window_s=round((last_qpc-first)/frequency, 3), dxgi_observed=len(seen),
                 gap_ms=round(max(gaps), 2), gap_near_ms=round(max(nearby), 2), **extra), first_new)


def new_signal_frame(seq, boundary):
    """Upper bound on the first nonzero sample index past the old PCM queue (1-based)."""
    for left, right in zip(seq, seq[1:]):
        written = right["pcm"] - left["pcm"]
        signal = right["nonzero"] - left["nonzero"]
        require(0 <= signal <= written, "impossible PCM signal count")
        # All samples up to the boundary could have been nonzero. Even if
        # the remainder were packed at the very end, one must play by here.
        new = signal - max(0, boundary - left["pcm"])
        if new > 0:
            return right["pcm"] - new + 1
    raise ValueError("no new nonzero audio after recovery")


def audit(target, minimum_s=300, presentmon=False, write=False):
    run = json.loads(Path(str(target) + ".json").read_text("utf-8-sig"))
    a, hist = run["audio"], run["carrier_history"]
    native, renderer = run["preview_decoder"], run["preview_renderer"]
    require(run["source_kind"] == "live-url" and run["bilibili_room_id"] == "8178490"
            and run["bilibili_stream_format"] and run["qt_platform"] == "windows"
            and run["metrics_only"] and not run["written"] and not target.exists(), "room, platform or privacy")
    require(run["requested_seconds"] >= minimum_s and run["requested_height"] == 720 and run["requested_fps"] == 30
            and run["requested_video_kbps"] == 1400 and run["codec"] == "HEVC"
            and not run["stopped"] and run["encoder_ok"] and run["decoder_ok"]
            and run["recovered"] and run["tx_bytes"] == run["rx_bytes"] > 0
            and run["tx_sha256"] == run["rx_sha256"] and len(run["tx_sha256"]) == 64, "duration or media integrity")
    require(run["preview_mode"] == "native" and not run["preview_error"] and not run["preview_fallback_reason"]
            and (native["native_width"], native["native_height"]) == (1280, 720)
            and (renderer["target_width"], renderer["target_height"]) == (960, 540)
            and native["full_frame_host_copies"] == 0 and renderer["dxgi_occluded_calls"] == 0
            and renderer["frames_skipped_while_hidden"] == 0, "native 720p or window visibility")
    frames = run["encoded_frames"]
    require(frames == run["decoded_frames"] == run["presented_frames"] == native["gpu_full_resolution_handoffs"]
            == renderer["dxgi_accepted_calls"] == a["sync_samples"] > 0 and not run["preview_dropped_frames"]
            and not run["video_nonmonotonic_pts_count"], "frame loss or reorder")
    samples = a["decoded_sample_frames"]
    require(a["sink"] == "qt-audio-output" and a["output_device"] and not run["sink_muted"]
            and not a["sink_error"] and a["sample_rate_hz"] == 48000 and a["channels"] == 2
            and samples == a["played_sample_frames"] == a["sink_processed_sample_frames"] >= 48000 * minimum_s
            and a["decoded_pcm_sha256"] == a["played_pcm_sha256"] != ""
            and not any(a[k] for k in ("silence_sample_frames", "dropped_sample_frames", "missing_timestamp_samples",
                                       "overlap_timestamp_samples")), "device output or PCM integrity")
    mode = {0: "single", 2: "adaptive"}[run["link"]]
    radio = run["radio"]
    profile = (mode, radio["model"], radio["speed_kmh"])
    require(profile in PROFILES and radio["carrier_mhz"] == 2400 and radio["k_db"] == 8 and run["psk_order"] == 2
            and run["seed"] == 3199 and run["snr_db"] == 37 and run["fec"], "radio profile")
    if mode == "adaptive":
        require(run["peak_mobile_margin_db"] > 0 and sum(v > 0 for v in run["tone_counts"]) > 1,
                "missing adaptive subcarrier loading")
    changes = run["link_changes"]
    require(len(changes) == 7 and [c["revision"] for c in changes] == list(range(7)), "missing revision")
    for c, snr, hz, jump in zip(changes, (37, 32, 34, 37, -8, 37, 37), (0, 12000, 12000, -6500, 150000, 12000, 0),
                                (0, 0, 65, -65, 65, 0, 0)):
        require(c["snr_db"] == snr and c["sample_rate_hz"] == 16e6 and c["fec"] and c["link"] == run["link"]
                and c["radio"]["model"] == profile[1] and c["radio"]["speed_kmh"] == profile[2]
                and c["radio"]["carrier_mhz"] == 2400 and c["radio"]["k_db"] == 8 and c["echo_gain"] == 0
                and c["carrier"]["mode"] == "closed" and c["carrier"]["offset_hz"] == hz
                and c["carrier"]["phase_deg"] == (35 if 1 <= c["revision"] <= 5 else 0)
                and c["carrier"]["step_deg"] == jump, "unexpected on-air parameters")
    require(all(x["first_packet"] < y["first_packet"] and x["wall_ms"] < y["wall_ms"]
                and x["backoff_ms"] <= y["backoff_ms"]
                for x, y in zip(changes, changes[1:])), "configuration order")
    require(all(abs(c["radio"]["start_s"] * 1000 - c["air_ms"] - c["backoff_ms"]) < 1e-6
                for c in changes), "mobile channel stopped during backoff")
    seq = run["carrier_trial"]
    require(sorted({s["stage"] for s in seq}) == list(range(7)) and
            all(x[k] <= y[k] for x, y in zip(seq, seq[1:]) for k in
                ("stage", "ms", "processed", "pcm", "nonzero", "video", "packets", "lost", "relocked")),
            "trial clock or counter reversed")
    begin = next(s for s in seq if s["stage"] == 4)
    restored = next(s for s in seq if s["stage"] == 5)
    bad, good = changes[4:6]
    require(100 <= restored["ms"] - begin["ms"] < 250 and
            good["lost"] > bad["lost"] and good["rejected"] > bad["rejected"]
            and good["lost"] > good["relocked"] and seq[-1]["relocked"] > good["relocked"],
            "no measured loss and relock across the outage")
    fix = run["carrier_recovery"]
    event = next((e for e in fix["cross_revision_events"]
                  if e["rejected_revision"] == 4 and e["accepted_revision"] == 5), None)
    require(event, "no rejected payload repaired after restoring the channel")
    require(0 < event["backoff_ms"] <= event["end_ms"] - event["start_ms"]
            and abs(good["backoff_ms"] - bad["backoff_ms"] - event["backoff_ms"]) < 1e-6,
            "missing channel evolution during the outage")
    require(bad["first_packet"] <= event["first_rejected"] < good["first_packet"] == event["accepted"]
            and 0 < event["retries"] <= fix["retry_limit"] == 3 and not fix["failure"]
            and hist["packets"] == run["packet_frames"] and run["packet_errors"] == hist["rejected"]
            == fix["repaired_rejections"] == fix["retries"] > 0 and not fix["unrepaired_rejections"]
            and fix["max_ms"] <= fix["deadline_ms"] == 250, "ordered recovery")
    # Playing the warm buffer alone cannot pass. Require new signal beyond the
    # last decoded audio frame and a newly decoded picture on the actual window.
    video = max(good["decoded_frames"], event["decoded_frames"])
    pcm = max(good["decoded_pcm"], event["decoded_pcm"])
    after = [s for s in seq if s["stage"] == 5 and s["packets"] > event["accepted"]
             and s["relocked"] > good["relocked"]]
    timing, first_new = video_clock(target, run, restored["ms"], video, presentmon, write)
    first_signal = new_signal_frame(seq, pcm)
    picture = next((s for s in after if s["video"] >= first_new and s["decoded"] >= first_new), None)
    audible = next((s for s in after if s["processed"] >= first_signal), None)
    require(picture and audible and seq[-1]["video"] == frames and seq[-1]["processed"] == samples
            and seq[-1]["nonzero"] > audible["nonzero"], "no sustained post-repair video or device audio")
    picture_ms, audio_ms = (s["ms"] - restored["ms"] for s in (picture, audible))
    require(timing["window_s"] >= minimum_s and seq[-1]["ms"] >= minimum_s * 1000
            and frames >= (run["requested_seconds"] - .5) * 30, "short playback")
    return dict(link=mode, model=profile[1], kmh=profile[2], **timing, frames=frames, samples=samples,
                packets=hist["packets"], rejected=hist["rejected"], repaired=fix["repaired_packets"],
                backoff_ms=round(fix["backoff_ms"], 2),
                outage_ms=restored["ms"] - begin["ms"], nack=event["first_rejected"], ack=event["accepted"],
                repair_ms=round(event["end_ms"]-event["start_ms"], 2), max_repair_ms=round(fix["max_ms"], 2),
                relock_ms=after[0]["ms"]-restored["ms"], picture_ms=picture_ms, audio_ms=audio_ms,
                resume_ms=max(picture_ms, audio_ms),
                p95_ms=run["packet_p95_ms"], sync_ms=a["sync_absolute_p95_ms"], underruns=a["underruns"],
                underrun_ms=a["max_underrun_ms"], device_restarts=a["output_restarts"],
                min_reserve_ms=round(a["minimum_refill_reserve_frames"]/48, 2),
                peak_sync_ms=a["sync_absolute_max_ms"], nonzero_samples=seq[-1]["nonzero"],
                rf_active_ms=round(run["simulated_air_ms"], 3),
                timely=run["playback_kept_up"], failures=run["realtime_failures"])


def stage_rows(target, row):
    """Actual per-revision counters at the radio, alongside the playback control clock."""
    run = json.loads(Path(str(target) + ".json").read_text("utf-8-sig"))
    changes = run["link_changes"]
    hist = run["carrier_history"]
    last = dict(first_packet=run["packet_frames"], rejected=run["packet_errors"], lost=hist["losses"],
                relocked=hist["relocks"], air_ms=run["simulated_air_ms"], backoff_ms=run["carrier_recovery"]["backoff_ms"])
    for c, end in zip(changes, changes[1:] + [last]):
        stage = c["revision"]
        command = next(s for s in run["carrier_trial"] if s["stage"] == stage)
        yield dict(link=row["link"], model=row["model"], kmh=row["kmh"], stage=stage, command_ms=command["ms"],
                   snr_db=c["snr_db"], offset_hz=c["carrier"]["offset_hz"], phase_deg=c["carrier"]["phase_deg"],
                   step_deg=c["carrier"]["step_deg"], first_packet=c["first_packet"],
                   packets=end["first_packet"]-c["first_packet"], rejected=end["rejected"]-c["rejected"],
                   losses=end["lost"]-c["lost"], relocks=end["relocked"]-c["relocked"],
                   air_ms=round(end["air_ms"]-c["air_ms"], 3), backoff_ms=round(end["backoff_ms"]-c["backoff_ms"], 3))


def write_summary(folder, results):
    """Publish only aggregate measurements, without playback addresses or device identifiers."""
    require(folder.resolve().drive.upper() == "D:", "use a new folder on D:")
    folder.mkdir(parents=True)
    trials, stages = [], []
    for key in PROFILES:
        if key not in results:
            continue
        target, row = results[key]
        trials.append({k: v for k, v in row.items() if k != "failures"})
        stages.extend(stage_rows(target, row))
    for name, rows in (("trials", trials), ("stages", stages)):
        with (folder / f"{name}.csv").open("x", encoding="utf-8", newline="") as f:
            writer = csv.DictWriter(f, fieldnames=list(rows[0]), lineterminator="\n")
            writer.writeheader()
            writer.writerows(rows)


def run_profile(app, root, mode, model, speed, presentmon=None):
    """One live source at a time to avoid sharing the foreground or mixing audio."""
    env = dict(os.environ, TMP=str(root), TEMP=str(root), QT_QPA_PLATFORM="windows",
               PSKLAB_LOG_DIR=str(root / "logs"), CUDA_CACHE_DISABLE="1")
    name = f"{mode}-{model}-{speed}"
    for attempt in range(3):
        target = root / (name + (f"-retry{attempt}" if attempt else "") + ".mkv")
        require(not any(root.glob(target.stem + ".*")), "choose a fresh output path")
        cmd = [str(app), "--live", "https://live.bilibili.com/8178490", str(target), "hevc", "720", "30",
               "310", "1400", "16", "preview", "audio", "av-timing", mode, "psk=2", "sync=closed",
               f"fading={model}", "rf-mhz=2400", f"speed-kmh={speed}", "k-db=8", "live-url",
               "preview-native", "preview-size=960x540", f"native-trace={target.with_suffix('.native.csv')}",
               "carrier-trial", "outage-ms=135"]
        print(datetime.now().isoformat(timespec="seconds"), target.stem, flush=True)
        with target.with_suffix(".log").open("xb") as log:
            if presentmon:
                from live_presentmon import capture
                returncode = capture(presentmon, target, cmd, app.parent, env, log)
            else:
                returncode = subprocess.run(cmd, cwd=app.parent, env=env, timeout=410, stdout=log, stderr=log).returncode
        report = json.loads(Path(str(target) + ".json").read_text("utf-8-sig"))
        if not returncode:
            return target
        if attempt == 2 or report.get("packet_frames") or "403" not in report.get("status", ""):
            raise RuntimeError(f"{target.stem} failed, inspect the local report")
        time.sleep(35 * (attempt + 1))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="cmd", required=True)
    run = sub.add_parser("run", help="visible, audible 310-second trials, no media recordings")
    run.add_argument("app", type=Path)
    run.add_argument("output", type=Path)
    run.add_argument("--presentmon", type=Path, help="PresentMon console executable for ETW + desktop ID checks")
    check = sub.add_parser("audit", help="recheck the original receiver paths")
    check.add_argument("targets", type=Path, nargs="+", help="paths ending in .mkv, not .mkv.json")
    check.add_argument("--presentmon", action="store_true", help="require companion ETW, desktop and visibility logs")
    check.add_argument("--summary-dir", type=Path, help="new D: directory for aggregate CSV files")
    names = {f"{a}-{b}-{c}": (a, b, c) for a, b, c in PROFILES}
    for subparser in (run, check):
        subparser.add_argument("--profile", choices=names, help="one radio profile (default: all eight)")
    args = parser.parse_args()
    profiles = (names[args.profile],) if args.profile else PROFILES
    if args.cmd == "run":
        app, root = args.app.resolve(strict=True), args.output.resolve()
        monitor = args.presentmon.resolve(strict=True) if args.presentmon else None
        require(root.drive.upper() == app.drive.upper() == "D:", "use a D: build and new output folder")
        root.mkdir(parents=True)
        targets = (run_profile(app, root, *profile, presentmon=monitor) for profile in profiles)
        summary = root / "summary"
    else:
        targets = args.targets
        require(len(targets) == len(profiles), "unexpected number of receiver paths")
        summary = args.summary_dir
    results = {}
    for target in targets:
        result = audit(target, presentmon=bool(args.presentmon), write=args.cmd == "run")
        print(json.dumps(result, ensure_ascii=False), flush=True)
        require(result["timely"] and not result["failures"] and not result["underruns"] and result["resume_ms"] < 2500,
                "playback, underrun or post-repair delivery failed")
        if args.presentmon:
            from live_presentmon import check_coverage
            check_coverage(result)
        else:
            require(result["dxgi_observed"] == result["frames"],
                    f"{target.stem}: incomplete DXGI evidence, cannot confirm every accepted present")
        results[(result["link"], result["model"], result["kmh"])] = (target, result)
    require(set(results) == set(profiles), "incomplete, unexpected or duplicate profiles")
    if summary:
        write_summary(summary, results)


if __name__ == "__main__":
    main()

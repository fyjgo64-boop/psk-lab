"""Independently verify the recovered tracks and content in a PSK Lab A/V fixture."""

import argparse
import array
import csv
import hashlib
import json
import math
import statistics
import subprocess
from pathlib import Path


def percentile95(values):
    return sorted(values)[math.ceil(len(values) * 0.95) - 1] if values else None


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def audio_pulses(pcm, first_pts_ms):
    samples = array.array("h", pcm)
    stride = 96 * 2
    loud = False
    for index in range(0, len(samples), stride):
        active = max(map(abs, samples[index:index + stride]), default=0) >= 2000
        if active and not loud:
            yield first_pts_ms + index / 96
        loud = active


def marker_pulses(rows):
    bright = False
    for row in rows:
        visible = int(row["marker_lightness"]) > 170
        if visible and not bright:
            yield row
        bright = visible


def check(args, stats):
    audio = stats["audio"]
    target = args.file
    probe = subprocess.run([
        args.ffprobe, "-v", "error", "-count_packets", "-show_streams", "-of", "json", str(target)
    ], check=True, capture_output=True)
    tracks = json.loads(probe.stdout)["streams"]
    video_track, audio_track = tracks
    decoder = subprocess.run([
        args.ffmpeg, "-v", "error", "-nostdin", "-xerror", "-i", str(target),
        "-map", "0:a:0", "-ar", "48000", "-ac", "2", "-f", "s16le", "pipe:1",
    ], check=True, capture_output=True)
    pcm = decoder.stdout
    pcm_sha256 = hashlib.sha256(pcm).hexdigest()
    file_sha256 = sha256(target)
    with Path(str(target) + ".av-timing.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))

    # Compare flash frames with the independently decoded PCM onset, using the
    # sink clock sampled by the application at paint or native GPU submission.
    tones = list(audio_pulses(pcm, audio["first_pts_ms"]))
    flashes = list(marker_pulses(rows))
    offsets = []
    matched = set()
    for flash in flashes:
        pts = int(flash["video_pts_ms"])
        eligible = [(abs(tone - pts), index) for index, tone in enumerate(tones) if index not in matched]
        if not eligible:
            break
        distance, index = min(eligible)
        if distance <= 300:
            matched.add(index)
            offsets.append(int(flash["audio_clock_us"]) / 1000 - tones[index])
    content_p95 = percentile95(list(map(abs, offsets)))
    pts = [int(row["video_pts_ms"]) for row in rows]
    clock = [int(row["audio_clock_us"]) for row in rows]
    elapsed = [(int(row.get("submit_elapsed_us") or row["paint_elapsed_us"]) - int(row["video_pts_ms"]) * 1000) / 1000
               for row in rows]
    expected_video = args.seconds * args.fps
    expected_audio = args.seconds * 48000
    actual_audio = len(pcm) // 4
    relaxed = args.source != "file"

    checks = {
        "complete_video": (
            (expected_video * (0.97 if relaxed else 1) <= stats["encoded_frames"]
             <= expected_video + (args.fps // 10 if relaxed else 0))
            and stats["encoded_frames"] == stats["decoded_frames"] == stats["presented_frames"] == len(rows)
            and stats["preview_dropped_frames"] == stats["video_lost_frames"] == 0
        ),
        "tracks": (
            video_track["codec_type"] == "video" and video_track["codec_name"] == args.codec
            and video_track["height"] == args.height and video_track["width"] == args.width
            and video_track["r_frame_rate"] == f"{args.fps}/1"
            and int(video_track["nb_read_packets"]) == stats["decoded_frames"]
            and audio_track["codec_type"] == "audio" and audio_track["codec_name"] == "opus"
            and audio_track["sample_rate"] == "48000" and audio_track["channels"] == 2
        ),
        "crc": stats["packet_errors"] == 0 and stats["packet_frames"] == stats["submitted_packet_frames"],
        "file_sha256": file_sha256 == stats["tx_sha256"] == stats["rx_sha256"] == stats["sha256"],
        "pcm_sha256": pcm_sha256 == audio["decoded_pcm_sha256"] == audio["played_pcm_sha256"],
        "audio_continuity": (
            abs(actual_audio - expected_audio) <= (4800 if relaxed else 0)
            and actual_audio == audio["decoded_sample_frames"] == audio["played_sample_frames"]
            and (relaxed or audio["silence_sample_frames"] == 0)
            and all(audio[key] == 0 for key in (
                "missing_timestamp_samples", "overlap_timestamp_samples", "dropped_sample_frames", "underruns"
            ))
        ),
        "timestamp_order": (
            bool(rows) and all(a < b for a, b in zip(pts, pts[1:]))
            and all(a <= b for a, b in zip(clock, clock[1:])) and stats["video_nonmonotonic_pts_count"] == 0
        ),
        "content_sync": (
            content_p95 is not None and content_p95 <= 80
            and len(offsets) >= args.seconds - (2 if relaxed else 1)
            and abs(len(flashes) - len(tones)) <= 1
        ),
        "playback": stats["playback_kept_up"] and audio["sync_absolute_p95_ms"] <= 80,
        "packet_delay": stats["packet_p95_ms"] <= 250,
    }
    live_boundaries = None
    if args.live_fixture_boundaries:
        packet_probe = subprocess.run([
            args.ffprobe, "-v", "error", "-select_streams", "v:0", "-show_packets",
            "-show_entries", "packet=pts_time", "-of", "json", str(target)
        ], check=True, capture_output=True)
        packet_pts = [round(float(packet["pts_time"]) * 1000) for packet in json.loads(packet_probe.stdout)["packets"]]
        expected_pts = [round(index * 1000 / args.fps) for index in range(expected_video)]
        checks["live_fixture_boundaries"] = (
            len(packet_pts) == expected_video and packet_pts == pts
            and all(abs(actual - expected) <= 1 for actual, expected in zip(packet_pts, expected_pts))
            and audio["first_pts_ms"] == 0 and actual_audio == expected_audio
            and audio["silence_sample_frames"] == 0
        )
        live_boundaries = {
            "expected_video_frames": expected_video, "packet_video_frames": len(packet_pts),
            "first_video_pts_ms": packet_pts[0] if packet_pts else None,
            "last_video_pts_ms": packet_pts[-1] if packet_pts else None,
            "expected_last_video_pts_ms": expected_pts[-1],
            "expected_pcm_sample_frames": expected_audio,
        }
    return {
        "passed": all(checks.values()),
        "checks": checks,
        "live_fixture_boundaries": live_boundaries,
        "tracks": tracks,
        "file_sha256": file_sha256,
        "pcm_sha256": pcm_sha256,
        "independent_pcm_samples": actual_audio,
        "application_video_measurement": stats.get("presentation_measurement", "qt-paint"),
        "paint_samples": len(rows),
        "video_marker_count": len(flashes),
        "audio_marker_count": len(tones),
        "paired_markers": len(offsets),
        "content_sync_signed_median_ms": statistics.median(offsets) if offsets else None,
        "content_sync_absolute_p95_ms": content_p95,
        "content_sync_absolute_max_ms": max(map(abs, offsets), default=None),
        "paint_clock_absolute_p95_ms": percentile95([int(row["abs_skew_us"]) / 1000 for row in rows]),
        "launch_to_paint_minus_pts_p95_ms": percentile95(elapsed),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("seconds", type=int)
    parser.add_argument("width", type=int)
    parser.add_argument("height", type=int)
    parser.add_argument("fps", type=int)
    parser.add_argument("codec")
    parser.add_argument("source", choices=("file", "capture", "live"))
    parser.add_argument("--ffmpeg", default="ffmpeg")
    parser.add_argument("--ffprobe", default="ffprobe")
    parser.add_argument("--live-fixture-boundaries", action="store_true")
    args = parser.parse_args()
    stats = json.loads(Path(str(args.file) + ".json").read_text(encoding="utf-8"))
    try:
        result = check(args, stats)
    except (OSError, subprocess.CalledProcessError, KeyError, ValueError) as error:
        result = {"passed": False, "error": str(error)}
    Path(str(args.file) + ".verify.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())

"""Check PSK Lab desktop PLL evidence. Print only measurements, never source URLs, paths, I/Q or media."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess


def require(ok, message):
    if not ok:
        raise ValueError(message)


def read(path):
    return json.loads(Path(path).read_text(encoding="utf-8-sig"))


def verify(kind, source, path):
    ui = kind == "switch"
    failed = kind == "open"
    movie = path / "rx.mkv" if ui else path
    run = read(path / "session.json" if ui else str(movie) + ".json")
    context = f"{source}/{kind}"
    h = run["carrier_history"]
    require(run["source_kind"] == source and run["qt_platform"] == "windows", context + " source/platform")
    require(run["snr_db"] == 37 and run["sample_rate_hz"] == 8e6 and run["link"] == 2 and run["fec"],
            context + " changed link")
    require(run["packet_frames"] == h["packets"] > 0 and run["packet_errors"] == h["rejected"],
            context + " packet counters")
    require(run["encoder_ok"] and run["encoded_frames"] > 0, context + " no video input")
    summary = {key: run[key] for key in (
        "source_kind", "requested_height", "requested_fps", "requested_seconds", "requested_video_kbps",
        "sample_rate_hz", "snr_db", "fec", "backend", "encoded_frames", "decoded_frames", "presented_frames",
        "preview_dropped_frames", "packet_p95_ms", "wire_errors", "playback_kept_up", "recovered")}
    summary["test"] = kind
    summary.update({key: h[key] for key in ("packets", "locked_packets", "rejected", "losses", "relocks")})
    if source == "live-url":
        require(run["bilibili_room_id"] and run["bilibili_stream_format"], context + " room resolution")
        summary["transport"] = run["bilibili_stream_format"]
    if not ui:
        c = run["carrier"]
        require(c["mode"] == ("open" if failed else "closed") and c["offset_hz"] == 12000
                and c["phase_deg"] == 35 and c["step_deg"] == (0 if kind == "steady" else 65),
                context + " wrong stimulus")
        summary["carrier"] = c
    if failed:
        require(not movie.exists() and not run["written"] and not run["recovered"] and h["state"] == "open"
                and h["rejected"] == h["packets"] and not h["locked_packets"] and not h["relocks"]
                and run["decoded_frames"] == run["presented_frames"] == 0, context + " unexpected recovery")
        require("拒收" in run["status"] and "载波恢复" in run["status"], context + " missing cause")
        return summary
    require(run["playback_kept_up"] and run["recovered"] and not run["realtime_failures"]
            and not run["preview_dropped_frames"] and not h["rejected"], context + " timing or delivery")
    with movie.open("rb") as f:
        digest = hashlib.file_digest(f, "sha256").hexdigest()
    require(digest == run["rx_sha256"].lower() == run["tx_sha256"].lower(), context + " SHA-256 mismatch")
    probe = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0", "-count_packets",
                                     "-show_entries", "stream=width,height,nb_read_packets", "-of", "json", movie])
    stream = json.loads(probe)["streams"][0]
    native = run["preview_decoder"]
    require(stream["width"] == native["native_width"] and stream["height"] == native["native_height"],
            context + " dimensions")
    require(int(stream["nb_read_packets"]) == run["encoded_frames"] == run["decoded_frames"]
            == run["presented_frames"] == native["gpu_full_resolution_handoffs"], context + " frame mismatch")
    summary.update(width=stream["width"], height=stream["height"], sha256_verified=True,
                   ffprobe_video_packets=int(stream["nb_read_packets"]))
    if ui:
        require("segments" not in run and h["state"] == "ideal", context + " restarted or incomplete")
        changes = [dict(first_packet=p["first_packet"], **p["carrier"]) for p in run["link_changes"]]
        require(changes[0]["mode"] == changes[-1]["mode"] == "ideal"
                and all(a["first_packet"] <= b["first_packet"] for a, b in zip(changes, changes[1:]))
                and any(c["mode"] == "open" for c in changes)
                and any(c["mode"] == "closed" and c["offset_hz"] == 12000 and c["step_deg"] == 65 for c in changes)
                and any(c["mode"] == "closed" and c["offset_hz"] == -6500 and c["kp"] == .20
                        and c["ki"] == .012 and c["step_deg"] == 0 for c in changes), context + " missing revision")
        scope = read(path / "scope.json")
        require(scope["view"]["kind"] == "pll" and scope["view"]["frozen"]
                and scope["carrier"]["settings"]["step_deg"] == 65, context + " wrong frozen view")
        points = {p["symbol"]: p for p in scope["carrier"]["points"]}
        expected = {0: "acquiring", 4: "tracking", 9: "lost", 13: "relocked", 14: "tracking"}
        require(all(points[i]["state"] == state for i, state in expected.items())
                and abs(points[9]["error_deg"] - 65) < 3 and abs(points[13]["error_deg"]) < 3,
                context + " missing or wrong PLL transition")
        summary.update(changes=changes, scope_packet=scope["sequence"], observations=[points[i] for i in expected])
    else:
        a = run["audio"]
        require(a["decoded_sample_frames"] == a["played_sample_frames"] > 0
                and a["underruns"] == a["dropped_sample_frames"] == 0, context + " audio delivery")
        summary["audio_sample_frames"] = a["played_sample_frames"]
        require(h["locked_packets"] == h["packets"], context + " missing tracking")
        if kind == "long":
            require(a["played_sample_frames"] >= 300 * 48000, context + " shorter than five minutes")
    require(h["losses"] == h["relocks"] and (h["losses"] == 0 if kind == "steady" else h["losses"] > 0),
            context + " unexpected lock history")
    return summary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("long", "open", "switch"):
        parser.add_argument("--" + name, type=Path, nargs=2, required=True, metavar=("FILE", "LIVE"),
                            help="Two MKV paths, or two --carrier-ui directories for --switch")
    parser.add_argument("--steady", type=Path, required=True)
    parser.add_argument("--fixture", type=Path, required=True)
    args = parser.parse_args()
    rows = [verify(name, source, path) for name in ("long", "open", "switch")
            for source, path in zip(("file", "live-url"), getattr(args, name))]
    rows += [verify("steady", "file", args.steady), verify("fixture", "synthetic-capture", args.fixture)]
    print(json.dumps(rows, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()

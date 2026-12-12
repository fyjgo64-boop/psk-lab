"""Check a private M8 recording locally. Only aggregate results are printed."""
import argparse
from bisect import bisect_left
from collections import Counter
from hashlib import sha256
import json
import math
import os
from pathlib import Path
from struct import unpack
import subprocess
import tempfile


def probe(path, source_clock=None):
    args = ["ffprobe", "-v", "error", "-show_entries",
            "stream=index,codec_type,width,height,codec_name:packet=stream_index,pts_time,dts_time,duration_time",
            "-of", "json", str(path)]
    obj = json.loads(subprocess.check_output(args))
    streams = {s["codec_type"]: s for s in obj["streams"]}
    result = {}
    for kind in ("audio", "video"):
        stream = streams[kind]
        pts = [(float(p["pts_time"]), float(p.get("duration_time", 0)))
               for p in obj["packets"] if p["stream_index"] == stream["index"] and "pts_time" in p]
        first = min(t for t, _ in pts)
        end = max(t+d for t,d in pts)
        result[kind] = dict(first=first, end=end, seconds=round(end-first, 6), packets=len(pts),
                            codec=stream["codec_name"])
        if kind == "video" and source_clock is not None:
            for packet in obj["packets"]:
                if packet["stream_index"] == stream["index"] and "pts_time" in packet:
                    dts = packet.get("dts_time")
                    source_clock.append((round(float(packet["pts_time"])*1000),
                                         round(float(dts)*1000) if dts is not None else None))
    result["size"] = [streams["video"][k] for k in ("width", "height")]
    return result


def check_live_clock(clock, displayed, source, received, sync, minimum):
    # Stream copy stops in decode order. A future reference picture can be
    # required to decode a B-frame before the cut. Its PTS is not the duration
    # of the displayed video. Check both clocks and every displayed frame.
    if not source or not clock or not displayed or len(clock) != sync["source_frames"]:
        return False
    times = sorted(p for p, _ in clock)
    cut = round(received["video"]["end"]*1000)
    decode = [t for _, t in clock if t is not None]
    if not decode or any(b < a for a, b in zip(decode, decode[1:])):
        return False
    later = [(p,t) for p,t in clock if p >= cut]
    if any(t is None or t > cut+80 or t >= p for p,t in later):
        return False
    max_delta = 0
    for pts in displayed:
        i = bisect_left(times, pts)
        max_delta = max(max_delta, min(abs(pts-t) for t in times[max(0,i-1):i+1]))
    source["video"].update(last_dts_ms=decode[-1], future_reference_packets=len(later),
                           max_pair_delta_ms=max_delta)
    return (all(source[k]["seconds"] >= minimum and
                abs(source[k]["first"]-received[k]["first"]) < .25 for k in ("video", "audio"))
            and abs(source["audio"]["end"]-received["audio"]["end"]) < .6
            and abs(decode[-1]-cut) <= 80 and max_delta == sync["max_source_delta_ms"] <= 80)


def read(path, live):
    count = Counter()
    tx, rx, pcm = sha256(), sha256(), sha256()
    seen = {k: set() for k in ("original", "tx", "rx", "camera", "block")}
    tx_size = rx_size = pcm_size = mic_size = 0
    last_pts = {}
    header = end = None
    packets = []
    with path.open("rb", buffering=1024*1024) as f:
        if f.read(8) != b"PSKEXP01":
            raise ValueError("Invalid signature")
        while lengths := f.read(8):
            n, m = unpack("<II", lengths)
            if n > 65536 or m > 40*1024*1024:
                raise ValueError("Record exceeds the reader limit")
            j = json.loads(f.read(n))
            b = f.read(m)
            if len(b) != m:
                raise ValueError("Incomplete record")
            k = j["k"]
            if k == "pcm" and j["input"]:
                k = "mic"
            if k == "header":
                header = j
            elif k == "end":
                end = j
            elif k == "packet":
                if j["id"] != count[k] or j["tx"] != tx_size or j["rx"] != rx_size:
                    raise ValueError("Packet sequence/offset mismatch")
                length = j["n"]
                tx.update(b[:length])
                rx.update(b[length:])
                tx_size += length
                rx_size += m-length
                packets.append(tx_size)
            elif k == "block":
                i = j["packet"]
                if not (0 <= i < len(packets) and 0 <= j["begin"] < j["end"] <= packets[i]
                        and (not i or packets[i-1] < j["end"])):
                    raise ValueError("Invalid block-to-packet mapping")
                if j["id"] < 0:
                    k = "sound_block"
            elif k in ("tx", "rx", "original"):
                if not (b.startswith(b"\xff\xd8") and b.endswith(b"\xff\xd9")):
                    raise ValueError("Missing preview")
            elif k == "camera":
                if m != j["w"]*j["h"]*(3 if j["nv12"] else 8)//2:
                    raise ValueError("Invalid camera plane length")
            elif k == "pcm":
                pcm.update(b)
                pcm_size += m
            elif k == "mic":
                mic_size += m
            elif k == "live":
                live.write(b)
            if k in seen:
                seen[k].add(j["pts"])
            if k in seen or k in ("mic", "pcm"):
                if k in last_pts and j["pts"] < last_pts[k]:
                    raise ValueError("Non-monotone PTS on "+k)
                last_pts[k] = j["pts"]
            count[k] += 1
    if not end or not header or end["records"] != sum(count.values()) - 1:
        raise ValueError("Record total mismatch")
    return header, end, seen, count, (tx.hexdigest(), rx.hexdigest(), pcm.hexdigest()), pcm_size, mic_size


def inspect(folder, ui, minimum):
    d = json.loads((folder/"rx.mkv.json").read_text(encoding="utf-8-sig"))
    sync = json.loads((folder/ui).read_text(encoding="utf-8-sig"))
    archive, = folder.glob("*.pskexp")
    source_clock = []
    with tempfile.TemporaryDirectory(dir=folder) as temp:
        remux = Path(temp)/"live.mkv"
        with remux.open("wb") as live:
            h, e, pts, count, hashes, pcm_size, mic_size = read(archive, live)
        source = probe(remux, source_clock) if count["live"] else None
    received = probe(folder/"rx.mkv")
    with (folder/"rx.mkv").open("rb") as stream:
        digest = sha256()
        for data in iter(lambda: stream.read(1024*1024), b""):
            digest.update(data)
    a = d["audio"]
    camera = d["camera"]
    failures = []
    def check(condition, code):
        if not condition:
            failures.append(code)
    check(h["mode"] == 3 and h["run_id"] == sync["run_id"] == d["run_id"]
          and sync["archive"] == d["experiment"] == archive.name, "identity")
    check(not (e["limited"] or e["lost"] or e["reference_failed"] or e["original_failed"])
          and e["mapping"] and e["written"], "recording")
    check(hashes[0] == hashes[1] == d["tx_sha256"] == d["rx_sha256"] == digest.hexdigest()
          and not d["packet_errors"] and not e["rejected"], "payload")
    check(count["packet"] == e["packets"] and count["iq"] == sync["iq_checked"] > 0, "iq")
    check(pts["rx"] == pts["tx"] == pts["block"] and len(pts["rx"]) == d["presented_frames"]
          == d["encoded_frames"] == d["decoded_frames"] == count["rx"] == count["tx"]
          == received["video"]["packets"] == sync["paired"] == sync["mapped"], "video")
    check(sync["source_paired"] == sync["frames"] and
          sync["max_source_delta_ms"] <= (0 if camera else 80), "original")
    check(hashes[2] == a["decoded_pcm_sha256"] == a["played_pcm_sha256"] and pcm_size ==
          a["decoded_sample_frames"]*4 == a["played_sample_frames"]*4, "pcm")
    check(not a["underruns"] and not a["dropped_sample_frames"] and
          a["sync_absolute_p95_ms"] <= 80, "audio")
    check(received["size"] == [d["decoded_preview_width"],d["decoded_preview_height"]]
          and received["size"][1] == h["height"] == d["requested_height"]
          and h["fps"] == d["requested_fps"], "preview")
    check(d["wall_ms"] >= 1000*minimum and min(received[k]["seconds"] for k in ("audio","video")) >= minimum,
          "duration")
    check(d["playback_kept_up"] and not d["realtime_failures"] and not d["preview_dropped_frames"],
          "realtime")
    check(sync["pass"] and sync["sink"] == "qt-default-muted" and len(sync["segments"]) == 4
          and all(s["samples"] >= 15 and s["starts"] == 1 and s["processed_us"] >= 1000000
                  and not s["mismatches"] and 0 <= s["p95_us"] <= 80000
                  and s["max_us"] <= 150000 for s in sync["segments"]), "replay")
    if camera:
        check(pts["original"] == pts["rx"] and count["original"] == d["capture_frames"]
              and count["camera"] and pts["camera"] <= pts["original"], "input_frames")
        check(mic_size == a["capture_samples"] * h["capture_channels"] * 2 > 0 and
              a["capture_samples"] == a["capture_target_samples"], "microphone")
        check(not d["capture_overwritten_frames"] and not d["capture_error"], "capture")
    else:
        check(check_live_clock(source_clock, pts["rx"], source, received, sync, minimum), "live_source")
    target = "camera_preset_" if camera else "requested_"
    return dict(passed=not failures, failures=failures, actual=received, live=source,
                preset=[d[target+"height"], d[target+"fps"]], encoded_fps=d["requested_fps"],
                sample_rate_hz=d["sample_rate_hz"], snr_db=d["snr_db"], link=d["link"],
                source_frames=sync["source_frames"],source_delta_ms=sync["max_source_delta_ms"],
                actual_fps=round(d["presentation_fps"],3),
                capture_size=[d["capture_input_width"],d["capture_input_height"]] if camera else None,
                nv12=d["camera_nv12_passthrough"] if camera else None,
                capture_fps=round(d["capture_input_fps"],3) if camera else None,
                frames=d["presented_frames"], packets=count["packet"], iq=count["iq"],
                raw_camera=count["camera"], pcm_frames=pcm_size//4, wall_ms=round(d["wall_ms"]),
                play_p95_ms=a["sync_absolute_p95_ms"], replay_p95_ms=max(s["p95_us"] for s in sync["segments"])/1000,
                replay_max_ms=max(s["max_us"] for s in sync["segments"])/1000,
                replay_samples=sum(s["samples"] for s in sync["segments"]),
                raw_iq_checked=sync["iq_checked"], audio_underruns=a["underruns"],
                preview_drops=d["preview_dropped_frames"], packet_errors=d["packet_errors"],
                capture_overwrites=d["capture_overwritten_frames"])


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("folder", type=Path)
    parser.add_argument("--app", type=Path, help="Run the real journal/Qt playback check first")
    parser.add_argument("--ui", default="sync.json")
    parser.add_argument("--minimum",type=float,default=300)
    args = parser.parse_args()
    if not math.isfinite(args.minimum) or args.minimum <= 0:
        parser.error("Duration must be positive.")
    root = args.folder.resolve(strict=True)
    if root.drive.upper() != "D:" or Path(args.ui).name != args.ui:
        parser.error("Use an isolated test folder on D: and a report basename.")
    if args.app:
        log, = (root/"logs").glob("*.jsonl")
        out = root/args.ui
        if out.exists():
            parser.error("Choose a new --ui name for a fresh replay.")
        env = dict(os.environ, TEMP=str(root), TMP=str(root), QT_QPA_PLATFORM="windows",
                   PSKLAB_LOG_DIR=str(root/"reader"), PSKLAB_EXPERIMENT_DIR=str(root/"reader"))
        subprocess.run([str(args.app.resolve(strict=True)), "--experiment-sync-check",str(log),str(out)],
                       env=env,check=True,timeout=180)
    summary = inspect(root,args.ui,args.minimum)
    print(json.dumps(summary, ensure_ascii=False))
    raise SystemExit(0 if summary["passed"] else 1)

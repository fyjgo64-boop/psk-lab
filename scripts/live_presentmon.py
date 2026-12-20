"""Collect independent Windows display events for a PSK Lab live receiver."""
import bisect
import csv
import ctypes as ct
from ctypes import wintypes as wt
import json
import math
from pathlib import Path
import subprocess
import time
import uuid


def window_probe(pid):
    """Sample the receiver's own client area only. Never read pixels or window titles."""
    user = ct.WinDLL("user32")
    query = ct.windll.kernel32.QueryPerformanceCounter
    user.GetForegroundWindow.restype = user.WindowFromPoint.restype = wt.HWND
    user.GetWindowThreadProcessId.argtypes = [wt.HWND, ct.POINTER(wt.DWORD)]
    user.WindowFromPoint.argtypes = [wt.POINT]
    user.GetClientRect.argtypes = [wt.HWND, ct.POINTER(wt.RECT)]
    user.ClientToScreen.argtypes = [wt.HWND, ct.POINTER(wt.POINT)]
    user.IsIconic.argtypes = user.IsWindowVisible.argtypes = [wt.HWND]

    def ours(hwnd):
        owner = wt.DWORD()
        return hwnd and user.GetWindowThreadProcessId(hwnd, ct.byref(owner)) and owner.value == pid

    window = None

    @ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def find(hwnd, _):
        nonlocal window
        rect = wt.RECT()
        if (ours(hwnd) and user.IsWindowVisible(hwnd) and user.GetClientRect(hwnd, ct.byref(rect))
                and rect.right >= 640 and rect.bottom >= 360):
            window = hwnd
            return False
        return True

    def probe():
        nonlocal window
        tick = ct.c_longlong()
        query(ct.byref(tick))
        if not ours(window):
            window = None
            user.EnumWindows(find, 0)
        rect = wt.RECT()
        visible = (window and user.IsWindowVisible(window) and not user.IsIconic(window)
                   and user.GetClientRect(window, ct.byref(rect)))
        points = 0
        if visible:
            for i in (1, 5, 9):
                for j in (1, 5, 9):
                    pt = wt.POINT(i * rect.right // 10, j * rect.bottom // 10)
                    if user.ClientToScreen(window, ct.byref(pt)) and ours(user.WindowFromPoint(pt)):
                        points += 1
        return tick.value, int(bool(visible)), int(bool(ours(user.GetForegroundWindow()))), points

    return probe


def capture(tool, target, cmd, cwd, env, log):
    """Launch the desktop strip reader and scope PresentMon to its PSK Lab child."""
    import psutil  # Only necessary for finding the PID in this opt-in desktop test.

    probe = Path(cwd) / "psklab_display_probe.exe"
    if not probe.is_file():
        raise FileNotFoundError(probe)
    probe_cmd = [str(probe), "desktop", str(target.with_suffix(".desktop.csv")), "410", *cmd, "desktop-stamp"]
    session = "PSKLab-" + uuid.uuid4().hex[:12]
    with target.with_suffix(".pm.log").open("xb") as pm_log, \
            target.with_suffix(".visibility.csv").open("x", newline="", encoding="utf-8") as samples:
        writer = csv.writer(samples)
        writer.writerow(("qpc", "visible", "foreground", "points"))
        player = subprocess.Popen(probe_cmd, cwd=cwd, env=env, stdout=log, stderr=log)
        monitor = None
        child = None
        try:
            parent = psutil.Process(player.pid)
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline and player.poll() is None:
                child = next((p for p in parent.children() if p.name().casefold() == "psklab.exe"), None)
                if child:
                    break
                time.sleep(.025)
            if not child:
                raise RuntimeError("desktop probe could not start PSKLab.exe")
            options = [str(tool), "--process_id", str(child.pid), "--session_name", session,
                       "--output_file", target.with_suffix(".presentmon.csv").name, "--qpc_time", "--v1_metrics",
                       "--no_console_stats", "--no_track_input", "--timed", "335",
                       "--terminate_after_timed", "--terminate_on_proc_exit"]
            monitor = subprocess.Popen(options, cwd=target.parent, env=env, stdout=pm_log, stderr=pm_log,
                                       creationflags=subprocess.CREATE_NO_WINDOW)
            sample = window_probe(child.pid)
            while player.poll() is None:
                if monitor.poll() is not None and child.is_running():
                    raise RuntimeError(f"PresentMon exited with {monitor.returncode}. See {pm_log.name}")
                writer.writerow(sample())
                time.sleep(.1)
            if player.returncode == 0:
                # Some Windows accounts cannot observe process exit events.
                # Keep the timed session alive for its final buffered events.
                monitor.wait(timeout=35)
                target.with_suffix(".pm.json").write_text(json.dumps({
                    "pid": child.pid, "exit": monitor.returncode
                }), encoding="utf-8")
            return player.returncode
        finally:
            if monitor and monitor.poll() is None:
                subprocess.run([str(tool), "--session_name", session, "--terminate_existing_session"],
                               cwd=target.parent, env=env, stdout=pm_log, stderr=pm_log, timeout=10,
                               creationflags=subprocess.CREATE_NO_WINDOW)
                monitor.wait(timeout=10)
            if player.poll() is None:
                if child and child.is_running():
                    child.terminate()
                player.wait(timeout=15)


def read_rows(path):
    with path.open("r", encoding="utf-8-sig", newline="") as f:
        yield from csv.DictReader(f)


def correlate(frames, seen, events, pid, frequency):
    """Join the ETW Present start to one exact application call, not the nearest frame."""
    by_chain = {}
    for row in events:
        if int(row["ProcessID"]) != pid or row["Runtime"] != "DXGI":
            continue
        tick = int(row["QPCTime"])
        by_chain.setdefault(row["SwapChainAddress"], []).append((tick, row))

    # A Qt process can own unrelated swap chains. Select only one chain
    # uniquely identified by the most timestamps within the recorded calls.
    starts = [int(v["present_call_qpc"]) for v in frames]
    ends = [int(v["present_return_qpc"]) for v in frames]
    if not starts or any(x > y for x, y in zip(starts, ends)) or any(
            x >= y for x, y in zip(ends, starts[1:])):
        raise ValueError("invalid application Present intervals")
    best = 0
    chosen = None
    for rows in by_chain.values():
        slots = {}
        for tick, event in rows:
            i = bisect.bisect_right(starts, tick) - 1
            if i >= 0 and tick <= ends[i]:
                slots.setdefault(i, []).append((tick, event))
        if len(slots) > best:
            best = len(slots)
            chosen = slots
        elif len(slots) == best:
            chosen = None
    if not chosen:
        raise ValueError("no unique PresentMon swap chain for this PID and QPC clock")

    joined = []
    for i, v in enumerate(frames):
        count = int(v["present_count"])
        matches = chosen.get(i, [])
        state, displayed = ("unresolved" if matches else "missing"), None
        if len(matches) == 1:
            tick, event = matches[0]
            delay = event["msUntilDisplayed"]
            ms = float(delay) if delay not in ("", "NA") else None
            if event["Dropped"] == "1" and ms == 0:
                state = "dropped"
            elif event["Dropped"] == "0" and ms and math.isfinite(ms) and ms > 0:
                state = "displayed"
                displayed = tick + round(ms * frequency / 1000)
        joined.append(dict(present_count=count, video_index=int(v["video_index"]), video_pts_ms=int(v["video_pts_ms"]),
                           present_call_qpc=starts[i], present_return_qpc=ends[i], dxgi_observed=count in seen,
                           pm_qpc=matches[0][0] if len(matches) == 1 else None,
                           present_mode=matches[0][1]["PresentMode"] if len(matches) == 1 else "",
                           status=state, display_qpc=displayed))
    return joined


def evidence(target, frames, seen, frequency, write=False):
    """Report observer disagreements. Only pixels carrying a valid ID prove pixel coverage."""
    info = json.loads(target.with_suffix(".pm.json").read_text("utf-8-sig"))
    log = target.with_suffix(".pm.log").read_text("utf-8-sig", errors="replace").lower()
    if info["exit"] or any("lost" in line and ("event" in line or "buffer" in line) for line in log.splitlines()):
        raise ValueError("incomplete PresentMon capture")
    joined = correlate(frames, seen, read_rows(target.with_suffix(".presentmon.csv")), info["pid"], frequency)
    first, last = (int(frames[i]["present_call_qpc"]) for i in (0, -1))
    points = [s for s in read_rows(target.with_suffix(".visibility.csv")) if first <= int(s["qpc"]) <= last]
    stamps = [first] + [int(s["qpc"]) for s in points] + [last]
    if not points or any(not 0 <= b-a < frequency for a, b in zip(stamps, stamps[1:])):
        raise ValueError("window sample coverage")
    obstructed = sum(s["visible"] != "1" or s["points"] != "9" for s in points)
    times = {}
    previous = 0
    for sample in read_rows(target.with_suffix(".desktop.csv")):
        if sample["sample_status"] != "marker" or int(sample["protected_content"]):
            continue
        marker = int(sample["marker_id"])
        tick = int(sample["qpc_ticks"])
        if not 1 <= marker <= len(frames) or marker < previous:
            raise ValueError("unexpected or reordered desktop stamp")
        if marker != previous:
            call = int(frames[marker-1]["present_call_qpc"])
            if not 0 <= tick-call < frequency or (times and tick <= times[previous]):
                raise ValueError("desktop stamp outside playback timeline")
            times[marker] = tick
            previous = marker

    confirmed = set()
    for i, item in enumerate(joined, 1):
        item["desktop_qpc"] = times.get(i)
        if i in times:
            confirmed.add(item["present_count"])
    if write:
        with target.with_suffix(".frame-check.csv").open("x", encoding="utf-8", newline="") as f:
            table = csv.DictWriter(f, fieldnames=joined[0])
            table.writeheader()
            table.writerows(joined)
    measured = [v["display_qpc"] for v in joined if v["display_qpc"]]
    if not measured or any(a >= b for a, b in zip(measured, measured[1:])):
        raise ValueError("missing or unordered PresentMon display events")
    gaps = [(t-s)*1000/frequency for s, t in zip(times.values(), list(times.values())[1:])]
    return dict(pm_displayed=len(measured),
                pm_dropped=sum(r["status"] == "dropped" for r in joined),
                pm_missing=sum(r["status"] == "missing" for r in joined),
                pm_missing_after_first=sum(r["status"] == "missing" for r in joined[1:]),
                pm_invalid=sum(r["status"] == "unresolved" for r in joined),
                desktop_observed=len(times), desktop_max_gap_ms=round(max(gaps, default=0), 3),
                dxgi_missing_on_desktop=len(confirmed - seen),
                pm_dropped_on_desktop=sum(r["status"] == "dropped" and bool(r["desktop_qpc"]) for r in joined),
                pm_missing_on_desktop=sum(r["status"] == "missing" and bool(r["desktop_qpc"]) for r in joined),
                visibility_samples=len(points), obstructed_samples=obstructed,
                foreground_samples=sum(s["foreground"] == "1" for s in points)), confirmed


def check_coverage(result):
    # v1 metrics use the preceding Present to compute a delta and can omit
    # the first event. Even that frame must be read back from the desktop.
    if (result["desktop_observed"] != result["frames"] or result["obstructed_samples"]
            or result["pm_invalid"] or result["pm_missing_after_first"] or not result["pm_displayed"]
            or result["pm_dropped_on_desktop"] != result["pm_dropped"]
            or result["pm_missing_on_desktop"] != result["pm_missing"]):
        raise ValueError("desktop coverage or ETW evidence incomplete")

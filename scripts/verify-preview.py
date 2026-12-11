"""Generate numbered A/V fixtures and verify full-resolution preview evidence."""

import argparse
import bisect
import csv
import hashlib
import json
import math
import subprocess
from pathlib import Path

import numpy as np


def fixture(args):
    width, height, fps = args.width, args.height, args.fps
    args.output.parent.mkdir(parents=True, exist_ok=True)
    background = args.output.with_suffix('.background.yuv')
    y = np.full((height, width), 88, dtype=np.uint8)
    u = np.full((height // 2, width // 2), 128, dtype=np.uint8)
    v = u.copy()
    # Align boundaries to both the 8-pixel period and the 4:2:0 sampling grid.
    x, top = width // 40 * 8, height // 36 * 8
    y[top:top + height // 5, x:x + width // 5] = np.where(np.arange(width // 5) % 8 < 4, 32, 220)
    cx = width // 12 * 8
    checker = (np.arange(height // 5)[:, None] // 4 + np.arange(width // 5) // 4) % 2
    y[top:top + height // 5, cx:cx + width // 5] = np.where(checker == 0, 32, 220)
    palette = ((16, 128, 128), (47, 128, 128), (78, 128, 128), (110, 128, 128),
               (141, 128, 128), (172, 128, 128), (203, 128, 128), (235, 128, 128),
               (81, 90, 240), (145, 54, 34), (41, 240, 110), (210, 20, 146))
    for index, (luma, cb, cr) in enumerate(palette):
        step = width // 32 * 2
        left, bottom = step * (index + 2), height // 4 * 2
        y[bottom:bottom + height // 8, left:left + step] = luma
        u[bottom // 2:(bottom + height // 8) // 2, left // 2:(left + step) // 2] = cb
        v[bottom // 2:(bottom + height // 8) // 2, left // 2:(left + step) // 2] = cr
    with background.open('wb') as out:
        for plane in (y, u, v):
            plane.tofile(out)

    bits = ('if(lt(X,8),mod(floor(166/pow(2,7-X)),2),'
            'if(lt(X,24),mod(floor(N/pow(2,23-X)),2),'
            'mod(floor(mod(N*73+floor(N/256)*29+199,256)/pow(2,31-X)),2)))')
    marker = (f"nullsrc=size=32x4:rate={fps},geq=lum='16+219*"
              f"if(lt(Y,2),gte(mod(N,{fps}),{fps / 4})*lt(mod(N,{fps}),{fps * 3 / 8}),{bits})':cb=128:cr=128")
    audio = r'aevalsrc=if(gte(mod(t\,1)\,0.25)*lt(mod(t\,1)\,0.375)\,0.4*sin(2*PI*1000*t)\,0):s=48000'
    tag = (f'[1:v]scale={width * 2 // 5}:{height // 30 * 2}:flags=neighbor,format=nv12,hwupload[tag];'
           f'[base][tag]overlay_cuda=x={width // 40 * 2}:y={height * 25 // 1080 * 2}[marked]')
    inputs = []
    repeat_chart = '[0:v]format=nv12,hwupload,loop=loop=-1:size=1:start=0,setpts=N'
    if args.static:
        graph = repeat_chart + '[base];' + tag
    else:
        # Keep a wide moving region below the measurement chart.
        motion_height = height // 3
        inputs = ['-f', 'lavfi', '-i', f'testsrc2=size={width}x{motion_height}:rate={fps}']
        graph = (repeat_chart + '[chart];[3:v]format=nv12,hwupload[motion];'
                 f'[chart][motion]overlay_cuda=x=0:y={height - motion_height}[base];' + tag)
    rate = ['-rc', 'constqp', '-qp', '8'] if args.static else [
        '-rc', 'vbr', '-cq', '15', '-b:v', '18M' if width == 3840 else '5M',
        '-maxrate', '24M' if width == 3840 else '7M', '-bufsize', '24M' if width == 3840 else '7M']
    subprocess.run([args.ffmpeg, '-hide_banner', '-loglevel', 'error', '-nostdin', '-y',
                    '-init_hw_device', 'cuda=psk:0', '-filter_hw_device', 'psk',
                    '-f', 'rawvideo', '-video_size', f'{width}x{height}', '-pixel_format', 'yuv420p',
                    '-framerate', str(fps), '-i', str(background), '-f', 'lavfi', '-i', marker,
                    '-f', 'lavfi', '-i', audio, *inputs, '-filter_complex', graph, '-map', '[marked]', '-map', '2:a:0',
                    '-t', str(args.seconds), '-c:v', 'hevc_nvenc', '-preset', 'p1', *rate,
                    '-g', str(fps), '-bf', '0', '-tag:v', 'hvc1', '-video_track_timescale', '120000',
                    '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', '-color_range', 'tv',
                    '-c:a', 'pcm_s16le', str(args.output)], check=True, timeout=max(60, args.seconds * 3))


def capture(command):
    result = subprocess.run(command, capture_output=True)
    if result.returncode:
        raise RuntimeError(result.stderr.decode('utf-8', 'replace'))
    return result.stdout


def probe(path, ffprobe):
    return json.loads(capture([ffprobe, '-v', 'error', '-select_streams', 'v:0', '-count_packets',
                               '-show_streams', '-of', 'json', str(path)]))['streams'][0]


def sha256(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def read_markers(path, track, ffmpeg, limit=None):
    w, h = track['width'], track['height']
    left, band, line = w // 20, w * 2 // 5, h // 12
    decoder = {'hevc': 'hevc_cuvid', 'av1': 'av1_cuvid'}[track['codec_name']]
    crop = f'{line - 16}x{h - line - 16}x{left}x{w - left - band}'
    raw = capture([ffmpeg, '-v', 'error', '-nostdin', '-xerror', '-hwaccel', 'cuda', '-c:v', decoder,
                   '-crop', crop, '-i', str(path), '-an', '-fps_mode', 'passthrough', '-threads', '1',
                   *(['-frames:v', str(limit)] if limit is not None else []),
                   '-vf', f'crop={band}:2:0:16,format=yuv420p,extractplanes=y', '-f', 'rawvideo', 'pipe:1'])
    cells = np.frombuffer(raw, np.uint8).reshape(-1, 2, band)[:, 0, (2 * np.arange(32) + 1) * w // 160]
    codes = np.packbits(cells > 128, axis=1).copy().view('>u4').ravel()
    ids = ((codes >> 8) & 65535).astype(np.int64)
    checksum = (ids * 73 + (ids >> 8) * 29 + 199) & 255
    return np.where(((codes >> 24) == 166) & ((codes & 255) == checksum), ids, -1)


def summarize(values):
    values = np.asarray(values, dtype=float)
    if not len(values):
        return {'count': 0}
    return {'count': len(values), 'mean': float(np.mean(values)), 'p50': float(np.median(values)),
            'p95': float(np.percentile(values, 95, method='higher')), 'max': float(np.max(values)),
            'min': float(np.min(values))}


def intervals(ticks, frequency):
    if len(ticks) < 2:
        return {'interval_ms': {'count': 0}}
    gaps = np.diff(ticks) * (1000 / frequency)
    seconds = (ticks[-1] - ticks[0]) / frequency
    return {'seconds': seconds, 'fps': (len(ticks) - 1) / seconds if seconds > 0 else None, 'interval_ms': summarize(gaps)}


def marker_sequence(ids, expected):
    valid = [int(value) for value in ids if value >= 0]
    return {'frames': len(ids), 'distinct': len(set(valid)), 'invalid': len(ids) - len(valid),
            'missing': len(set(range(expected)).difference(valid)), 'repeated': len(valid) - len(set(valid)),
            'complete_order': len(ids) == expected and all(frame == i for i, frame in enumerate(ids))}


def read_csv(path):
    with path.open(encoding='utf-8-sig', newline='') as stream:
        return list(csv.DictReader(stream))


def corroborate_desktop_gaps(distinct, unreadable_ticks, trace, statistics, frequency, refresh):
    markers, ticks = zip(*distinct) if distinct else ((), ())
    if len(markers) < 2 or any(right <= left for left, right in zip(markers, markers[1:])):
        return []
    if any(right <= left for left, right in zip(ticks, ticks[1:])):
        return []

    # GetLastPresentCount identifies the submission. GetFrameStatistics identifies a flip at a vblank.
    presents = [int(row['present_count']) for row in trace if int(row['dxgi_status']) == 0]
    if any(right <= left for left, right in zip(presents, presents[1:])):
        return []
    observations = {}
    last_present = last_refresh = last_qpc = 0
    for row in statistics:
        present, refresh_count, sync_count, qpc = (int(row[key]) for key in
            ('present_count', 'present_refresh_count', 'sync_refresh_count', 'sync_qpc'))
        if present <= last_present or refresh_count <= last_refresh or qpc <= last_qpc:
            return []
        last_present, last_refresh, last_qpc = present, refresh_count, qpc
        if refresh_count == sync_count:
            observations[present] = (refresh_count, qpc)

    # Tie each recovered ID to a different unreadable desktop sample near that observed refresh.
    tolerance = round(frequency / (2 * refresh))
    samples = sorted(unreadable_ticks)
    last_sample = -1
    confirmed = []
    captured = set(markers)
    for frame in trace:
        marker, present = int(frame['marker_id']), int(frame['present_count'])
        if marker in captured or present not in observations or int(frame['dxgi_status']) != 0:
            continue
        index = bisect.bisect_left(markers, marker)
        if not 0 < index < len(markers):
            continue
        refresh_count, qpc = observations[present]
        if not ticks[index - 1] < qpc < ticks[index] or not 0 < int(frame['present_call_qpc']) <= qpc:
            continue
        sample = bisect.bisect_left(samples, max(ticks[index - 1] + 1, qpc - tolerance), lo=last_sample + 1)
        if sample == len(samples) or samples[sample] >= ticks[index] or samples[sample] > qpc + tolerance:
            continue
        last_sample = sample
        confirmed.append({'marker_id': marker, 'present_id': present, 'refresh_count': refresh_count,
                          'sync_qpc': qpc, 'unreadable_sample_qpc': samples[sample]})
    return confirmed


def desktop_sequence(path, expected, frequency, refresh, trace, statistics_path):
    rows = read_csv(path)
    desktop = [(int(row['marker_id']), int(row['qpc_ticks'])) for row in rows if row['sample_status'] == 'marker']
    distinct = [(marker, tick) for index, (marker, tick) in enumerate(desktop)
                if index == 0 or desktop[index - 1][0] != marker]
    ticks = [tick for _, tick in distinct]
    pixel_sequence = marker_sequence([marker for marker, _ in distinct], expected)
    confirmed = []
    verified = distinct
    if pixel_sequence['missing'] and statistics_path.is_file():
        unreadable_ticks = [int(row['qpc_ticks']) for row in rows if row['sample_status'] == 'invalid-marker']
        confirmed = corroborate_desktop_gaps(distinct, unreadable_ticks, trace, read_csv(statistics_path), frequency, refresh)
        if confirmed:
            flip_samples = [(item['marker_id'], item['sync_qpc']) for item in confirmed]
            verified = sorted(distinct + flip_samples, key=lambda item: item[1])
    slots = {}
    for delta in np.diff(ticks):
        count = round(int(delta) * refresh / frequency)
        slots[str(count)] = slots.get(str(count), 0) + 1
    return {'marker_sequence': pixel_sequence,
            'composition_cadence': intervals(ticks, frequency), 'refresh_hz': refresh, 'approx_refresh_intervals': slots,
            'confirmed_by_flip_statistics': confirmed,
            'verified_sequence': marker_sequence([marker for marker, _ in verified], expected),
            'verified_cadence': intervals([tick for _, tick in verified], frequency),
            'consecutive_same_marker_samples': len(desktop) - len(distinct),
            'accumulated_frames_gt_one_rows': sum(int(row['accumulated_frames']) > 1 for row in rows),
            'readback_backlog_rows': sum(row['sample_status'] == 'readback-backlog' for row in rows)}


def display_cadence_passes(cadence, fps, refresh):
    rate = cadence.get('fps')
    max_interval = math.ceil(refresh / fps - 0.01) * 1000 / refresh
    return rate is not None and fps * 0.97 <= rate <= fps * 1.05 and cadence['interval_ms']['p95'] <= max_interval + 1.5


def presentmon_sequence(path, trace, expected, frequency):
    rows = []
    for entry in read_csv(path):
        row = {name.casefold(): value for name, value in entry.items()}
        runtime = row.get('runtime') or row.get('presentruntime', '')
        if not runtime.startswith('DXGI') or row['application'].casefold() != 'psklab.exe':
            continue
        tick = row.get('timeinqpc') or row.get('qpctime') or row.get('cpustartqpc')
        if tick is None:
            raise ValueError('PresentMon needs --qpc_time.')
        rows.append((int(tick), row))
    rows.sort(key=lambda entry: entry[0])
    starts = [start for start, _ in rows]
    joined, displayed, dropped = [], [], 0
    tolerance = round(frequency / 4000)
    for frame in trace:
        call, returned = int(frame['present_call_qpc']), int(frame['present_return_qpc'])
        lo = bisect.bisect_left(starts, call - tolerance)
        hi = bisect.bisect_right(starts, returned + tolerance)
        if not call or hi - lo != 1:
            continue
        tick, row = rows[lo]
        joined.append(tick)
        delay = row.get('msuntildisplayed', '')
        if row.get('dropped') == '1' or delay in ('', 'NA') or float(delay) <= 0:
            dropped += 1
        else:
            displayed.append((int(frame['marker_id']), tick + round(float(delay) * frequency / 1000)))
    return {'matched_dxgi_calls': len(set(joined)), 'dropped_or_unresolved': dropped,
            'displayed_sequence': marker_sequence([marker for marker, _ in displayed], expected),
            'displayed_cadence': intervals([tick for _, tick in displayed], frequency)}


def evidence(args):
    expected = args.seconds * args.fps
    streams = {key: probe(path, args.ffprobe) for key, path in (('source', args.source), ('recovered', args.recovered))}
    # Only the input may be longer than the requested window. Reject extra recovered frames.
    markers = {key: marker_sequence(read_markers(path, streams[key], args.ffmpeg,
                                                 expected if key == 'source' else None), expected)
               for key, path in (('source', args.source), ('recovered', args.recovered))}
    stats = json.loads(Path(str(args.recovered) + '.json').read_text(encoding='utf-8'))
    render, decode = stats['preview_renderer'], stats['preview_decoder']
    if 'qpc_frequency' not in render:
        raise RuntimeError('Native rendering did not produce a QPC clock.')
    clock = render['qpc_frequency']
    decoded_trace = Path(str(args.trace) + '.decode.csv')
    decoder_rows = read_csv(decoded_trace)
    rows = read_csv(args.trace)
    analysis = {'video_streams': streams, 'marker_sequences': markers,
                'sha256': {'source': sha256(args.source), 'recovered': sha256(args.recovered),
                           'decode_trace': sha256(decoded_trace), 'render_trace': sha256(args.trace)},
                'renderer': render, 'decoder': decode}
    def column(name):
        return np.asarray([int(row[name]) for row in rows], dtype=np.int64)
    mapped, ready, begin, queued = (column(name) for name in
        ('nvdec_mapped_qpc', 'gpu_handoff_qpc', 'draw_begin_qpc', 'draw_queued_qpc'))
    expected_w, expected_h = streams['recovered']['width'], streams['recovered']['height']
    durations = np.array([float(row['gpu_scale_ms']) for row in rows])
    late = np.diff(queued) * 1000 / clock > 1500 / args.fps
    decoding_timestamps = [int(row['nvdec_mapped_qpc']) for row in decoder_rows]
    analysis['application'] = {
        'decoded_cadence': intervals(decoding_timestamps, clock), 'gpu_handoff_cadence': intervals(ready, clock),
        'submitted_cadence': intervals(queued, clock), 'native_marker_sequence': marker_sequence(column('marker_id'), expected),
        'before_playback_queue_marker_sequence': marker_sequence([int(row['marker_id']) for row in decoder_rows], expected),
        'app_index_sequence': marker_sequence(column('video_index'), expected),
        'gpu_handoff_ms': summarize((ready - mapped) * 1000 / clock), 'queue_ms': summarize((begin - ready) * 1000 / clock),
        'gpu_scale_ms': summarize(durations[durations >= 0]), 'draw_enqueue_ms': summarize((queued - begin) * 1000 / clock),
        'dxgi_call_ms': summarize((column('present_return_qpc') - column('present_call_qpc'))[column('present_call_qpc') > 0] * 1000 / clock),
        'dxgi_statistics_present_counts': len(set(column('dxgi_stats_present_count')) - {0}),
        'late_submit_intervals_over_one_and_half_periods': int(np.count_nonzero(late)),
        'already_staged_before_prior_submit_for_late_intervals': int(np.count_nonzero(late & (ready[1:] < queued[:-1]))),
    }
    samples = stats.get('preview_resource_samples', [])
    analysis['resources'] = {key: summarize([row[key] for row in samples if key in row])
        for key in ('gpu_active_percent', 'memory_active_percent', 'nvenc_percent', 'nvdec_percent',
                    'app_cpu_one_core_percent', 'encoder_cpu_one_core_percent', 'audio_decode_cpu_one_core_percent',
                    'host_working_set_bytes', 'device_vram_bytes')}
    analysis['resources']['logical_processor_count'] = stats.get('logical_processor_count')
    verification = json.loads(Path(str(args.recovered) + '.verify.json').read_text(encoding='utf-8'))
    checks = {
        'transport_and_pcm': verification['passed'] and stats['wire_errors'] == 0 and stats['psk_order'] == 4,
        'content_ids': all(pair['complete_order'] for pair in markers.values()) and
        analysis['application']['before_playback_queue_marker_sequence']['complete_order'] and
        analysis['application']['native_marker_sequence']['complete_order'],
        'decode_and_submit_join': len(decoder_rows) == len(rows) and all(
            all(frame[field] == observed[field] for field in ('video_index','marker_id','video_pts_ms','nvdec_mapped_qpc','gpu_handoff_qpc'))
            for frame, observed in zip(rows, decoder_rows)),
        'app_ids': analysis['application']['app_index_sequence']['complete_order'] and render['application_submitted_frames'] == expected,
        'render_target_dimensions': (expected_w, expected_h) == (decode['native_width'], decode['native_height']) ==
        (decode['texture_luma_width'], decode['texture_luma_height']) and
        (render['target_width'], render['target_height']) == (args.target_width, args.target_height) and
        (render['video_viewport_width'], render['video_viewport_height']) == (args.target_width, args.target_height),
        'source_matches_coded_profile': (streams['source']['width'], streams['source']['height']) == (expected_w, expected_h)
        and streams['source']['r_frame_rate'] == f'{args.fps}/1',
        'gpu_only_pixels': decode['full_frame_host_copies'] == 0 and decode['gpu_full_resolution_handoffs'] == expected,
        'timestamp_order': bool(len(rows)) and all(np.all(t > 0) for t in (mapped, ready, begin, queued)) and
        bool(np.all((mapped <= ready) & (ready <= begin) & (begin <= queued))),
        'gpu_draw_timestamps': len(rows) == expected and np.count_nonzero(durations >= 0) >= math.ceil(expected * 0.99),
        'realtime_application': args.fps * 0.97 <= analysis['application']['submitted_cadence'].get('fps', 0) <= args.fps * 1.05,
    }
    if args.desktop_csv:
        analysis['desktop'] = desktop_sequence(args.desktop_csv, expected, clock, args.refresh, rows,
                                               Path(str(args.trace) + '.dxgi.csv'))
        checks['desktop'] = analysis['desktop']['verified_sequence']['complete_order'] and display_cadence_passes(
            analysis['desktop']['verified_cadence'], args.fps, args.refresh)
    if args.presentmon_csv:
        analysis['presentmon'] = presentmon_sequence(args.presentmon_csv, rows, expected, clock)
        checks['presentmon'] = analysis['presentmon']['displayed_sequence']['complete_order'] and display_cadence_passes(
            analysis['presentmon']['displayed_cadence'], args.fps, args.refresh)
    analysis['checks'] = {key: bool(value) for key, value in checks.items()}
    analysis['passed'] = all(checks.values())
    return analysis


def pixels(path, ffmpeg, index=None, gray=False):
    video_filter = []
    if index is not None:
        video_filter.append(f'select=eq(n\\,{index})')
    if gray:
        video_filter.extend(('format=yuv420p', 'extractplanes=y'))
    elif index is not None:
        video_filter.append('scale=in_color_matrix=bt709:flags=accurate_rnd+full_chroma_int')
    filters = ['-vf', ','.join(video_filter)] if video_filter else []
    return np.frombuffer(capture([ffmpeg, '-v', 'error', '-nostdin', '-i', str(path), '-map', '0:v:0', *filters,
                                  '-frames:v', '1', '-pix_fmt', 'gray' if gray else 'rgb24', '-threads', '1',
                                  '-f', 'rawvideo', 'pipe:1']), np.uint8)


def area_resize(image, width, height):
    def axis_average(matrix, count, axis):
        rows = np.moveaxis(matrix, axis, -1)
        edges = np.linspace(0, rows.shape[-1], count + 1)
        pixel = np.minimum(np.floor(edges).astype(int), rows.shape[-1] - 1)
        integral = np.concatenate((np.zeros((*rows.shape[:-1], 1)), np.cumsum(rows, axis=-1, dtype=np.float64)), axis=-1)
        totals = integral[..., pixel] + rows[..., pixel] * (edges - pixel)
        return np.moveaxis(np.diff(totals) / np.diff(edges), -1, axis)
    return axis_average(axis_average(image, width, 1), height, 0)


def error_metrics(reference, comparison):
    error = reference.astype(float) - comparison
    mse = float(np.mean(error ** 2))
    return {'mse': mse, 'mae': float(np.mean(np.abs(error))),
            'psnr_db': float(10 * np.log10(255 ** 2 / mse)) if mse else None}


def png_marker(image):
    h, w = image.shape[:2]
    cells = image[h // 12, w // 20 + (2 * np.arange(32) + 1) * w // 160, 1]
    code = int.from_bytes(np.packbits(cells > 128).tobytes(), 'big')
    ident = (code >> 8) & 65535
    return ident if (code >> 24) == 166 and (code & 255) == (ident * 73 + (ident >> 8) * 29 + 199) & 255 else -1


def quality(args):
    video = probe(args.recovered, args.ffprobe)
    w, h = video['width'], video['height']
    target = probe(args.native_png, args.ffprobe)
    tw, th = target['width'], target['height']
    if (tw, th) != (args.target_width, args.target_height):
        raise RuntimeError(f'Unexpected GPU target {tw}x{th}.')
    reference = Path(str(args.output) + '.reference.png')
    source_gray = pixels(args.source, args.ffmpeg, args.index, gray=True).reshape(h, w)
    recovered_gray = pixels(args.recovered, args.ffmpeg, args.index, gray=True).reshape(h, w)
    pristine = np.fromfile(args.source.with_suffix('.background.yuv'), np.uint8, count=w * h).reshape(h, w)
    recovered_rgb = pixels(args.recovered, args.ffmpeg, args.index).reshape(h, w, 3)
    economy_recovered = pixels(args.economy_recovered, args.ffmpeg, args.index).reshape(h, w, 3)
    same_recovery = np.array_equal(recovered_rgb, economy_recovered)
    direct = area_resize(recovered_rgb, tw, th)
    native = pixels(args.native_png, args.ffmpeg).reshape(th, tw, 3)
    economy = pixels(args.economy_png, args.ffmpeg).reshape(th, tw, 3)
    subprocess.run([args.ffmpeg, '-v', 'error', '-nostdin', '-y', '-f', 'rawvideo', '-pixel_format', 'rgb24',
                    '-video_size', f'{tw}x{th}', '-i', 'pipe:0', '-frames:v', '1', str(reference)],
                   input=np.round(direct).astype(np.uint8).tobytes(), check=True)
    x, y = w // 40 * 8, h // 36 * 8
    roi_source = (slice(y + 24, y + h // 5 - 24), slice(x + 24, x + w // 5 - 24))
    roi = (slice(math.ceil((y + 24) * th / h), math.floor((y + h // 5 - 24) * th / h)),
           slice(math.ceil((x + 24) * tw / w), math.floor((x + w // 5 - 24) * tw / w)))
    checker_x = w // 12 * 8
    checker_roi = (roi[0], slice(math.ceil((checker_x + 24) * tw / w), math.floor((checker_x + w // 5 - 24) * tw / w)))
    def signal(image):
        rows = image[roi][:, :, 1].mean(axis=0)
        return rows - rows.mean()
    template = signal(direct)
    contrast = {key: float(signal(image) @ template / (template @ template))
                for key, image in (('direct', direct), ('native_gpu', native), ('economy', economy))}
    palette = []
    for i in range(12):
        sx = (w // 32 * 2) * (i + 2.5)
        sy = (h // 4 * 2) + h // 16
        px, py = round(sx * tw / w), round(sy * th / h)
        palette.append({key: [round(value, 2) for value in image[py - 3:py + 4, px - 3:px + 4].mean(axis=(0, 1))]
                        for key, image in (('reference_rgb', direct), ('native_rgb', native), ('economy_rgb', economy))})
    native_error = error_metrics(direct[roi], native[roi])
    economy_error = error_metrics(direct[roi], economy[roi])
    snapshots = {'native': png_marker(native), 'economy': png_marker(economy)}
    palette_mae = float(np.mean(np.abs(np.array([patch['reference_rgb'] for patch in palette]) -
                                      np.array([patch['native_rgb'] for patch in palette]))))
    return {'passed': same_recovery and all(marker == args.index for marker in snapshots.values()) and palette_mae < 5 and
            0.85 <= contrast['native_gpu'] <= 1.15 and abs(contrast['economy']) < 0.3 and native_error['mse'] < economy_error['mse'],
            'video_index': args.index, 'source_width': w, 'source_height': h, 'target_width': tw, 'target_height': th,
            'snapshot_marker_ids': snapshots, 'native_palette_mean_absolute_error_rgb': palette_mae,
            'same_decoded_4k_frame': bool(same_recovery),
            'decoded_4k_rgb_sha256': hashlib.sha256(recovered_rgb.tobytes()).hexdigest(),
            'roi_2k': [roi[1].start, roi[0].start, roi[1].stop, roi[0].stop],
            'source_fixture_encoding_error_y': error_metrics(pristine[roi_source], source_gray[roi_source]),
            'transport_encoding_error_y': error_metrics(source_gray[roi_source], recovered_gray[roi_source]),
            'native_error_rgb_vs_direct': native_error, 'economy_error_rgb_vs_direct': economy_error,
            'checker_native_error_vs_direct': error_metrics(direct[checker_roi], native[checker_roi]),
            'checker_economy_error_vs_direct': error_metrics(direct[checker_roi], economy[checker_roi]),
            'stripe_contrast_relative_to_reference': contrast, 'palette_patch_centers': palette,
            'reference_sha256': sha256(reference), 'native_sha256': sha256(args.native_png), 'economy_sha256': sha256(args.economy_png)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest='mode', required=True)
    build = commands.add_parser('fixture')
    build.add_argument('output', type=Path)
    build.add_argument('--width', type=int, default=3840)
    build.add_argument('--height', type=int, default=2160)
    build.add_argument('--fps', type=int, default=120)
    build.add_argument('--seconds', type=int, default=120)
    build.add_argument('--static', action='store_true')
    trace = commands.add_parser('evidence')
    trace.add_argument('source', type=Path)
    trace.add_argument('recovered', type=Path)
    trace.add_argument('trace', type=Path)
    trace.add_argument('output', type=Path)
    trace.add_argument('--seconds', type=int, required=True)
    trace.add_argument('--fps', type=int, required=True)
    trace.add_argument('--desktop-csv', type=Path)
    trace.add_argument('--presentmon-csv', type=Path)
    trace.add_argument('--refresh', type=float, default=180.076)
    compare = commands.add_parser('quality')
    compare.add_argument('source', type=Path)
    compare.add_argument('recovered', type=Path)
    compare.add_argument('native_png', type=Path)
    compare.add_argument('economy_png', type=Path)
    compare.add_argument('output', type=Path)
    compare.add_argument('--economy-recovered', type=Path, required=True)
    compare.add_argument('--index', type=int, default=60)
    for command in (trace, compare):
        command.add_argument('--target-width', type=int, default=2560)
        command.add_argument('--target-height', type=int, default=1440)
        command.add_argument('--ffprobe', default='ffprobe')
    for command in (build, trace, compare):
        command.add_argument('--ffmpeg', default='ffmpeg')
    args = parser.parse_args()
    if args.mode == 'fixture':
        if args.seconds < 1 or args.seconds * args.fps >= 65536 or (args.width, args.height) not in ((3840, 2160), (1280, 720)):
            parser.error('Use 3840×2160 or 1280×720 and a frame count between 1 and 65535.')
        fixture(args)
        return 0
    if args.mode == 'evidence' and (args.seconds < 1 or args.fps < 1 or args.refresh <= 0):
        parser.error('Duration, video frame rate and refresh rate must be positive.')
    try:
        result = evidence(args) if args.mode == 'evidence' else quality(args)
    except (OSError, RuntimeError, ValueError, KeyError, IndexError, subprocess.CalledProcessError) as error:
        result = {'passed': False, 'error': str(error)}
    args.output.write_text(json.dumps(result, indent=2) + '\n', encoding='utf-8')
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())

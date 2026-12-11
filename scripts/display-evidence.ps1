function Get-SampleP95([double[]]$Values) {
    if (-not $Values.Count) { return }
    [Array]::Sort($Values)
    [Math]::Round($Values[[Math]::Ceiling(0.95 * $Values.Count) - 1], 3)
}

function Measure-DesktopSequence($Capture, [int]$Period, [int]$Expected, [double]$QpcFrequency, $Paints, [double]$RefreshHz) {
    if ($QpcFrequency -le 0 -or $Period -lt 2 -or $Expected -lt 2) { return }
    $captureRows = @($Capture | Sort-Object { [long]$_.qpc_ticks })
    $valid = @($captureRows | Where-Object { [int]$_.marker_id -ge 0 -and [int]$_.marker_id -lt $Period })
    if ($valid.Count -lt 2) { return }
    $first = $valid[0]
    $firstTick = [long]$first.qpc_ticks
    $endTick = [long]$valid[-1].qpc_ticks
    $msPerTick = 1000 / $QpcFrequency
    $gaps = [Collections.Generic.List[double]]::new()
    $acquireWait = [Collections.Generic.List[double]]::new()
    $acquireLag = [Collections.Generic.List[double]]::new()
    $copyQueue = [Collections.Generic.List[double]]::new()
    $readback = [Collections.Generic.List[double]]::new()
    $updateGaps = [Collections.Generic.List[double]]::new()
    $paintGaps = [Collections.Generic.List[double]]::new()
    $paintDurations = [Collections.Generic.List[double]]::new()
    $compositorLag = [Collections.Generic.List[double]]::new()
    $paintByIndex = @{}
    $fastPaintCount = 0
    [long]$lastPaint = 0
    foreach ($paint in $Paints) {
        $index = [int]$paint.video_index
        $at = [long]$paint.paint_begin_qpc
        $returned = [long]$paint.paint_return_qpc
        if ($at -le $lastPaint -or $returned -lt $at -or $index -ne $paintByIndex.Count -or $index -ge $Expected) { break }
        $paintByIndex[$index] = $paint
        $paintDurations.Add(($returned - $at) * $msPerTick)
        if ($lastPaint) {
            $gapMs = ($at - $lastPaint) * $msPerTick
            $paintGaps.Add($gapMs)
            if ($RefreshHz -gt 0 -and $gapMs -lt 1000 / $RefreshHz) { ++$fastPaintCount }
        }
        $lastPaint = $at
    }
    $traceComplete = $null -ne $Paints -and $Paints.Count -eq $Expected -and $paintByIndex.Count -eq $Expected
    $previous = [int]$first.marker_id
    $position = $previous
    $lastMarkerTick = $firstTick
    [long]$lastUpdate = 0
    $observerBudget = 0
    $possiblyMissedByObserver = 0
    $unresolvedPaintClock = 0
    $paintedBetweenUpdates = 0
    $extraUpdates = 0
    $invalid = 0
    $maxAccumulated = 0
    foreach ($row in $captureRows) {
        $tick = [long]$row.qpc_ticks
        if ($tick -le $lastUpdate) { return }
        if ($lastUpdate) { $updateGaps.Add(($tick - $lastUpdate) * $msPerTick) }
        $previousUpdate = $lastUpdate
        $lastUpdate = $tick
        $accumulated = [int]$row.accumulated_frames
        $maxAccumulated = [Math]::Max($maxAccumulated, $accumulated)
        $extra = [Math]::Max(0, $accumulated - 1)
        $extraUpdates += $extra
        if ([long]$row.acquired_qpc -ge $tick) {
            $acquireLag.Add(([long]$row.acquired_qpc - $tick) * $msPerTick)
            $acquireWait.Add(([long]$row.acquired_qpc - [long]$row.acquire_begin_qpc) * $msPerTick)
        }
        if ([long]$row.copy_queued_qpc -gt 0) {
            $copyQueue.Add(([long]$row.copy_queued_qpc - [long]$row.acquired_qpc) * $msPerTick)
        }
        if ([long]$row.marker_ready_qpc -gt 0 -and [long]$row.copy_queued_qpc -gt 0) {
            $readback.Add(([long]$row.marker_ready_qpc - [long]$row.copy_queued_qpc) * $msPerTick)
        }
        if ($tick -lt $firstTick -or $tick -gt $endTick) { continue }
        $id = [int]$row.marker_id
        $observerBudget += $extra
        if ($id -lt 0 -or $id -ge $Period) {
            ++$invalid
            ++$observerBudget
            continue
        }
        if ($tick -ne $firstTick -and $id -eq $previous) {
            # A later sample with the same ID bounds the start of the next gap.
            $observerBudget = 0
            continue
        }
        if ($tick -ne $firstTick) {
            $jump = ($id - $previous + $Period) % $Period
            if ($jump -gt $Period / 2) { return }
            $possiblyMissedByObserver += [Math]::Min($jump - 1, $observerBudget)
            if ($traceComplete -and $observerBudget -eq 0) {
                for ($i = $position + 1; $i -lt $position + $jump; ++$i) {
                    $paint = $paintByIndex[$i]
                    if ($paint -and [long]$paint.paint_begin_qpc -ge $previousUpdate -and [long]$paint.paint_return_qpc -le $tick) {
                        ++$paintedBetweenUpdates
                    }
                }
            }
            $position += $jump
            if ($position -ge $Expected) { return }
            $gaps.Add(($tick - $lastMarkerTick) * $msPerTick)
        }
        if ($traceComplete) {
            $latency = ($tick - [long]$paintByIndex[$position].paint_begin_qpc) * $msPerTick
            if ($latency -ge 0) { $compositorLag.Add($latency) } else { ++$unresolvedPaintClock }
        }
        $lastMarkerTick = $tick
        $previous = $id
        $observerBudget = 0
    }
    if ($gaps.Count -eq 0) { return }
    $observed = $gaps.Count + 1
    $within = $position - [int]$first.marker_id + 1 - $observed
    [ordered]@{
        FirstMarkerMs = [double]$first.process_elapsed_ms; Observed = $observed; Missing = $Expected - $observed
        BeforeFirst = [int]$first.marker_id; Within = $within; AfterLast = $Expected - 1 - $position
        ExtraDesktopUpdates = $extraUpdates; InvalidBetweenMarkers = $invalid
        PossiblyMissedByObserver = $possiblyMissedByObserver
        MissingBeyondObserverBacklog = $within - $possiblyMissedByObserver
        Fps = [Math]::Round($gaps.Count * $QpcFrequency / ($lastMarkerTick - $firstTick), 3)
        GapP95Ms = Get-SampleP95 $gaps.ToArray()
        GapMaxMs = [Math]::Round(($gaps | Measure-Object -Maximum).Maximum, 3)
        Acquisition = [ordered]@{
            DesktopUpdates = $captureRows.Count; MaxAccumulatedFrames = $maxAccumulated
            InvalidMarkerUpdates = @($captureRows | Where-Object {
                $_.sample_status -eq 'invalid-marker' -or (-not $_.sample_status -and [int]$_.marker_id -eq -1)
            }).Count
            DroppedReadbacks = if ($captureRows[0].PSObject.Properties['sample_status']) {
                @($captureRows | Where-Object sample_status -in 'readback-backlog', 'readback-timeout').Count
            }
            UpdateIntervalP95Ms = Get-SampleP95 $updateGaps.ToArray()
            AcquireWaitP95Ms = Get-SampleP95 $acquireWait.ToArray()
            UpdateToAcquireP95Ms = Get-SampleP95 $acquireLag.ToArray()
            AcquireToCopyQueuedP95Ms = Get-SampleP95 $copyQueue.ToArray()
            StripReadbackP95Ms = Get-SampleP95 $readback.ToArray()
        }
        ApplicationClock = [ordered]@{
            Complete = $traceComplete; Paints = $paintByIndex.Count; PaintIntervalP95Ms = Get-SampleP95 $paintGaps.ToArray()
            PaintDurationP95Ms = Get-SampleP95 $paintDurations.ToArray()
            IntervalsBelowOneRefresh = $fastPaintCount
            PaintBeginToDesktopUpdateP95Ms = Get-SampleP95 $compositorLag.ToArray()
            MatchedPaints = $compositorLag.Count; DesktopUpdatesBeforeTheirPaint = $unresolvedPaintClock
            MissingIdsPaintedBetweenAdjacentDesktopUpdates = $paintedBetweenUpdates
        }
    }
}

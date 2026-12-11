#requires -Version 7.2
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'display-evidence.ps1')

function New-Sample([long]$Tick, [int]$Id, [int]$Accumulated = 1, [string]$Status = 'marker') {
    [pscustomobject]@{ qpc_ticks = $Tick; process_elapsed_ms = $Tick; accumulated_frames = $Accumulated
        marker_id = $Id; acquire_begin_qpc = $Tick - 4; acquired_qpc = $Tick + 1
        copy_queued_qpc = $Tick + 2; marker_ready_qpc = $Tick + 4; sample_status = $Status }
}

$rows = @(
    New-Sample 100 0
    New-Sample 120 2 2
    New-Sample 130 2 2
    New-Sample 140 4
    New-Sample 160 6
    New-Sample 150 -1 1 'readback-backlog'
    New-Sample 170 7
)
$times = 95, 105, 115, 133, 138, 145, 155, 165
$trace = @(for ($i = 0; $i -lt $times.Count; ++$i) {
    [pscustomobject]@{ video_index = $i; paint_begin_qpc = $times[$i]; paint_return_qpc = $times[$i] + 1 }
})
$result = Measure-DesktopSequence $rows 8 8 1000 $trace 180
if ($result.Observed -ne 5 -or $result.Missing -ne 3 -or $result.PossiblyMissedByObserver -ne 2 -or
    $result.MissingBeyondObserverBacklog -ne 1 -or $result.InvalidBetweenMarkers -ne 1 -or
    $result.Acquisition.DroppedReadbacks -ne 1 -or $result.Acquisition.MaxAccumulatedFrames -ne 2 -or
    $result.Acquisition.AcquireWaitP95Ms -ne 5 -or $result.Acquisition.UpdateToAcquireP95Ms -ne 1 -or
    $result.Acquisition.AcquireToCopyQueuedP95Ms -ne 1 -or
    $result.Acquisition.StripReadbackP95Ms -ne 2 -or -not $result.ApplicationClock.Complete -or
    $result.ApplicationClock.MatchedPaints -ne 5 -or $result.ApplicationClock.MissingIdsPaintedBetweenAdjacentDesktopUpdates -ne 1) {
    throw 'Desktop gap attribution or QPC timing failed.'
}

$wrapped = @(New-Sample 100 1; New-Sample 110 2; New-Sample 120 3; New-Sample 130 0)
$result = Measure-DesktopSequence $wrapped 4 6 1000 $null 180
if ($result.Missing -ne 2 -or $result.BeforeFirst -ne 1 -or $result.AfterLast -ne 1 -or
    $result.MissingBeyondObserverBacklog -ne 0 -or $result.ApplicationClock.Complete) {
    throw 'A wrapped sequence or an unobserved edge was classified incorrectly.'
}
$backwards = @(New-Sample 100 4; New-Sample 110 3)
if (Measure-DesktopSequence $backwards 8 8 1000 $null 180) { throw 'A backwards ID was accepted.' }

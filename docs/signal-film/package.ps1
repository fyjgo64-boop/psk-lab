#requires -Version 7.2
[CmdletBinding()]
param([string]$WorkDir='.local/machine', [string]$Output='output/video/PSK_Lab_3199_Machine.mp4')
$ErrorActionPreference = 'Stop'
$work = [IO.Path]::GetFullPath($WorkDir)
$movie = [IO.Path]::GetFullPath($Output)
if ($work -notlike 'D:\*' -or $movie -notlike 'D:\*') { throw 'Render the film on D:.' }
$env:TEMP = $env:TMP = $work
[void](New-Item -ItemType Directory -Force -Path (Split-Path $movie -Parent))
Push-Location -LiteralPath $work
try {
    $book = Get-Content -Raw -Encoding utf8 -LiteralPath 'timing.json' | ConvertFrom-Json
    foreach ($ch in $book) {
        $frames = & ffprobe -v error -select_streams v:0 -show_entries stream=nb_frames -of csv=p=0 "$($ch.id).mp4"
        if ($LASTEXITCODE -or [int]$frames -ne $ch.frames) { throw "Missing or stale chapter $($ch.id)" }
    }
    # Rebuild a common frame clock. Concatenating the per-file rounded durations
    # directly would introduce a small timestamp error at every splice.
    $common = @('-nostdin','-hide_banner','-loglevel','warning','-y','-f','concat','-safe','0','-i','list.txt')
    $bytes = ($book | ForEach-Object { (Get-Item -LiteralPath "$($_.id).mp4").Length } | Measure-Object -Sum).Sum
    if ($book[0].way -and $bytes -lt 87000000) {
        & ffmpeg @common -i voice.wav -f ffmetadata -i chapters.txt -map 0:v:0 -c:v copy -map 1:a:0 -map_metadata 2 -map_chapters 2 -metadata:s:a:0 language=zho -c:a aac -ar 48000 -b:a 80k -movflags +faststart $movie
        if ($LASTEXITCODE) { throw 'Mux failed.' }
    } else {
    $codec = @('-map','0:v:0','-vf','setpts=N/(30*TB)','-r','30','-fps_mode','cfr',
        '-c:v','libx264','-pix_fmt','yuv420p','-threads','12','-preset','faster','-tune','animation',
        '-colorspace','bt709','-color_primaries','bt709','-color_trc','bt709',
        '-b:v','652k','-g','180','-passlogfile','encode-pass')
    Write-Output 'Analyzing scene complexity'
    & ffmpeg @common @codec -pass 1 -an -progress pass1.log -f null NUL
    if ($LASTEXITCODE) { throw 'First pass failed.' }
    Write-Output 'Encoding H.264, AAC and chapters'
    & ffmpeg @common -i voice.wav -f ffmetadata -i chapters.txt @codec -pass 2 -map 1:a:0 -map_metadata 2 -map_chapters 2 -metadata:s:a:0 language=zho -c:a aac -ar 48000 -b:a 80k -movflags +faststart -progress pass2.log $movie
    if ($LASTEXITCODE) { throw 'Second pass failed.' }
    }
    $meta = & ffprobe -v error -show_format -show_streams -show_chapters -of json $movie | ConvertFrom-Json
    $video = $meta.streams | Where-Object codec_type -eq 'video'
    $audio = $meta.streams | Where-Object codec_type -eq 'audio'
    if ($LASTEXITCODE -or $video.codec_name -ne 'h264' -or $audio.codec_name -ne 'aac' -or
        $video.width -ne 1920 -or $video.height -ne 1080 -or $video.avg_frame_rate -ne '30/1' -or
        [int]$video.nb_frames -ne ($book | Measure-Object frames -Sum).Sum -or
        [Math]::Abs([double]$video.duration - [double]$audio.duration) -gt 0.034 -or
        $meta.chapters.Count -ne $book.Count) { throw 'Unexpected output stream properties.' }
    for ($i=0; $i -lt $book.Count; $i++) {
        if ([Math]::Abs([double]$meta.chapters[$i].start_time - $book[$i].start/30.0) -gt 0.001 -or
            $meta.chapters[$i].tags.title -ne "$($book[$i].part) · $($book[$i].title)") { throw "Wrong chapter $i" }
    }
    & ffmpeg -nostdin -v error -xerror -i $movie -map 0:v:0 -map 0:a:0 -f null NUL
    if ($LASTEXITCODE) { throw 'Final decode failed.' }
    Write-Output "Decoded $($video.nb_frames) frames, $($meta.chapters.Count) chapters and Mandarin audio. $movie"
} finally {
    Pop-Location
}

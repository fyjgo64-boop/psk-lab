#requires -Version 7.2
[CmdletBinding()]
param([Parameter(Mandatory)][string]$WorkDir, [int]$Rate=2, [string]$LessonPath=(Join-Path $PSScriptRoot 'lesson.json'))
$ErrorActionPreference = 'Stop'
$target = [IO.Path]::GetFullPath($WorkDir)
if ($target -notlike 'D:\*') { throw 'Keep the generated audio on D:.' }
$voiceDir = Join-Path $target 'voice'
New-Item -Path $voiceDir -ItemType Directory -Force | Out-Null
$env:TEMP=$env:TMP=$target
$speaker = New-Object -ComObject SAPI.SpVoice
$voice = $speaker.GetVoices() | Where-Object { $_.GetDescription() -match 'Huihui' } | Select-Object -First 1
if (-not $voice) {throw 'Install the Mandarin SAPI desktop voice or supply the PCM files.'}
$speaker.Voice = $voice
$speaker.Rate = $Rate
$chapters = Get-Content -Raw -Encoding utf8 -LiteralPath $LessonPath | ConvertFrom-Json
foreach ($chapter in $chapters) {
    $index=0
    foreach ($step in $chapter.steps) {
        $phrase = 0
        foreach ($sentence in $step.text) {
            $audio = New-Object -ComObject SAPI.SpFileStream
            $audio.Format.Type = 22
            $file = Join-Path $voiceDir "$($chapter.id)-$index-$phrase.wav"
            $audio.Open($file,3,$false)
            try {
                $speaker.AudioOutputStream = $audio
                [void]$speaker.Speak($sentence)
            } finally {
                $audio.Close()
            }
            $phrase += 1
        }
        $index += 1
    }
    Write-Output $chapter.id
}

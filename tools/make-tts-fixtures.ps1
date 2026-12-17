<#
.SYNOPSIS
    Generates three text-to-speech recordings of the standard Speak test script with Windows SAPI:
    correct reading, three wrong words, three skipped words. Used to check that a script-restricted
    recogniser does not report the script word when the speaker said something else (D1.11).

.PARAMETER OutDir
    Folder for tts.srt and tts-correct.wav / tts-wrong.wav / tts-skip.wav (16 kHz mono).
#>
param([Parameter(Mandatory)][string]$OutDir)

$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force $OutDir | Out-Null
Add-Type -AssemblyName System.Speech

$script = @(
    "Welcome to the new review experience today",
    "Following the pull requests you follow grouped by readiness",
    "Not ready yet the first blocking reason shows as a chip",
    "Authored shows your team's pull requests in the same list",
    "Required reviews are the pull requests waiting for you",
    "Sorry to interrupt but this part matters a lot",
    "Open a request and it opens beside the list",
    "That is the whole new review experience"
)
$variants = @{
    correct = $script
    wrong   = @($script[0],
                "Following the pull requests you follow grouped by happiness",
                "Not ready yet the first banana reason shows as a chip",
                $script[3],
                "Required reviews are the pull requests dancing for you",
                $script[5], $script[6], $script[7])
    skip    = @($script[0],
                "Following the pull you follow grouped by readiness",
                $script[2],
                "Authored shows your pull requests in the same list",
                $script[4], $script[5],
                "Open a request and it opens the list",
                $script[7])
}

# The SRT carries the correct script; timestamps are placeholders.
$srt = for ($i = 0; $i -lt $script.Count; $i++) {
    "{0}`n00:00:{1:00},000 --> 00:00:{2:00},000`n{3}`n" -f ($i + 1), (3 * $i), (3 * $i + 3), $script[$i]
}
Set-Content -Path (Join-Path $OutDir "tts.srt") -Value ($srt -join "`n") -Encoding UTF8

$synth = New-Object System.Speech.Synthesis.SpeechSynthesizer
$synth.Rate = 0
foreach ($name in $variants.Keys) {
    $inputs = @()
    $i = 0
    foreach ($line in $variants[$name]) {
        $raw = Join-Path $OutDir "$name-$i.raw.wav"
        $synth.SetOutputToWaveFile($raw)
        $synth.Speak($line)
        $synth.SetOutputToNull()
        $wav = Join-Path $OutDir "$name-$i.wav"
        & ffmpeg -y -v error -i $raw -ac 1 -ar 16000 $wav
        Remove-Item $raw
        $inputs += $wav
        $i++
    }
    $args = @("-y", "-v", "error")
    foreach ($w in $inputs) { $args += @("-i", $w) }
    $filter = ""
    for ($k = 0; $k -lt $inputs.Count; $k++) { $filter += "[$k]apad=pad_dur=1.2[p$k];" }
    for ($k = 0; $k -lt $inputs.Count; $k++) { $filter += "[p$k]" }
    $filter += "concat=n=$($inputs.Count):v=0:a=1[out]"
    $args += @("-filter_complex", $filter, "-map", "[out]", "-c:a", "pcm_s16le", (Join-Path $OutDir "tts-$name.wav"))
    & ffmpeg @args
    $inputs | Remove-Item
}
Write-Host "Wrote tts.srt and tts-correct/wrong/skip.wav to $OutDir"

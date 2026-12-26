# Rebuild what changed, then: .\run.ps1 -Play opens the game; without -Play it is a test run
# with no window: [-Frames n] [-Keys '300:A 310:-'], picture in build\screen.bmp
param([string]$Rom = "$env:USERPROFILE\Downloads\NSMBUSA.nds", [int]$Frames = 600, [int]$Seconds = 40, [string]$Keys = '', [switch]$Play)
Set-Location $PSScriptRoot
$env:PATH = "$PSScriptRoot\toolchain\w64devkit\bin;$env:PATH"
$stamp = "build\gen.stamp"
$inputs = Get-Item tools\recomp.py, tools\armc.py, tools\analyze.py, tools\ndsrom.py, build\seeds.txt -ErrorAction SilentlyContinue
$LASTEXITCODE = 0
if (-not (Test-Path $stamp) -or ($inputs | Where-Object { $_.LastWriteTime -gt (Get-Item $stamp).LastWriteTime })) {
    python -I tools\recomp.py $Rom build\gen build\seeds.txt
    if (-not $LASTEXITCODE) { Set-Content $stamp "" }
}
if ($LASTEXITCODE) { exit 1 }
$m = Start-Process toolchain\w64devkit\bin\make.exe -ArgumentList '-j2','SHELL=sh' -NoNewWindow -PassThru -Wait -RedirectStandardOutput build\make.txt -RedirectStandardError build\makeerr.txt
if ($m.ExitCode) { Get-Content build\makeerr.txt | Select-Object -First 20; exit 1 }
if ($Play) { & .\build\nsmb.exe $Rom; exit $LASTEXITCODE }
$p = Start-Process build\nsmb.exe -ArgumentList "`"$Rom`"", $Frames, "`"$Keys`"" -NoNewWindow -PassThru -RedirectStandardOutput build\run.txt -RedirectStandardError build\runerr.txt
if (-not $p.WaitForExit($Seconds * 1000)) { $p.Kill(); $p.WaitForExit(); "stopped after $Seconds s" }
Get-Content build\run.txt -TotalCount 80
Get-Content build\runerr.txt

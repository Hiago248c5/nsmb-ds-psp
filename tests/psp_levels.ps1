# Open levels in PPSSPP and compare the pictures with the PC version: tests\psp_levels.ps1 -Rom path -Levels A02_1,H12_3
# Needs build\levels.exe and build\map.state (tests/build_levels.sh).
param([string]$Rom="$env:USERPROFILE\Downloads\NSMBUSA.nds",[string[]]$Levels,[string]$Keys)
$d="$pwd\toolchain\ppsspp"; $g="$d\memstick\PSP\GAME\NSMB"; $py="$pwd\toolchain\venv\Scripts\python.exe"
if(-not $Keys){ $Keys=[IO.File]::ReadAllText("$pwd\build\lv\keys.txt").Trim() }
$last=[int]([regex]::Matches($Keys,'(\d+):P')|Select-Object -Last 1).Groups[1].Value
if(Test-Path "$g\nsmb.sav"){ Move-Item "$g\nsmb.sav" "$g\before-test.sav" -Force }
foreach($l in $Levels){
    $o="$pwd\build\lvp\$l"; New-Item -ItemType Directory -Force "$o\build","$o\pc\build" | Out-Null; Remove-Item "$g\log.txt","$g\build\*.bmp","$g\nsmb.sav" -ErrorAction SilentlyContinue
    & $py tools\level.py $Rom $l $g; Copy-Item "$g\patch.txt" "$o\pc\patch.txt"; [IO.File]::WriteAllText("$o\pc\skip.txt","3250")
    [IO.File]::WriteAllText("$g\keys.txt","300:A 306:- 600:A 606:- 2800:RIGHT 2810:- $Keys"); [IO.File]::WriteAllText("$g\skip.txt","3250")
    $env:STATE_LOAD="$pwd\build\map.state"; $env:ROM=$Rom
    $pc=Start-Process "$pwd\build\levels.exe" -ArgumentList "`"$Rom`"",($last+2),"`"$Keys`"" -WorkingDirectory "$o\pc" -WindowStyle Hidden -PassThru -RedirectStandardOutput "$o\pc\log.txt"
    $t=Get-Date; $p=Start-Process "$d\PPSSPPWindows64.exe" -ArgumentList "`"$g\EBOOT.PBP`"" -WorkingDirectory $d -PassThru
    while(((Get-Date)-$t).TotalSeconds -lt 110 -and -not $p.HasExited){ Start-Sleep 1; if(Select-String -Path "$g\log.txt" -Pattern "^\[$last\] picture|STOP" -Quiet -ErrorAction SilentlyContinue){break} }
    if(-not $p.HasExited){ [void]$p.CloseMainWindow(); if(-not $p.WaitForExit(6000)){ $p.Kill() } }; [void]$pc.WaitForExit(30000)
    Copy-Item "$g\log.txt" $o; Copy-Item "$g\build\*.bmp" "$o\build"
    $speed=(Select-String -Path "$g\log.txt" -Pattern 'speed (\d+)%' | Select-Object -Skip 1 | ForEach-Object { [int]$_.Matches[0].Groups[1].Value } | Measure-Object -Minimum).Minimum
    "$l $([int]((Get-Date)-$t).TotalSeconds)s min speed $speed% $((Select-String -Path "$g\log.txt" -Pattern 'STOP.*|not drawn.*|unmapped.*' | Select-Object -First 2 | ForEach-Object { $_.Matches[0].Value }) -join '; ') $(& $py tests\picdiff.py $o)"
}
Remove-Item "$g\keys.txt","$g\skip.txt","$g\patch.txt","$g\nsmb.sav" -ErrorAction SilentlyContinue
if(Test-Path "$g\before-test.sav"){ Move-Item "$g\before-test.sav" "$g\nsmb.sav" }

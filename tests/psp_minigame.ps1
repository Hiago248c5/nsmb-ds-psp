# Open one minigame in PPSSPP with the pen only and compare with the PC pictures: tests\psp_minigame.ps1 -Name var3 -Tab 170 -X 223 -Y 72
# Needs build\mg\<name> (tests/minigames.sh, which also lists tab, x and y).
param([string]$Name="var3",[int]$Tab=170,[int]$X=223,[int]$Y=72)
$d="$pwd\toolchain\ppsspp"; $g="$d\memstick\PSP\GAME\NSMB"; $o="$pwd\build\mgp\$Name"
New-Item -ItemType Directory -Force "$o\build","$o\pc\build" | Out-Null; Remove-Item "$g\log.txt","$g\build\*.bmp" -ErrorAction SilentlyContinue
$k="400:T150,131 412:- 700:T123,144 712:- 870:T46,$Tab 882:- 950:T$X,$Y 962:- 1100:P 1200:P 1210:T128,150 1222:- 1300:P 1310:T128,96 1316:T128,80 1322:T140,60 1328:T160,40 1334:- 1420:P 1430:T60,120 1436:T80,110 1442:T110,90 1448:- 1520:P"
if(Test-Path "$g\nsmb.sav"){ Move-Item "$g\nsmb.sav" "$g\before-test.sav" -Force }
[IO.File]::WriteAllText("$g\keys.txt",$k); [IO.File]::WriteAllText("$g\skip.txt","1090")
$t=Get-Date; $p=Start-Process "$d\PPSSPPWindows64.exe" -ArgumentList "`"$g\EBOOT.PBP`"" -WorkingDirectory $d -PassThru
while(((Get-Date)-$t).TotalSeconds -lt 110 -and -not $p.HasExited){ Start-Sleep 1; if(Select-String -Path "$g\log.txt" -Pattern '^\[1520\] picture|STOP' -Quiet -ErrorAction SilentlyContinue){break} }
if(-not $p.HasExited){ [void]$p.CloseMainWindow(); if(-not $p.WaitForExit(6000)){ $p.Kill() } }
Copy-Item "$g\log.txt" $o; Copy-Item "$g\build\*.bmp" "$o\build"
foreach($n in 1100,1200,1300,1420,1520){ Copy-Item "build\mg\$Name\build\shot0$n.bmp" "$o\pc\build" }
"$Name $([int]((Get-Date)-$t).TotalSeconds)s $((Select-String -Path "$g\log.txt" -Pattern 'STOP.*|not drawn.*|unmapped.*' | Select-Object -First 2 | ForEach-Object { $_.Matches[0].Value }) -join '; ') $(& toolchain\venv\Scripts\python.exe tests\picdiff.py $o)"
Remove-Item "$g\keys.txt","$g\skip.txt","$g\nsmb.sav" -ErrorAction SilentlyContinue
if(Test-Path "$g\before-test.sav"){ Move-Item "$g\before-test.sav" "$g\nsmb.sav" }

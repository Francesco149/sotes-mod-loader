# C:\sml-win\launch.ps1 — run by the interactive task sml-win-launch: start the exe named in launch.txt (line 1 =
# game dir, line 2 = exe, line 3 = a dev-server port: no oss_loader.cfg needed for it, line 4 = arguments) in the desktop session, detached; record the pid.
$l = Get-Content C:\sml-win\launch.txt
if ($l.Count -gt 2 -and $l[2]) { $env:OSS_DEVSERVER = $l[2] }
$a = @{ FilePath = (Join-Path $l[0] $l[1]); WorkingDirectory = $l[0]; PassThru = $true }
if ($l.Count -gt 3 -and $l[3]) { $a.ArgumentList = $l[3] }
$p = Start-Process @a
"$($p.Id)" | Set-Content C:\sml-win\pid.txt

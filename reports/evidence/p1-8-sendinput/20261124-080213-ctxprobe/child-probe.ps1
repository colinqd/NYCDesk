Add-Type -Path 'd:\MyProg\NYCDesk\build\coord-tmp\ctxprobe-type.ps1' -ErrorAction Stop
'child pid=' + $PID + ' session=' + [System.Diagnostics.Process]::GetCurrentProcess().SessionId
[Ctx]::Probe()

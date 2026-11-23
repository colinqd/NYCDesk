@echo off
powershell -NoProfile -ExecutionPolicy Bypass -File "C:\NYCDeskTest\agent.ps1" -Action probe -Mode capture -Level gdi -Frames 10 -TimeoutSec 120 > C:\NYCDeskTest\logs\task-D-gdi.log 2>&1
echo exit=%ERRORLEVEL% >> C:\NYCDeskTest\logs\task-D-gdi.log


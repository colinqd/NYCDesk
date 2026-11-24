@echo off
set NYCDESK_TRACE_INPUT=1
"d:\MyProg\NYCDesk\build\win_media\nycdesk_host.exe" --listen 127.0.0.1:51901 --max-messages 1 > "d:\MyProg\NYCDesk\reports\evidence\p1-8-sendinput\20261124-080649-real\point0.host.out.log" 2> "d:\MyProg\NYCDesk\reports\evidence\p1-8-sendinput\20261124-080649-real\point0.host.err.log"

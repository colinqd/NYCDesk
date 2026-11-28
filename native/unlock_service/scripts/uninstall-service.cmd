@echo off
rem 卸载 NYCDeskInput 服务（需要管理员）：先停再删，顺序由 BuildUninstallPlan 决定。
setlocal
set "EXE=%~dp0..\nycdesk_unlock_service.exe"
if not exist "%EXE%" (
  echo ERROR: 找不到 "%EXE%"。
  exit /b 1
)
net session >nul 2>&1
if errorlevel 1 (
  echo ERROR: 需要管理员权限。请右键“以管理员身份运行”。
  exit /b 1
)
"%EXE%" uninstall
exit /b %ERRORLEVEL%

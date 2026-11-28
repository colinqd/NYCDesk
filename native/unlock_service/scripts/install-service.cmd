@echo off
rem 安装 NYCDeskInput 服务（需要管理员）：把同目录上一级的 nycdesk_unlock_service.exe 登记进 SCM。
rem
rem 为什么脚本只做“转调”而不自己拼 sc 参数：安装计划在 control.cpp 里，由单测逐条钉住。
rem 脚本再拼一份，迟早出现“脚本装的”和“程序卸载的”名字/参数不一致，而那种错只在真装时暴露。
setlocal
set "EXE=%~dp0..\nycdesk_unlock_service.exe"
if not exist "%EXE%" (
  echo ERROR: 找不到 "%EXE%"，请先构建 nycdesk_unlock_service 目标。
  exit /b 1
)
net session >nul 2>&1
if errorlevel 1 (
  echo ERROR: 需要管理员权限。请右键“以管理员身份运行”。
  exit /b 1
)
"%EXE%" install
exit /b %ERRORLEVEL%

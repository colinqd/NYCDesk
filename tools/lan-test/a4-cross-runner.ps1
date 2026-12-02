# A4 跨机 LAN 轮编排脚本（默认：本机 host <-> .92 client）。
#
# 默认方向 -Direction local-host：host 在**本机**监听 0.0.0.0:47777（P1-8 已验证本机 47777
# 入站可从局域网访问），client 在 **.92** 上回连 <本机IP>:47777，因此无需新增 .92 放行。
# .92 端通过管理共享 C$ 投放临时脚本，再由交互式计划任务（默认 NYCDesk_env）执行。
#
# 默认轮次（local-host）：
#   media   : 本机 host（--video --frames 300） -> .92 client（收 300 帧，存 cross300.bmp 后取回）
#   input   : 本机 host（--echo-input --echo-only） -> .92 client（--input-selftest）
#   longrun : 本机 host（--video --frames 0） -> .92 client（--receive-sec 300 + 采样）
#
# 可选方向 -Direction remote-host（旧方向，必须先在 .92 入站放行 -Port）：
#   media/longrun: .92 host -> 本机 client
#
# 默认 -DryRun:$true：只打印将执行的命令/远端脚本，不写文件、不跑 schtasks、不起进程。
# 真正执行时本机与 .92 都不得有其它 nycdesk_host/client 在跑（脚本会先做本机守卫）。
#
# 用法：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\lan-test\a4-cross-runner.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\lan-test\a4-cross-runner.ps1 `
#     -DryRun:$false -RemotePassword <密码> -Rounds media,input,longrun
#   powershell ... -DryRun:$false -Direction remote-host -Port 47778   # 需 .92 放行 47778
#
# 退出码：0 = 预演或全部 PASS；1 = 判据 FAIL；2 = 环境/部署错误；3 = 端口未放行/防火墙。
#
# 注意：
#   * `--save-frame-last` 在 CLI 里是开关，BMP 路径由 `--save-frame <bmp>` 给出。
#   * local-host 方向只依赖本机 47777 入站；remote-host 方向必须在 .92 放行 -Port。
#   * 计划任务约定：NYCDesk_env 在交互会话执行 C:\nycdesk-lan\job.cmd（历史部署方式）。

[CmdletBinding()]
param(
  [ValidateSet('media', 'input', 'longrun')]
  [string[]]$Rounds = @('media', 'input', 'longrun'),

  [ValidateSet('local-host', 'remote-host')]
  [string]$Direction = 'local-host',

  [string]$LanHostIp = '192.168.110.92',
  # 本机已放行的入站端口（P1-8 验证过 47777）。
  [int]$Port = 47777,

  # input 轮本机 host 的监听端口；0 = 与 Port 相同（不同轮次串行，端口可复用）。
  [int]$Port2 = 0,

  # 空 = reports\evidence\p1-lan-a4-cross\<yyyyMMdd-HHmmss>
  [string]$EvidenceDir = '',

  [bool]$DryRun = $true,

  [string]$RemoteRoot = 'C:\nycdesk-lan',
  [string]$RemoteTaskName = 'NYCDesk_env',
  [string]$RemoteUser = 'chome',
  [string]$RemotePassword = '',

  [int]$MediaFrames = 300,
  [int]$InputEchoWaitMs = 1500,
  [int]$LongrunSeconds = 300,
  [int]$StatsSeconds = 60,

  [int]$PortWaitSec = 40,
  [int]$ClientTimeoutSec = 420,
  [int]$HostExitWaitSec = 60,
  [int]$LongrunTimeoutSec = 900
)

$ErrorActionPreference = 'Stop'

$scriptRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$repoRoot = Split-Path -Parent (Split-Path -Parent $scriptRoot)
$hostExe = Join-Path $repoRoot 'build\win_media\nycdesk_host.exe'
$clientExe = Join-Path $repoRoot 'build\win_media\nycdesk_client.exe'

$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
if ([string]::IsNullOrWhiteSpace($EvidenceDir)) {
  $EvidenceDir = Join-Path $repoRoot ('reports\evidence\p1-lan-a4-cross\' + $stamp)
}
$evidenceDir = $EvidenceDir
if ($Port2 -eq 0) { $Port2 = $Port }
if ([string]::IsNullOrWhiteSpace($RemotePassword)) {
  $RemotePassword = [Environment]::GetEnvironmentVariable('NYCDESK_LAN_PASSWORD')
}

$remoteRel = $RemoteRoot -replace '^[A-Za-z]:\\?', ''
$script:remoteRootShare = '\\' + $LanHostIp + '\C$\' + $remoteRel
$script:remoteLogShare = Join-Path $script:remoteRootShare 'logs'
$script:remoteScriptShare = Join-Path $script:remoteRootShare 'a4-cross'

$script:checks = New-Object System.Collections.ArrayList
$script:logLines = New-Object System.Collections.ArrayList
$script:exitCode = 0

function Write-Log {
  param([string]$Text)
  Write-Host $Text
  [void]$script:logLines.Add($Text)
}

function Add-Check {
  param([string]$Round, [string]$Name, [bool]$Ok, [string]$Detail)
  [void]$script:checks.Add([pscustomobject]@{ Round = $Round; Name = $Name; Ok = $Ok; Detail = $Detail })
  $status = 'FAIL'
  if ($Ok) { $status = 'PASS' }
  Write-Log ('[{0}] {1} :: {2}  {3}' -f $status, $Round, $Name, $Detail)
}

function Get-Number {
  param([string]$Text, [string]$Pattern)
  if ([string]::IsNullOrEmpty($Text)) { return $null }
  $match = [regex]::Match($Text, $Pattern)
  if (-not $match.Success) { return $null }
  return [double]::Parse($match.Groups[1].Value, [System.Globalization.CultureInfo]::InvariantCulture)
}

function Get-Line {
  param([string]$Text, [string]$Pattern)
  if ([string]::IsNullOrEmpty($Text)) { return '' }
  $match = [regex]::Match($Text, $Pattern)
  if ($match.Success) { return $match.Value }
  return ''
}

function ConvertTo-ArgLine {
  param([string[]]$ArgList)
  $quoted = @()
  foreach ($arg in $ArgList) {
    if ($arg -match '[\s"]') { $quoted += ('"' + ($arg -replace '"', '\"') + '"') } else { $quoted += $arg }
  }
  return ($quoted -join ' ')
}

function ConvertTo-PsLiteral {
  param([string]$Value)
  return ("'" + ($Value -replace "'", "''") + "'")
}

function Get-LocalIpTowards {
  param([string]$Target)
  $udp = New-Object System.Net.Sockets.UdpClient
  try {
    $udp.Connect($Target, 9)
    $endpoint = $udp.Client.LocalEndPoint
    if ($null -ne $endpoint) { return $endpoint.Address.ToString() }
    return ''
  } catch {
    return ''
  } finally {
    $udp.Close()
  }
}

function Ensure-EvidenceDir {
  if ($DryRun) { return }
  New-Item -ItemType Directory -Force -Path $evidenceDir | Out-Null
}

function Save-CommandPlan {
  param([string]$Name, [string[]]$Lines)
  if ($DryRun) { return }
  Set-Content -LiteralPath (Join-Path $evidenceDir $Name) -Value ($Lines -join "`r`n") -Encoding UTF8
}

function New-RemoteProcessScript {
  param([string]$Root, [string]$ExeName, [string]$Tag, [string[]]$ArgList, [int]$WaitSec)
  $argLiteral = (@($ArgList | ForEach-Object { ConvertTo-PsLiteral $_ }) -join ', ')
  $lines = @(
    '# generated by tools/lan-test/a4-cross-runner.ps1',
    '$ErrorActionPreference = ''Continue''',
    ('$root = ' + (ConvertTo-PsLiteral $Root)),
    '$logDir = Join-Path $root ''logs''',
    'New-Item -ItemType Directory -Force -Path $logDir | Out-Null',
    ('$out = Join-Path $logDir ' + (ConvertTo-PsLiteral ($Tag + '.out.log'))),
    ('$err = Join-Path $logDir ' + (ConvertTo-PsLiteral ($Tag + '.err.log'))),
    ('$result = Join-Path $logDir ' + (ConvertTo-PsLiteral ($Tag + '.result.log'))),
    'Remove-Item $out, $err, $result -Force -ErrorAction SilentlyContinue',
    ('$argList = @(' + $argLiteral + ')'),
    ('$exe = Join-Path $root ' + (ConvertTo-PsLiteral $ExeName)),
    '$proc = Start-Process -FilePath $exe -ArgumentList $argList -WindowStyle Hidden -PassThru -RedirectStandardOutput $out -RedirectStandardError $err',
    ('$finished = $proc.WaitForExit(' + ($WaitSec * 1000) + ')'),
    'if (-not $finished) { try { $proc.Kill() } catch { } }',
    '$code = -999',
    'try { if ($proc.HasExited) { $code = $proc.ExitCode } } catch { }',
    ('Add-Content -Path $result -Value (''exit='' + $code + '' finished='' + $finished)'),
    ''
  )
  return ($lines -join "`r`n")
}

function Publish-RemoteJob {
  param([string]$Name, [string]$ScriptText)
  if ($DryRun) { return $true }
  New-Item -ItemType Directory -Force -Path $script:remoteScriptShare | Out-Null
  Set-Content -LiteralPath (Join-Path $script:remoteScriptShare ($Name + '.ps1')) -Value $ScriptText -Encoding UTF8
  $remoteScriptPath = $RemoteRoot + '\a4-cross\' + $Name + '.ps1'
  $consolePath = $RemoteRoot + '\logs\' + $Name + '.console.log'
  $jobLines = @(
    '@echo off',
    ('powershell -NoProfile -ExecutionPolicy Bypass -File "' + $remoteScriptPath + '" > "' + $consolePath + '" 2>&1'),
    ('echo exit=%ERRORLEVEL% >> "' + $consolePath + '"')
  )
  Set-Content -LiteralPath (Join-Path $script:remoteRootShare 'job.cmd') -Value ($jobLines -join "`r`n") -Encoding ASCII
  return $true
}

function Start-RemoteJob {
  $pwdDisplay = '***'
  if ([string]::IsNullOrWhiteSpace($RemotePassword)) {
    $pwdDisplay = '<未设置: -RemotePassword 或 NYCDESK_LAN_PASSWORD>'
  }
  Write-Log ('[REMOTE] schtasks /run /s {0} /u {1} /p {2} /tn {3}' -f $LanHostIp, $RemoteUser, $pwdDisplay, $RemoteTaskName)
  if ($DryRun) { return $true }
  $output = & schtasks /run /s $LanHostIp /u $RemoteUser /p $RemotePassword /tn $RemoteTaskName 2>&1 | Out-String
  if ($LASTEXITCODE -ne 0) {
    Write-Log ('[REMOTE] schtasks 失败: ' + $output.Trim())
    return $false
  }
  return $true
}

function Wait-RemoteConsole {
  param([string]$Name, [int]$TimeoutSec)
  if ($DryRun) { return $null }
  $path = Join-Path $script:remoteLogShare ($Name + '.console.log')
  $deadline = (Get-Date).AddSeconds($TimeoutSec)
  while ((Get-Date) -lt $deadline) {
    if (Test-Path -LiteralPath $path) {
      $text = Get-Content -LiteralPath $path -Raw -ErrorAction SilentlyContinue
      if ($null -ne $text -and $text -match 'exit=\d+') { return $text }
    }
    Start-Sleep -Milliseconds 500
  }
  return $null
}

function Get-RemoteText {
  param([string]$Name)
  if ($DryRun) { return '' }
  $path = Join-Path $script:remoteLogShare $Name
  if (-not (Test-Path -LiteralPath $path)) { return '' }
  $text = Get-Content -LiteralPath $path -Raw -ErrorAction SilentlyContinue
  if ($null -eq $text) { return '' }
  return $text
}

function Get-RemoteConsoleDone {
  param([string]$Name)
  $text = Get-RemoteText -Name ($Name + '.console.log')
  if ($text -match 'exit=\d+') { return $text }
  return $null
}

function Wait-RemotePort {
  param([string]$Tag, [int]$TimeoutSec)
  if ($DryRun) { return $null }
  $path = Join-Path $script:remoteLogShare ($Tag + '.out.log')
  $deadline = (Get-Date).AddSeconds($TimeoutSec)
  while ((Get-Date) -lt $deadline) {
    if (Test-Path -LiteralPath $path) {
      $text = Get-Content -LiteralPath $path -Raw -ErrorAction SilentlyContinue
      if ($null -ne $text) {
        $match = [regex]::Match($text, 'port=(\d+)')
        if ($match.Success) { return [int]$match.Groups[1].Value }
      }
    }
    Start-Sleep -Milliseconds 250
  }
  return $null
}

function Copy-RemoteLogFile {
  param([string]$RemoteName, [string]$LocalName)
  if ($DryRun) { return $false }
  $source = Join-Path $script:remoteLogShare $RemoteName
  if (-not (Test-Path -LiteralPath $source)) { return $false }
  $target = Join-Path $evidenceDir $LocalName
  Copy-Item -LiteralPath $source -Destination $target -Force -ErrorAction SilentlyContinue
  return (Test-Path -LiteralPath $target)
}

function Copy-RemoteRootFile {
  param([string]$RemoteName, [string]$LocalPath)
  if ($DryRun) { return $false }
  $source = Join-Path $script:remoteRootShare $RemoteName
  if (-not (Test-Path -LiteralPath $source)) { return $false }
  Copy-Item -LiteralPath $source -Destination $LocalPath -Force -ErrorAction SilentlyContinue
  return (Test-Path -LiteralPath $LocalPath)
}

function Start-LocalProcess {
  param([string]$Exe, [string[]]$ArgList, [string]$WorkDir)
  $info = New-Object System.Diagnostics.ProcessStartInfo
  $info.FileName = $Exe
  $info.Arguments = (ConvertTo-ArgLine $ArgList)
  $info.WorkingDirectory = $WorkDir
  $info.UseShellExecute = $false
  $info.RedirectStandardOutput = $true
  $info.RedirectStandardError = $true
  $process = New-Object System.Diagnostics.Process
  $process.StartInfo = $info
  [void]$process.Start()
  return $process
}

function Start-LocalHostWithPort {
  param([string]$Exe, [string[]]$ArgList, [string]$Round, [int]$ExpectedPort, [string]$CheckPrefix)
  try {
    $process = Start-LocalProcess -Exe $Exe -ArgList $ArgList -WorkDir $repoRoot
  } catch {
    Write-Log ('[ERROR] 本机 host 启动失败: ' + $_.Exception.Message)
    Add-Check $Round ($CheckPrefix + '_started') $false $_.Exception.Message
    return $null
  }
  $portTask = $process.StandardOutput.ReadLineAsync()
  $firstLine = ''
  if ($portTask.Wait(15000)) { $firstLine = $portTask.Result }
  $portMatch = [regex]::Match($firstLine, 'port=(\d+)')
  if ([string]::IsNullOrWhiteSpace($firstLine) -or -not $portMatch.Success) {
    Write-Log '[ERROR] 本机 host 未打印 port='
    try { $process.Kill() } catch { }
    Add-Check $Round ($CheckPrefix + '_port') $false ('first_line=' + $firstLine)
    return $null
  }
  $actualPort = [int]$portMatch.Groups[1].Value
  Write-Log ('[INFO] 本机 host port=' + $actualPort)
  Add-Check $Round ($CheckPrefix + '_port_matches') ($actualPort -eq $ExpectedPort) ('printed=' + $actualPort + ' expected=' + $ExpectedPort)
  return [pscustomobject]@{
    Process   = $process
    Port      = $actualPort
    FirstLine = $firstLine
    OutTask   = $process.StandardOutput.ReadToEndAsync()
    ErrTask   = $process.StandardError.ReadToEndAsync()
  }
}

function Invoke-LocalProcess {
  param([string]$Exe, [string[]]$ArgList, [string]$OutName, [string]$ErrName, [int]$TimeoutSec)
  $process = Start-LocalProcess -Exe $Exe -ArgList $ArgList -WorkDir $repoRoot
  $outTask = $process.StandardOutput.ReadToEndAsync()
  $errTask = $process.StandardError.ReadToEndAsync()
  $finished = $process.WaitForExit($TimeoutSec * 1000)
  if (-not $finished) { try { $process.Kill() } catch { } }
  $outText = ''
  $errText = ''
  try { $outText = $outTask.Result } catch { }
  try { $errText = $errTask.Result } catch { }
  Set-Content -LiteralPath (Join-Path $evidenceDir $OutName) -Value $outText -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir $ErrName) -Value $errText -Encoding UTF8
  $exitCode = -999
  try { if ($process.HasExited) { $exitCode = $process.ExitCode } } catch { }
  return [pscustomobject]@{ ExitCode = $exitCode; Finished = $finished; Stdout = $outText; Stderr = $errText }
}

function Get-BmpSize {
  param([string]$Path)
  if (-not (Test-Path -LiteralPath $Path)) { return $null }
  $stream = [System.IO.File]::OpenRead($Path)
  try {
    $buffer = New-Object byte[] 54
    [void]$stream.Read($buffer, 0, 54)
    $width = [BitConverter]::ToInt32($buffer, 18)
    $height = [BitConverter]::ToInt32($buffer, 22)
    $bytes = (Get-Item -LiteralPath $Path).Length
    return [pscustomobject]@{ Width = $width; Height = $height; Bytes = $bytes }
  } finally {
    $stream.Close()
  }
}

function New-RemoteListenerScript {
  param([string]$Root, [int]$ListenPort, [int]$HoldSec, [string]$ResultName)
  $lines = @(
    '# generated by tools/lan-test/a4-cross-runner.ps1',
    '$ErrorActionPreference = ''Continue''',
    ('$logDir = Join-Path ' + (ConvertTo-PsLiteral $Root) + ' ''logs'''),
    'New-Item -ItemType Directory -Force -Path $logDir | Out-Null',
    ('$result = Join-Path $logDir ' + (ConvertTo-PsLiteral $ResultName)),
    'Remove-Item $result -Force -ErrorAction SilentlyContinue',
    'try {',
    ('  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Any, ' + $ListenPort + ')'),
    '  $listener.Start()',
    '  Add-Content -Path $result -Value ''listening''',
    ('  $deadline = (Get-Date).AddSeconds(' + $HoldSec + ')'),
    '  while ((Get-Date) -lt $deadline) {',
    '    Start-Sleep -Milliseconds 200',
    '    if ($listener.Pending()) { $client = $listener.AcceptTcpClient(); $client.Close(); break }',
    '  }',
    '  $listener.Stop()',
    '  Add-Content -Path $result -Value ''done''',
    '} catch {',
    '  Add-Content -Path $result -Value (''error: '' + $_.Exception.Message)',
    '}'
  )
  return ($lines -join "`r`n")
}

function New-RemoteProbeScript {
  param([string]$Root, [string]$TargetHost, [int]$TargetPort, [string]$ResultName)
  $lines = @(
    '# generated by tools/lan-test/a4-cross-runner.ps1',
    '$ErrorActionPreference = ''Continue''',
    ('$logDir = Join-Path ' + (ConvertTo-PsLiteral $Root) + ' ''logs'''),
    'New-Item -ItemType Directory -Force -Path $logDir | Out-Null',
    ('$result = Join-Path $logDir ' + (ConvertTo-PsLiteral $ResultName)),
    'Remove-Item $result -Force -ErrorAction SilentlyContinue',
    'try {',
    ('  $ok = Test-NetConnection -ComputerName ' + (ConvertTo-PsLiteral $TargetHost) + ' -Port ' + $TargetPort + ' -InformationLevel Quiet -WarningAction SilentlyContinue'),
    '  Add-Content -Path $result -Value (''reachable='' + $ok)',
    '} catch {',
    '  Add-Content -Path $result -Value ''reachable=False''',
    '}'
  )
  return ($lines -join "`r`n")
}

function Test-TcpConnect {
  param([string]$Computer, [int]$TcpPort, [int]$TimeoutMs)
  $client = New-Object System.Net.Sockets.TcpClient
  try {
    $task = $client.BeginConnect($Computer, $TcpPort, $null, $null)
    if (-not $task.AsyncWaitHandle.WaitOne($TimeoutMs)) { return $false }
    $client.EndConnect($task)
    return $true
  } catch {
    return $false
  } finally {
    $client.Close()
  }
}

# .92 作为监听端：起临时 listener，本机用 TCP 连接探测（比空敲 Test-NetConnection 更能区分
# 「防火墙丢弃」和「没有进程监听」——后者这里不存在，因为 listener 已先起来）。
function Test-RemoteInboundPort {
  param([int]$TcpPort)
  Write-Log ('[PRECHECK] .92 临时监听 0.0.0.0:' + $TcpPort + '，本机探测 ' + $LanHostIp + ':' + $TcpPort)
  if ($DryRun) {
    Write-Log ('[DRY-RUN] .92: TcpListener(Any,' + $TcpPort + ') 保持 30s；本机 Test-NetConnection -ComputerName ' + $LanHostIp + ' -Port ' + $TcpPort)
    return $true
  }
  $name = 'a4cross-precheck-' + $stamp
  $resultName = 'precheck-listener-' + $stamp + '.result.log'
  $scriptText = New-RemoteListenerScript -Root $RemoteRoot -ListenPort $TcpPort -HoldSec 30 -ResultName $resultName
  [void](Publish-RemoteJob -Name $name -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) { return $false }
  $resultPath = Join-Path $script:remoteLogShare $resultName
  $deadline = (Get-Date).AddSeconds(20)
  $listening = $false
  while ((Get-Date) -lt $deadline) {
    if (Test-Path -LiteralPath $resultPath) {
      $text = Get-Content -LiteralPath $resultPath -Raw -ErrorAction SilentlyContinue
      if ($null -ne $text -and $text -match 'listening') { $listening = $true; break }
      if ($null -ne $text -and $text -match 'error:') {
        Write-Log ('[PRECHECK] .92 监听失败: ' + $text.Trim())
        return $false
      }
    }
    Start-Sleep -Milliseconds 300
  }
  if (-not $listening) {
    Write-Log '[PRECHECK] .92 临时 listener 未在 20s 内就绪（计划任务未启动或 SMB 不可达）'
    return $false
  }
  $ok = Test-TcpConnect -Computer $LanHostIp -TcpPort $TcpPort -TimeoutMs 3000
  Write-Log ('[PRECHECK] 本机 -> ' + $LanHostIp + ':' + $TcpPort + ' reachable=' + $ok)
  [void](Wait-RemoteConsole -Name $name -TimeoutSec 45)
  [void](Copy-RemoteLogFile -RemoteName ($name + '.console.log') -LocalName 'precheck-remote-console.log')
  return $ok
}

# 本机作为监听端（local-host 的 media/longrun 与 input 轮）：本机起临时 listener，
# .92 在 schtasks 交互会话里用 Test-NetConnection 回连探测。
function Test-LocalInboundPort {
  param([int]$TcpPort)
  $localIp = Get-LocalIpTowards -Target $LanHostIp
  if ([string]::IsNullOrWhiteSpace($localIp)) {
    Write-Log '[PRECHECK] 无法确定本机 LAN IP'
    return $false
  }
  Write-Log ('[PRECHECK] 本机临时监听 0.0.0.0:' + $TcpPort + '，.92 探测 ' + $localIp + ':' + $TcpPort)
  if ($DryRun) {
    Write-Log ('[DRY-RUN] 本机 TcpListener(Any,' + $TcpPort + ')；.92 执行 Test-NetConnection -ComputerName ' + $localIp + ' -Port ' + $TcpPort)
    return $true
  }
  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Any, $TcpPort)
  try {
    $listener.Start()
  } catch {
    Write-Log ('[PRECHECK] 本机监听失败: ' + $_.Exception.Message)
    return $false
  }
  try {
    $name = 'a4cross-probe-' + $stamp
    $resultName = 'precheck-probe-' + $stamp + '.result.log'
    $scriptText = New-RemoteProbeScript -Root $RemoteRoot -TargetHost $localIp -TargetPort $TcpPort -ResultName $resultName
    [void](Publish-RemoteJob -Name $name -ScriptText $scriptText)
    if (-not (Start-RemoteJob)) { return $false }
    $resultPath = Join-Path $script:remoteLogShare $resultName
    $deadline = (Get-Date).AddSeconds(30)
    while ((Get-Date) -lt $deadline) {
      if (Test-Path -LiteralPath $resultPath) {
        $text = Get-Content -LiteralPath $resultPath -Raw -ErrorAction SilentlyContinue
        if ($null -ne $text -and $text -match 'reachable=(True|False)') {
          [void](Wait-RemoteConsole -Name $name -TimeoutSec 45)
          $ok = $text -match 'reachable=True'
          Write-Log ('[PRECHECK] .92 -> ' + $localIp + ':' + $TcpPort + ' reachable=' + $ok)
          return $ok
        }
      }
      Start-Sleep -Milliseconds 300
    }
    Write-Log '[PRECHECK] .92 回连探测结果超时'
    return $false
  } finally {
    $listener.Stop()
  }
}

function Invoke-MediaLocalHostRound {
  $round = 'media'
  $tag = 'a4cross-media-' + $stamp
  $bmpPath = Join-Path $evidenceDir 'media-frame.bmp'
  $remoteBmp = 'cross300.bmp'
  $remoteBmpPath = $RemoteRoot + '\' + $remoteBmp
  $localIp = Get-LocalIpTowards -Target $LanHostIp
  $localIpText = $localIp
  if ([string]::IsNullOrWhiteSpace($localIpText)) { $localIpText = '<本机LAN-IP>' }
  $hostArgs = @('--listen', ('0.0.0.0:' + $Port), '--print-port', '--video', '--fps', '30', '--frames', "$MediaFrames", '--insecure-plaintext', '--allow-unauthenticated')
  $clientArgs = @('--host', $localIpText, '--port', "$Port", '--insecure-plaintext', '--frames', "$MediaFrames",
                  '--save-frame', $remoteBmpPath, '--save-frame-last', '--timeout-ms', '120000')
  Write-Log ''
  Write-Log '===== ROUND media（本机 host -> .92 client，local-host）====='
  Save-CommandPlan -Name 'media.command.txt' -Lines @(
    ('LOCAL host   : ' + $hostExe + ' ' + (ConvertTo-ArgLine $hostArgs)),
    ('REMOTE client: ' + $RemoteRoot + '\nycdesk_client.exe ' + (ConvertTo-ArgLine $clientArgs)),
    ('REMOTE job   : schtasks /run /s ' + $LanHostIp + ' /u ' + $RemoteUser + ' /p *** /tn ' + $RemoteTaskName)
  )
  Write-Log ('[CMD] local host: ' + (ConvertTo-ArgLine $hostArgs))
  Write-Log ('[CMD] remote client: nycdesk_client.exe ' + (ConvertTo-ArgLine $clientArgs))
  if ($DryRun) {
    Write-Log ('[DRY-RUN] .92 client 回连 ' + $localIpText + ':' + $Port + '；BMP 取回 ' + $bmpPath)
    Write-Log '[DRY-RUN] 判据：capture_degraded=1 / frames=300 / dropped=0 / decode_errors=0 / BMP 1920x1080'
    return
  }
  if (-not (Test-Path -LiteralPath $hostExe)) {
    Write-Log ('[ERROR] 缺少本机 host: ' + $hostExe)
    Add-Check $round 'local_host_exists' $false $hostExe
    $script:exitCode = 2
    return
  }
  if ([string]::IsNullOrWhiteSpace($localIp)) {
    Write-Log '[ERROR] 无法确定本机 LAN IP，.92 client 无目标可连'
    Add-Check $round 'local_ip' $false '空'
    $script:exitCode = 2
    return
  }
  # 清掉上一次残留，避免把旧 BMP 当成本轮证据。
  $remoteBmpShare = Join-Path $script:remoteRootShare $remoteBmp
  if (Test-Path -LiteralPath $remoteBmpShare) { Remove-Item -LiteralPath $remoteBmpShare -Force -ErrorAction SilentlyContinue }
  $hostInfo = Start-LocalHostWithPort -Exe $hostExe -ArgList $hostArgs -Round $round -ExpectedPort $Port -CheckPrefix 'local_host'
  if ($null -eq $hostInfo) { $script:exitCode = 2; return }
  $scriptText = New-RemoteProcessScript -Root $RemoteRoot -ExeName 'nycdesk_client.exe' -Tag $tag -ArgList $clientArgs -WaitSec ($ClientTimeoutSec + 60)
  [void](Publish-RemoteJob -Name $tag -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) {
    try { $hostInfo.Process.Kill() } catch { }
    Add-Check $round 'remote_job_started' $false 'schtasks /run 失败'
    $script:exitCode = 2
    return
  }
  $consoleText = Wait-RemoteConsole -Name $tag -TimeoutSec ($ClientTimeoutSec + 60)
  if ($null -eq $consoleText) { Write-Log '[WARN] .92 client 未在等待窗口内退出（console 无 exit=）' }
  $hostExited = $hostInfo.Process.WaitForExit(($HostExitWaitSec + 60) * 1000)
  if (-not $hostExited) { try { $hostInfo.Process.Kill() } catch { } }
  $hostRest = ''
  $hostErr = ''
  try { $hostRest = $hostInfo.OutTask.Result } catch { }
  try { $hostErr = $hostInfo.ErrTask.Result } catch { }
  $hostOut = $hostInfo.FirstLine + "`n" + $hostRest
  Set-Content -LiteralPath (Join-Path $evidenceDir 'media.host.out.log') -Value $hostOut -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir 'media.host.err.log') -Value $hostErr -Encoding UTF8
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'media.client.out.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'media.client.err.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'media.console.log')
  if (-not (Copy-RemoteRootFile -RemoteName $remoteBmp -LocalPath $bmpPath)) {
    Write-Log ('[WARN] 未取回远端 BMP: ' + $remoteBmpPath)
  }
  $clientOut = ''
  $clientErr = ''
  $clientOutPath = Join-Path $evidenceDir 'media.client.out.log'
  $clientErrPath = Join-Path $evidenceDir 'media.client.err.log'
  if (Test-Path -LiteralPath $clientOutPath) { $clientOut = Get-Content -LiteralPath $clientOutPath -Raw -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $clientErrPath) { $clientErr = Get-Content -LiteralPath $clientErrPath -Raw -ErrorAction SilentlyContinue }
  if ($null -eq $clientOut) { $clientOut = '' }
  if ($null -eq $clientErr) { $clientErr = '' }

  $hostState = Get-Line $hostOut 'host_state .*capture_degraded=\d+.*'
  $hostTx = Get-Line $hostOut 'video_tx frames=\d+.*'
  $clientRx = Get-Line $clientOut 'video_rx frames=\d+.*'
  $clientSaved = Get-Line $clientOut 'saved .*'
  if ($hostState -ne '') { Write-Log ('[raw:media] host: ' + $hostState) }
  if ($hostTx -ne '') { Write-Log ('[raw:media] host: ' + $hostTx) }
  if ($clientRx -ne '') { Write-Log ('[raw:media] client: ' + $clientRx) }
  if ($clientSaved -ne '') { Write-Log ('[raw:media] client: ' + $clientSaved) }
  if ($hostErr.Trim() -ne '') { Write-Log ('[raw:media] host stderr: ' + (($hostErr.Trim() -split "`r?`n") -join ' | ')) }
  if ($clientErr.Trim() -ne '') { Write-Log ('[raw:media] client stderr: ' + (($clientErr.Trim() -split "`r?`n") -join ' | ')) }

  $degraded = Get-Number $hostOut 'capture_degraded=(\d+)'
  $rxFrames = Get-Number $clientOut 'video_rx frames=(\d+)'
  $dropped = Get-Number $clientOut 'video_rx .*dropped=(\d+)'
  $decodeErrors = Get-Number $clientOut 'video_rx .*decode_errors=(\d+)'
  $bmp = Get-BmpSize -Path $bmpPath
  $bmpOk = $false
  $bmpDetail = $bmpPath + ' 缺失'
  if ($null -ne $bmp) {
    $bmpOk = (($bmp.Width -eq 1920) -and ([math]::Abs($bmp.Height) -eq 1080))
    $bmpDetail = ('w=' + $bmp.Width + ' h=' + $bmp.Height + ' bytes=' + $bmp.Bytes)
  }

  Add-Check $round 'capture_degraded_1' (($null -ne $degraded) -and ($degraded -eq 1)) ('capture_degraded=' + $degraded)
  Add-Check $round 'frames_eq_300' (($null -ne $rxFrames) -and ($rxFrames -eq $MediaFrames)) ('frames=' + $rxFrames + ' expected=' + $MediaFrames)
  Add-Check $round 'dropped_0' (($null -ne $dropped) -and ($dropped -eq 0)) ('dropped=' + $dropped)
  Add-Check $round 'decode_errors_0' (($null -ne $decodeErrors) -and ($decodeErrors -eq 0)) ('decode_errors=' + $decodeErrors)
  Add-Check $round 'bmp_1920x1080' $bmpOk $bmpDetail
}

function Invoke-MediaRound {
  if ($Direction -eq 'remote-host') {
    Invoke-MediaRemoteHostRound
  } else {
    Invoke-MediaLocalHostRound
  }
}

function Invoke-MediaRemoteHostRound {
  $round = 'media'
  $tag = 'a4cross-media-' + $stamp
  Write-Log ''
  Write-Log '===== ROUND media（.92 host -> 本机 client）====='
  $bmpPath = Join-Path $evidenceDir 'media-frame.bmp'
  $remoteArgs = @('--listen', ('0.0.0.0:' + $Port), '--print-port', '--video', '--fps', '30', '--frames', "$MediaFrames", '--insecure-plaintext', '--allow-unauthenticated')
  $localArgs = @('--host', $LanHostIp, '--port', "$Port", '--insecure-plaintext', '--frames', "$MediaFrames",
                 '--save-frame', $bmpPath, '--save-frame-last', '--timeout-ms', '120000')
  $remoteWaitSec = [int][math]::Ceiling($MediaFrames / 2.0) + 180
  Save-CommandPlan -Name 'media.command.txt' -Lines @(
    ('REMOTE host : ' + $RemoteRoot + '\nycdesk_host.exe ' + (ConvertTo-ArgLine $remoteArgs)),
    ('REMOTE job  : schtasks /run /s ' + $LanHostIp + ' /u ' + $RemoteUser + ' /p *** /tn ' + $RemoteTaskName),
    ('LOCAL client: ' + $clientExe + ' ' + (ConvertTo-ArgLine $localArgs))
  )
  Write-Log ('[CMD] remote host: nycdesk_host.exe ' + (ConvertTo-ArgLine $remoteArgs))
  Write-Log ('[CMD] local client: ' + (ConvertTo-ArgLine $localArgs))
  if ($DryRun) {
    Write-Log '[DRY-RUN] 将远端脚本投放到 ' + $script:remoteScriptShare + ' 后 schtasks /run；本机 client 同步执行。'
    Write-Log '[DRY-RUN] 判据：capture_degraded=1 / frames=300 / dropped=0 / decode_errors=0 / BMP 1920x1080'
    return
  }
  if (-not (Test-Path -LiteralPath $clientExe)) {
    Write-Log ('[ERROR] 缺少本机 client: ' + $clientExe)
    Add-Check $round 'local_client_exists' $false $clientExe
    $script:exitCode = 2
    return
  }
  $scriptText = New-RemoteProcessScript -Root $RemoteRoot -ExeName 'nycdesk_host.exe' -Tag $tag -ArgList $remoteArgs -WaitSec $remoteWaitSec
  [void](Publish-RemoteJob -Name $tag -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) {
    Add-Check $round 'remote_job_started' $false 'schtasks /run 失败'
    $script:exitCode = 2
    return
  }
  $actualPort = Wait-RemotePort -Tag $tag -TimeoutSec $PortWaitSec
  if ($null -eq $actualPort) {
    Write-Log ('[ERROR] .92 host 未在 ' + $PortWaitSec + 's 内打印 port=（防火墙/计划任务/会话问题）')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'media.host.out.log')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'media.host.err.log')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'media.console.log')
    Add-Check $round 'remote_host_port' $false '未打印 port='
    $script:exitCode = 2
    return
  }
  Write-Log ('[INFO] .92 host port=' + $actualPort)
  Add-Check $round 'remote_host_port_matches' ($actualPort -eq $Port) ('printed=' + $actualPort + ' expected=' + $Port)

  try {
    $clientResult = Invoke-LocalProcess -Exe $clientExe -ArgList $localArgs -OutName 'media.client.out.log' -ErrName 'media.client.err.log' -TimeoutSec $ClientTimeoutSec
  } catch {
    Write-Log ('[ERROR] 本机 client 启动失败: ' + $_.Exception.Message)
    Add-Check $round 'local_client_started' $false $_.Exception.Message
    $script:exitCode = 2
    return
  }
  $consoleText = Wait-RemoteConsole -Name $tag -TimeoutSec $HostExitWaitSec
  if ($null -eq $consoleText) { Write-Log '[WARN] .92 host 未在等待窗口内退出（console 无 exit=）' }
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'media.host.out.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'media.host.err.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'media.console.log')

  $hostOut = ''
  $hostErr = ''
  $hostPath = Join-Path $evidenceDir 'media.host.out.log'
  $hostErrPath = Join-Path $evidenceDir 'media.host.err.log'
  if (Test-Path -LiteralPath $hostPath) { $hostOut = Get-Content -LiteralPath $hostPath -Raw -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $hostErrPath) { $hostErr = Get-Content -LiteralPath $hostErrPath -Raw -ErrorAction SilentlyContinue }
  if ($null -eq $hostOut) { $hostOut = '' }
  if ($null -eq $hostErr) { $hostErr = '' }
  $clientOut = $clientResult.Stdout
  $clientErr = $clientResult.Stderr

  $hostState = Get-Line $hostOut 'host_state .*capture_degraded=\d+.*'
  $hostTx = Get-Line $hostOut 'video_tx frames=\d+.*'
  $clientRx = Get-Line $clientOut 'video_rx frames=\d+.*'
  $clientSaved = Get-Line $clientOut 'saved .*'
  if ($hostState -ne '') { Write-Log ('[raw:media] host: ' + $hostState) }
  if ($hostTx -ne '') { Write-Log ('[raw:media] host: ' + $hostTx) }
  if ($clientRx -ne '') { Write-Log ('[raw:media] client: ' + $clientRx) }
  if ($clientSaved -ne '') { Write-Log ('[raw:media] client: ' + $clientSaved) }
  if ($hostErr.Trim() -ne '') { Write-Log ('[raw:media] host stderr: ' + (($hostErr.Trim() -split "`r?`n") -join ' | ')) }
  if ($clientErr.Trim() -ne '') { Write-Log ('[raw:media] client stderr: ' + (($clientErr.Trim() -split "`r?`n") -join ' | ')) }

  $degraded = Get-Number $hostOut 'capture_degraded=(\d+)'
  $rxFrames = Get-Number $clientOut 'video_rx frames=(\d+)'
  $dropped = Get-Number $clientOut 'video_rx .*dropped=(\d+)'
  $decodeErrors = Get-Number $clientOut 'video_rx .*decode_errors=(\d+)'
  $bmp = Get-BmpSize -Path $bmpPath
  $bmpOk = $false
  $bmpDetail = $bmpPath + ' 缺失'
  if ($null -ne $bmp) {
    $bmpOk = (($bmp.Width -eq 1920) -and ([math]::Abs($bmp.Height) -eq 1080))
    $bmpDetail = ('w=' + $bmp.Width + ' h=' + $bmp.Height + ' bytes=' + $bmp.Bytes)
  }

  Add-Check $round 'capture_degraded_1' (($null -ne $degraded) -and ($degraded -eq 1)) ('capture_degraded=' + $degraded)
  Add-Check $round 'frames_eq_300' (($null -ne $rxFrames) -and ($rxFrames -eq $MediaFrames)) ('frames=' + $rxFrames + ' expected=' + $MediaFrames)
  Add-Check $round 'dropped_0' (($null -ne $dropped) -and ($dropped -eq 0)) ('dropped=' + $dropped)
  Add-Check $round 'decode_errors_0' (($null -ne $decodeErrors) -and ($decodeErrors -eq 0)) ('decode_errors=' + $decodeErrors)
  Add-Check $round 'bmp_1920x1080' $bmpOk $bmpDetail
  if ($clientResult.ExitCode -ne 0) {
    Write-Log ('[WARN] 本机 client exit=' + $clientResult.ExitCode + ' finished=' + $clientResult.Finished)
  }
}

function Invoke-InputRound {
  $round = 'input'
  $tag = 'a4cross-input-' + $stamp
  Write-Log ''
  Write-Log '===== ROUND input（本机 host -> .92 client）====='
  $localIp = Get-LocalIpTowards -Target $LanHostIp
  if ([string]::IsNullOrWhiteSpace($localIp)) { $localIp = '<本机LAN-IP>' }
  $localArgs = @('--listen', ('0.0.0.0:' + $Port2), '--print-port', '--echo-input', '--echo-only', '--max-messages', '0', '--insecure-plaintext', '--allow-unauthenticated')
  $remoteArgs = @('--host', $localIp, '--port', "$Port2", '--insecure-plaintext', '--input-selftest',
                  '--input-echo-wait', "$InputEchoWaitMs", '--timeout-ms', '60000')
  Save-CommandPlan -Name 'input.command.txt' -Lines @(
    ('LOCAL host  : ' + $hostExe + ' ' + (ConvertTo-ArgLine $localArgs)),
    ('REMOTE client: ' + $RemoteRoot + '\nycdesk_client.exe ' + (ConvertTo-ArgLine $remoteArgs)),
    ('REMOTE job  : schtasks /run /s ' + $LanHostIp + ' /u ' + $RemoteUser + ' /p *** /tn ' + $RemoteTaskName)
  )
  Write-Log ('[CMD] local host: ' + (ConvertTo-ArgLine $localArgs))
  Write-Log ('[CMD] remote client: nycdesk_client.exe ' + (ConvertTo-ArgLine $remoteArgs))
  if ($DryRun) {
    Write-Log '[DRY-RUN] 先由 .92 回连探测本机 ' + $Port2 + ' 端口，再起本机 host 与远端 client。'
    Write-Log '[DRY-RUN] 判据：input_echo ok:true received=15 expected=15 / rejected=0'
    return
  }
  if (-not (Test-Path -LiteralPath $hostExe)) {
    Write-Log ('[ERROR] 缺少本机 host: ' + $hostExe)
    Add-Check $round 'local_host_exists' $false $hostExe
    $script:exitCode = 2
    return
  }
  if (-not (Test-LocalInboundPort -TcpPort $Port2)) {
    $rule = 'NYCDesk LAN TCP ' + $Port2
    Write-Log ('[PRECHECK] 本机入站端口 ' + $Port2 + ' 未放行/不可达（.92 无法回连）。需在本机执行（管理员）：')
    Write-Log ('  netsh advfirewall firewall add rule name="' + $rule + '" dir=in action=allow protocol=TCP localport=' + $Port2)
    Add-Check $round 'local_inbound_reachable' $false ('tcp ' + $Port2 + ' blocked')
    $script:exitCode = 3
    return
  }
  Add-Check $round 'local_inbound_reachable' $true ('tcp ' + $Port2)
  # 预检 listener 刚释放，给内核一点时间回收同一端口，避免 host 绑定失败。
  Start-Sleep -Milliseconds 500

  $hostProcess = $null
  try {
    $hostProcess = Start-LocalProcess -Exe $hostExe -ArgList $localArgs -WorkDir $repoRoot
  } catch {
    Write-Log ('[ERROR] 本机 host 启动失败: ' + $_.Exception.Message)
    Add-Check $round 'local_host_started' $false $_.Exception.Message
    $script:exitCode = 2
    return
  }
  $portTask = $hostProcess.StandardOutput.ReadLineAsync()
  $firstLine = ''
  if ($portTask.Wait(15000)) { $firstLine = $portTask.Result }
  $portMatch = [regex]::Match($firstLine, 'port=(\d+)')
  if ([string]::IsNullOrWhiteSpace($firstLine) -or -not $portMatch.Success) {
    Write-Log '[ERROR] 本机 host 未打印 port='
    try { $hostProcess.Kill() } catch { }
    Add-Check $round 'local_host_port' $false ('first_line=' + $firstLine)
    $script:exitCode = 2
    return
  }
  $actualPort = [int]$portMatch.Groups[1].Value
  Write-Log ('[INFO] 本机 host port=' + $actualPort)
  Add-Check $round 'local_host_port_matches' ($actualPort -eq $Port2) ('printed=' + $actualPort + ' expected=' + $Port2)
  $hostOutTask = $hostProcess.StandardOutput.ReadToEndAsync()
  $hostErrTask = $hostProcess.StandardError.ReadToEndAsync()

  $scriptText = New-RemoteProcessScript -Root $RemoteRoot -ExeName 'nycdesk_client.exe' -Tag $tag -ArgList $remoteArgs -WaitSec 90
  [void](Publish-RemoteJob -Name $tag -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) {
    try { $hostProcess.Kill() } catch { }
    Add-Check $round 'remote_job_started' $false 'schtasks /run 失败'
    $script:exitCode = 2
    return
  }
  $consoleText = Wait-RemoteConsole -Name $tag -TimeoutSec 120
  if ($null -eq $consoleText) { Write-Log '[WARN] .92 client 未在 120s 内退出（console 无 exit=）' }
  $hostExited = $hostProcess.WaitForExit(20000)
  if (-not $hostExited) { try { $hostProcess.Kill() } catch { } }
  $hostRest = ''
  $hostErr = ''
  try { $hostRest = $hostOutTask.Result } catch { }
  try { $hostErr = $hostErrTask.Result } catch { }
  $hostOut = $firstLine + "`n" + $hostRest
  Set-Content -LiteralPath (Join-Path $evidenceDir 'input.host.out.log') -Value $hostOut -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir 'input.host.err.log') -Value $hostErr -Encoding UTF8
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'input.client.out.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'input.client.err.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'input.console.log')

  $clientOut = ''
  $clientErr = ''
  $clientOutPath = Join-Path $evidenceDir 'input.client.out.log'
  $clientErrPath = Join-Path $evidenceDir 'input.client.err.log'
  if (Test-Path -LiteralPath $clientOutPath) { $clientOut = Get-Content -LiteralPath $clientOutPath -Raw -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $clientErrPath) { $clientErr = Get-Content -LiteralPath $clientErrPath -Raw -ErrorAction SilentlyContinue }
  if ($null -eq $clientOut) { $clientOut = '' }
  if ($null -eq $clientErr) { $clientErr = '' }

  $echoLine = Get-Line $clientOut 'input_echo ok:(true|false) received=\d+ expected=\d+ mismatches=\d+'
  $statsLine = Get-Line $hostOut 'input_stats .*rejected=\d+.*'
  if ($echoLine -ne '') { Write-Log ('[raw:input] client: ' + $echoLine) }
  if ($statsLine -ne '') { Write-Log ('[raw:input] host: ' + $statsLine) }
  if ($clientErr.Trim() -ne '') { Write-Log ('[raw:input] client stderr: ' + (($clientErr.Trim() -split "`r?`n") -join ' | ')) }

  $received = Get-Number $clientOut 'input_echo ok:(?:true|false) received=(\d+)'
  $expected = Get-Number $clientOut 'input_echo ok:(?:true|false) received=\d+ expected=(\d+)'
  $echoOk = ($echoLine -match 'ok:true')
  $rejected = Get-Number $hostOut 'input_stats .*rejected=(\d+)'

  Add-Check $round 'echo_ok_true' $echoOk ('line=' + $echoLine)
  Add-Check $round 'received_15_expected_15' (($null -ne $received) -and ($null -ne $expected) -and ($received -eq 15) -and ($expected -eq 15)) ('received=' + $received + ' expected=' + $expected)
  Add-Check $round 'rejected_0' (($null -ne $rejected) -and ($rejected -eq 0)) ('rejected=' + $rejected)
}

# ---- 采样逻辑复用 tools\test\longrun-video.ps1（复制，不 import）----
function New-LinePump {
  param([System.IO.StreamReader]$Reader)
  return @{
    Reader  = $Reader
    Pending = $Reader.ReadLineAsync()
    Lines   = (New-Object System.Collections.Generic.List[string])
  }
}

function Pump-Lines {
  param($Pump)
  while (($null -ne $Pump.Pending) -and $Pump.Pending.IsCompleted) {
    $line = $null
    try { $line = $Pump.Pending.Result } catch { $line = $null }
    if ($null -eq $line) {
      $Pump.Pending = $null
      break
    }
    $Pump.Lines.Add($line)
    $Pump.Pending = $Pump.Reader.ReadLineAsync()
  }
}

function Invoke-LongrunLocalHostRound {
  $round = 'longrun'
  $tag = 'a4cross-longrun-' + $stamp
  $localIp = Get-LocalIpTowards -Target $LanHostIp
  $localIpText = $localIp
  if ([string]::IsNullOrWhiteSpace($localIpText)) { $localIpText = '<本机LAN-IP>' }
  $hostArgs = @('--listen', ('0.0.0.0:' + $Port), '--print-port', '--video', '--fps', '30', '--frames', '0', '--insecure-plaintext', '--allow-unauthenticated')
  $clientArgs = @('--host', $localIpText, '--port', "$Port", '--insecure-plaintext', '--receive-sec', "$LongrunSeconds",
                  '--stats-interval', "$StatsSeconds", '--timeout-ms', '60000')
  Write-Log ''
  Write-Log ('===== ROUND longrun（本机 host -> .92 client，local-host，' + $LongrunSeconds + 's）=====')
  Save-CommandPlan -Name 'longrun.command.txt' -Lines @(
    ('LOCAL host   : ' + $hostExe + ' ' + (ConvertTo-ArgLine $hostArgs)),
    ('REMOTE client: ' + $RemoteRoot + '\nycdesk_client.exe ' + (ConvertTo-ArgLine $clientArgs)),
    ('REMOTE job   : schtasks /run /s ' + $LanHostIp + ' /u ' + $RemoteUser + ' /p *** /tn ' + $RemoteTaskName)
  )
  Write-Log ('[CMD] local host: ' + (ConvertTo-ArgLine $hostArgs))
  Write-Log ('[CMD] remote client: nycdesk_client.exe ' + (ConvertTo-ArgLine $clientArgs))
  if ($DryRun) {
    Write-Log ('[DRY-RUN] 本机 host 发帧，.92 client 连续收 ' + $LongrunSeconds + 's，每 ' + $StatsSeconds + 's 打一行 video_progress。')
    Write-Log '[DRY-RUN] 判据：fps p05>=20 / dropped=0 / decode_errors=0 / assemble_errors=0 / reconnects=0'
    return
  }
  if (-not (Test-Path -LiteralPath $hostExe)) {
    Write-Log ('[ERROR] 缺少本机 host: ' + $hostExe)
    Add-Check $round 'local_host_exists' $false $hostExe
    $script:exitCode = 2
    return
  }
  if ([string]::IsNullOrWhiteSpace($localIp)) {
    Write-Log '[ERROR] 无法确定本机 LAN IP，.92 client 无目标可连'
    Add-Check $round 'local_ip' $false '空'
    $script:exitCode = 2
    return
  }
  $hostInfo = Start-LocalHostWithPort -Exe $hostExe -ArgList $hostArgs -Round $round -ExpectedPort $Port -CheckPrefix 'local_host'
  if ($null -eq $hostInfo) { $script:exitCode = 2; return }
  $scriptText = New-RemoteProcessScript -Root $RemoteRoot -ExeName 'nycdesk_client.exe' -Tag $tag -ArgList $clientArgs -WaitSec ($LongrunSeconds + 180)
  [void](Publish-RemoteJob -Name $tag -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) {
    try { $hostInfo.Process.Kill() } catch { }
    Add-Check $round 'remote_job_started' $false 'schtasks /run 失败'
    $script:exitCode = 2
    return
  }
  $started = Get-Date
  $watchdogSeconds = [math]::Max($LongrunTimeoutSec, $LongrunSeconds + 180)
  $samples = New-Object System.Collections.Generic.List[string]
  $samples.Add('elapsed_s,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects')
  $nextSampleAt = 0
  $consoleText = $null
  $timedOut = $false
  while ($true) {
    $elapsed = [int]((Get-Date) - $started).TotalSeconds
    if ($elapsed -ge $nextSampleAt) {
      $remoteOut = Get-RemoteText -Name ($tag + '.out.log')
      $latest = $null
      foreach ($line in ($remoteOut -split "`r?`n")) {
        if ($line -match '^video_progress ') { $latest = $line }
      }
      $framesTotal = $null
      $intervalFps = $null
      $dropped = $null
      $decodeErrors = $null
      $assembleErrors = $null
      $reconnects = $null
      if ($null -ne $latest) {
        $framesTotal = Get-Number $latest 'frames_total=(\d+)'
        $intervalFps = Get-Number $latest 'interval_fps=([0-9.]+)'
        $dropped = Get-Number $latest 'dropped=(\d+)'
        $decodeErrors = Get-Number $latest 'decode_errors=(\d+)'
        $assembleErrors = Get-Number $latest 'assemble_errors=(\d+)'
        $reconnects = Get-Number $latest 'reconnects=(\d+)'
      }
      $samples.Add(('{0},{1},{2},{3},{4},{5},{6}' -f $elapsed, $framesTotal, $intervalFps, $dropped, $decodeErrors, $assembleErrors, $reconnects))
      Write-Log ('[sample:longrun] t={0}s frames={1} interval_fps={2}' -f $elapsed, $framesTotal, $intervalFps)
      $nextSampleAt = $elapsed + 30
    }
    $consoleText = Get-RemoteConsoleDone -Name $tag
    if ($null -ne $consoleText) { break }
    if ($elapsed -ge $watchdogSeconds) {
      Write-Log ('[ERROR] .92 client 超过 {0}s 仍未退出' -f $watchdogSeconds)
      $timedOut = $true
      break
    }
    Start-Sleep -Milliseconds 500
  }
  if ($null -eq $consoleText) { $consoleText = Wait-RemoteConsole -Name $tag -TimeoutSec 60 }
  if ($null -eq $consoleText) { Write-Log '[WARN] .92 client 未退出（console 无 exit=）' }
  $hostExited = $hostInfo.Process.WaitForExit(($HostExitWaitSec + 60) * 1000)
  if (-not $hostExited) { try { $hostInfo.Process.Kill() } catch { } }
  $hostRest = ''
  $hostErr = ''
  try { $hostRest = $hostInfo.OutTask.Result } catch { }
  try { $hostErr = $hostInfo.ErrTask.Result } catch { }
  $hostOut = $hostInfo.FirstLine + "`n" + $hostRest
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.host.out.log') -Value $hostOut -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.host.err.log') -Value $hostErr -Encoding UTF8
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'longrun.client.out.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'longrun.client.err.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'longrun.console.log')
  $clientStdout = ''
  $clientStderr = ''
  $clientOutPath = Join-Path $evidenceDir 'longrun.client.out.log'
  $clientErrPath = Join-Path $evidenceDir 'longrun.client.err.log'
  if (Test-Path -LiteralPath $clientOutPath) { $clientStdout = Get-Content -LiteralPath $clientOutPath -Raw -ErrorAction SilentlyContinue }
  if (Test-Path -LiteralPath $clientErrPath) { $clientStderr = Get-Content -LiteralPath $clientErrPath -Raw -ErrorAction SilentlyContinue }
  if ($null -eq $clientStdout) { $clientStdout = '' }
  if ($null -eq $clientStderr) { $clientStderr = '' }
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.samples.csv') -Value ($samples -join "`r`n") -Encoding UTF8

  $rxLine = Get-Line $clientStdout 'video_rx frames=\d+.*'
  if ($rxLine -ne '') { Write-Log ('[raw:longrun] client: ' + $rxLine) }
  if ($clientStderr.Trim() -ne '') { Write-Log ('[raw:longrun] client stderr: ' + (($clientStderr.Trim() -split "`r?`n") -join ' | ')) }
  if ($timedOut) { Write-Log '[WARN] .92 client 被 watchdog 等待结束' }
  if ($hostErr.Trim() -ne '') { Write-Log ('[raw:longrun] host stderr: ' + (($hostErr.Trim() -split "`r?`n") -join ' | ')) }

  $dropped = Get-Number $clientStdout 'video_rx .*dropped=(\d+)'
  $decodeErrors = Get-Number $clientStdout 'video_rx .*decode_errors=(\d+)'
  $assembleErrors = Get-Number $clientStdout 'video_rx .*assemble_errors=(\d+)'
  $reconnects = Get-Number $clientStdout 'video_rx .*reconnects=(\d+)'

  # p05：跳过第一个区间（解码器预热），与 longrun-video.ps1 口径一致。
  $fpsValues = @()
  foreach ($line in ($clientStdout -split "`r?`n")) {
    if ($line -match '^video_progress ') {
      $value = Get-Number $line 'interval_fps=([0-9.]+)'
      if ($null -ne $value) { $fpsValues += $value }
    }
  }
  $steadyFps = @()
  if ($fpsValues.Count -gt 1) {
    $steadyFps = @($fpsValues[1..($fpsValues.Count - 1)])
  } else {
    $steadyFps = @($fpsValues)
  }
  $p05 = $null
  if ($steadyFps.Count -gt 0) {
    $sorted = @($steadyFps | Sort-Object)
    $p05 = $sorted[[int][math]::Floor(0.05 * ($sorted.Count - 1))]
  }

  Add-Check $round 'fps_p05_ge_20' (($null -ne $p05) -and ($p05 -ge 20)) ('p05=' + $p05 + ' samples=' + $steadyFps.Count)
  Add-Check $round 'dropped_0' (($null -ne $dropped) -and ($dropped -eq 0)) ('dropped=' + $dropped)
  Add-Check $round 'decode_errors_0' (($null -ne $decodeErrors) -and ($decodeErrors -eq 0)) ('decode_errors=' + $decodeErrors)
  Add-Check $round 'assemble_errors_0' (($null -ne $assembleErrors) -and ($assembleErrors -eq 0)) ('assemble_errors=' + $assembleErrors)
  Add-Check $round 'reconnects_0' (($null -ne $reconnects) -and ($reconnects -eq 0)) ('reconnects=' + $reconnects)
}

function Invoke-LongrunRound {
  if ($Direction -eq 'remote-host') {
    Invoke-LongrunRemoteHostRound
  } else {
    Invoke-LongrunLocalHostRound
  }
}

function Invoke-LongrunRemoteHostRound {
  $round = 'longrun'
  $tag = 'a4cross-longrun-' + $stamp
  Write-Log ''
  Write-Log '===== ROUND longrun（.92 host -> 本机 client，' + $LongrunSeconds + 's）====='
  $remoteArgs = @('--listen', ('0.0.0.0:' + $Port), '--print-port', '--video', '--fps', '30', '--frames', '0', '--insecure-plaintext', '--allow-unauthenticated')
  $localArgs = @('--host', $LanHostIp, '--port', "$Port", '--insecure-plaintext', '--receive-sec', "$LongrunSeconds",
                 '--stats-interval', "$StatsSeconds", '--timeout-ms', '60000')
  $remoteWaitSec = $LongrunSeconds + 180
  Save-CommandPlan -Name 'longrun.command.txt' -Lines @(
    ('REMOTE host : ' + $RemoteRoot + '\nycdesk_host.exe ' + (ConvertTo-ArgLine $remoteArgs)),
    ('REMOTE job  : schtasks /run /s ' + $LanHostIp + ' /u ' + $RemoteUser + ' /p *** /tn ' + $RemoteTaskName),
    ('LOCAL client: ' + $clientExe + ' ' + (ConvertTo-ArgLine $localArgs))
  )
  Write-Log ('[CMD] remote host: nycdesk_host.exe ' + (ConvertTo-ArgLine $remoteArgs))
  Write-Log ('[CMD] local client: ' + (ConvertTo-ArgLine $localArgs))
  if ($DryRun) {
    Write-Log '[DRY-RUN] 远端 host 起监听后，本机 client 连续收 ' + $LongrunSeconds + 's，每 ' + $StatsSeconds + 's 打一行 video_progress。'
    Write-Log '[DRY-RUN] 判据：fps p05>=20 / dropped=0 / decode_errors=0 / assemble_errors=0 / reconnects=0'
    return
  }
  if (-not (Test-Path -LiteralPath $clientExe)) {
    Write-Log ('[ERROR] 缺少本机 client: ' + $clientExe)
    Add-Check $round 'local_client_exists' $false $clientExe
    $script:exitCode = 2
    return
  }
  $scriptText = New-RemoteProcessScript -Root $RemoteRoot -ExeName 'nycdesk_host.exe' -Tag $tag -ArgList $remoteArgs -WaitSec $remoteWaitSec
  [void](Publish-RemoteJob -Name $tag -ScriptText $scriptText)
  if (-not (Start-RemoteJob)) {
    Add-Check $round 'remote_job_started' $false 'schtasks /run 失败'
    $script:exitCode = 2
    return
  }
  $actualPort = Wait-RemotePort -Tag $tag -TimeoutSec $PortWaitSec
  if ($null -eq $actualPort) {
    Write-Log ('[ERROR] .92 host 未在 ' + $PortWaitSec + 's 内打印 port=')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'longrun.host.out.log')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'longrun.host.err.log')
    [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'longrun.console.log')
    Add-Check $round 'remote_host_port' $false '未打印 port='
    $script:exitCode = 2
    return
  }
  Write-Log ('[INFO] .92 host port=' + $actualPort)
  Add-Check $round 'remote_host_port_matches' ($actualPort -eq $Port) ('printed=' + $actualPort + ' expected=' + $Port)

  $clientProcess = $null
  try {
    $clientProcess = Start-LocalProcess -Exe $clientExe -ArgList $localArgs -WorkDir $repoRoot
  } catch {
    Write-Log ('[ERROR] 本机 client 启动失败: ' + $_.Exception.Message)
    Add-Check $round 'local_client_started' $false $_.Exception.Message
    $script:exitCode = 2
    return
  }
  $outPump = New-LinePump -Reader $clientProcess.StandardOutput
  $errPump = New-LinePump -Reader $clientProcess.StandardError
  $started = Get-Date
  $watchdogSeconds = [math]::Max($LongrunTimeoutSec, $LongrunSeconds + 180)
  $samples = New-Object System.Collections.Generic.List[string]
  $samples.Add('elapsed_s,frames_total,interval_fps,dropped,decode_errors,assemble_errors,reconnects')
  $nextSampleAt = 0
  $clientKilled = $false
  while ($true) {
    Pump-Lines -Pump $outPump
    Pump-Lines -Pump $errPump
    if ($clientProcess.HasExited) { break }
    $elapsed = [int]((Get-Date) - $started).TotalSeconds
    if ($elapsed -ge $nextSampleAt) {
      $latest = $null
      for ($i = $outPump.Lines.Count - 1; $i -ge 0; $i--) {
        if ($outPump.Lines[$i] -match '^video_progress ') { $latest = $outPump.Lines[$i]; break }
      }
      $framesTotal = $null
      $intervalFps = $null
      $dropped = $null
      $decodeErrors = $null
      $assembleErrors = $null
      $reconnects = $null
      if ($null -ne $latest) {
        $framesTotal = Get-Number $latest 'frames_total=(\d+)'
        $intervalFps = Get-Number $latest 'interval_fps=([0-9.]+)'
        $dropped = Get-Number $latest 'dropped=(\d+)'
        $decodeErrors = Get-Number $latest 'decode_errors=(\d+)'
        $assembleErrors = Get-Number $latest 'assemble_errors=(\d+)'
        $reconnects = Get-Number $latest 'reconnects=(\d+)'
      }
      $samples.Add(('{0},{1},{2},{3},{4},{5},{6}' -f $elapsed, $framesTotal, $intervalFps, $dropped, $decodeErrors, $assembleErrors, $reconnects))
      Write-Log ('[sample:longrun] t={0}s frames={1} interval_fps={2}' -f $elapsed, $framesTotal, $intervalFps)
      $nextSampleAt = $elapsed + 30
    }
    if ($elapsed -ge $watchdogSeconds) {
      Write-Log ('[ERROR] client 超过 {0}s 仍未退出，强制结束' -f $watchdogSeconds)
      try { $clientProcess.Kill() } catch { }
      $clientKilled = $true
      break
    }
    Start-Sleep -Milliseconds 200
  }
  if (-not $clientProcess.HasExited) { try { $clientProcess.Kill() } catch { } }
  $clientExit = -999
  try { $clientProcess.WaitForExit(5000); $clientExit = $clientProcess.ExitCode } catch { }
  foreach ($pump in @($outPump, $errPump)) {
    $guard = 0
    while (($null -ne $pump.Pending) -and ($guard -lt 200)) {
      Pump-Lines -Pump $pump
      if (($null -ne $pump.Pending) -and (-not $pump.Pending.IsCompleted)) {
        if (-not $pump.Pending.Wait(200)) { break }
      }
      $guard++
    }
  }
  $clientStdout = $outPump.Lines -join "`n"
  $clientStderr = $errPump.Lines -join "`n"
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.client.out.log') -Value $clientStdout -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.client.err.log') -Value $clientStderr -Encoding UTF8
  Set-Content -LiteralPath (Join-Path $evidenceDir 'longrun.samples.csv') -Value ($samples -join "`r`n") -Encoding UTF8

  $consoleText = Wait-RemoteConsole -Name $tag -TimeoutSec ($HostExitWaitSec + 60)
  if ($null -eq $consoleText) { Write-Log '[WARN] .92 host 未在等待窗口内退出（console 无 exit=）' }
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.out.log') -LocalName 'longrun.host.out.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.err.log') -LocalName 'longrun.host.err.log')
  [void](Copy-RemoteLogFile -RemoteName ($tag + '.console.log') -LocalName 'longrun.console.log')

  $rxLine = Get-Line $clientStdout 'video_rx frames=\d+.*'
  if ($rxLine -ne '') { Write-Log ('[raw:longrun] client: ' + $rxLine) }
  if ($clientStderr.Trim() -ne '') { Write-Log ('[raw:longrun] client stderr: ' + (($clientStderr.Trim() -split "`r?`n") -join ' | ')) }
  if ($clientKilled) { Write-Log '[WARN] client 被 watchdog 结束' }
  if ($clientExit -ne 0) { Write-Log ('[WARN] client exit=' + $clientExit) }

  $dropped = Get-Number $clientStdout 'video_rx .*dropped=(\d+)'
  $decodeErrors = Get-Number $clientStdout 'video_rx .*decode_errors=(\d+)'
  $assembleErrors = Get-Number $clientStdout 'video_rx .*assemble_errors=(\d+)'
  $reconnects = Get-Number $clientStdout 'video_rx .*reconnects=(\d+)'

  # p05：跳过第一个区间（解码器预热），与 longrun-video.ps1 口径一致。
  $fpsValues = @()
  foreach ($line in $outPump.Lines) {
    if ($line -match '^video_progress ') {
      $value = Get-Number $line 'interval_fps=([0-9.]+)'
      if ($null -ne $value) { $fpsValues += $value }
    }
  }
  $steadyFps = @()
  if ($fpsValues.Count -gt 1) {
    $steadyFps = @($fpsValues[1..($fpsValues.Count - 1)])
  } else {
    $steadyFps = @($fpsValues)
  }
  $p05 = $null
  if ($steadyFps.Count -gt 0) {
    $sorted = @($steadyFps | Sort-Object)
    $p05 = $sorted[[int][math]::Floor(0.05 * ($sorted.Count - 1))]
  }

  Add-Check $round 'fps_p05_ge_20' (($null -ne $p05) -and ($p05 -ge 20)) ('p05=' + $p05 + ' samples=' + $steadyFps.Count)
  Add-Check $round 'dropped_0' (($null -ne $dropped) -and ($dropped -eq 0)) ('dropped=' + $dropped)
  Add-Check $round 'decode_errors_0' (($null -ne $decodeErrors) -and ($decodeErrors -eq 0)) ('decode_errors=' + $decodeErrors)
  Add-Check $round 'assemble_errors_0' (($null -ne $assembleErrors) -and ($assembleErrors -eq 0)) ('assemble_errors=' + $assembleErrors)
  Add-Check $round 'reconnects_0' (($null -ne $reconnects) -and ($reconnects -eq 0)) ('reconnects=' + $reconnects)
}

function Write-Summary {
  $path = Join-Path $evidenceDir 'summary.txt'
  $lines = New-Object System.Collections.Generic.List[string]
  $lines.Add('A4 跨机 LAN 轮 summary（Direction=' + $Direction + '）')
  $lines.Add('生成时间: ' + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss zzz'))
  $lines.Add('Rounds: ' + ($Rounds -join ','))
  $lines.Add('Direction: ' + $Direction + '  LanHostIp: ' + $LanHostIp + '  Port: ' + $Port + '  Port2: ' + $Port2)
  $role = 'host(media/longrun/input)'
  if ($Direction -eq 'remote-host') { $role = 'client(media/longrun) / host(input)' }
  $lines.Add('本机角色: ' + $role)
  $lines.Add('')
  $lines.Add('===== 判据（PASS/FAIL）=====')
  foreach ($check in $script:checks) {
    $status = 'FAIL'
    if ($check.Ok) { $status = 'PASS' }
    $lines.Add(('[%s] %s :: %s  %s' -f $status, $check.Round, $check.Name, $check.Detail))
  }
  $lines.Add('')
  $lines.Add('===== 原始关键行 =====')
  foreach ($line in $script:logLines) { $lines.Add($line) }
  $lines.Add('')
  $failed = @($script:checks | Where-Object { -not $_.Ok })
  if ($script:exitCode -eq 3) {
    $lines.Add('RESULT: BLOCKED（端口未放行/防火墙）')
  } elseif ($script:exitCode -eq 2) {
    $lines.Add('RESULT: ENVIRONMENT ERROR（部署/计划任务/进程启动）')
  } elseif ($failed.Count -eq 0) {
    $lines.Add('RESULT: ALL PASS')
  } else {
    $lines.Add(('RESULT: {0} FAILED' -f $failed.Count))
  }
  Set-Content -LiteralPath $path -Value ($lines -join "`r`n") -Encoding UTF8
}

# ============================ main ============================
$localIpText = Get-LocalIpTowards -Target $LanHostIp
Write-Log ('== A4 cross run stamp=' + $stamp + ' dry_run=' + $DryRun)
Write-Log ('== .92=' + $LanHostIp + ' direction=' + $Direction + ' port=' + $Port + ' port2=' + $Port2 + ' local_ip=' + $localIpText)
Write-Log ('== evidence=' + $evidenceDir)

if (-not $DryRun) {
  $running = @(Get-Process -Name 'nycdesk_host', 'nycdesk_client' -ErrorAction SilentlyContinue)
  if ($running.Count -gt 0) {
    Write-Log '[ERROR] 本机已有 nycdesk_host/client 在运行（例如 E6 长稳），拒绝启动：'
    foreach ($proc in $running) { Write-Log ('  pid=' + $proc.Id + ' ' + $proc.ProcessName) }
    exit 2
  }
  if ([string]::IsNullOrWhiteSpace($RemotePassword)) {
    Write-Log '[ERROR] 缺少 -RemotePassword 或环境变量 NYCDESK_LAN_PASSWORD（schtasks /run 需要）'
    exit 2
  }
}
Ensure-EvidenceDir

$needRemote = ($Rounds -contains 'media') -or ($Rounds -contains 'longrun')
if ($needRemote) {
  if ($Direction -eq 'remote-host') {
    $inboundOk = Test-RemoteInboundPort -TcpPort $Port
    if (-not $DryRun) { Add-Check 'precheck' ('remote_inbound_' + $Port) $inboundOk ('tcp ' + $LanHostIp + ':' + $Port) }
    if (-not $inboundOk) {
      Write-Log ('[PRECHECK] .92 入站 ' + $Port + ' 被丢弃/未放行（remote-host 方向）。需在 .92 执行（管理员）：')
      Write-Log ('  netsh advfirewall firewall add rule name="NYCDesk LAN TCP ' + $Port + '" dir=in action=allow protocol=TCP localport=' + $Port)
      $script:exitCode = 3
      if (-not $DryRun) { Write-Summary }
      if ($DryRun) { exit 0 }
      exit 3
    }
  } else {
    $inboundOk = Test-LocalInboundPort -TcpPort $Port
    if (-not $DryRun) { Add-Check 'precheck' ('local_inbound_' + $Port) $inboundOk ('tcp ' + $localIpText + ':' + $Port) }
    if (-not $inboundOk) {
      Write-Log ('[PRECHECK] 本机入站 ' + $Port + ' 未放行/不可达（.92 无法回连）。需在本机执行（管理员）：')
      Write-Log ('  netsh advfirewall firewall add rule name="NYCDesk LAN TCP ' + $Port + '" dir=in action=allow protocol=TCP localport=' + $Port)
      $script:exitCode = 3
      if (-not $DryRun) { Write-Summary }
      if ($DryRun) { exit 0 }
      exit 3
    }
  }
}

foreach ($round in $Rounds) {
  switch ($round) {
    'media' { Invoke-MediaRound }
    'input' { Invoke-InputRound }
    'longrun' { Invoke-LongrunRound }
  }
  if (($script:exitCode -eq 2) -or ($script:exitCode -eq 3)) { break }
}

$failed = @($script:checks | Where-Object { -not $_.Ok })
if (-not $DryRun) {
  Write-Summary
  Write-Host ''
  Write-Host ('evidence_dir=' + $evidenceDir)
}
if ($DryRun) {
  Write-Host 'DRY-RUN 完成（未写文件、未跑 schtasks、未启动任何进程）。'
  exit 0
}
if ($script:exitCode -ne 0) { exit $script:exitCode }
if ($failed.Count -gt 0) {
  Write-Host ('RESULT: {0} FAILED' -f $failed.Count)
  exit 1
}
Write-Host 'RESULT: ALL PASS'
exit 0

# 双向文件互传端到端验收（schema_rev 21 的一条可复现口径）。
#
# 为什么用真二进制、真回环、两段进程：本仓库的教训是「进程内成立 ≠ 跨会话成立」，
# 而文件互传的要害恰好全在跨进程那一侧 —— 落盘的 .part、sha256 校验、原子改名、
# 断点续传的 resume_from，任何一条都不能用进程内的假对象代替。
#
# 口径（也是报告里的数字来源）：
#   1. 1 KiB / 10 MiB / 100 MiB 各跑两个方向（客户端→宿主、宿主→客户端），
#      收端文件的 sha256 必须与源文件逐字节相等；
#   2. 4 MiB 以上的传输，file_progress 必须单调不减（UI 进度只会前进）；
#   3. 50 MiB 传一半打死客户端，宿主留住 .part；重启客户端后宿主用 resume_from>0
#      续传，最终 sha256 仍然相等。
#
# 只处理自己起的进程：所有 Kill 都作用在本次运行 Start-Process 出来的对象上。
# 不用 SendInput/keybd_event：这里没有任何输入注入，宿主一律带 --echo-only。

param(
  [string]$BuildDir = "",
  [string]$WorkDir = "",
  [int]$TimeoutSec = 240,
  [switch]$SkipResume
)

$ErrorActionPreference = "Stop"

$RepoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if ([string]::IsNullOrEmpty($BuildDir)) {
  $BuildDir = Join-Path $RepoRoot "build\ci\win-media-msvc-release"
}
$HostExe = Join-Path $BuildDir "nycdesk_host.exe"
$ClientExe = Join-Path $BuildDir "nycdesk_client.exe"
if (-not (Test-Path $HostExe)) { throw "找不到宿主：$HostExe（先跑 MSVC 构建）" }
if (-not (Test-Path $ClientExe)) { throw "找不到客户端：$ClientExe" }

if ([string]::IsNullOrEmpty($WorkDir)) {
  $WorkDir = Join-Path ([System.IO.Path]::GetTempPath()) ("nycdesk-ft-e2e-" + [guid]::NewGuid().ToString("N"))
}
New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
. (Join-Path $PSScriptRoot 'e2e_isolation.ps1')
$isoArgs = Get-IsolatedHostArgs -Root $WorkDir

$script:Failures = @()
$script:Results = @()

function Add-Failure([string]$what) {
  $script:Failures += $what
  Write-Host ("  FAIL  " + $what) -ForegroundColor Red
}

function Check([bool]$ok, [string]$what) {
  if ($ok) { Write-Host ("  ok    " + $what) -ForegroundColor DarkGray } else { Add-Failure $what }
}

function New-FreePort {
  $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Loopback, 0)
  $listener.Start()
  $port = ([System.Net.IPEndPoint]$listener.LocalEndpoint).Port
  $listener.Stop()
  return $port
}

function New-TestFile([string]$path, [long]$size) {
  $buffer = New-Object byte[] (1MB)
  $rng = [System.Security.Cryptography.RandomNumberGenerator]::Create()
  $stream = [System.IO.File]::Open($path, [System.IO.FileMode]::Create, [System.IO.FileAccess]::Write)
  try {
    $remaining = $size
    while ($remaining -gt 0) {
      $n = [int][Math]::Min([long]$buffer.Length, $remaining)
      $rng.GetBytes($buffer, 0, $n)
      $stream.Write($buffer, 0, $n)
      $remaining -= $n
    }
  } finally {
    $stream.Dispose()
    $rng.Dispose()
  }
}

function Get-Sha256([string]$path) {
  return (Get-FileHash -Algorithm SHA256 -Path $path).Hash.ToLowerInvariant()
}

# Start-Process -PassThru 的 ExitCode 在 WaitForExit(ms) 之后是空的（.NET 4.x 不给句柄），
# 而 -Wait 又没有超时。所以这里直接用 Diagnostics.Process：行读取用 ReadLineAsync 轮询，
# 既能落盘做现场，也能在进程跑着的时候读 port=/file_recv_done。
function Start-Logged([string]$exe, [string[]]$argList, [string]$tag) {
  $outPath = Join-Path $WorkDir ($tag + ".out.txt")
  $errPath = Join-Path $WorkDir ($tag + ".err.txt")
  $psi = New-Object System.Diagnostics.ProcessStartInfo
  $psi.FileName = $exe
  $psi.Arguments = (($argList | ForEach-Object {
        if ($_ -match '[\s"]') { '"' + $_ + '"' } else { $_ }
      }) -join ' ')
  $psi.UseShellExecute = $false
  $psi.RedirectStandardOutput = $true
  $psi.RedirectStandardError = $true
  $psi.CreateNoWindow = $true
  [System.IO.File]::WriteAllText($outPath, "")
  [System.IO.File]::WriteAllText($errPath, "")
  $proc = New-Object System.Diagnostics.Process
  $proc.StartInfo = $psi
  $null = $proc.Start()
  $run = [pscustomobject]@{
    Proc = $proc
    Out = $outPath
    Err = $errPath
    OutText = (New-Object System.Text.StringBuilder)
    ErrText = (New-Object System.Text.StringBuilder)
    LastFlush = Get-Date
    OutTask = $proc.StandardOutput.ReadLineAsync()
    ErrTask = $proc.StandardError.ReadLineAsync()
    Exited = $false
    Code = $null
  }
  return $run
}

function Pump-Logged($run) {
  if ($null -eq $run) { return }
  $grown = $false
  while ($null -ne $run.OutTask -and $run.OutTask.Wait(0)) {
    $line = $run.OutTask.Result
    if ($null -eq $line) { $run.OutTask = $null; break }
    [void]$run.OutText.Append($line).Append("`r`n")
    $grown = $true
    $run.OutTask = $run.Proc.StandardOutput.ReadLineAsync()
  }
  while ($null -ne $run.ErrTask -and $run.ErrTask.Wait(0)) {
    $line = $run.ErrTask.Result
    if ($null -eq $line) { $run.ErrTask = $null; break }
    [void]$run.ErrText.Append($line).Append("`r`n")
    $grown = $true
    $run.ErrTask = $run.Proc.StandardError.ReadLineAsync()
  }
  # 每 1 秒才落一次盘：100 MB 的客户端进度行有十万条，每拍都重写整份文件会把
  # 抽干 stdout 的速度拖到比传输还慢（管道一满客户端就卡在 printf 上）。
  if ($grown -and (((Get-Date) - $run.LastFlush).TotalMilliseconds -ge 1000)) {
    Flush-Logged $run
  }
}

function Flush-Logged($run) {
  if ($null -eq $run) { return }
  [System.IO.File]::WriteAllText($run.Out, $run.OutText.ToString())
  [System.IO.File]::WriteAllText($run.Err, $run.ErrText.ToString())
  $run.LastFlush = Get-Date
}

function Wait-Log($runs, [string]$pattern, [int]$timeoutMs) {
  $deadline = (Get-Date).AddMilliseconds($timeoutMs)
  while ((Get-Date) -lt $deadline) {
    foreach ($run in $runs) {
      Pump-Logged $run
      if ($run.OutText.ToString() -match $pattern) { return $matches[0] }
    }
    Start-Sleep -Milliseconds 30
  }
  return $null
}

function Wait-Exit($run, $runsForPump, [int]$timeoutMs) {
  $deadline = (Get-Date).AddMilliseconds($timeoutMs)
  while ((Get-Date) -lt $deadline) {
    if ($run.Proc.WaitForExit(50)) {
      Pump-Logged $run
      foreach ($other in $runsForPump) { Pump-Logged $other }
      $run.Exited = $true
      $run.Code = $run.Proc.ExitCode
      Flush-Logged $run
      return $run.Code
    }
    foreach ($other in $runsForPump) { Pump-Logged $other }
  }
  return $null
}

# 进度必须单调：把 dir=<send|recv> 的 bytes= 逐条取出来比对。
function Assert-Monotonic([string]$text, [string]$dir, [string]$tag) {
  $values = @()
  # 宿主打 `file_progress dir=recv bytes=N`，客户端打 `file_progress id=1 dir=send bytes=N/M`：
  # 两种格式都要认，否则客户端那一侧永远 0 条。
  foreach ($m in [regex]::Matches($text, "file_progress (?:id=\d+ )?dir=" + $dir + " bytes=(\d+)")) {
    $values += [long]$m.Groups[1].Value
  }
  if ($values.Count -eq 0) { return $false }
  $mono = $true
  for ($i = 1; $i -lt $values.Count; $i++) {
    if ($values[$i] -lt $values[$i - 1]) { $mono = $false }
  }
  Check $mono ("$tag file_progress dir=$dir 单调不减（$($values.Count) 条）")
  return $mono
}

function Stop-Owned($run) {
  if ($null -eq $run -or $null -eq $run.Proc) { return }
  try {
    if (-not $run.Proc.HasExited) {
      $run.Proc.Kill()
      $null = $run.Proc.WaitForExit(5000)
    }
    Pump-Logged $run
    Flush-Logged $run
  } catch { }
}

# 会话通道 TLS：宿主在 port= 之后打印本端证书 SPKI pin，客户端拿它做 --peer-tls-pin。
# 为什么不用 --insecure-plaintext：独立文件通道没有 SRP，只有会话本身是 TLS 且钉了
# 宿主身份时客户端才会拨它（MakeFileChannelFactory 的判据）；明文下文件通道永远不启用，
# 这条 E2E 就测不到它。
function Wait-HostPin($hostRun, [string]$label) {
  $hit = Wait-Log @($hostRun) "session_tls=on spki_pin=([0-9a-f]{64})" 15000
  if ($null -eq $hit) { return $null }
  $m = [regex]::Match($hit, "spki_pin=([0-9a-f]{64})")
  if (-not $m.Success) { return $null }
  return $m.Groups[1].Value
}

# 一次单方向传输。Kind = client_to_host | host_to_client
function Invoke-Transfer([string]$label, [long]$size, [string]$kind) {
  $case = Join-Path $WorkDir $label
  New-Item -ItemType Directory -Force -Path $case | Out-Null
  $src = Join-Path $case "payload-$label.bin"
  New-TestFile $src $size
  $srcSha = Get-Sha256 $src
  $hostDir = Join-Path $case "host-recv"
  $clientDir = Join-Path $case "client-recv"
  New-Item -ItemType Directory -Force -Path $hostDir | Out-Null
  New-Item -ItemType Directory -Force -Path $clientDir | Out-Null

  $port = New-FreePort
  $hostArgs = @("--print-port", "--listen", "127.0.0.1:$port", "--echo-only", "--allow-unauthenticated", "--file-port", "0") + $isoArgs
  if ($kind -eq "client_to_host") {
    $hostArgs += @("--allow-file-transfer", "--file-recv-dir", $hostDir)
  } else {
    $hostArgs += @("--allow-file-transfer", "--file-recv-dir", $hostDir, "--send-file", $src)
  }
  $hostRun = Start-Logged $HostExe $hostArgs "$label-host"
  $clientRun = $null
  try {
    if ($null -eq (Wait-Log @($hostRun) "port=$port" 15000)) {
      Check $false ("$label 宿主在 15s 内没打印 port=$port")
      return
    }
    $pin = Wait-HostPin $hostRun $label
    if ($null -eq $pin) {
      Check $false ("$label 宿主没打印会话 TLS pin")
      return
    }
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    if ($kind -eq "client_to_host") {
      $clientRun = Start-Logged $ClientExe @("--host", "127.0.0.1", "--port", "$port",
        "--peer-tls-pin", $pin, "--send-file", $src) "$label-client"
    } else {
      $clientRun = Start-Logged $ClientExe @("--host", "127.0.0.1", "--port", "$port",
        "--peer-tls-pin", $pin, "--recv-dir", $clientDir) "$label-client"
    }
    $clientCode = Wait-Exit $clientRun @($clientRun, $hostRun) ($TimeoutSec * 1000)
    Check ($clientCode -eq 0) ("$label 客户端退出码=0（实际 $clientCode）")

    if ($kind -eq "client_to_host") {
      $done = Wait-Log @($hostRun) "(?:file_channel_|file_)recv_done name=[^\r\n]+" 30000
      Check ($null -ne $done) ("$label 宿主打印 file_recv_done")
    } else {
      $done = Wait-Log @($clientRun) "(?:file_channel_|file_)recv_done name=[^\r\n]+" 30000
      Check ($null -ne $done) ("$label 客户端打印 file_recv_done")
    }
    $hostCode = Wait-Exit $hostRun @($hostRun) ($TimeoutSec * 1000)
    Check ($hostCode -eq 0) ("$label 宿主退出码=0（实际 $hostCode）")
    $sw.Stop()

    $clientText = $clientRun.OutText.ToString()
    $hostText = $hostRun.OutText.ToString()

    $recvPath = $null
    $pattern = "(?:file_channel_|file_)recv_done name=(\S+) path=(\S+) size=(\d+) sha256=(\S+) resume_from=(\d+)"
    if ($kind -eq "client_to_host") {
      $m = [regex]::Matches($hostText, $pattern)
      Check ($m.Count -ge 1) ("$label 宿主 file_recv_done 行可解析")
      if ($m.Count -ge 1) {
        $recvPath = $m[0].Groups[2].Value
        Check ([long]$m[0].Groups[3].Value -eq $size) ("$label 收到字节数=$size")
        Check ($m[0].Groups[4].Value.ToLowerInvariant() -eq $srcSha) ("$label 宿主打印的 sha256 与源相等")
      }
    } else {
      $m = [regex]::Matches($clientText, $pattern)
      Check ($m.Count -ge 1) ("$label 客户端 file_recv_done 行可解析")
      if ($m.Count -ge 1) {
        $recvPath = $m[0].Groups[2].Value
        Check ([long]$m[0].Groups[3].Value -eq $size) ("$label 收到字节数=$size")
        Check ($m[0].Groups[4].Value.ToLowerInvariant() -eq $srcSha) ("$label 客户端打印的 sha256 与源相等")
      }
    }

    if ($null -ne $recvPath -and (Test-Path $recvPath)) {
      Check ((Get-Sha256 $recvPath) -eq $srcSha) ("$label 落盘文件 sha256 与源逐字节相等")
      $part = $recvPath + ".part"
      Check (-not (Test-Path $part)) ("$label 收尾后没有残留 .part")
    } else {
      Add-Failure ("$label 收端文件不存在：$recvPath")
    }

    # 4 MiB 以下的文件按设计不会打进度行（LogFileProgress 每 4 MiB 一条），
    # 所以小文件改看 file_transfer_result 的块数，不拿"没有输出"当失败。
    if ($size -ge 4MB) {
      # 独立文件通道的进度只在主控端（桥事件）打，宿主侧没有 file_progress 行；
      # 所以每个方向只要求「至少一端给出单调进度」。
      $recvSeen = Assert-Monotonic ($(if ($kind -eq "client_to_host") { $hostText } else { $clientText })) "recv" $label
      $sendSeen = Assert-Monotonic ($(if ($kind -eq "client_to_host") { $clientText } else { $hostText })) "send" $label
      Check ($recvSeen -or $sendSeen) ("$label 进度行至少一端可观测（recv=$recvSeen send=$sendSeen）")
    } else {
      $senderText = if ($kind -eq "client_to_host") { $clientText } else { $hostText }
      # 宿主打 file_transfer_result send_ok=1 / send_chunks=1；客户端打 file_result outcome=sent / file_send_done。
      $senderOk = ($senderText -match "file_transfer_result send_ok=1") -or ($senderText -match "file_result id=\d+ outcome=sent") -or ($senderText -match "file_channel_send_done name=")
      Check $senderOk ("$label 小文件 send_ok=1")
      $singleChunk = ($senderText -match "send_chunks=1") -or ($senderText -match "file_send_done name=") -or ($senderText -match "file_channel_send_done name=")
      Check $singleChunk ("$label 小文件只发 1 块")
    }

    # 独立文件通道（schema_rev 33）：--file-port 0 让内核分配端口，避免撞上用户正在跑的
    # 生产宿主（默认 7813）；判据是「通道就绪 + 收发结果行带 file_channel_ 前缀」。
    Check ($hostText -match "file_channel=ready port=\d+") ("$label 文件通道已就绪")
    if ($kind -eq "client_to_host") {
      Check ($hostText -match "file_channel_recv_done name=") ("$label 宿主经文件通道收完")
      Check ($clientText -match "file_channel_send_done name=") ("$label 客户端经文件通道发完")
    } else {
      Check ($hostText -match "file_channel_send_done name=") ("$label 宿主经文件通道发完")
      Check ($clientText -match "file_channel_recv_done name=") ("$label 客户端经文件通道收完")
    }

    $script:Results += [pscustomobject]@{
      Case = $label
      Size = $size
      Kind = $kind
      Seconds = [Math]::Round($sw.Elapsed.TotalSeconds, 2)
      MiBps = [Math]::Round(($size / 1MB) / [Math]::Max($sw.Elapsed.TotalSeconds, 0.001), 2)
      Sha = $srcSha.Substring(0, 16)
    }
  } finally {
    Stop-Owned $clientRun
    Stop-Owned $hostRun
  }
}

# 断点续传：50 MiB 传一半打死客户端（只打死自己起的那个），重启后必须从 resume_from>0 继续。
function Invoke-Resume([long]$size) {
  $label = "resume-$([int]($size / 1MB))MB"
  $case = Join-Path $WorkDir $label
  New-Item -ItemType Directory -Force -Path $case | Out-Null
  $src = Join-Path $case "payload-resume.bin"
  New-TestFile $src $size
  $srcSha = Get-Sha256 $src
  $hostDir = Join-Path $case "host-recv"
  New-Item -ItemType Directory -Force -Path $hostDir | Out-Null

  $port = New-FreePort
  $hostRun = Start-Logged $HostExe (@("--print-port", "--listen", "127.0.0.1:$port", "--serve",
    "--echo-only", "--allow-file-transfer", "--file-recv-dir", $hostDir, "--allow-unauthenticated", "--file-port", "0") + $isoArgs) "$label-host"
  $first = $null
  $second = $null
  try {
    if ($null -eq (Wait-Log @($hostRun) "port=$port" 15000)) {
      Check $false "$label 宿主没打印 port=$port"
      return
    }
    $pin = Wait-HostPin $hostRun $label
    if ($null -eq $pin) {
      Check $false "$label 宿主没打印会话 TLS pin"
      return
    }
    $first = Start-Logged $ClientExe @("--host", "127.0.0.1", "--port", "$port",
      "--peer-tls-pin", $pin, "--send-file", $src) "$label-client1"

    $part = Join-Path $hostDir "payload-resume.bin.part"
    $deadline = (Get-Date).AddSeconds(120)
    $reached = 0
    while ((Get-Date) -lt $deadline) {
      Pump-Logged $first
      Pump-Logged $hostRun
      if (Test-Path $part) {
        $reached = (Get-Item $part).Length
        if ($reached -gt [long]($size / 4)) { break }
      }
      if ($first.Exited -or $first.Proc.HasExited) { break }
      Start-Sleep -Milliseconds 20
    }
    Check ($reached -gt [long]($size / 4)) ("$label 中途 .part 已长到 $reached 字节（> 1/4）")
    Stop-Owned $first
    $killedAt = if (Test-Path $part) { (Get-Item $part).Length } else { 0 }
    Write-Host ("  info  $label 在 .part=$killedAt 字节处打死客户端") -ForegroundColor DarkGray

    $second = Start-Logged $ClientExe @("--host", "127.0.0.1", "--port", "$port",
      "--peer-tls-pin", $pin, "--send-file", $src) "$label-client2"
    $code = Wait-Exit $second @($second, $hostRun) ($TimeoutSec * 1000)
    Check ($code -eq 0) ("$label 重启客户端退出码=0（实际 $code）")

    $hostText = $hostRun.OutText.ToString()
    $m = [regex]::Matches($hostText, "(?:file_channel_|file_)recv_done name=(\S+) path=(\S+) size=(\d+) sha256=(\S+) resume_from=(\d+)")
    Check ($m.Count -ge 1) "$label 宿主最终打印 file_recv_done"
    if ($m.Count -ge 1) {
      $resumeFrom = [long]$m[0].Groups[5].Value
      Check ($resumeFrom -gt 0) ("$label resume_from=$resumeFrom 大于 0")
      Check ([long]$m[0].Groups[3].Value -eq $size) ("$label 最终字节数=$size")
      Check ($m[0].Groups[4].Value.ToLowerInvariant() -eq $srcSha) ("$label 宿主打印 sha256 与源相等")
      $recvPath = $m[0].Groups[2].Value
      if (Test-Path $recvPath) {
        Check ((Get-Sha256 $recvPath) -eq $srcSha) ("$label 续传后落盘 sha256 与源逐字节相等")
      } else {
        Add-Failure "$label 续传后文件不存在：$recvPath"
      }
    }
    Check ($second.OutText.ToString() -match "file_offer (?:id=\d+ )?name=\S*payload-resume\.bin") "$label 第二次 offer 发出"
    Check ($hostRun.OutText.ToString() -match "file_channel_recv_done name=") "$label 续传经文件通道"
  } finally {
    Stop-Owned $first
    Stop-Owned $second
    Stop-Owned $hostRun
  }
}

Write-Host "双向文件互传 e2e：$HostExe"
Write-Host "工作目录：$WorkDir"
Write-Host ""

$sizes = @(
  @{ Name = "1KB"; Bytes = 1KB },
  @{ Name = "10MB"; Bytes = 10MB },
  @{ Name = "100MB"; Bytes = 100MB }
)
foreach ($s in $sizes) {
  Write-Host ("== " + $s.Name + " 客户端→宿主")
  Invoke-Transfer ($s.Name + "-c2h") $s.Bytes "client_to_host"
  Write-Host ("== " + $s.Name + " 宿主→客户端")
  Invoke-Transfer ($s.Name + "-h2c") $s.Bytes "host_to_client"
}

if (-not $SkipResume) {
  Write-Host "== 50MB 断点续传"
  Invoke-Resume (50MB)
}

Write-Host ""
Write-Host "结果："
$script:Results | Format-Table -AutoSize | Out-String | Write-Host

if ($script:Failures.Count -gt 0) {
  Write-Host ("FAILED：" + $script:Failures.Count + " 项") -ForegroundColor Red
  foreach ($f in $script:Failures) { Write-Host ("  - " + $f) -ForegroundColor Red }
  exit 1
}
Write-Host "全部通过" -ForegroundColor Green
exit 0

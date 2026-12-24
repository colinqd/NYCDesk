# W5.1：3×3 双向矩阵 e2e 的方向驱动脚本。
#
# 每一条「方向」按五段串行验收（缺一不可）：
#   1. 连接     —— peer --both 自连（TCP 建链 + 协议回声闭环）
#   2. 画面     —— 既有 smoke-video-e2e.ps1（捕获/激励图 → 编码 → 分片 → 解码 → 质量断言）
#   3. 断线重连 —— 本脚本自带：host 被强杀后在同端口重启，client 的通道自动重连并继续收帧
#   4. 正常结束 —— 以上各段退出码 0，且本脚本启动的子进程全部自然退出（无残留）
#
# 输入段**已删除**（2026-12-01）：原来它跑的是 smoke-input-e2e.ps1，而那套脚本靠
# `--input-selftest` 往被控端前台窗口打真实的 A/左方向/小键盘回车 —— 一条注入路径，
# 与 CREW「测试不许往真实桌面注入输入」直接冲突。三份注入型脚本与那个 CLI 入口一并删掉了
# （规则见 docs/test-injection-gate.md）。输入通道的验收现在只在两处：native 单测（假后端，
# 零注入）与 `--input-script` + `host --echo-input --echo-only` 的手动回放。矩阵不再声明覆盖输入。
#
# 为什么断线重连要自己写：既有脚本都只覆盖「一次建链到底」。而「链路断了能不能自己接回来」
# 是矩阵验收的独立判据，必须看到 client 输出的 `reconnects>=1`，不能只看进程没崩。
#
# 交付范围（如实）：本机只有 Windows，因此仅 w-w 可执行；其余方向写 DEFERRED + 解锁条件，
# 退出码 3（!= PASS），不伪装通过。
#
# 用法（仓库根）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/matrix/run_matrix.ps1 -Direction w-w
#   powershell ... -Direction w-l          # 输出 DEFERRED，exit 3
# 退出码：0 = PASS；1 = FAIL；2 = 环境/前置失败；3 = DEFERRED。

[CmdletBinding()]
param(
    [ValidateSet('w-w', 'w-l', 'l-w', 'w-a', 'a-w', 'l-a', 'a-l')]
    [string]$Direction = 'w-w',
    [int]$Port = 3210,
    [string]$OutDir = '',
    [int]$ReconnectFrames = 300,
    [int]$ReconnectBudgetMs = 90000
)

$ErrorActionPreference = 'Stop'

$repoRoot = Split-Path -Parent (Split-Path -Parent (Split-Path -Parent $PSScriptRoot))
if ([string]::IsNullOrWhiteSpace($OutDir)) {
    $OutDir = Join-Path $repoRoot ("reports\evidence\w5-1\20261125\" + $Direction)
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
. (Join-Path (Split-Path -Parent $PSScriptRoot) 'e2e_isolation.ps1')
$isoArgs = Get-IsolatedHostArgs -Root $OutDir
# 只核对本脚本启动的进程是否残留：用户机器上正常跑着生产宿主（nycdesk_host.exe），
# 按镜像名清点会把那个实例算成残留，clean_exit 永远红。
$preExisting = @(Get-Process -Name 'nycdesk_host', 'nycdesk_client', 'nycdesk_peer' -ErrorAction SilentlyContinue | ForEach-Object { $_.Id })

$binDir = Join-Path $repoRoot 'build\win_media'
$peerExe = Join-Path $binDir 'nycdesk_peer.exe'
$hostExe = Join-Path $binDir 'nycdesk_host.exe'
$clientExe = Join-Path $binDir 'nycdesk_client.exe'
$probeExe = Join-Path $binDir 'mf_encode_probe.exe'

$stages = New-Object System.Collections.Generic.List[object]
$script:failures = 0

function Add-Stage {
    param([string]$Name, [string]$Status, [string]$Detail)
    $stage = [ordered]@{ name = $Name; status = $Status; detail = $Detail }
    [void]$stages.Add($stage)
    Write-Host ("[{0}] {1}: {2}" -f $Status, $Name, $Detail)
    if ($Status -eq 'FAIL') { $script:failures++ }
}

function Write-Evidence([string]$Name, [string]$Text) {
    Set-Content -LiteralPath (Join-Path $OutDir $Name) -Value $Text -Encoding UTF8
}

function Get-Sha256([string]$Path) {
    if (-not (Test-Path -LiteralPath $Path)) { return '' }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# 原生程序把诊断写 stderr 是正常行为；在 $ErrorActionPreference='Stop' 下
# PowerShell 5 会把重定向来的 stderr 当成终止错误。这里临时放宽，只认退出码。
function Invoke-Native([string]$Exe, [string[]]$Arguments) {
    $previous = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        $text = & $Exe @Arguments 2>&1 | Out-String
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previous
    }
    return [ordered]@{ rc = $rc; text = $text }
}

# -- 方向可执行性 --------------------------------------------------------------
if ($Direction -ne 'w-w') {
    $reason = switch ($Direction) {
        'w-l' { '无 Linux 端可执行产物（W3 仅基础层，无 X11 捕获/注入/渲染）' }
        'l-w' { '无 Linux 端可执行产物（W3 仅基础层，无 X11 捕获/注入/渲染）' }
        'w-a' { '无 Android 被控端（W4.3 阻塞于 D-052），且无 adb 设备' }
        'a-w' { '无 Android 控制端（W4.2 未落地），且无 adb 设备' }
        'l-a' { 'Linux 与 Android 两端均缺可执行产物' }
        'a-l' { 'Linux 与 Android 两端均缺可执行产物' }
        default { '未知方向' }
    }
    Add-Stage 'direction' 'DEFERRED' $reason
    $matrix = [ordered]@{
        direction    = $Direction
        status       = 'DEFERRED'
        reason       = $reason
        unlock       = '两个平台都具备可执行 peer + 图形会话/真机后，用同一脚本换方向复跑'
        generated_at = (Get-Date).ToString('o')
        machine      = [ordered]@{
            hostname = $env:COMPUTERNAME
            os       = [System.Environment]::OSVersion.VersionString
        }
    }
    ($matrix | ConvertTo-Json -Depth 5) | Set-Content -LiteralPath (Join-Path $OutDir 'matrix.json') -Encoding UTF8
    Write-Host 'RESULT: DEFERRED（不计 PASS）'
    exit 3
}

if (-not (Test-Path -LiteralPath $peerExe) -or -not (Test-Path -LiteralPath $hostExe) -or
    -not (Test-Path -LiteralPath $clientExe) -or -not (Test-Path -LiteralPath $probeExe)) {
    Write-Host "FAIL: 缺少 build\win_media 产物（先 bash tools/build/build_win_media.sh）"
    exit 2
}

# -- 1. 连接 -------------------------------------------------------------------
$connect = Invoke-Native $peerExe @('--both', "$Port")
$connectLog = $connect.text
$connectRc = $connect.rc
Write-Evidence 'stage1-connect.out' $connectLog
if (($connectRc -eq 0) -and ($connectLog -match 'handshake ok')) {
    Add-Stage 'connect' 'PASS' ("peer --both {0} rc=0 handshake ok" -f $Port)
} else {
    Add-Stage 'connect' 'FAIL' ("rc={0} handshake_ok={1}" -f $connectRc, [bool]($connectLog -match 'handshake ok'))
}

# -- 2. 画面 -------------------------------------------------------------------
$video = Invoke-Native 'powershell' @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', (Join-Path $repoRoot 'tools\test\smoke-video-e2e.ps1'))
$videoLog = $video.text
$videoRc = $video.rc
Write-Evidence 'stage2-video.out' $videoLog
if ($videoRc -eq 0) {
    Add-Stage 'video' 'PASS' 'smoke-video-e2e ALL PASS'
} else {
    Add-Stage 'video' 'FAIL' ("smoke-video-e2e rc={0}" -f $videoRc)
}

# -- 3. 断线重连 ---------------------------------------------------------------
function Start-Captured([string]$Exe, [string[]]$Arguments) {
    $info = New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName = $Exe
    $info.Arguments = ($Arguments -join ' ')
    $info.WorkingDirectory = $repoRoot
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $process = New-Object System.Diagnostics.Process
    $process.StartInfo = $info
    [void]$process.Start()
    return $process
}

function Stop-Quiet($Process) {
    if ($null -eq $Process) { return }
    try {
        $Process.Refresh()
        if (-not $Process.HasExited) { Stop-Process -Id $Process.Id -Force -ErrorAction SilentlyContinue }
    } catch { }
}

function Wait-PortLine($Process, [int]$TimeoutMs) {
    # 启动横幅在 port= 之前还有 host_instance 等行：逐行读到 port= 为止。
    $deadline = (Get-Date).AddMilliseconds($TimeoutMs)
    $task = $Process.StandardOutput.ReadLineAsync()
    while ((Get-Date) -lt $deadline) {
        if (-not $task.Wait(100)) { continue }
        $line = $task.Result
        if ($null -eq $line) { return $null }
        $match = [regex]::Match($line, '^port=(\d+)')
        if ($match.Success) { return [int]$match.Groups[1].Value }
        $task = $Process.StandardOutput.ReadLineAsync()
    }
    return $null
}

# 激励图：让重连段不依赖真实桌面捕获（与 smoke-video-e2e 共用同一张）。
$mediaDir = Join-Path $repoRoot 'build\p1-media'
New-Item -ItemType Directory -Force -Path $mediaDir | Out-Null
$bmpPath = Join-Path $mediaDir 'pattern.bmp'
if (-not (Test-Path -LiteralPath $bmpPath)) {
    $make = Invoke-Native $probeExe @('--make-bmp', $bmpPath)
    Write-Evidence 'stage3-make-bmp.out' $make.text
    if ($make.rc -ne 0) {
        Add-Stage 'reconnect' 'FAIL' ("生成激励图失败 rc={0}" -f $make.rc)
    }
}

# 会话通道默认 TLS，但这一段要验的是「host 被杀掉后同端口重启、client 重连」：
# 进程内自签身份每个进程都换，重启后 pin 必然变化，把 pin 固定下来就只能把私钥写进仓库（禁止）。
# 所以这条重连矩阵显式声明明文（--insecure-plaintext），TLS 路径由 smoke-* 与 session_tls 用例覆盖。
$hostArgs = @('--listen', "127.0.0.1:$Port", '--print-port', '--video',
              '--fps', '30', '--bitrate', '8000', '--frames', '0', '--stimulus-bmp', $bmpPath,
              '--no-static-skip', '--insecure-plaintext', '--allow-unauthenticated') + $isoArgs
$clientArgs = @('--host', '127.0.0.1', '--port', "$Port", '--insecure-plaintext',
                '--frames', "$ReconnectFrames", '--timeout-ms', "$ReconnectBudgetMs")

$hostA = $null
$hostB = $null
$client = $null
try {
    $hostA = Start-Captured $hostExe $hostArgs
    $portLine = Wait-PortLine $hostA 15000
    if ($null -eq $portLine) {
        Add-Stage 'reconnect' 'FAIL' 'host A 未在 15s 内打印 port='
    } else {
        $client = Start-Captured $clientExe $clientArgs
        $clientOutTask = $client.StandardOutput.ReadToEndAsync()
        $clientErrTask = $client.StandardError.ReadToEndAsync()
        $hostAOutTask = $hostA.StandardOutput.ReadToEndAsync()

        # 先让它真的收一段（>1s 的帧），再制造断线；否则「重连」可能其实只是首连。
        Start-Sleep -Milliseconds 2500
        Stop-Quiet $hostA
        Write-Host ("== host A 已强杀（端口 {0}），500ms 后同端口重启" -f $Port)
        Start-Sleep -Milliseconds 500

        $hostB = Start-Captured $hostExe $hostArgs
        $hostBPort = Wait-PortLine $hostB 15000
        if ($null -eq $hostBPort) {
            Add-Stage 'reconnect' 'FAIL' 'host B 未在 15s 内重新绑定端口'
        } else {
            # 必须异步抽干 host B 的 stdout：不抽的话管道缓冲（约 4KB）几秒就满，
            # 宿主阻塞在 printf 上，画面随之停发 —— 看起来像「重连后收不到帧」。
            $hostBOutTask = $hostB.StandardOutput.ReadToEndAsync()
            $hostBErrTask = $hostB.StandardError.ReadToEndAsync()
            $exited = $client.WaitForExit($ReconnectBudgetMs + 15000)
            if (-not $exited) { Stop-Quiet $client }
            $clientOut = $clientOutTask.Result
            $clientErr = $clientErrTask.Result
            Write-Evidence 'stage3-reconnect-client.out' ($clientOut + "`n---- stderr ----`n" + $clientErr)
            Write-Evidence 'stage3-reconnect-hostA.out' $hostAOutTask.Result
            if (-not $hostB.WaitForExit(20000)) { Stop-Quiet $hostB }
            Write-Evidence 'stage3-reconnect-hostB.out' ($hostBOutTask.Result + "`n---- stderr ----`n" + $hostBErrTask.Result)

            $clientRc = -1
            if ($client.HasExited) { $clientRc = $client.ExitCode }
            $frames = $null
            $reconnects = $null
            $match = [regex]::Match($clientOut, 'video_rx frames=(\d+).*?reconnects=(\d+)')
            if ($match.Success) {
                $frames = [int]$match.Groups[1].Value
                $reconnects = [int]$match.Groups[2].Value
            }
            $ok = ($clientRc -eq 0) -and ($null -ne $frames) -and ($frames -ge $ReconnectFrames) -and
                  ($null -ne $reconnects) -and ($reconnects -ge 1)
            $detail = "client_rc={0} frames={1}/{2} reconnects={3}" -f $clientRc, $frames, $ReconnectFrames, $reconnects
            if ($ok) {
                Add-Stage 'reconnect' 'PASS' $detail
            } else {
                Add-Stage 'reconnect' 'FAIL' $detail
            }
        }
    }
}
catch {
    Add-Stage 'reconnect' 'FAIL' ("异常：" + $_.Exception.Message)
}
finally {
    Stop-Quiet $client
    Stop-Quiet $hostA
    Stop-Quiet $hostB
}

# -- 4. 正常结束 ---------------------------------------------------------------
$leftover = @(Get-Process -Name 'nycdesk_host', 'nycdesk_client', 'nycdesk_peer' -ErrorAction SilentlyContinue | Where-Object { $preExisting -notcontains $_.Id })
if ($leftover.Count -eq 0) {
    Add-Stage 'clean_exit' 'PASS' '无残留 nycdesk_* 进程'
} else {
    Add-Stage 'clean_exit' 'FAIL' ("残留进程：" + (($leftover | ForEach-Object { $_.ProcessName + '#' + $_.Id }) -join ','))
}

# -- 汇总 ----------------------------------------------------------------------
$status = 'PASS'
if ($script:failures -gt 0) { $status = 'FAIL' }
$matrix = [ordered]@{
    direction = $Direction
    status    = $status
    port      = $Port
    generated_at = (Get-Date).ToString('o')
    machine   = [ordered]@{
        hostname = $env:COMPUTERNAME
        os       = [System.Environment]::OSVersion.VersionString
        user     = $env:USERNAME
    }
    artifacts = [ordered]@{
        peer   = [ordered]@{ path = $peerExe; sha256 = (Get-Sha256 $peerExe) }
        host   = [ordered]@{ path = $hostExe; sha256 = (Get-Sha256 $hostExe) }
        client = [ordered]@{ path = $clientExe; sha256 = (Get-Sha256 $clientExe) }
    }
    stages    = $stages.ToArray()
}
($matrix | ConvertTo-Json -Depth 6) | Set-Content -LiteralPath (Join-Path $OutDir 'matrix.json') -Encoding UTF8

Write-Host ''
if ($status -eq 'PASS') {
    Write-Host ("RESULT: ALL PASS（{0} 段，证据 {1}）" -f $stages.Count, $OutDir)
    exit 0
}
Write-Host ("RESULT: {0} FAILED（证据 {1}）" -f $script:failures, $OutDir)
exit 1

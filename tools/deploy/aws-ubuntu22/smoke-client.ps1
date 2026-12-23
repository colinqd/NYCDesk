# 阶段 A 的真客户端冒烟：Windows 的 nycdesk_host / nycdesk_client 连 WSL 里**按部署包安装**的信令服务。
#
# 与 tools/test/wsl-cross-signaling.ps1 的区别：那一份验的是"信令链路能通"，会话通道显式明文
# （--insecure-plaintext）。这一份要的是**生产形态**：信令 TLS 1.3 + 签发 CA pin，会话通道
# 也走 TLS 1.3（客户端用 --peer-tls-pin 校验宿主的会话证书）。
#
# 用法（Windows 侧，信令已在 WSL 里监听 0.0.0.0:<port>）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File smoke-client.ps1 `
#       -SignalPort 8443 -PinHex <64 hex> -WorkDir D:\...\build\e2e\deploy-smoke
#
# 退出码：0 全绿；1 有断言失败；2 前置条件不满足。

param(
    [int]$SignalPort = 8443,
    # 信令服务地址。WSL2 的 localhost 转发在部分机器上不可用（Windows 侧连 127.0.0.1 超时），
    # 那就用 `wsl hostname -I` 拿到的 IP。证书 SAN 必须覆盖这个地址。
    [string]$SignalHost = "127.0.0.1",
    [string]$PinHex = "",
    [string]$WorkDir = "",
    [int]$Frames = 30,
    [int]$TimeoutMs = 25000,
    [string]$BinDir = "",
    # 可选的会话身份（PKCS#12）：本机若禁止 CNG 持久化密钥（NCryptFinalizeKey 0x80090010），
    # 宿主无法"进程内生成一次性自签证书"，就用这个 PFX 顶替，会话通道仍然是 TLS 1.3。
    # 生成方法见 docs/signaling-deploy-runbook.md §2 的客户端冒烟一节。
    [string]$SessionPfx = "",
    # 宿主会话端口。0 = 自动挑一个空闲端口（推荐）：开发机上经常有别的 host/桌面端占着固定端口，
    # 撞上就表现为 host「监听失败 IoError」，而真正原因是别人已经在用那个端口。
    [int]$HostPort = 0,
    # 可选：客户端用的信令 pin。默认与 -PinHex 相同（正常情况下就该相同）。
    # 只有拿旧版客户端二进制做回归时才需要分开：2026-11-27 之前构建的客户端钉的是**叶子**，
    # 之后（D-053）钉的是**签发 CA**。两种都是这条链上的合法对象，但值不同。
    [string]$ClientPinHex = "",
    # schema_rev 15 起宿主注册时上报会话证书 SPKI pin、lookup_reply 下发。带上这个开关就不给
    # --peer-tls-pin，验证"客户端从信令拿到 pin"这条新链路（就是"只输 6 位配对码"的场景）。
    [switch]$NoPeerTlsPin,
    # 信令注册用配对码：显式传给宿主，不再从宿主日志里读回码值（NYCD-351 N-01）。
    [string]$PairCode = "246810"
)

$ErrorActionPreference = "Stop"

if ([Console]::IsOutputRedirected) {
    try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }
}

# 进程环境里同时存在 HTTPS_PROXY / https_proxy 这类「仅大小写不同」的重复键时，
# .NET 的 ProcessStartInfo.EnvironmentVariables（大小写不敏感）在继承环境时直接抛，
# 表现为「子进程都起不来」。这里在启动前把它们收敛成一份。
for ($pass = 0; $pass -lt 8; $pass++) {
    $dupGroups = @([Environment]::GetEnvironmentVariables('Process').Keys) |
        Group-Object { $_.ToUpperInvariant() } | Where-Object { $_.Count -gt 1 }
    if ($dupGroups.Count -eq 0) { break }
    foreach ($g in $dupGroups) {
        for ($i = 1; $i -lt $g.Group.Count; $i++) {
            try { [Environment]::SetEnvironmentVariable($g.Group[$i], $null, 'Process') } catch { }
        }
    }
}

# 从脚本位置向上找仓库根：这个脚本既可能在 tools/deploy/aws-ubuntu22/，也可能在
# 部署包根目录（dist/signaling-deploy/），两种深度不同，写死 ../.. 会指错。
function Find-RepoRoot([string]$start) {
    $d = Get-Item $start
    for ($i = 0; $i -lt 8 -and $null -ne $d; $i++) {
        if (Test-Path (Join-Path $d.FullName ".git")) { return $d.FullName }
        $d = $d.Parent
    }
    return $start
}
$RepoRoot = Find-RepoRoot $PSScriptRoot
$BinDir = if ([string]::IsNullOrWhiteSpace($BinDir)) { Join-Path $RepoRoot "build/win_media" } else { $BinDir }
$HostExe = Join-Path $BinDir "nycdesk_host.exe"
$ClientExe = Join-Path $BinDir "nycdesk_client.exe"
if ([string]::IsNullOrWhiteSpace($WorkDir)) { $WorkDir = Join-Path $RepoRoot "build/e2e/deploy-smoke" }

# 挑端口时必须真的 bind 一次再释放，不能只看 netstat：Windows 的排除端口段
# （Hyper-V/WSL 动态保留）里 bind 会失败，而 netstat 里看不到任何占用者。
function Find-FreePort([int]$start, [int]$count) {
    for ($p = $start; $p -lt ($start + $count); $p++) {
        $listener = $null
        try {
            $listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Any, $p)
            $listener.Start()
            $listener.Stop()
            return $p
        } catch {
            if ($null -ne $listener) { try { $listener.Stop() } catch { } }
        }
    }
    return 0
}

$checks = New-Object System.Collections.ArrayList
function Add-Check([string]$name, [bool]$ok, [string]$detail) {
    $null = $checks.Add([pscustomobject]@{ Name = $name; Ok = $ok; Detail = $detail })
    $tag = if ($ok) { "PASS" } else { "FAIL" }
    Write-Host ("  {0}  {1}{2}" -f $tag, $name, $(if ($detail) { "  ($detail)" } else { "" }))
}
function Stop-Quiet($proc) {
    if ($null -ne $proc -and -not $proc.HasExited) {
        try { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue } catch { }
    }
}

if (-not (Test-Path $HostExe)) { Write-Error "缺少 $HostExe（先构建 win_media）"; exit 2 }
if (-not (Test-Path $ClientExe)) { Write-Error "缺少 $ClientExe（先构建 win_media）"; exit 2 }
if ($PinHex -notmatch '^[0-9a-fA-F]{64}$') { Write-Error "-PinHex 必须是 64 位 hex"; exit 2 }
$PinHex = $PinHex.ToLowerInvariant()
$ClientPin = if ([string]::IsNullOrWhiteSpace($ClientPinHex)) { $PinHex } else { $ClientPinHex.ToLowerInvariant() }
if ($ClientPin -notmatch '^[0-9a-f]{64}$') { Write-Error "-ClientPinHex 必须是 64 位 hex"; exit 2 }

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$hostLog = Join-Path $WorkDir "smoke-host.log"
$clientLog = Join-Path $WorkDir "smoke-client.log"
$framePath = Join-Path $WorkDir "smoke-frame.bmp"
foreach ($f in @($hostLog, "${hostLog}.err", $clientLog, "${clientLog}.err", $framePath)) {
    try { [System.IO.File]::Delete($f) } catch { }
}

Write-Host ""
Write-Host "== 真客户端冒烟：Windows host/client -> 信令服务 $SignalHost`:$SignalPort（TLS 1.3 + pin） =="
Write-Host "  host=$HostExe"
Write-Host "  client=$ClientExe"
Write-Host "  workdir=$WorkDir"

$hostProc = $null
$clientProc = $null
try {
    # 会话通道保持默认的 TLS（不加 --insecure-plaintext）：宿主会打印 session_tls=on 与 spki_pin。
    $listenPort = if ($HostPort -gt 0) { $HostPort } else { Find-FreePort 47800 200 }
    if ($listenPort -le 0) { Write-Error "找不到空闲的宿主端口（47800..47999）"; exit 2 }
    Write-Host "  宿主端口=$listenPort"
    $hostArgs = @(
        "--listen", "0.0.0.0:$listenPort",
        "--via-signaling", "$($SignalHost):$SignalPort",
        "--tls-pin", $PinHex,
        "--pair-code", $PairCode,
        "--settings-file", (Join-Path $WorkDir "host-settings.json"),
        "--capture", "gdi", "--video", "--fps", "10", "--frames", "0",
        "--echo-input", "--print-port", "--allow-unauthenticated"
    )
    if (-not [string]::IsNullOrWhiteSpace($SessionPfx)) {
        if (-not (Test-Path $SessionPfx)) { Write-Error "缺少会话身份 PFX：$SessionPfx"; exit 2 }
        $hostArgs += @("--tls-cert-pfx", $SessionPfx)
    }
    $hostProc = Start-Process -FilePath $HostExe -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $hostLog -RedirectStandardError "${hostLog}.err" -ArgumentList $hostArgs

    $hostRegistered = $false
    $hostSessionPin = $null
    for ($i = 0; $i -lt 200; $i++) {
        Start-Sleep -Milliseconds 100
        if ($hostProc.HasExited) { break }
        if (Test-Path $hostLog) {
            # 文件刚创建时 -Raw 可能返回 $null；后面 [regex]::Match 不接受 null。
            $text = [string](Get-Content $hostLog -Raw -Encoding UTF8)
            if ($null -eq $hostSessionPin) {
                $pm = [regex]::Match($text, "session_tls=on spki_pin=([0-9a-f]{64})")
                if ($pm.Success) { $hostSessionPin = $pm.Groups[1].Value }
            }
            if (-not $hostRegistered) {
                $cm = [regex]::Match($text, "pair_code=<redacted>\s+pair_code_len=$($PairCode.Length)\s+device_id=")
                if ($cm.Success) { $hostRegistered = $true }
            }
        }
        if ($hostRegistered -and $null -ne $hostSessionPin) { break }
    }
    if (-not $hostRegistered) {
        $tail = if (Test-Path "${hostLog}.err") { (Get-Content "${hostLog}.err" -Tail 5 -Encoding UTF8) -join " / " } else { "" }
        Add-Check "host 在信令服务上完成 register" $false $tail
        throw "host 未注册成功"
    }
    Add-Check "host 在信令服务上完成 register（pair_code=<redacted> pair_code_len=$($PairCode.Length)）" $true ""
    Add-Check "host 会话通道 TLS 身份已建立（session_tls=on）" ($null -ne $hostSessionPin) $(if ($hostSessionPin) { "spki_pin=" + $hostSessionPin.Substring(0, 16) + "…" } else { "日志无 session_tls=on" })

    if ($null -eq $hostSessionPin) {
        # 没有会话 pin 就只能证明信令这一跳；不悄悄退回明文，直接报出来。
        Add-Check "客户端可以建立会话（需要宿主会话 pin）" $false "宿主没有打印 spki_pin，跳过客户端连接"
        throw "缺少宿主会话 pin"
    }

    $clientArgs = @(
        "--via-signaling", "$($SignalHost):$SignalPort",
        "--tls-pin", $ClientPin,
        "--code", $PairCode,
        "--frames", "$Frames",
        "--timeout-ms", "$TimeoutMs",
        "--save-frame", $framePath
    )
    if (-not $NoPeerTlsPin) { $clientArgs += @("--peer-tls-pin", $hostSessionPin) }
    $clientProc = Start-Process -FilePath $ClientExe -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $clientLog -RedirectStandardError "${clientLog}.err" -ArgumentList $clientArgs
    $done = $clientProc.WaitForExit($TimeoutMs + 20000)
    if (-not $done) { Stop-Quiet $clientProc }

    $out = if (Test-Path $clientLog) { [string](Get-Content $clientLog -Raw -Encoding UTF8) } else { "" }
    $hostOut = if (Test-Path $hostLog) { [string](Get-Content $hostLog -Raw -Encoding UTF8) } else { "" }
    $errTail = if (Test-Path "${clientLog}.err") { (Get-Content "${clientLog}.err" -Tail 6 -Encoding UTF8) -join " / " } else { "" }

    Add-Check "client 经信令 lookup 拿到候选" ($out -match "pairing_ok pair_code=<redacted> pair_code_len=$($PairCode.Length) device_id=") $errTail
    Add-Check "client 完成 signaling connect" ($out -match "signaling_connect session=") $errTail
    Add-Check "信令通道记录 tls_version=1.3（客户端）" ($out -match '"tls_version":"1\.3"') $errTail
    Add-Check "信令通道记录 tls_version=1.3（宿主）" ($hostOut -match '"tls_version":"1\.3"') ""
    Add-Check "会话通道 TLS 1.3 建立（client session_tls=1.3）" ($out -match "session_tls=1\.3") $errTail
    if ($NoPeerTlsPin) {
        Add-Check "客户端从信令下发拿到会话 pin（未传 --peer-tls-pin）" ($out -match "session_tls=1\.3") $errTail
    }
    $video = [regex]::Match($out, "video_rx frames=(\d+) bytes=(\d+) fps=([0-9\.]+)")
    Add-Check "client 收到视频帧并解码" ($video.Success -and [int]$video.Groups[1].Value -gt 0) `
        $(if ($video.Success) { "frames=$($video.Groups[1].Value) bytes=$($video.Groups[2].Value) fps=$($video.Groups[3].Value)" } else { "无 video_rx" })
    Add-Check "落盘一帧 BMP" ((Test-Path $framePath) -and ((Get-Item $framePath).Length -gt 1024)) `
        $(if (Test-Path $framePath) { "size=$((Get-Item $framePath).Length)" } else { "文件不存在" })
}
catch {
    if ($checks.Count -eq 0 -or -not ($checks | Where-Object { -not $_.Ok })) {
        Add-Check "冒烟异常中断" $false $_.Exception.Message
    }
    Write-Host ("  错误：" + $_.Exception.Message)
}
finally {
    Stop-Quiet $clientProc
    Stop-Quiet $hostProc
}

$failed = @($checks | Where-Object { -not $_.Ok })
$passed = @($checks | Where-Object { $_.Ok })
Write-Host ""
Write-Host ("  冒烟：PASS={0} FAIL={1}" -f $passed.Count, $failed.Count)
Write-Host ("  证据：{0}" -f $WorkDir)
if ($failed.Count -gt 0) { exit 1 }
exit 0

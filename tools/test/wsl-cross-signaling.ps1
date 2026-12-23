# WSL 跨平台信令验收：Windows 的 nycdesk_client.exe 连**在 WSL(Linux) 里跑的**信令服务。
#
# 为什么单独一个脚本：C 段要驱动的是 Windows 二进制，只能在 Windows 侧起进程；
# 而信令服务在 WSL 里。两边的交界就是 127.0.0.1:<SignalPort>（WSL2 的 localhost 转发）。
#
# 测什么、不测什么：
#   - 测：Windows 客户端 → Linux 信令服务的 register/lookup/connect 全链，
#         信令通道是**真 TLS 1.3 + SPKI pin**（不是跳过校验）。
#   - 不测：会话通道 TLS。这里两侧都用 --insecure-plaintext 显式明文，理由是
#         本机对工作区路径拒绝建 CNG 密钥容器（NCryptFinalizeKey 0x80090010），
#         会话证书起不来会掩盖掉真正要验的信令链路。会话 TLS 已有 W↔W 覆盖。
#
# 用法（在 Windows 上，信令已在 WSL 里监听 0.0.0.0:<SignalPort>）：
#   powershell -File tools/test/wsl-cross-signaling.ps1 -SignalPort 39100 -PinHex <64 hex>
#
# 退出码：0 全绿；1 有断言失败；2 前置条件不满足。

param(
    [int]$SignalPort = 39100,
    [string]$PinHex = "",
    [string]$WorkDir = "",
    [int]$Frames = 30,
    [int]$TimeoutMs = 20000,
    [string]$BinDir = "",
    [string]$PairCode = "SIG12345"
)

$ErrorActionPreference = "Stop"

# 输出被重定向（从 WSL interop 或 CI 调用）时，PowerShell 5.1 默认按控制台代码页
# （zh-CN 上是 GBK）写 stdout，落到 UTF-8 的日志里就是乱码。这里只在重定向时切 UTF-8，
# 保持在真实控制台里跑的中文显示不变。
if ([Console]::IsOutputRedirected) {
    try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch { }
}

# 进程环境里如果同时存在 HTTPS_PROXY 与 https_proxy 这种「仅大小写不同」的重复键，
# .NET 的 ProcessStartInfo.EnvironmentVariables（大小写不敏感的 StringDictionary）
# 在继承环境时直接抛
#   「已添加项。字典中的关键字:"HTTPS_PROXY"所添加的关键字:"https_proxy"」
# 结果是 Start-Process 连子进程都起不来，而报错点看起来跟被测代码毫无关系。
# 注意 -UseNewEnvironment 救不了：崩在读 getter 那一步，早于清空环境。
# 这里在起进程前把每组重复键收敛成一份。Windows 的 SetEnvironmentVariable 是大小写
# 不敏感的，删一个名字可能顺手删掉同组的另一种写法，所以每删一轮都重新枚举，直到收敛。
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

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "../..")).Path
$BinDir = if ([string]::IsNullOrWhiteSpace($BinDir)) { Join-Path $RepoRoot "build/win_media" } else { $BinDir }
$HostExe = Join-Path $BinDir "nycdesk_host.exe"
$ClientExe = Join-Path $BinDir "nycdesk_client.exe"
if ([string]::IsNullOrWhiteSpace($WorkDir)) { $WorkDir = Join-Path $RepoRoot "build/e2e/wsl-cross" }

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

# ---------------------------------------------------------------- 前置
if (-not (Test-Path $HostExe)) { Write-Error "缺少 $HostExe（先构建 win_media）"; exit 2 }
if (-not (Test-Path $ClientExe)) { Write-Error "缺少 $ClientExe（先构建 win_media）"; exit 2 }
if ($PinHex -notmatch '^[0-9a-fA-F]{64}$') { Write-Error "-PinHex 必须是 64 位 hex（信令证书 SPKI SHA-256）"; exit 2 }
$PinHex = $PinHex.ToLowerInvariant()
if ($PairCode -notmatch '^[A-Za-z0-9]{6,64}$') { Write-Error "-PairCode 必须是 6–64 位字母或数字"; exit 2 }
$PairCode = $PairCode.ToUpperInvariant()

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$hostLog = Join-Path $WorkDir "cross-host.log"
$clientLog = Join-Path $WorkDir "cross-client.log"
$framePath = Join-Path $WorkDir "cross-frame.bmp"
foreach ($f in @($hostLog, "${hostLog}.err", $clientLog, "${clientLog}.err", $framePath)) {
    try { [System.IO.File]::Delete($f) } catch { }
}

Write-Host ""
Write-Host "== C. Windows 客户端 -> WSL 信令（127.0.0.1:$SignalPort，TLS 1.3 + pin） =="
Write-Host "  host=$HostExe"
Write-Host "  client=$ClientExe"
Write-Host "  workdir=$WorkDir"

$hostProc = $null
$clientProc = $null
try {
    # ------------------------------------------------------------ host 注册
    # --insecure-plaintext 只作用于**会话**通道；信令仍是 TLS+pin。
    # 子进程环境的重复键问题在脚本开头已收敛，这里正常继承即可。
    $hostProc = Start-Process -FilePath $HostExe -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $hostLog -RedirectStandardError "${hostLog}.err" -ArgumentList @(
        "--listen", "0.0.0.0:47777",
        "--via-signaling", "127.0.0.1:$SignalPort",
        "--tls-pin", $PinHex,
        "--require-code", $PairCode,
        "--pair-code", $PairCode,
        "--insecure-plaintext",
        "--capture", "gdi", "--video", "--fps", "10", "--frames", "0",
        "--echo-input", "--print-port"
    )

    $pairCode = $PairCode
    for ($i = 0; $i -lt 150; $i++) {
        Start-Sleep -Milliseconds 100
        if ($hostProc.HasExited) { break }
        if (Test-Path $hostLog) {
            $m = Select-String -Path $hostLog -Pattern "pair_code=<redacted>\s+pair_code_len=$($PairCode.Length)\s+device_id=" | Select-Object -First 1
            if ($m) { break }
        }
    }
    if (-not $m) {
        $tail = if (Test-Path "${hostLog}.err") { (Get-Content "${hostLog}.err" -Tail 5 -Encoding UTF8) -join " / " } else { "" }
        Add-Check "host 在 WSL 信令上完成 register 并拿到配对码" $false $tail
        throw "host 未注册成功"
    }
    Add-Check "host 在 WSL 信令上完成 register（pair_code=<redacted> pair_code_len=$($PairCode.Length)）" $true ""

    # 顺带证明：host 打印的 signaling 端点确实是 WSL 里的那个，而不是回落到直连。
    $sigLine = Select-String -Path $hostLog -Pattern "signaling=([0-9\.]+:\d+)" | Select-Object -First 1
    Add-Check "host 走的是信令注册路径" ($null -ne $sigLine) $(if ($sigLine) { "signaling=" + $sigLine.Matches[0].Groups[1].Value } else { "日志无 signaling=" })

    # ------------------------------------------------------------ client 连接
    $clientProc = Start-Process -FilePath $ClientExe -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $clientLog -RedirectStandardError "${clientLog}.err" -ArgumentList @(
        "--via-signaling", "127.0.0.1:$SignalPort",
        "--tls-pin", $PinHex,
        "--code", $pairCode,
        "--insecure-plaintext",
        "--frames", "$Frames",
        "--timeout-ms", "$TimeoutMs",
        "--save-frame", $framePath
    )
    $done = $clientProc.WaitForExit($TimeoutMs + 15000)
    if (-not $done) { Stop-Quiet $clientProc }

    # 日志是 Windows 程序写的 UTF-8（不是控制台代码页），按默认 ANSI 读会把 detail 读成乱码；
    # 判据本身只 grep ASCII，但证据里出现的提示文字也得能看。
    $out = if (Test-Path $clientLog) { Get-Content $clientLog -Raw -Encoding UTF8 } else { "" }
    $errTail = if (Test-Path "${clientLog}.err") { (Get-Content "${clientLog}.err" -Tail 6 -Encoding UTF8) -join " / " } else { "" }

    # 三个判据分别是：lookup 成功、connect 成功、画面真的到了。
    Add-Check "client 经 WSL 信令 lookup 拿到候选并连上宿主" ($out -match "pairing_ok pair_code=<redacted> pair_code_len=$($PairCode.Length) device_id=") $errTail
    Add-Check "client 完成 signaling connect（会话建立）" ($out -match "signaling_connect session=") $errTail
    $video = [regex]::Match($out, "video_rx frames=(\d+) bytes=(\d+) fps=([0-9\.]+)")
    Add-Check "client 收到视频帧并解码" ($video.Success -and [int]$video.Groups[1].Value -gt 0) `
    $(if ($video.Success) { "frames=$($video.Groups[1].Value) bytes=$($video.Groups[2].Value) fps=$($video.Groups[3].Value)" } else { "无 video_rx" })
    Add-Check "落盘一帧 BMP（可复核画面非空）" ((Test-Path $framePath) -and ((Get-Item $framePath).Length -gt 1024)) `
    $(if (Test-Path $framePath) { "size=$((Get-Item $framePath).Length)" } else { "文件不存在" })
}
catch {
    if ($checks.Count -eq 0 -or -not ($checks | Where-Object { -not $_.Ok })) {
        Add-Check "C 段异常中断" $false $_.Exception.Message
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
Write-Host ("  C 段：PASS={0} FAIL={1}" -f $passed.Count, $failed.Count)
Write-Host ("  证据：{0}" -f $WorkDir)
if ($failed.Count -gt 0) { exit 1 }
exit 0

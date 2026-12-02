# 被控端单实例 / 接管 / 测试档位隔离的端到端验收。
#
# 为什么要有这份脚本：单实例的判据全部是**跨进程**的（命名互斥、PID 存活、记录落盘），
# 单元测试只能证明"我们自己造的串能读回来"。这里起真宿主、看真日志、真退出码。
#
# 用法（Windows，先构建 nycdesk_host.exe）：
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools/test/host-instance-accept.ps1 `
#       -HostExe build\win_media\nycdesk_host.exe
#
# 纪律（与 CREW 一致）：自己起的宿主在 finally 里全部按 PID 停掉；端口用 478xx 段，
# 不碰用户的 7812；实例记录落在临时目录，不写用户的 %LOCALAPPDATA%\NYCDesk。
param(
  [Parameter(Mandatory = $true)][string]$HostExe
)

$ErrorActionPreference = 'Stop'
$HostExe = (Resolve-Path $HostExe).Path
$root = Join-Path ([System.IO.Path]::GetTempPath()) ("nycdesk-host-accept-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $root | Out-Null
$inst = Join-Path $root 'inst'
New-Item -ItemType Directory -Path $inst | Out-Null
$prodIdentity = Join-Path $root 'id-prod'
$testIdentity = Join-Path $root 'id-test'
$procs = New-Object System.Collections.ArrayList
$portsByPid = @{}
$failures = New-Object System.Collections.ArrayList
$threw = $false

function Assert-True([bool]$ok, [string]$what) {
  if ($ok) { Write-Output "PASS  $what" }
  else { Write-Output "FAIL  $what"; [void]$failures.Add($what) }
}

function Start-Host([string[]]$argv, [string]$name, [int]$port) {
  $out = Join-Path $root "$name.log"
  $p = Start-Process -FilePath $HostExe -ArgumentList $argv -PassThru -NoNewWindow `
       -RedirectStandardOutput $out -RedirectStandardError "$out.err"
  [void]$procs.Add($p)
  $portsByPid[$p.Id] = $port
  return $p
}

# 停之前再确认一次"这个 PID 现在确实还听着这个端口"：PID 会被复用，
# 只凭一个十几分钟前记下的 PID 去 Stop-Process，杀错的对象可能与本产品无关。
function Stop-OwnHost($p) {
  if ($p.HasExited) { return }
  $expected = $portsByPid[$p.Id]
  if ($expected -and (Get-Command Get-NetTCPConnection -ErrorAction SilentlyContinue)) {
    $owner = Get-NetTCPConnection -LocalPort $expected -State Listen -ErrorAction SilentlyContinue |
             Select-Object -First 1 -ExpandProperty OwningProcess
    if ($owner -and $owner -ne $p.Id) {
      Write-Output ("SKIP  pid=$($p.Id) 端口 $expected 现在属于 pid=$owner，不按旧 PID 杀")
      return
    }
  }
  Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
}

function Wait-Line([string]$file, [string]$pattern, [int]$seconds = 20) {
  $deadline = (Get-Date).AddSeconds($seconds)
  while ((Get-Date) -lt $deadline) {
    if (Test-Path $file) {
      $hit = Get-Content $file -ErrorAction SilentlyContinue | Select-String -Pattern $pattern | Select-Object -First 1
      if ($hit) { return $hit.Line }
    }
    Start-Sleep -Milliseconds 100
  }
  throw "等待 $pattern 超时（$file）"
}

# 只给"预期会自己退出"的进程用：Start-Process 的非阻塞对象上 ExitCode 读不到（本机 PS 5.1
# 实测为空），必须用 -Wait 启动；长驻宿主走 Start-Host，不读退出码。
function Start-HostAndWait([string[]]$argv, [string]$name) {
  $out = Join-Path $root "$name.log"
  $p = Start-Process -FilePath $HostExe -ArgumentList $argv -PassThru -NoNewWindow -Wait `
       -RedirectStandardOutput $out -RedirectStandardError "$out.err"
  return $p
}

function Show-Log([string]$name) {
  $file = Join-Path $root "$name.log"
  Write-Output "---- $name"
  if (Test-Path $file) { Get-Content $file | Select-String -Pattern 'host_instance' | ForEach-Object { $_.Line } }
  if (Test-Path "$file.err") { Get-Content "$file.err" | ForEach-Object { $_.Line } }
}

# 2026-12-01（NYCD-82）起宿主**必须**显式声明认证方式：既没有配对码、也没有声明
# 「本次不认证」时直接 exit 3，而且那道闸门在取锁**之前**——于是这些用例连 lock= 那一行
# 都打不出来（本脚本因此静默红了一整天，和 host_instance_e2e_test.dart 同一次事故）。
# 这里走产品默认的认证那条路（给出配对码），不声明"不认证"来绕过 authgate。
$prodArgs = @('--serve', '--listen', '127.0.0.1:47851', '--print-port', '--echo-only',
              '--require-code', '310002',
              '--instance-dir', $inst, '--identity-dir', $prodIdentity)
$testArgs = @('--profile', 'test', '--serve', '--listen', '127.0.0.1:47852', '--print-port',
              '--echo-only', '--require-code', '310002',
              '--instance-dir', $inst, '--identity-dir', $testIdentity)

try {
  Write-Output '== 1) 正常启动：lock=acquired =='
  $a = Start-Host $prodArgs 'a' 47851
  $line = Wait-Line (Join-Path $root 'a.log') 'lock=acquired'
  Assert-True ($line -match 'profile=prod') "生产宿主取锁（$line）"

  Write-Output '== 1b) 第二次点「允许被控」（同参数）：拒绝并交出持有者，供桌面壳接管 =='
  $b = Start-HostAndWait $prodArgs 'b'
  $code = $b.ExitCode
  $refused = Wait-Line (Join-Path $root 'b.log') 'lock=refused'
  Assert-True ($code -eq 3) '第二个生产宿主以 exit 3 退出（不是普通失败）'
  Assert-True ($refused -match "owner_pid=$($a.Id)") "拒绝行指明了持有者 PID"
  Assert-True ($refused -match 'reason=another_instance') '原因可机读'
  Assert-True (-not $a.HasExited) '先起的宿主没有被顶掉'

  Write-Output '== 2) 生产在跑时起测试档位：独立身份 + 拒绝启动 =='
  $t = Start-HostAndWait $testArgs 't'
  $code = $t.ExitCode
  $testRefused = Wait-Line (Join-Path $root 't.log') 'lock=refused'
  Assert-True ($code -eq 4) '测试档位以 exit 4 退出（不占生产身份）'
  Assert-True ($testRefused -match 'reason=production_running') '原因是 production_running'

  Write-Output '== 2b) 生产停了之后，测试档位能起来（同端口、独立锁名） =='
  Stop-Process -Id $a.Id -Force
  $a.WaitForExit(10000) | Out-Null
  $t2 = Start-Host $testArgs 't2' 47852
  $testLine = Wait-Line (Join-Path $root 't2.log') 'lock=acquired'
  Assert-True ($testLine -match 'profile=test') '测试档位取到自己的锁'

  Write-Output '== 3) --parent-pid：会话前父进程消失 → 宿主正常收工（exit 0 + 记录被删 + 锁归还）=='
  # 这一条是 CLI 侧的独立验收路径（产品宿主二进制 + 真进程 + 真退出码），与 ctest 的
  # host_parent_gone（起一个编进 common 会话层的验收宿主）互为交叉证据：那条验的是
  # "会话进行中放键"，这条验的是"真 nycdesk_host.exe 会不会被 --parent-pid 正常收走"。
  #
  # 为什么退出码要绕一层 Start-Job：Start-Process 的非阻塞对象读不到 ExitCode（本机 PS 5.1
  # 实测为空），而 `-Wait` 会把脚本卡住、没法在中途杀掉"桌面壳"。所以让一个作业去 -Wait
  # 并把退出码带回来，父进程则由本脚本单独起、单独杀。
  $ppDir = Join-Path $root 'pp'
  New-Item -ItemType Directory -Path $ppDir | Out-Null
  $ppLog = Join-Path $root 'pp.log'
  $ppArgs = @('--profile', 'test', '--serve', '--listen', '127.0.0.1:47854', '--print-port',
              '--echo-only', '--require-code', '310002',
              '--instance-dir', $ppDir, '--identity-dir', (Join-Path $ppDir 'id'))

  # 扮演桌面壳：一个真实存在、能被强杀的长睡进程。
  $shell = Start-Process -FilePath (Join-Path $PSHOME 'powershell.exe') `
      -ArgumentList '-NoProfile', '-NonInteractive', '-Command', 'Start-Sleep -Seconds 180' `
      -PassThru -NoNewWindow
  [void]$procs.Add($shell)
  Assert-True (-not $shell.HasExited) "桌面壳进程已起来（pid=$($shell.Id)）"

  $ppJob = Start-Job -ScriptBlock {
    param($exe, $argline, $log)
    $p = Start-Process -FilePath $exe -ArgumentList $argline -PassThru -NoNewWindow -Wait `
         -RedirectStandardOutput $log -RedirectStandardError "$log.err"
    return $p.ExitCode
  } -ArgumentList $HostExe, (@($ppArgs + @('--parent-pid', "$($shell.Id)")) -join ' '), $ppLog

  try {
    $line = Wait-Line $ppLog 'lock=acquired'
    Assert-True ($line -match 'profile=test') "带 --parent-pid 的测试台取到自己的锁（$line）"
    $null = Wait-Line $ppLog "host_parent_watch parent_pid=$($shell.Id) state=armed"
    Assert-True $true "看门狗已武装（父进程 = 桌面壳 pid=$($shell.Id)）"
    $null = Wait-Line $ppLog 'port=47854'

    # 「好东西存在」先立住：记录必须已经落盘且带着父进程 PID。否则下一条"记录被删"
    # 会被"根本没写记录"满足（没有坏东西的断言必须配好东西存在的断言）。
    $records = @(Get-ChildItem $ppDir -Filter 'host-instance-test-*' -File -ErrorAction SilentlyContinue)
    Assert-True ($records.Count -eq 1) "实例记录已落盘（找到 $($records.Count) 份）"
    if ($records.Count -ge 1) {
      $body = Get-Content $records[0].FullName -Raw
      Assert-True ($body -match "parent_pid=$($shell.Id)") '记录里的 parent_pid 指向桌面壳'
    }

    Stop-Process -Id $shell.Id -Force
    $done = Wait-Job $ppJob -Timeout 20
    Assert-True ($null -ne $done) '父进程消失后宿主自己退出（20s 内）'
    $code = $null
    if ($null -ne $done) { $code = Receive-Job $ppJob }
    Assert-True ($code -eq 0) "宿主 exit 0（实际 $code；强杀拿不到这个码）"
    Assert-True ((Get-Content $ppLog -Raw) -match 'host_parent_watch state=gone action=shutdown') `
        '日志里有 host_parent_watch state=gone（不是被强杀）'
    $recordsAfter = @(Get-ChildItem $ppDir -Filter 'host-instance-test-*' -File -ErrorAction SilentlyContinue)
    Assert-True ($recordsAfter.Count -eq 0) '实例记录被删（强杀会留在盘上，下一任只能 adopted）'

    # 锁也还回去了：同参数再起一个走 acquired，而不是去捡无主锁。
    $next = Start-Host $ppArgs 'pp2' 47854
    $nextLine = Wait-Line (Join-Path $root 'pp2.log') 'lock=(acquired|adopted)'
    Assert-True ($nextLine -match 'lock=acquired') "收工时放了锁，新宿主直接 acquired（$nextLine）"
  }
  finally {
    # 作业里起的那台宿主不是 $procs 的对象（Start-Process -Wait 的对象只在作业里），
    # 而 Stop-Job 只杀作业自己的 powershell —— 宿主会活下来继续持有测试锁，把下一轮验收
    # 变成 lock=refused。所以按**自己的实例目录**（本脚本现造的 GUID 临时路径）认领并停掉：
    # 别人的宿主用的是别的目录，绝不会被这里认错。
    Get-CimInstance Win32_Process -Filter "Name='nycdesk_host.exe'" -ErrorAction SilentlyContinue |
        Where-Object { $_.CommandLine -and $_.CommandLine.Contains($ppDir) } |
        ForEach-Object { Stop-Process -Id $_.ProcessId -Force -ErrorAction SilentlyContinue }
    Stop-Job $ppJob -ErrorAction SilentlyContinue
    Remove-Job $ppJob -Force -ErrorAction SilentlyContinue
  }

  Write-Output '== 4) 强杀生产宿主留下无主记录：下一个宿主接管并打 stale_owner =='
  $staleArgs = @('--serve', '--listen', '127.0.0.1:47853', '--print-port', '--echo-only',
                 '--require-code', '310002',
                 '--instance-dir', $inst, '--identity-dir', $prodIdentity)
  $victim = Start-Host $staleArgs 'a2' 47853
  # 上一轮被强杀的那个 prod 宿主留下了记录 → 这一轮本来就会走 adopted；两种都算"起来了"。
  $null = Wait-Line (Join-Path $root 'a2.log') 'lock=(acquired|adopted)'
  $victimPid = $victim.Id
  Stop-Process -Id $victimPid -Force
  $victim.WaitForExit(10000) | Out-Null
  Start-Sleep -Milliseconds 500
  $adopter = Start-Host $staleArgs 'a3' 47853
  $adopted = Wait-Line (Join-Path $root 'a3.log') 'lock=adopted'
  Assert-True ($adopted -match "stale_owner=$victimPid") "接管行带 stale_owner=$victimPid"
}
catch {
  Write-Output ("ERROR: " + $_.Exception.Message)
  $threw = $true
}
finally {
  # 只停自己起的进程（PID 来自本脚本），不按名字杀。
  foreach ($p in $procs) { Stop-OwnHost $p }
  foreach ($p in $procs) { try { $p.WaitForExit(5000) | Out-Null } catch { } }

  Write-Output '== 5) 收工：本脚本起的进程一个不剩 =='
  $left = @($procs | Where-Object { -not $_.HasExited })
  Assert-True ($left.Count -eq 0) '自己起的宿主全部退出（$HostExe 没有残留）'
  $others = @(Get-Process nycdesk_host -ErrorAction SilentlyContinue)
  Write-Output ("（本机当前 nycdesk_host 进程数：$($others.Count)；他人/用户自己的进程不在本脚本职责内）")
  foreach ($p in $others) {
    if ($procs | Where-Object { $_.Id -eq $p.Id }) { continue }
    Write-Output ("  另见 pid=$($p.Id) start=$($p.StartTime)")
  }
  Show-Log 'a'
  Show-Log 'b'
  Show-Log 't'
  Show-Log 't2'
  Show-Log 'a3'
  Remove-Item $root -Recurse -Force -ErrorAction SilentlyContinue
  if ($failures.Count -gt 0 -or $threw) {
    Write-Output ("RESULT: FAILED " + $failures.Count + " 项；异常=" + $threw)
    exit 1
  }
  Write-Output 'RESULT: PASS'
}

#!/usr/bin/env bash
# 在 Linux（WSL2 / 容器 / 云主机）上跑「只有 Linux 能证明」的那部分测试，并给出汇总。
#
# 存在的理由：仓库门禁 runall.py 跑在 Windows 上，Linux 薄壳
# （cmd/signaling-linux）的**真实进程入口**从未被任何自动化执行过；
# native/linux_media 的 transport/capture 用例也只在 Linux 上可编可测。
# 这两块无法在 Windows 上替代，必须在 Linux 里跑一次并留证。
#
# 用法：
#   bash tools/test/wsl-linux-check.sh                 # 全跑（A 信令 / B linux_media / C 跨平台）
#   bash tools/test/wsl-linux-check.sh --skip-media    # 只跑信令 + 跨平台（不需要 X11 依赖）
#   bash tools/test/wsl-linux-check.sh --skip-cross    # 不驱动 Windows 客户端
#   bash tools/test/wsl-linux-check.sh --skip-signaling
#
# 三段各证什么：
#   A. 信令：Linux 薄壳真实进程 + go test -race + TLS 1.3/CA/pin 往返 + 明文被拒
#   B. linux_media：transport / capture / 编码 / 引擎装配（Xvfb 虚拟屏）
#   C. 跨平台：Windows 的 nycdesk_client.exe 经 Linux 信令完成 lookup/connect/收帧
#
# 退出码：0 = 全绿（允许 SKIP）；1 = 有 FAIL；2 = 用错（例如在 Windows 上跑）。
#
# 依赖（B 段用）：
#   sudo apt-get install -y build-essential cmake ninja-build pkg-config \
#     libx11-dev libxext-dev libxrandr-dev libxtst-dev libva-dev xvfb x11-utils \
#     libopenh264-dev
#
# openh264 在 CMake 里是 REQUIRED（编码器属于 capture 级），缺它不是「跳过某个用例」
# 而是整套 configure 直接失败。没有 root / 不想动系统包时，脚本会自己
# `apt-get download` + `dpkg -x` 落一份到 ~/.cache/nycdesk/openh264，再用
# NYCDESK_OPENH264_ROOT 交给 run-ci.sh —— 拿到的是同版本真库，只是不装进系统。

set -uo pipefail

SRC="$(cd "$(dirname "$0")/../.." && pwd)"
SIG_PORT="${NYCDESK_SIG_PORT:-39100}"
HOOK_PORT="${NYCDESK_HOOK_PORT:-39101}"

run_signaling=1
run_media=1
run_cross=1
for a in "$@"; do
    case "$a" in
        --skip-media) run_media=0 ;;
        --skip-signaling) run_signaling=0 ;;
        --skip-cross) run_cross=0 ;;
        -h|--help) awk 'NR>1 && /^set -uo/{exit} NR>1' "$0"; exit 0 ;;
        *) echo "未知参数：$a" >&2; exit 2 ;;
    esac
done

EVID_DIR="$SRC/build/e2e"
mkdir -p "$EVID_DIR"
SUMMARY="$EVID_DIR/wsl-summary.txt"
: >"$SUMMARY"

pass_n=0
fail_n=0
skip_n=0
ok()   { echo "  PASS  $*"; pass_n=$((pass_n + 1)); printf 'PASS\t%s\n' "$*" >>"$SUMMARY"; }
bad()  { echo "  FAIL  $*"; fail_n=$((fail_n + 1)); printf 'FAIL\t%s\n' "$*" >>"$SUMMARY"; }
skip() { echo "  SKIP  $*"; skip_n=$((skip_n + 1)); printf 'SKIP\t%s\n' "$*" >>"$SUMMARY"; }
hdr()  { echo; echo "== $* =="; printf '\n== %s ==\n' "$*" >>"$SUMMARY"; }

if [ "$(uname -s)" != "Linux" ]; then
    echo "这个脚本必须在 Linux 里跑（WSL2 / 容器 / 云主机），当前是 $(uname -s)。" >&2
    echo "WSL2 里的用法： wsl -d <发行版名> -- bash /mnt/d/MyProg/NYCDesk/tools/test/wsl-linux-check.sh" >&2
    exit 2
fi

hdr "环境"
echo "  src=$SRC"
echo "  kernel=$(uname -r)  arch=$(uname -m)"
if grep -qi microsoft /proc/version 2>/dev/null; then
    echo "  wsl=yes  $(grep -oiE 'WSL[0-9]' /proc/version | head -1)"
else
    echo "  wsl=no"
fi
if [ -r /etc/os-release ]; then
    # shellcheck disable=SC1091
    echo "  distro=$(. /etc/os-release && echo "${PRETTY_NAME:-unknown}")"
fi

# ---------------------------------------------------------------- A. 信令
hdr "A. 信令服务器（Linux 薄壳真实入口）"
if [ "$run_signaling" -eq 1 ]; then
    mkdir -p "$SRC/build/e2e"

    # A1：有 Go 就用源码跑竞态测试（比跑二进制更强，能看数据竞争）。
    # 没有系统包时退到用户目录的工具链：脚本不联网装东西，只认已经放好的那一份。
    if ! command -v go >/dev/null 2>&1 && [ -x "$HOME/.local/opt/go/bin/go" ]; then
        export PATH="$HOME/.local/opt/go/bin:$PATH"
    fi
    if command -v go >/dev/null 2>&1; then
        echo "  go=$(go version)"
        log="$SRC/build/e2e/wsl-go-test.log"
        if ( cd "$SRC/server/signaling" && go test -race -count=1 ./... ) >"$log" 2>&1; then
            ok "go test -race ./...（日志 build/e2e/wsl-go-test.log）"
        else
            bad "go test -race ./... 失败"
            tail -20 "$log" | sed 's/^/        /'
        fi
    else
        skip "没有 Go 工具链（apt install golang-go 或 snap install go）"
    fi

    # A2：预编译二进制 + 真实 TLS 握手 + 真实框架自检。
    # 这一段是「Linux 入口跑不跑得起来」的唯一直接证据，不依赖 Go 工具链。
    bin="$SRC/build/aws/signaling-linux"
    cert="$SRC/build/aws/devcert"
    tool="$SRC/build/aws/signtool"
    if [ -x "$bin" ] && [ -x "$cert" ] && [ -x "$tool" ]; then
        tmp="$(mktemp -d)"
        sigpid=""
        cleanup() {
            [ -n "$sigpid" ] && kill "$sigpid" 2>/dev/null
            rm -rf "$tmp"
        }
        trap cleanup EXIT

        if "$cert" -out "$tmp/tls" -hosts "127.0.0.1,localhost" >"$tmp/devcert.log" 2>&1; then
            ok "devcert 生成证书与 pin"
        else
            bad "devcert 失败"; tail -5 "$tmp/devcert.log" | sed 's/^/        /'
        fi

        "$bin" --listen "127.0.0.1:$SIG_PORT" \
            --tls-cert "$tmp/tls/server.pem" --tls-key "$tmp/tls/server.key" \
            --require-tls --hook-addr "127.0.0.1:$HOOK_PORT" >"$tmp/sig.log" 2>&1 &
        sigpid=$!

        up=0
        for _ in $(seq 1 50); do
            if (exec 3<>"/dev/tcp/127.0.0.1/$SIG_PORT") 2>/dev/null; then
                up=1
                break
            fi
            sleep 0.1
        done
        if [ "$up" -eq 1 ]; then
            ok "signaling-linux 在 Linux 上监听 127.0.0.1:$SIG_PORT"
        else
            bad "signaling-linux 没起来"
            tail -10 "$tmp/sig.log" | sed 's/^/        /'
        fi

        if [ "$up" -eq 1 ]; then
            # healthz 走 hook 端口，证明 --hook-addr 在 Linux 上也真监听。
            if command -v curl >/dev/null 2>&1; then
                if body="$(curl -fsS "http://127.0.0.1:$HOOK_PORT/healthz" 2>/dev/null)"; then
                    ok "healthz 应答：$body"
                else
                    bad "healthz 不应答（127.0.0.1:$HOOK_PORT）"
                fi
            else
                skip "没有 curl，跳过 healthz"
            fi

            # TLS 1.3 + CA 校验 + SPKI pin 三道全过才算通。
            pin="$(cat "$tmp/tls/server.pin" 2>/dev/null | tr -d '[:space:]')"
            out="$("$tool" ping --addr "127.0.0.1:$SIG_PORT" --nonce 7 \
                --tls-ca "$tmp/tls/ca.pem" --tls-pin "$pin" 2>&1)"
            rc=$?
            if [ "$rc" -eq 0 ] && printf '%s' "$out" | grep -q '"id":112'; then
                ok "signtool ping 经 TLS 1.3 + CA + pin 往返成功"
            else
                bad "signtool ping 失败（rc=$rc）：$out"
            fi

            # 明文必须被拒：这是 --require-tls 的实际效果，不是配置声明。
            if "$tool" ping --addr "127.0.0.1:$SIG_PORT" --nonce 8 >/dev/null 2>&1; then
                bad "明文 ping 竟然成功了（--require-tls 没生效）"
            else
                ok "明文 ping 被拒（--require-tls 生效）"
            fi
        fi

        echo "  服务端日志尾 3 行："
        tail -3 "$tmp/sig.log" 2>/dev/null | sed 's/^/        /'
        cleanup
        trap - EXIT
    else
        skip "缺 build/aws/{signaling-linux,devcert,signtool}（在 Windows 上交叉编译：build/aws 目录）"
    fi
else
    skip "按参数跳过"
fi

# ------------------------------------------------------------ B. linux_media
hdr "B. native/linux_media（transport / capture / 编码 / 引擎装配）"
if [ "$run_media" -eq 1 ]; then
    missing=""
    for c in g++ cmake; do
        command -v "$c" >/dev/null 2>&1 || missing="$missing $c"
    done
    command -v ninja >/dev/null 2>&1 || command -v make >/dev/null 2>&1 || missing="$missing ninja|make"

    if [ -n "$missing" ]; then
        skip "缺构建工具：$missing"
        echo "        sudo apt-get install -y build-essential cmake ninja-build pkg-config"
    elif [ ! -f /usr/include/X11/Xlib.h ]; then
        skip "缺 X11 头文件，capture 级无法编译"
        echo "        sudo apt-get install -y libx11-dev libxext-dev libxrandr-dev libxtst-dev libva-dev xvfb x11-utils"
    else
        log="$SRC/build/e2e/wsl-linux-media.log"
        mkdir -p "$SRC/build/e2e"

        # openh264 在 CMake 里是 REQUIRED，缺它 configure 必失败 —— 所以先想办法弄到库。
        oh264="${NYCDESK_OPENH264_ROOT:-}"
        if [ -z "$oh264" ] && ! pkg-config --exists openh264 2>/dev/null; then
            cache="$HOME/.cache/nycdesk/openh264"
            oh264="$cache/usr/usr"
            if [ ! -f "$oh264/include/wels/codec_api.h" ]; then
                echo "  系统里没有 openh264，尝试用户态解包到 $cache …"
                rm -rf "$cache"
                mkdir -p "$cache/deb" "$cache/usr"
                if ( cd "$cache/deb" && apt-get download libopenh264-dev libopenh264-6 >/dev/null 2>&1 ); then
                    for f in "$cache"/deb/*.deb; do dpkg -x "$f" "$cache/usr" 2>/dev/null; done
                fi
            fi
            if [ -f "$oh264/include/wels/codec_api.h" ]; then
                echo "  使用用户态 openh264（同版本真库，只是不装进系统）：$oh264"
            else
                oh264=""
            fi
        fi

        if [ -n "$oh264" ] || pkg-config --exists openh264 2>/dev/null; then
            # 仓库唯一的 Linux 构建入口：容器与 WSL 走同一份 run-ci.sh。
            if ( export NYCDESK_SRC="$SRC"
                 [ -n "$oh264" ] && export NYCDESK_OPENH264_ROOT="$oh264"
                 bash "$SRC/native/linux_media/container/run-ci.sh" ) >"$log" 2>&1; then
                cases="$(grep -cE '^\s*[0-9]+/[0-9]+ Test\s+#' "$log" 2>/dev/null || true)"
                stat="$(grep -oE '用例 [0-9]+ 个，失败 [0-9]+ 个' "$log" 2>/dev/null | tail -1)"
                ok "run-ci.sh 全绿（日志 build/e2e/wsl-linux-media.log${cases:+，$cases 个套件}${stat:+，$stat}）"
                grep -E 'tests passed|BUILD-OK' "$log" | tail -2 | sed 's/^/        /'
            else
                bad "run-ci.sh 失败"
                grep -E 'Failed|error:|FAILED|CMake Error' "$log" | head -8 | sed 's/^/        /'
                echo "        完整日志：build/e2e/wsl-linux-media.log"
            fi
        else
            skip "缺 openh264（capture 级必需）：sudo apt-get install -y libopenh264-dev"
        fi
    fi
else
    skip "按参数跳过"
fi

# ------------------------------------------------- C. 跨平台（Windows 客户端 → WSL 信令）
hdr "C. 跨平台：Windows nycdesk_client → Linux(WSL) 信令"
if [ "$run_cross" -eq 1 ]; then
    bin="$SRC/build/aws/signaling-linux"
    cert="$SRC/build/aws/devcert"
    ps1="$SRC/tools/test/wsl-cross-signaling.ps1"
    certdir="$SRC/build/e2e/wsl-signaling"
    cross_log="$SRC/build/e2e/wsl-cross.log"
    # WSL 里调 Windows 可执行文件靠 interop；关掉 interop 的发行版只能手动跑。
    if ! command -v powershell.exe >/dev/null 2>&1; then
        skip "WSL interop 不可用，无法从 Linux 侧驱动 Windows 客户端"
        echo "        请在 Windows 上手动跑： powershell -File tools\\test\\wsl-cross-signaling.ps1 -SignalPort $SIG_PORT -PinHex <pin>"
    elif [ ! -x "$bin" ] || [ ! -x "$cert" ] || [ ! -f "$ps1" ]; then
        skip "缺 build/aws/{signaling-linux,devcert} 或 wsl-cross-signaling.ps1"
    else
        mkdir -p "$certdir"
        if [ ! -f "$certdir/ca.pem" ] || [ "${NYCDESK_FRESH_CERT:-0}" = "1" ]; then
            "$cert" -out "$certdir" -hosts "127.0.0.1,localhost" >"$certdir/devcert.log" 2>&1
        fi
        pin="$(tr -d '[:space:]' <"$certdir/server.pin" 2>/dev/null)"
        crosspid=""
        # 必须监听 0.0.0.0：WSL2 的 localhost 转发从 Windows 侧进来，
        # 只绑 127.0.0.1 时 Win 侧能不能连上取决于发行版转发实现，不可依赖。
        "$bin" --listen "0.0.0.0:$SIG_PORT" \
            --tls-cert "$certdir/server.pem" --tls-key "$certdir/server.key" \
            --require-tls >"$certdir/sig.log" 2>&1 &
        crosspid=$!
        up=0
        for _ in $(seq 1 50); do
            if (exec 3<>"/dev/tcp/127.0.0.1/$SIG_PORT") 2>/dev/null; then up=1; break; fi
            sleep 0.1
        done
        if [ "$up" -ne 1 ]; then
            bad "WSL 里的信令没起来（见 build/e2e/wsl-signaling/sig.log）"
            tail -5 "$certdir/sig.log" | sed 's/^/        /'
        else
            ok "信令在 WSL 上监听 0.0.0.0:$SIG_PORT（pin=${pin:0:8}…）"
            if powershell.exe -NoProfile -ExecutionPolicy Bypass \
                -File "$(wslpath -w "$ps1")" \
                -SignalPort "$SIG_PORT" -PinHex "$pin" \
                -WorkDir "$(wslpath -w "$SRC/build/e2e/wsl-cross")" 2>&1 | tee "$cross_log" | sed 's/^/        /'; then
                ok "Windows 客户端经 Linux 信令完成 lookup + connect + 收到画面"
            else
                bad "C 段断言失败（详见 build/e2e/wsl-cross.log）"
            fi
            # 服务端侧证词：真有 TLS 会话与业务请求进来，而不是客户端自说自话。
            if grep -q 'tls_session' "$certdir/sig.log" 2>/dev/null; then
                ok "服务端日志有 TLS 会话记录（$(grep -c 'tls_session' "$certdir/sig.log") 条）"
            else
                skip "服务端日志无 tls_session 行（日志级别可能被调高）"
            fi
        fi
        [ -n "$crosspid" ] && kill "$crosspid" 2>/dev/null
    fi
else
    skip "按参数跳过"
fi

# ---------------------------------------------------------------- 汇总
hdr "汇总"
echo "  PASS=$pass_n  FAIL=$fail_n  SKIP=$skip_n"
printf '\nPASS=%s FAIL=%s SKIP=%s\n' "$pass_n" "$fail_n" "$skip_n" >>"$SUMMARY"

# 归档：把本轮日志与汇总放进 reports/evidence/wsl/<日期>/，和真机证据同一套存放约定。
stamp="$(date +%Y%m%d)"
arc="$SRC/reports/evidence/wsl/$stamp"
mkdir -p "$arc"
for f in wsl-summary.txt wsl-go-test.log wsl-linux-media.log wsl-cross.log; do
    [ -f "$EVID_DIR/$f" ] && cp "$EVID_DIR/$f" "$arc/" 2>/dev/null
done
[ -d "$SRC/build/e2e/wsl-cross" ] && cp -r "$SRC/build/e2e/wsl-cross" "$arc/" 2>/dev/null
[ -d "$SRC/build/e2e/wsl-signaling" ] && cp -r "$SRC/build/e2e/wsl-signaling" "$arc/" 2>/dev/null
echo "  证据归档：reports/evidence/wsl/$stamp/"

if [ "$fail_n" -gt 0 ]; then
    echo "  结论：有失败，不能记绿。"
    exit 1
fi
echo "  结论：Linux 侧可证部分全部通过（SKIP 项按提示补依赖后重跑）。"
exit 0

#!/usr/bin/env bash
# 打 NYCDesk 信令服务器的**部署包**（不提交进仓库，产物在 dist/，已被 .gitignore 排除）。
#
# 用法（在开发机上跑，需要 Go 与 git）：
#   bash tools/deploy/aws-ubuntu22/build-deploy.sh                # 两个架构都打（默认）
#   bash tools/deploy/aws-ubuntu22/build-deploy.sh --arch amd64   # 只打一个架构
#   OUT_DIR=/tmp/pkg bash tools/deploy/aws-ubuntu22/build-deploy.sh
#
# 产物布局（dist/signaling-deploy/）：
#   bin/signaling-linux-{amd64,arm64}   服务端（静态、无 cgo）
#   bin/signtool-linux-{amd64,arm64}    装完自检/冒烟用的客户端
#   bin/muxd-linux-{amd64,arm64}        8443 入口分流器（信令/隧道/中继共用一个端口）
#   bin/nycdesk-relay-linux-{amd64,arm64} 中继服务（NAT 后面被控端的那条路）
#   bin/nycdesk-upgrade-linux-{amd64,arm64} 自升级工具（第一批只有 --check）
#   systemd/nycdesk-signaling.service.in  单元模板（安装脚本渲染）
#   install-signaling.sh               幂等安装 / --uninstall
#   healthcheck.sh                     服务器本地健康检查（服务自带一份）
#   predeploy-check.sh                 上线前自检
#   smoke-client.ps1                   阶段 A 的 Windows 真客户端冒烟（仅开发机用）
#   tls/                               证书目录布局（由 gen-server-cert.sh 填充）
#   pki/                               manifest 与验签公钥（由 gen-server-cert.sh 填充）
#   VERSION / SHA256SUMS
#
# 纪律：
#   - 部署包里**没有** devcert、没有开发信任开关、没有私钥生成工具；
#   - 重新打包不清 tls/ 与 pki/ 里已有的证书（换证书是 gen-server-cert.sh 的显式动作，
#     不是"重打一次包"的副作用 —— 静默换 pin 会让所有客户端连不上）。
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "$HERE/../../.." && pwd)"
SIGNALING_DIR="$REPO/server/signaling"
INGRESS_DIR="$REPO/server/ingress"

ARCHS="amd64 arm64"
SKIP_BUILD=0
while [ "$#" -gt 0 ]; do
  case "$1" in
    --arch) ARCHS="${2:?--arch 需要 amd64|arm64|both}"; shift 2 ;;
    # 改脚本/文档时不必每次重编 6MB 的二进制；产物存在才生效，不会拿旧二进制冒充新构建。
    --skip-build) SKIP_BUILD=1; shift ;;
    -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//' >&2; exit 0 ;;
    *) echo "build-deploy: 未知选项 $1" >&2; exit 2 ;;
  esac
done
case "$ARCHS" in
  both|all) ARCHS="amd64 arm64" ;;
esac
for a in $ARCHS; do
  case "$a" in
    amd64|arm64) ;;
    *) echo "build-deploy: --arch 只接受 amd64|arm64|both（收到 '$a'）" >&2; exit 2 ;;
  esac
done

OUT_DIR="${OUT_DIR:-$REPO/dist/signaling-deploy}"
case "$OUT_DIR" in
  "$REPO/dist/"*) ;;
  *) echo "build-deploy: OUT_DIR 必须在仓库的 dist/ 下（会被 rm -rf）：$OUT_DIR" >&2; exit 2 ;;
esac

command -v go >/dev/null 2>&1 || { echo "build-deploy: 需要 go 工具链" >&2; exit 1; }

# 版本号的唯一真源是仓库根 VERSION：二进制里用 -X main.version 注入，升级工具拿它
# 与清单比。缺这个文件时**不能**猜一个版本 —— 猜出来的数会让"要不要升级"变成掷骰子。
VERSION_FILE="$REPO/VERSION"
if [ ! -f "$VERSION_FILE" ]; then
  echo "FAIL: 缺 $VERSION_FILE（版本号唯一真源）" >&2
  exit 1
fi
APP_VERSION="$(tr -d '[:space:]' < "$VERSION_FILE")"
if ! printf '%s' "$APP_VERSION" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.+-]+)?$'; then
  echo "FAIL: $VERSION_FILE 的内容 '$APP_VERSION' 不是 semver（升级判定需要可比较的版本号）" >&2
  exit 1
fi

echo "== 打部署包 =="
echo "  repo=$REPO"
echo "  out=$OUT_DIR"
echo "  arch=$ARCHS"

# 保留已生成的证书：重打包不应该等于换身份。
# 先把它们挪到临时目录，清完再把目录放回来。
STAGE="$(mktemp -d)"
trap 'rm -rf "$STAGE"' EXIT
for keep in tls pki; do
  if [ -d "$OUT_DIR/$keep" ]; then
    mkdir -p "$STAGE/$keep"
    cp -a "$OUT_DIR/$keep/." "$STAGE/$keep/"
  fi
done
# endpoint.json 与证书是同一套身份，属于"打包产物"里唯一需要跨打包保留的文件。
if [ -f "$OUT_DIR/endpoint.json" ]; then cp -a "$OUT_DIR/endpoint.json" "$STAGE/endpoint.json"; fi
# --skip-build 时保留上一轮的二进制，否则下面的"复用"检查永远看不到它们。
if [ "$SKIP_BUILD" -eq 1 ] && [ -d "$OUT_DIR/bin" ]; then
  mkdir -p "$STAGE/bin"
  cp -a "$OUT_DIR/bin/." "$STAGE/bin/"
fi
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR/bin" "$OUT_DIR/systemd" "$OUT_DIR/tls" "$OUT_DIR/pki"
for keep in tls pki; do
  if [ -d "$STAGE/$keep" ]; then
    cp -a "$STAGE/$keep/." "$OUT_DIR/$keep/"
  fi
done
if [ -f "$STAGE/endpoint.json" ]; then cp -a "$STAGE/endpoint.json" "$OUT_DIR/endpoint.json"; fi
if [ -d "$STAGE/bin" ]; then cp -a "$STAGE/bin/." "$OUT_DIR/bin/"; fi

# Windows 上的 go 是原生程序：`-o /c/Users/...` 会被它当成「当前盘符下的 c:\Users\...」，
# 命令**退出码 0** 却什么都没写（实测：C:\c\Users\... 被建出来，目标路径是空的）。
# 这类"成功了但没产物"的假绿必须在这一层挡住：先转原生路径（tools/lib/native_path.sh），
# 再断言产物真的存在且是 ELF。
# shellcheck source=../../../lib/native_path.sh
. "$HERE/../../../tools/lib/native_path.sh"

build_one() {  # <arch> <模块目录> <cmd包名> <输出路径> [额外 ldflags]
  local arch="$1" mod="$2" pkg="$3" out="$4" extra="${5:-}"
  ( cd "$mod" && \
    CGO_ENABLED=0 GOOS=linux GOARCH="$arch" go build -trimpath -buildvcs=false \
      -ldflags "-s -w $extra" -o "$(native_path "$out")" "./cmd/$pkg" )
  if [ ! -s "$out" ]; then
    echo "FAIL: go build 没有产出 $out（路径转换问题？）" >&2
    exit 1
  fi
  # 断言产物真的是 ELF：只有 GOOS=linux 生效才能过，比"文件存在"强一档。
  if [ "$(head -c 4 "$out" | od -An -tx1 | tr -d ' \n')" != "7f454c46" ]; then
    echo "FAIL: $out 不是 ELF 文件（GOOS=linux 没生效？）" >&2
    exit 1
  fi
}

for arch in $ARCHS; do
  if [ "$SKIP_BUILD" -eq 1 ]; then
    if [ ! -s "$OUT_DIR/bin/signaling-linux-$arch" ] || [ ! -s "$OUT_DIR/bin/signtool-linux-$arch" ] ||
       [ ! -s "$OUT_DIR/bin/muxd-linux-$arch" ] || [ ! -s "$OUT_DIR/bin/nycdesk-relay-linux-$arch" ] ||
       [ ! -s "$OUT_DIR/bin/nycdesk-upgrade-linux-$arch" ]; then
      echo "FAIL: --skip-build 但 $OUT_DIR/bin 里没有 $arch 的二进制" >&2
      exit 1
    fi
    echo "  跳过构建 linux/$arch（复用现有二进制）"
    continue
  fi
  echo "  构建 linux/$arch ..."
  build_one "$arch" "$SIGNALING_DIR" signaling-linux "$OUT_DIR/bin/signaling-linux-$arch" "-X main.version=$APP_VERSION"
  build_one "$arch" "$SIGNALING_DIR" signtool "$OUT_DIR/bin/signtool-linux-$arch"
  # 入口与中继各自独立成进程、独立端口：入口是所有人的第一跳，它挂了不该连带中继；
  # 中继只被入口以回环地址访问，公网入口仍然只有 8443 一个（docs/ingress.md）。
  build_one "$arch" "$INGRESS_DIR" muxd "$OUT_DIR/bin/muxd-linux-$arch" "-X main.version=$APP_VERSION"
  build_one "$arch" "$SIGNALING_DIR" relay "$OUT_DIR/bin/nycdesk-relay-linux-$arch" "-X main.version=$APP_VERSION"
  # 升级工具自己也进包：线上没有 go 工具链，缺了它就等于"只能人工 scp"。
  build_one "$arch" "$SIGNALING_DIR" nycdesk-upgrade "$OUT_DIR/bin/nycdesk-upgrade-linux-$arch" "-X main.version=$APP_VERSION"
  ls -l "$OUT_DIR/bin/signaling-linux-$arch" "$OUT_DIR/bin/signtool-linux-$arch" \
        "$OUT_DIR/bin/muxd-linux-$arch" "$OUT_DIR/bin/nycdesk-relay-linux-$arch" \
        "$OUT_DIR/bin/nycdesk-upgrade-linux-$arch" | sed 's/^/    /'
done

install -m 0644 "$HERE/systemd/nycdesk-signaling.service.in" "$OUT_DIR/systemd/"
# 入口与中继的单元是**成品**而不是模板：参数就是那几个后端地址，模板化只会让"线上跑的是
# 哪一版"更难确认。两份都必须进包——线上手抄单元正是"仓库里的单元与线上不一致"的来源。
install -m 0644 "$INGRESS_DIR/nycdesk-muxd.service" "$OUT_DIR/systemd/"
install -m 0644 "$REPO/server/relay/nycdesk-relay.service" "$OUT_DIR/systemd/"
# connect-qr.py 是装完打印二维码用的（纯标准库，不需要目标机装任何包）。
# 漏装的表现是「装完只有地址没有码」——所以它在 predeploy 里是必检项。
for f in install-signaling.sh healthcheck.sh predeploy-check.sh unit-effective.sh connect-qr.py; do
  install -m 0755 "$HERE/$f" "$OUT_DIR/$f"
done
install -m 0644 "$REPO/tools/lib/native_path.sh" "$OUT_DIR/native_path.sh"
for f in smoke-client.ps1 README.md; do
  if [ -f "$HERE/$f" ]; then install -m 0644 "$HERE/$f" "$OUT_DIR/$f"; fi
done
if [ -f "$HERE/tls-README.md" ]; then install -m 0644 "$HERE/tls-README.md" "$OUT_DIR/tls/README.md"; fi
if [ -f "$HERE/pki-README.md" ]; then install -m 0644 "$HERE/pki-README.md" "$OUT_DIR/pki/README.md"; fi

# git 是原生程序：`-C /c/...` 会被它当成「当前盘符下的 c\...」，直接报 not a git repository，
# 然后 `|| echo unknown` 把失败洗成一个看起来正常的版本号。先转原生路径。
VERSION="$(git -C "$(native_path "$REPO")" rev-parse --short HEAD 2>/dev/null || echo unknown)"
{
  echo "commit=$VERSION"
  echo "app_version=$APP_VERSION"
  echo "built_at=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
  echo "go=$(go version | awk '{print $3}')"
  echo "arch=$ARCHS"
} > "$OUT_DIR/VERSION"

# 校验和覆盖除自身以外的所有文件：包在传输/解压后被改动都能被发现。
( cd "$OUT_DIR" && find . -type f ! -name SHA256SUMS -print0 | sort -z | xargs -0 sha256sum > SHA256SUMS )

echo
echo "== 产物 =="
( cd "$OUT_DIR" && find . -maxdepth 2 -type f | sort | sed 's/^/  /' )
echo
echo "部署包: $OUT_DIR"
echo "下一步: 中继链路按 docs/ingress.md §3 装（secret → 中继 → 信令 --relay-* → 入口单元）"
echo "      证书: bash tools/deploy/aws-ubuntu22/gen-server-cert.sh --hosts <信令地址>,127.0.0.1,localhost --port 8443"
echo "      然后: bash $OUT_DIR/predeploy-check.sh --port 8443"

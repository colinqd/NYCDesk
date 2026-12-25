#!/usr/bin/env bash
# PKI 脚本共用函数（被 init-root.sh / init-intermediate.sh / issue-leaf.sh / inspect.sh source）。
#
# 为什么抽成一份：SAN 推导与 pin 算法是**契约**，三个脚本各写一份必然漂移。
# 最有价值的一条是 pin_of_cert：它必须与 tools/deploy/aws-ubuntu22/install-signaling.sh
# 里的 pin_of_cert 逐字节等价，否则「运维用 inspect.sh 核对、安装脚本用另一个值」，
# 客户端下发的 pin 与服务器实际证书对不上，故障表现为「连不上」，排查成本极高。

set -euo pipefail

# 私钥一律 0600、目录 0700：从建目录的那一刻起就收紧，别指望事后 chmod 补。
umask 077

die() { printf 'FAIL: %s\n' "$*" >&2; exit 1; }
warn() { printf 'WARN: %s\n' "$*" >&2; }
info() { printf '%s\n' "$*"; }

require_cmd() {
  command -v "$1" >/dev/null 2>&1 || die "缺少命令 $1（PKI 脚本需要 openssl；Ubuntu: apt install openssl）"
}

# 绝对路径（目录必须已存在）。
abs_path() { ( cd "$1" && pwd -P ); }

# openssl 在 Windows 上是原生 PE 程序，不认 MSYS 的 /c/... 路径（会当成当前盘的 /c/... 建失败）。
# 所有**传给 openssl 的文件参数**都要过 native_path（cygpath -m，见 tools/lib/native_path.sh），
# 包括 openssl.cnf 里的 dir。
PKI_LIB_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=../lib/native_path.sh
. "$PKI_LIB_DIR/../lib/native_path.sh"

# PKI 材料绝不能落在 git 工作区里：一次 `git add -A` 就会把 CA 私钥送进历史，
# 而 git 历史里的密钥等于永久泄露（删文件、force push 都救不回来）。
# 目标目录可以还不存在：先落到最近的已存在祖先再往上走，否则「先 mkdir 再拒绝」
# 会在工作区里留下一个空目录——看起来像半个成功。
ensure_outside_git() {
  local dir="$1" probe base parent
  [ -n "$dir" ] || die "输出目录为空"
  # 先归一化成绝对路径再往上走：`./pki` 这种相对路径往上走一层就变成 `.`，
  # 而 `.` 在下面的循环里被当成终止条件跳过，结果就是「查了，但什么都没查」。
  if [ -d "$dir" ]; then
    probe="$(abs_path "$dir")"
  else
    base="$(dirname "$dir")"
    while [ ! -d "$base" ] && [ "$base" != "/" ] && [ -n "$base" ]; do base="$(dirname "$base")"; done
    [ -d "$base" ] || die "找不到可用的父目录：$dir"
    probe="$(abs_path "$base")/$(basename "$dir")"
  fi
  while : ; do
    if [ -e "$probe/.git" ]; then
      die "拒绝在 git 工作区内创建 PKI 材料：$probe（换到工作区外的目录，例如 /srv/nycdesk-pki）"
    fi
    [ "$probe" = "/" ] && break
    parent="$(dirname "$probe")"
    [ "$parent" = "$probe" ] && break
    probe="$parent"
  done
}

# ---- 名称与地址校验 ------------------------------------------------------
# 与 install-signaling.sh 同一个正则：证书里的名字必须能被那个脚本接受，
# 两处校验哪怕差一个字符，运维就会遇到「证书签出来了、部署脚本拒绝启动」。
HOSTNAME_RE='^[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?(\.[A-Za-z0-9]([A-Za-z0-9-]*[A-Za-z0-9])?)*$'
IPV4_OCTET='(25[0-5]|2[0-4][0-9]|1[0-9]{2}|[1-9]?[0-9])'
IPV4_RE="^${IPV4_OCTET}(\.${IPV4_OCTET}){3}$"

# 域名归一化 + 校验。带 scheme/端口/路径的一律拒绝并给出可执行的提示：
# `https://signal.aisvr.asia` 如果把 scheme 悄悄剥掉，签出来的证书看起来是对的，
# 但运维以为「SAN 里是他写的那串」，实际少了字符——所以宁可让它红。
normalize_domain() {
  local raw="$1"
  case "$raw" in
    *'://'*) die "域名 '$raw' 带了 scheme；只接受主机名，写成 ${raw#*://} 这样的形式" ;;
    */*)     die "域名 '$raw' 含路径分隔符；只接受主机名（不要带 /path 或 :port）" ;;
    *:*)     die "域名 '$raw' 含冒号；只接受主机名（端口不写在这里）" ;;
    *' '*|'') die "域名 '$raw' 非法（为空或含空白）" ;;
  esac
  local lower
  lower="$(printf '%s' "$raw" | tr 'A-Z' 'a-z')"
  if ! printf '%s' "$lower" | grep -Eq "$HOSTNAME_RE"; then
    die "域名 '$raw' 非法（RFC 1123 主机名：字母数字与连字符，段首尾不能是连字符）"
  fi
  case "$lower" in
    .*) die "域名 '$raw' 不能以点开头" ;;
    *.) die "域名 '$raw' 不能以点结尾" ;;
  esac
  printf '%s' "$lower"
}

normalize_ip() {
  local raw="$1"
  printf '%s' "$raw" | grep -Eq "$IPV4_RE" || die "IP '$raw' 不是合法的 IPv4"
  printf '%s' "$raw"
}

# 有效期：叶子默认 90 天，上限 397（CA/B Forum 对公开叶子证书的上限；私有 PKI 也照此收，
# 免得某天「临时签个一年」变成绕不开的例外）。0/负数/非数字/超上限全部拒绝。
validate_days() {
  local raw="$1" max="$2" what="$3"
  printf '%s' "$raw" | grep -Eq '^[0-9]+$' || die "$what 必须是正整数天（收到 '$raw'）"
  [ "$raw" -ge 1 ] || die "$what 必须 ≥1 天（收到 $raw）"
  [ "$raw" -le "$max" ] || die "$what 超过上限 $max 天（收到 $raw）"
}

# ---- 契约：SAN 与 pin ---------------------------------------------------
# SAN 推导规则**与 install-signaling.sh 完全一致**：域名 + 弹性 IP（可选）+ 两个回环。
# 少一个 127.0.0.1 的后果不是立刻可见的：客户端 pin 校验不看主机名，但链校验看，
# 于是「本机自检失败、公网连得上」这种半通状态要等到换服务器那天才炸。
build_san() {
  local domain="$1" eip="$2"
  if [ -n "$eip" ]; then
    printf 'DNS:%s,IP:%s,IP:127.0.0.1,DNS:localhost' "$domain" "$eip"
  else
    printf 'DNS:%s,IP:127.0.0.1,DNS:localhost' "$domain"
  fi
}

# 叶子/CA 的 SPKI SHA-256（小写 64 hex）。
# 算法与 install-signaling.sh 的 pin_of_cert 逐字相同：对 SPKI DER 做 SHA-256，
# 不是对整张证书——对整张证书 hash 的话，每次续期都要把全网客户端重配一遍 pin。
#
# 空输入的 SHA-256 是 e3b0c442…b855：openssl 读不到文件时管道照样吐出这 64 个 hex，
# 正好通过「64 位 hex」的形状校验。所以显式把它当失败——否则「pin 推导静默变空」
# 会伪装成一次成功的校验，而故障要到客户端连不上时才暴露。
EMPTY_SHA256=e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855

pin_of_cert() {
  local pin
  pin="$(openssl x509 -in "$(native_path "$1")" -noout -pubkey 2>/dev/null \
    | openssl pkey -pubin -outform DER 2>/dev/null \
    | openssl dgst -sha256 -hex 2>/dev/null \
    | sed 's/^.*= *//' \
    | tr 'A-F' 'a-f' \
    | tr -d '[:space:]')"
  if [ -z "$pin" ] || [ "$pin" = "$EMPTY_SHA256" ]; then
    return 1
  fi
  printf '%s' "$pin"
}

# 便捷：对一个证书跑 `openssl x509 -noout ...`（自动处理 Windows 路径）。
x509_field() {
  local f="$1"
  shift
  openssl x509 -in "$(native_path "$f")" -noout "$@"
}

# 从证书取 SAN 条目，一行一条。
san_lines() {
  openssl x509 -in "$(native_path "$1")" -noout -ext subjectAltName 2>/dev/null \
    | tail -n +2 | tr ',' '\n' | sed 's/^[[:space:]]*//; s/[[:space:]]*$//' \
    | sed 's/^IP Address:/IP:/' \
    | grep -v '^$' || true
}

not_after_epoch() {
  local raw
  raw="$(openssl x509 -in "$(native_path "$1")" -noout -enddate | sed 's/^notAfter=//')"
  # openssl 的 notAfter 是 "Nov 26 12:00:00 2036 GMT"；GNU date -d 认得，BSD date 不认。
  date -u -d "$raw" +%s 2>/dev/null || die "无法解析 notAfter（'$raw'）；本脚本需要 GNU date"
}

# 把多证书 PEM 拆成单证书文件（$2 为工作目录）。只拆公钥证书，不涉及任何私钥。
split_pem_certs() {
  awk -v dir="$2" '
    /-----BEGIN CERTIFICATE-----/ { n++; out = dir "/cert" n ".pem" }
    out { print > out }
    /-----END CERTIFICATE-----/ { close(out); out = "" }
    END { print n + 0 }
  ' "$1"
}

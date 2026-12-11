#!/usr/bin/env bash
# 钉死版本的远程文件，只有这一个下载入口。
#
# 为什么要有这个文件（COL-261，2026-12-11）：`lint-kotlin` 红在日志里的 `curl: (22) … 429`。
# 起因不在代码 —— Maven Central 把 jar 的下载限流了，而 `curl --retry 3` 只重试连接类错误，
# 429 一撞满就把整条 job 判成门禁红，读日志的人会以为 Kotlin 有告警。
# 下载失败与「被检对象不合格」是两类事，必须在**日志与退出码**上都分开：
# 这里用退出码 3 = 取不到/校验不过（基础设施故障），调用方据此打 `<DOMAIN>-INFRA` 注解并让人重跑 job，
# 而不是混成一次「代码红了」。
#
# 退避 2s/8s/30s：Measured 的 429 窗口通常是几秒到几十秒，立刻重试等于继续撞限流。
# 404/403 之类不重试 —— 那是 pin 的地址错了，重试只会把 40 秒白白花掉。
#
# 用法：
#   bash tools/ci/fetch_pinned.sh --url URL --sha256 SHA --out PATH [--name LABEL] [--size BYTES] [--retries N]
# 退出码：0 = 本地已有且校验通过（命中缓存）或下载并校验通过；3 = 取不到 / 校验不过。
set -uo pipefail

url="" sha="" out="" name="" want_size="" retries=4
while [ $# -gt 0 ]; do
    case "$1" in
        --url) url="$2"; shift 2 ;;
        --sha256) sha="$2"; shift 2 ;;
        --out) out="$2"; shift 2 ;;
        --name) name="$2"; shift 2 ;;
        --size) want_size="$2"; shift 2 ;;
        --retries) retries="$2"; shift 2 ;;
        *) echo "fetch_pinned: 未知参数 $1" >&2; exit 3 ;;
    esac
done
if [ -z "$url" ] || [ -z "$sha" ] || [ -z "$out" ]; then
    echo "fetch_pinned: --url / --sha256 / --out 都是必填" >&2
    exit 3
fi
[ -n "$name" ] || name="$(basename "$out")"

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# 校验不过就说明这份文件不是我们 pin 的那份（上游换了 / 镜像给了半截 / 传输被改），
# 三种都不许继续用：装下去等于让 lint 结果失去可复现性。
verified() {
    local file="$1"
    [ -s "$file" ] || { echo "空文件"; return 1; }
    if [ -n "$want_size" ]; then
        local got_size
        got_size="$(wc -c <"$file" | tr -d ' ')"
        [ "$got_size" = "$want_size" ] || { echo "字节数 $got_size != $want_size"; return 1; }
    fi
    local got
    got="$(sha256_of "$file")"
    [ "$got" = "$sha" ] || { echo "sha256 $got != $sha"; return 1; }
    return 0
}

# Windows 上 curl 是原生程序，不认 MSYS 的 /c/... 路径：本仓库的开发 shell 设了
# MSYS_NO_PATHCONV=1，`-o /c/Users/...` 会被它写成 C:/c/Users/... 然后报 curl: (23)。
# 这里统一换成原生路径，调用方传哪种写法都行。
native_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -w "$1"
    else
        printf '%s' "$1"
    fi
}

if [ -f "$out" ]; then
    if verified "$out" >/dev/null 2>&1; then
        echo "fetch: $name 命中本地缓存 $out（sha256 校验通过）"
        exit 0
    fi
    echo "fetch: $name 本地副本校验不过（缓存被写坏或版本已换），丢弃重下"
    rm -f "$out"
fi

mkdir -p "$(dirname "$out")" || { echo "fetch: 建不了目录 $(dirname "$out")" >&2; exit 3; }
# 临时名带 $$：同一个缓存目录被两个进程同时用（本地并行跑两条车道）时，
# 共用 `.part` 会让两个 curl 交替写同一个文件，最后按 sha256 一验就是「校验不过」——
# 2026-12-11 本地实测撞到过，症状像 pin 写错了，其实是自己踩自己。
tmp="$out.part.$$"
delays=(2 8 30)
reason="未尝试"

for ((attempt = 1; attempt <= retries; attempt++)); do
    rm -f "$tmp"
    # curl 自己的 stderr 要留住：走 HTTPS 代理时 429 只能从 "CONNECT tunnel failed, response 429"
    # 这一行看出来（curl 此时退出码是 56、http_code 是 000）。原始事故的日志里只有 `curl: (22)`，
    # 谁都读不出「被限流」三个字 —— 这里把那一行原样带进 reason。
    code="$(curl -sS -L --connect-timeout 20 --max-time 600 -o "$(native_path "$tmp")" -w '%{http_code}' "$url" 2>"$tmp.err")"
    rc=$?
    detail="$(tail -n 1 "$tmp.err" 2>/dev/null | tr -d '
')"
    rm -f "$tmp.err"
    if [ "$rc" -eq 0 ] && [ "$code" = "200" ]; then
        if bad="$(verified "$tmp")"; then
            mv "$tmp" "$out"
            echo "fetch: $name 下载完成（第 $attempt 次尝试，sha256 校验通过）"
            exit 0
        fi
        reason="下载到了但校验不过：$bad"
    elif [ "$code" = "429" ] || { [ "$code" -ge 500 ] 2>/dev/null && [ "$code" != "000" ]; }; then
        reason="HTTP $code（上游限流/不可用）"
    elif [ "$rc" -ne 0 ] && [ "$code" = "000" ]; then
        case "$detail" in
            *429*) reason="HTTP 429 限流（$detail）" ;;
            *) reason="curl 退出码 $rc（${detail:-无 stderr}）" ;;
        esac
    else
        reason="HTTP $code"
        # 4xx（除 429）不会自愈，重试只是浪费时间。
        echo "fetch: $name 取不到 $url：$reason（不重试）" >&2
        echo "fetch: INFRA $name 取不到：$reason" >&2
        exit 3
    fi
    if [ "$attempt" -lt "$retries" ]; then
        delay=${delays[$((attempt - 1))]:-30}
        echo "fetch: $name 第 $attempt/$retries 次失败：$reason，${delay}s 后重试"
        sleep "$delay"
    fi
done

rm -f "$tmp"
echo "fetch: INFRA $name 取不到 $url：$reason（已重试 $retries 次）" >&2
exit 3

#!/usr/bin/env bash
# 钉死版本的远程文件，只有这一个下载入口。
#
# 为什么要有这个文件（COL-261，2026-12-11）：`lint-kotlin` 红在日志里的 `curl: (22) … 429`。
# 起因不在代码 —— Maven Central 把 jar 的下载限流了，而 `curl --retry 3` 只重试连接类错误，
# 429 一撞满就把整条 job 判成门禁红，读日志的人会以为 Kotlin 有告警。
# 下载失败与「被检对象不合格」是两类事，必须在**日志与退出码**上都分开：
# 这里用退出码 3 = 取不到 / 校验不过（基础设施故障），调用方据此打 `<DOMAIN>-INFRA` 注解并让人重跑 job，
# 而不是混成一次「代码红了」。
#
# 重试判据（review 2026-12-11 修过一次）：**只有「拿到了响应头、且确实是 4xx 非 429」才不重试。**
# 第一版写成「http_code 有值且不是 429/5xx → 不重试」，于是传输中途断（curl 18/28/56，此时
# `%{http_code}` 早就写了 200 —— 它只说明响应头是好的，正文是半截的）会被当成 404 一样直接判死。
# 40MB 的包断一次就红，正是这个文件的退避最该起作用的那一类。
#
# 退避 2s/8s/30s：实测的 429 窗口通常是几秒到几十秒，立刻重试等于继续撞限流。
# 404/403 之类不重试 —— 那是 pin 的地址错了，重试只会把 40 秒白白花掉。
#
# 用法：
#   bash tools/ci/fetch_pinned.sh --url URL --sha256 SHA --out PATH [--name LABEL] [--size BYTES] [--retries N]
#   bash tools/ci/fetch_pinned.sh --selftest [--json]
# 退出码：0 = 本地已有且校验通过（命中缓存）或下载并校验通过；3 = 取不到 / 校验不过。
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

sha256_of() {
    if command -v sha256sum >/dev/null 2>&1; then
        sha256sum "$1" | cut -d' ' -f1
    else
        shasum -a 256 "$1" | cut -d' ' -f1
    fi
}

# 校验不过就说明这份文件不是我们 pin 的那份（上游换了 / 镜像给了半截 / 传输被改），
# 三种都不许继续用：装下去等于让 lint / 构建结果失去可复现性。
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

# ---------------------------------------------------------------------------
# 自测：用假 curl 把每个判断分支的证据做出来。
# 为什么（review 2026-12-11）：传输中途断落进「不重试」那一支的 bug，没有假 curl 时只能靠读代码发现。
# runall.py --selftest 会跑到这里（见 runall.py 里 fetchpin 的那段）。
# ---------------------------------------------------------------------------
FAKE_BODY_OK="payload-ok"
FAKE_BODY_BAD="payload-truncated"

_fake_curl() {  # $1 = 目录，$2 = 模式；生成一个假 curl（模式与目录通过环境变量传，避免嵌套转义）
    local dir="$1"
    cat >"$dir/curl" <<'FAKE'
#!/usr/bin/env bash
out=""
while [ $# -gt 0 ]; do
    case "$1" in
        -o) out="$2"; shift 2 ;;
        *) shift ;;
    esac
done
calls_file="$FAKE_DIR/calls"
calls=$(( $(cat "$calls_file" 2>/dev/null || echo 0) + 1 ))
printf '%s\n' "$calls" >"$calls_file"
case "$FAKE_MODE" in
    flaky:*)
        fail_n="${FAKE_MODE#flaky:}"
        if [ "$calls" -le "$fail_n" ]; then
            printf '%s' "$FAKE_BODY_BAD" >"$out"
            printf '200'
            printf 'curl: (56) Recv failure: Connection reset by peer\n' >&2
            exit 56
        fi
        printf '%s' "$FAKE_BODY_OK" >"$out"; printf '200'; exit 0 ;;
    always56)
        printf '%s' "$FAKE_BODY_BAD" >"$out"; printf '200'
        printf 'curl: (18) transfer closed with outstanding read data remaining\n' >&2
        exit 18 ;;
    http404)
        # 真实 curl 不带 -f 时，服务端 404 也是退出码 0、http_code=404 —— 假 curl 必须一样，
        # 否则「404 不重试」这条分支等于没被验到。
        printf '404'; exit 0 ;;
    badsha)
        printf '%s' "$FAKE_BODY_BAD" >"$out"; printf '200'; exit 0 ;;
esac
exit 1
FAKE
    chmod +x "$dir/curl"
}

_run_selftest() {
    local want_json="${1:-0}" work good_sha cases=0 hits=0 json_rows="" line
    work="$(mktemp -d)"
    good_sha="$(printf '%s' "$FAKE_BODY_OK" | { sha256sum 2>/dev/null || shasum -a 256; } | cut -d' ' -f1)"

    # 每个 case 都要求：退出码、输出里必须有的一句话、以及绝不能出现的一句话（防止「因为别的原因红」蒙对）。
    _case() {
        local case_name="$1" want_rc="$2" must="$3" forbid="$4" mode="$5" want_attempts="${6:-}"
        local dir="$work/$case_name" target log rc detail
        mkdir -p "$dir"
        target="$dir/target.bin"
        rm -f "$dir/calls"
        _fake_curl "$dir"
        FAKE_DIR="$dir" FAKE_MODE="$mode" FAKE_BODY_OK="$FAKE_BODY_OK" FAKE_BODY_BAD="$FAKE_BODY_BAD" \
            PATH="$dir:$PATH" bash "$SCRIPT_DIR/fetch_pinned.sh" \
            --url "https://example.invalid/x.bin" --sha256 "$good_sha" --out "$target" \
            --name "x.bin" --retries 3 --delays "0 0" >"$dir/log" 2>&1
        rc=$?
        log="$(cat "$dir/log")"
        cases=$((cases + 1))
        local attempts
        attempts="$(cat "$dir/calls" 2>/dev/null || echo 0)"
        detail="rc=$rc attempts=$attempts"
        if [ "$rc" != "$want_rc" ]; then
            detail="$detail 期望 rc=$want_rc"
        elif ! printf '%s' "$log" | grep -qF "$must"; then
            detail="$detail 缺「$must」"
        elif [ -n "$forbid" ] && printf '%s' "$log" | grep -qF "$forbid"; then
            detail="$detail 不该出现「$forbid」"
        elif [ -n "$want_attempts" ] && [ "$attempts" != "$want_attempts" ]; then
            # 「重试过几次」必须钉住：只验退出码与措辞的话，把 else 分支改回「一次就判死」也能蒙对。
            detail="$detail 期望尝试 $want_attempts 次"
        else
            hits=$((hits + 1))
            if [ "$want_json" = 0 ]; then echo "DETECTED fetchpin $case_name $detail"; fi
            json_rows="$json_rows${json_rows:+,}{\"fixture\":\"$case_name\",\"detail\":\"$detail\"}"
            return 0
        fi
        if [ "$want_json" = 0 ]; then echo "MISSED fetchpin $case_name $detail"; fi
        return 1
    }

    # 1. 传输中途断两次、第三次成功：必须重试并最终成功（review 指出的那一类）。
    _case transient_reset_then_success 0 "第 2/3 次失败" "不重试" "flaky:2" 3
    # 2. 一直断：必须重试到上限后 exit 3，且不能声称「HTTP 200 …… 不重试」。
    _case midtransfer_200_exits_3 3 "传输中断" "不重试" "always56" 3
    # 3. 404：不重试（pin 的地址错了，重试是浪费时间），一次就 exit 3。
    _case http_404_no_retry 3 "（不重试）" "次失败" "http404" 1
    # 4. 下到了但内容不对：也得重试，最后 exit 3 并说明校验不过。
    _case badsha_retries_then_exit3 3 "校验不过" "不重试" "badsha" 3

    # 5. 本地已有正确文件：一次都不许调 curl（这就是 CI 缓存命中那条路）。
    local cache_dir="$work/cache_hit" cache_target
    mkdir -p "$cache_dir"
    cache_target="$cache_dir/target.bin"
    printf '%s' "$FAKE_BODY_OK" >"$cache_target"
    rm -f "$cache_dir/calls"
    _fake_curl "$cache_dir"
    FAKE_DIR="$cache_dir" FAKE_MODE="always56" FAKE_BODY_OK="$FAKE_BODY_OK" FAKE_BODY_BAD="$FAKE_BODY_BAD" \
        PATH="$cache_dir:$PATH" bash "$SCRIPT_DIR/fetch_pinned.sh" \
        --url "https://example.invalid/x.bin" --sha256 "$good_sha" --out "$cache_target" \
        --name "x.bin" >"$cache_dir/log" 2>&1
    rc=$?
    cases=$((cases + 1))
    if [ "$rc" = 0 ] && grep -qF "命中本地缓存" "$cache_dir/log" && [ ! -f "$cache_dir/calls" ]; then
        hits=$((hits + 1))
        if [ "$want_json" = 0 ]; then echo "DETECTED fetchpin cache_hit_skips_download rc=0 attempts=0"; fi
        json_rows="$json_rows${json_rows:+,}{\"fixture\":\"cache_hit_skips_download\",\"detail\":\"rc=0 attempts=0\"}"
    elif [ "$want_json" = 0 ]; then
        echo "MISSED fetchpin cache_hit_skips_download rc=$rc"
    fi

    rm -rf "$work"
    if [ "$want_json" = 1 ]; then
        local ok=false
        [ "$hits" = "$cases" ] && ok=true
        printf '{"gate":"fetchpin","detected":[%s],"hits":%d,"expected":%d,"ok":%s}\n' \
            "$json_rows" "$hits" "$cases" "$ok"
    else
        echo "SELFTEST fetchpin $hits/$cases"
    fi
    [ "$hits" = "$cases" ]
}

if [ "${1:-}" = "--selftest" ]; then
    want_json=0
    [ "${2:-}" = "--json" ] && want_json=1
    _run_selftest "$want_json"
    exit $?
fi

url="" sha="" out="" name="" want_size="" retries=4 delays_spec="2 8 30"
while [ $# -gt 0 ]; do
    case "$1" in
        --url) url="$2"; shift 2 ;;
        --sha256) sha="$2"; shift 2 ;;
        --out) out="$2"; shift 2 ;;
        --name) name="$2"; shift 2 ;;
        --size) want_size="$2"; shift 2 ;;
        --retries) retries="$2"; shift 2 ;;
        --delays) delays_spec="$2"; shift 2 ;;
        *) echo "fetch_pinned: 未知参数 $1" >&2; exit 3 ;;
    esac
done
if [ -z "$url" ] || [ -z "$sha" ] || [ -z "$out" ]; then
    echo "fetch_pinned: --url / --sha256 / --out 都是必填" >&2
    exit 3
fi
[ -n "$name" ] || name="$(basename "$out")"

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
read -r -a delays <<<"$delays_spec"
reason="未尝试"

for ((attempt = 1; attempt <= retries; attempt++)); do
    rm -f "$tmp"
    # curl 自己的 stderr 要留住：走 HTTPS 代理时 429 只能从 "CONNECT tunnel failed, response 429"
    # 这一行看出来（curl 此时退出码是 56、http_code 是 000）。原始事故的日志里只有 `curl: (22)`，
    # 谁都读不出「被限流」三个字 —— 这里把那一行原样带进 reason。
    code="$(curl -sS -L --connect-timeout 20 --max-time 600 -o "$(native_path "$tmp")" -w '%{http_code}' "$url" 2>"$tmp.err")"
    rc=$?
    detail="$(tail -n 1 "$tmp.err" 2>/dev/null | tr -d '\r')"
    rm -f "$tmp.err"
    if [ "$rc" -eq 0 ] && [ "$code" = "200" ]; then
        if bad="$(verified "$tmp")"; then
            mv "$tmp" "$out"
            echo "fetch: $name 下载完成（第 $attempt 次尝试，sha256 校验通过）"
            exit 0
        fi
        reason="下载到了但校验不过：$bad"
    elif [ "$rc" -ne 0 ] && [ "$code" = "200" ]; then
        # 响应头是好的、正文是半截的：这是最容易被误判成成功的失败。
        reason="传输中断：curl 退出码 $rc（HTTP $code 已收到响应头，正文不完整）${detail:+：$detail}"
    elif [ "$code" = "429" ] || { [ "$code" -ge 500 ] 2>/dev/null && [ "$code" != "000" ]; }; then
        reason="HTTP $code（上游限流/不可用）"
    elif [ "$rc" -ne 0 ] && [ "$code" = "000" ]; then
        case "$detail" in
            *429*) reason="HTTP 429 限流（$detail）" ;;
            *) reason="curl 退出码 $rc（${detail:-无 stderr}）" ;;
        esac
    elif [ "$rc" -eq 0 ] && [ "$code" != "200" ]; then
        reason="HTTP $code"
        # curl 正常退出、只是服务端回了 4xx（且不是 429）：pin 的地址错了，重试只是浪费时间。
        echo "fetch: $name 取不到 $url：$reason（不重试）" >&2
        echo "fetch: INFRA $name 取不到：$reason" >&2
        exit 3
    else
        # 兜底必须是「重试」：凡是没被判死的都算基础设施类，宁可多花 40 秒，
        # 也不要把一次网络抖动翻译成一次 job 红。
        reason="未知失败（curl 退出码 $rc，HTTP $code）${detail:+：$detail}"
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

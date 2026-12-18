#!/usr/bin/env bash
# NYCDesk Kotlin 静态门禁（COL-237）—— 本地与 CI 的唯一入口。
#
# 两个工具都 pin 版本并校验 sha256：lint 结果必须可复现，不能今天 1.23.8、明天 2.x。
#   * detekt 1.23.8：最后一个支持 Kotlin 1.9.x（本仓库 Kotlin 1.9.22）的 1.x 版本；
#     2.x 要求 Kotlin 2.x，且把 unused 规则族并进了 style（本配置正是按 1.23.8 写的）。
#   * ktlint 1.4.1：本项目实测通过的版本；1.5+ 新增规则会改变存量口径。
#
# 0 新告警 = 当前告警全部在 apps/android/detekt-baseline.xml 里，且 baseline 只许删不许加。
# ktlint 没有 baseline 机制：历史豁免逐条写在根 .editorconfig 的 ktlint_standard_* = disabled。
#
# 退出码三档（COL-261）：0 = 干净；1 = 检出告警/棘轮越界（代码问题）；2 = 工具没准备好（基础设施）。
# 分成两档是因为 2026-12-11 撞过：Maven 429 让 `lint-kotlin` 红在下载步，日志里只有 `curl: (22)`，
# 读的人先怀疑代码。下载走 tools/ci/fetch_pinned.sh（带退避，429/5xx 不会一次就判死），
# 仍然取不到时打 `::error::LINT-INFRA` 并 exit 2 —— 这种红重跑就行，不是代码问题。
set -euo pipefail

DETEKT_VERSION=1.23.8
KTLINT_VERSION=1.4.1
DETEKT_SHA256=3afe89a11120303c73c9bdda3d8fe558dd9070a6937d27819ddc04b275381245
KTLINT_SHA256=abff61ead7dabdf1264ae7dce61cb5325e602896f33f3ee2fbc359238adeac70

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CACHE_DIR="${NYCDESK_LINT_CACHE:-$HOME/.cache/nycdesk-lint}"
DETEKT_JAR="$CACHE_DIR/detekt-cli-$DETEKT_VERSION-all.jar"
KTLINT_JAR="$CACHE_DIR/ktlint-cli-$KTLINT_VERSION-all.jar"

# CI 的 actions/cache 用这个 key：把两个 sha256 串进去，jar 一换 key 就换，缓存不会命中旧版本。
# key 由脚本自己算，yml 里不重复写一份版本号与 sha —— 两处各写一份迟早不一致。
if [ "${1:-}" = "--print-cache-key" ]; then
    printf 'kotlin-lint-detekt-%s-ktlint-%s
' "$DETEKT_SHA256" "$KTLINT_SHA256"
    exit 0
fi

# java 在 Windows 上不认 MSYS 的 /c/... 路径。
to_native_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -w "$1"
    else
        printf '%s' "$1"
    fi
}

# 缓存命中（CI 的 actions/cache 或本机上次的下载）走同一个入口：fetch_pinned.sh 命中时只做 sha256 校验，
# 不联网，所以「命中」和「新下载」在日志里是两句不同的行，能直接看出行走的是哪条。
fetch_jar() {
    local url="$1" jar="$2" want="$3" name="$4"
    if bash "$REPO_ROOT/tools/ci/fetch_pinned.sh" --url "$url" --sha256 "$want" --out "$jar" --name "$name"; then
        return 0
    fi
    echo "::error::LINT-INFRA $name 取不到或校验不过（$url）"
    echo "lint 工具链没准备好：这是基础设施故障，不是代码问题，重跑本 job 即可。排查见 docs/ci.md §10。" >&2
    exit 2
}

# ---- detekt 基线棘轮（2026-12-18，复审 R-19）----
#
# 基线从「绝对值上限」改成「只许下降的棘轮」：以前 BASELINE_MAX=283 这一个是常量，
# 它能挡住「加一条」，却挡不住 283 条永远停在那里 —— 删掉一条的结果是下一个人又能加回一条。
# 现在条数记在 tools/lint/detekt-baseline-ratchet.txt 里：
#   * 条数 > 棘轮        → 红（有人往 baseline 里加告警）
#   * 条数 < 棘轮        → 红（删了就必须把棘轮一起下调，否则下降不可信）
# 返回值三档：0 = 通过；1 = 代码问题；2 = 棘轮文件本身不可用（基础设施）。
baseline_ratchet() {
    local baseline="$1" ratchet="$2" count recorded
    # 基线本身缺失时 `grep -c` 会返回 0，然后被读成「比棘轮少 → 请下调」——
    # 那会把「文件被删了」诊断成「该改数字」，所以先判存在。
    if [ ! -f "$baseline" ]; then
        echo "::error::LINT-INFRA detekt baseline 缺失：$baseline" >&2
        return 2
    fi
    if [ ! -f "$ratchet" ]; then
        echo "::error::LINT-INFRA 棘轮文件缺失：$ratchet" >&2
        return 2
    fi
    count=$(grep -c '<ID>' "$baseline" || true)
    recorded=$(grep -vE '^[[:space:]]*(#|$)' "$ratchet" | tail -n 1 || true)
    case "$recorded" in
        ''|*[!0-9]*)
            echo "::error::LINT-INFRA 棘轮文件里读不出条数（最后一行必须是数字）：$ratchet" >&2
            return 2 ;;
    esac
    if [ "$count" -gt "$recorded" ]; then
        echo "detekt baseline 条目 $count > 棘轮 $recorded：baseline 只许删不许加" >&2
        echo "  新告警请修掉；确需豁免要由评审裁决并同时上调 $ratchet（见 docs/ci.md 棘轮一节）" >&2
        return 1
    fi
    if [ "$count" -lt "$recorded" ]; then
        echo "detekt baseline 条目 $count < 棘轮 $recorded：删了就必须把棘轮下调到 $count" >&2
        echo "  只删条目不改 $ratchet，下一个人就能把这些条目原样加回来 —— 摊薄等于没修。" >&2
        return 1
    fi
    echo "detekt baseline $count 条 = 棘轮 $recorded（未增长）"
    return 0
}

# 棘轮自测：不下载 jar、不碰真 baseline。每个用例都必须拿到预期退出码 ——
# 尤其「基线加一条必须红」：一个对坏输入也返回 0 的检查，等于没在检查。
SELFTEST_TMP=""
lint_selftest() {
    local failures=0
    local tmp
    SELFTEST_TMP=$(mktemp -d)
    tmp="$SELFTEST_TMP"
    trap 'rm -rf "$SELFTEST_TMP"' EXIT
    printf '  <CurrentIssues>
    <ID>a</ID>
    <ID>b</ID>
  </CurrentIssues>
' > "$tmp/two.xml"
    printf '  <CurrentIssues>
    <ID>a</ID>
  </CurrentIssues>
' > "$tmp/one.xml"
    printf '  <CurrentIssues>
    <ID>a</ID>
    <ID>b</ID>
    <ID>c</ID>
  </CurrentIssues>
' > "$tmp/three.xml"
    printf '# 注释行与空行都要被跳过

2
' > "$tmp/ratchet.txt"
    printf 'no number here
' > "$tmp/bad-ratchet.txt"

    expect_ratchet_code() {
        local want="$1" baseline="$2" ratchet="$3" name="$4" got=0
        baseline_ratchet "$baseline" "$ratchet" >/dev/null 2>&1 || got=$?
        if [ "$got" != "$want" ]; then
            echo "  FAIL $name：期望 exit $want，实际 $got" >&2
            failures=$((failures + 1))
        else
            echo "  PASS $name（exit $got）"
        fi
    }

    expect_ratchet_code 0 "$tmp/two.xml" "$tmp/ratchet.txt" "条数持平 → 绿"
    expect_ratchet_code 1 "$tmp/three.xml" "$tmp/ratchet.txt" "基线加一条 → 红"
    expect_ratchet_code 1 "$tmp/one.xml" "$tmp/ratchet.txt" "基线少一条但棘轮没下调 → 红"
    expect_ratchet_code 2 "$tmp/two.xml" "$tmp/bad-ratchet.txt" "棘轮文件读不出数字 → 基础设施红"
    expect_ratchet_code 2 "$tmp/two.xml" "$tmp/missing.txt" "棘轮文件缺失 → 基础设施红"
    expect_ratchet_code 2 "$tmp/missing-baseline.xml" "$tmp/ratchet.txt" "基线文件缺失 → 基础设施红"

    if [ "$failures" -ne 0 ]; then
        echo "LINT-RATCHET-SELFTEST FAIL（$failures 项不符合预期）" >&2
        return 1
    fi
    echo "LINT-RATCHET-SELFTEST PASS 6/6"
    return 0
}

if [ "${1:-}" = "--selftest" ]; then
    # 自测通过就结束：不下载 jar、不扫真代码（CI 里是 detekt 之前的独立一步）。
    lint_selftest || exit 1
    exit 0
fi

mkdir -p "$CACHE_DIR"
fetch_jar \
    "https://repo.maven.apache.org/maven2/io/gitlab/arturbosch/detekt/detekt-cli/$DETEKT_VERSION/detekt-cli-$DETEKT_VERSION-all.jar" \
    "$DETEKT_JAR" "$DETEKT_SHA256" "detekt-cli-$DETEKT_VERSION-all.jar"
fetch_jar \
    "https://repo.maven.apache.org/maven2/com/pinterest/ktlint/ktlint-cli/$KTLINT_VERSION/ktlint-cli-$KTLINT_VERSION-all.jar" \
    "$KTLINT_JAR" "$KTLINT_SHA256" "ktlint-cli-$KTLINT_VERSION-all.jar"

DETEKT_JAR_NATIVE="$(to_native_path "$DETEKT_JAR")"
KTLINT_JAR_NATIVE="$(to_native_path "$KTLINT_JAR")"

cd "$REPO_ROOT"
status=0

# 棘轮：存量只许修掉、不许再冻。detekt 走「只许下降」的棘轮（条数记在
# tools/lint/detekt-baseline-ratchet.txt）；ktlint 没有下降机制，仍是绝对值上限。
ratchet_status=0
baseline_ratchet apps/android/detekt-baseline.xml tools/lint/detekt-baseline-ratchet.txt ||
    ratchet_status=$?
if [ "$ratchet_status" -eq 2 ]; then
    echo "lint 棘轮配置本身不可用：这是基础设施故障（exit 2），不是代码问题" >&2
    exit 2
fi
if [ "$ratchet_status" -ne 0 ]; then
    status=1
fi
KTLINT_EXEMPTIONS_MAX=42
exemption_count=$(grep -c '^ktlint_standard_.* = disabled' .editorconfig || true)
if [ "$exemption_count" -gt "$KTLINT_EXEMPTIONS_MAX" ]; then
    echo "ktlint 历史豁免 $exemption_count > $KTLINT_EXEMPTIONS_MAX：只许修掉后删行，不许再加" >&2
    status=1
fi

# tests/fixtures/violations 下的 .kt 是门禁故意写坏的夹具，不扫；三棵树显式列出，
# 避免将来新增目录被误扫或漏扫。
echo "== detekt $DETEKT_VERSION（baseline: apps/android/detekt-baseline.xml，0 新告警）"
if ! java -jar "$DETEKT_JAR_NATIVE" \
    --input apps/android/app/src,apps/android_server/app/src,apps/android_server/buildSrc/src \
    --config apps/android/detekt.yml \
    --build-upon-default-config \
    --jvm-target 17 \
    --baseline apps/android/detekt-baseline.xml; then
    status=1
fi

echo "== ktlint $KTLINT_VERSION（历史豁免见 .editorconfig，其余规则 0 违规）"
if ! java -jar "$KTLINT_JAR_NATIVE" --relative \
    'apps/android/app/src/**/*.kt' \
    'apps/android_server/app/src/**/*.kt' \
    'apps/android_server/buildSrc/src/**/*.kt'; then
    status=1
fi

exit "$status"

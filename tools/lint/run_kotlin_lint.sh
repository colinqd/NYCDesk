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
set -euo pipefail

DETEKT_VERSION=1.23.8
KTLINT_VERSION=1.4.1
DETEKT_SHA256=3afe89a11120303c73c9bdda3d8fe558dd9070a6937d27819ddc04b275381245
KTLINT_SHA256=abff61ead7dabdf1264ae7dce61cb5325e602896f33f3ee2fbc359238adeac70

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CACHE_DIR="${NYCDESK_LINT_CACHE:-$HOME/.cache/nycdesk-lint}"
DETEKT_JAR="$CACHE_DIR/detekt-cli-$DETEKT_VERSION-all.jar"
KTLINT_JAR="$CACHE_DIR/ktlint-cli-$KTLINT_VERSION-all.jar"

# java 在 Windows 上不认 MSYS 的 /c/... 路径。
to_native_path() {
    if command -v cygpath >/dev/null 2>&1; then
        cygpath -w "$1"
    else
        printf '%s' "$1"
    fi
}

fetch_jar() {
    local url="$1" jar="$2" want="$3" name="$4"
    [ -f "$jar" ] || curl -fsSL --retry 3 -o "$jar" "$url"
    local got
    got="$(cd "$CACHE_DIR" && sha256sum "$name" | cut -d' ' -f1)"
    if [ "$got" != "$want" ]; then
        echo "sha256 mismatch for $name: want $want got $got" >&2
        rm -f "$jar"
        exit 1
    fi
}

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

# 棘轮：存量只许修掉、不许再冻。detekt baseline 与 ktlint 豁免都只能是 283/42 条或更少，
# 多一条就红 —— 否则「遇到告警就刷 baseline / 加一行 disabled」会把这道闸慢慢关掉。
BASELINE_MAX=283
KTLINT_EXEMPTIONS_MAX=42
baseline_count=$(grep -c '<ID>' apps/android/detekt-baseline.xml)
if [ "$baseline_count" -gt "$BASELINE_MAX" ]; then
    echo "detekt baseline 条目 $baseline_count > $BASELINE_MAX：baseline 只许删不许加" >&2
    status=1
fi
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

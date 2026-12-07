#!/usr/bin/env bash
# 发布签名的两条硬断言（NYCD-163 附带任务）。
#
#   1. 给了 NYCDESK_KEYSTORE_PROPERTIES → assembleRelease 出**已签名** APK，
#      且证书 SHA-256 指纹等于钉死值（Captain 用 keytool -list -v 读出，两边必须一致）。
#   2. 不给 → assembleRelease 出**未签名** APK，apksigner verify 明确失败，
#      并且构建日志里有一条「未签名」警告（不许静默退回 debug 签名）。
#
# 用法：./verify-release-signing.sh [signed|unsigned|both]（默认 both）
# 注意：每次都会重新编 release 包（--rerun-tasks），两轮约几分钟。
set -u

cd "$(dirname "$0")" || exit 1

# Captain 用 keytool -list -v 读出的是「大写 + 冒号」；apksigner --print-certs 打的是「小写、无分隔」。
# 同一个值两种写法，所以比较前先归一化（去冒号、转小写）；直接字符串比对会假红。
EXPECTED_SHA256="EA:EC:04:C8:88:65:E1:02:72:AD:6A:66:DC:06:D1:86:54:D6:9F:67:A3:A8:DC:AB:BD:4F:1F:2D:A7:D2:9C:A6"
APK_DIR="app/build/outputs/apk/release"
PROPS="${NYCDESK_KEYSTORE_PROPS_FOR_TEST:-D:/CapyData/keys/keystore.properties}"

normalize_sha() { echo "$1" | tr -d ':' | tr 'A-F' 'a-f'; }

android_home="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [ -z "$android_home" ]; then
    echo "FAIL: 没有 ANDROID_HOME/ANDROID_SDK_ROOT，找不到 apksigner" >&2
    exit 1
fi
build_tools=$(ls -d "$android_home"/build-tools/*/ 2>/dev/null | sort -V | tail -1)
APKSIGNER="${build_tools}apksigner.bat"
AAPT2="${build_tools}aapt2.exe"
[ -e "$APKSIGNER" ] || { echo "FAIL: 缺少 apksigner：$APKSIGNER" >&2; exit 1; }

fail() { echo "FAIL: $*" >&2; exit 1; }

[ -f "$PROPS" ] || fail "keystore.properties 不存在：$PROPS"

run_signed() {
    echo "== 场景 1：NYCDESK_KEYSTORE_PROPERTIES 已设置"
    rm -rf "$APK_DIR"
    NYCDESK_KEYSTORE_PROPERTIES="$PROPS" ./gradlew :app:assembleRelease --rerun-tasks \
        > /tmp/nycd-signing-signed.log 2>&1 || {
            tail -30 /tmp/nycd-signing-signed.log >&2
            fail "assembleRelease（已签名场景）失败"
        }
    [ -f "$APK_DIR/app-release.apk" ] || fail "没出 app-release.apk（产物：$(ls "$APK_DIR" 2>/dev/null)）"
    local out actual
    out=$("$APKSIGNER" verify --print-certs "$APK_DIR/app-release.apk" 2>&1) || {
        echo "$out" >&2
        fail "apksigner 校验已签名 APK 失败"
    }
    actual=$(echo "$out" | grep -i "certificate SHA-256 digest:" | head -1 | sed 's/.*digest: *//')
    [ -n "$actual" ] || { echo "$out" | head -5 >&2; fail "apksigner 没打 SHA-256 指纹"; }
    if [ "$(normalize_sha "$actual")" != "$(normalize_sha "$EXPECTED_SHA256")" ]; then
        echo "  实际：$actual" >&2
        fail "证书指纹不等于钉死值 $EXPECTED_SHA256"
    fi
    echo "   证书 SHA-256（apksigner 原样）：$actual"
    echo "   证书 SHA-256（归一化后）：$(normalize_sha "$EXPECTED_SHA256")"
    if [ -x "$AAPT2" ]; then
        local badging
        badging=$("$AAPT2" dump badging "$APK_DIR/app-release.apk" 2>/dev/null | head -1)
        echo "   $badging"
        echo "$badging" | grep -F "versionCode='400'" > /dev/null \
            || fail "versionCode 不是 VERSION(0.4.0) 推导出来的 400：$badging"
        echo "$badging" | grep -F "versionName='0.4.0'" > /dev/null \
            || fail "versionName 不是仓库根 VERSION 的 0.4.0：$badging"
    fi
    echo "PASS: 已签名，指纹与钉死值一致，versionName/versionCode 来自 VERSION"
}

run_unsigned() {
    echo "== 场景 2：NYCDESK_KEYSTORE_PROPERTIES 未设置"
    rm -rf "$APK_DIR"
    ( unset NYCDESK_KEYSTORE_PROPERTIES; ./gradlew :app:assembleRelease --rerun-tasks ) \
        > /tmp/nycd-signing-unsigned.log 2>&1 || {
            tail -30 /tmp/nycd-signing-unsigned.log >&2
            fail "assembleRelease（未签名场景）失败：没有 keystore 也不该编不过"
        }
    grep -F "release 产物将【未签名】" /tmp/nycd-signing-unsigned.log > /dev/null \
        || fail "构建日志里没有「未签名」警告（不许静默退回 debug 签名）"
    [ -f "$APK_DIR/app-release-unsigned.apk" ] \
        || fail "没出 app-release-unsigned.apk（产物：$(ls "$APK_DIR" 2>/dev/null)）"
    [ -f "$APK_DIR/app-release.apk" ] && fail "没有 keystore 却出了 app-release.apk —— 可能退回了 debug 签名"
    if "$APKSIGNER" verify "$APK_DIR/app-release-unsigned.apk" > /tmp/nycd-signing-unsigned-verify.log 2>&1; then
        cat /tmp/nycd-signing-unsigned-verify.log >&2
        fail "apksigner 居然校验通过了未签名 APK"
    fi
    # apksigner 对未签名 APK 的原话是 "DOES NOT VERIFY / Missing META-INF/MANIFEST.MF"：
    # 版本不同措辞会变，认「明确拒绝 + 缺签名清单」这两条之一，而不是钉死一句话。
    grep -qiE "not signed|missing META-INF/MANIFEST.MF|DOES NOT VERIFY" /tmp/nycd-signing-unsigned-verify.log \
        || { cat /tmp/nycd-signing-unsigned-verify.log >&2; fail "apksigner 的失败原因不是「未签名」"; }
    echo "   $(head -2 /tmp/nycd-signing-unsigned-verify.log | tr '\n' ' ')"
    echo "PASS: 无 keystore → 未签名产物 + 警告，apksigner 明确拒绝"
}

case "${1:-both}" in
    signed) run_signed ;;
    unsigned) run_unsigned ;;
    both) run_signed; run_unsigned ;;
    *) fail "用法：$0 [signed|unsigned|both]" ;;
esac

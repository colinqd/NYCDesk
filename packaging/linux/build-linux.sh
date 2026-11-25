#!/usr/bin/env bash
# W5.3：Linux 打包入口（tarball + 可选 AppImage）。
#
# 现状（如实）：W3 只落了 linux_media 的基础层（socket/evdev/caps），**没有** peer 可执行文件，
# 因此本脚本在没有 `build/linux_media/nycdesk_peer` 时直接以 DEFERRED 退出（码 3），
# 不产假包、不把「没构建」写成「已打包」。
#
# 用法：
#   bash packaging/linux/build-linux.sh            # 无产物 → DEFERRED
#   bash packaging/linux/build-linux.sh --appimage # 额外尝试 AppImage（需 appimagetool）
# 退出码：0 = 已产出；2 = 环境缺依赖；3 = DEFERRED（缺 Linux peer 产物）。

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
VERSION="${VERSION:-0.1.0-w5}"
DIST="$ROOT/packaging/dist"
BIN="$ROOT/build/linux_media/nycdesk_peer"
MAKE_APPIMAGE=0
[ "${1:-}" = "--appimage" ] && MAKE_APPIMAGE=1

if [ ! -x "$BIN" ]; then
  printf 'DEFERRED: 缺少 %s（W3 仅基础层，无 Linux peer 可执行文件）\n' "$BIN"
  printf '解锁条件：W3.2–W3.5 落地并在 Linux 上构建出 nycdesk_peer 后重跑本脚本\n'
  exit 3
fi

mkdir -p "$DIST"
STAGE="$DIST/nycdesk-$VERSION-linux-x64"
rm -rf "$STAGE"
mkdir -p "$STAGE/lib"
cp "$BIN" "$STAGE/nycdesk_peer"
cp "$ROOT/README.md" "$STAGE/README.md"
printf '%s\n' "$VERSION" > "$STAGE/VERSION"

# 依赖库随包（ldd 里非系统路径的项），避免目标机缺 so。
if command -v ldd >/dev/null 2>&1; then
  while read -r lib; do
    [ -f "$lib" ] && cp "$lib" "$STAGE/lib/" || true
  done < <(ldd "$BIN" | awk '{print $3}' | grep '^/' | grep -v -E '^/(lib|usr/lib)' || true)
fi

TARBALL="$DIST/nycdesk-$VERSION-linux-x64.tar.gz"
tar -C "$DIST" -czf "$TARBALL" "nycdesk-$VERSION-linux-x64"
sha256sum "$TARBALL" > "$TARBALL.sha256"
printf 'tarball=%s\n' "$TARBALL"

if [ "$MAKE_APPIMAGE" -eq 1 ]; then
  if ! command -v appimagetool >/dev/null 2>&1; then
    printf 'DEFERRED: 未安装 appimagetool，跳过 AppImage\n'
    exit 0
  fi
  APPDIR="$DIST/nycdesk-$VERSION.AppDir"
  rm -rf "$APPDIR"
  cp -r "$STAGE" "$APPDIR"
  cat > "$APPDIR/AppRun" <<'EOF'
#!/bin/sh
HERE="$(dirname "$(readlink -f "$0")")"
exec "$HERE/nycdesk_peer" "$@"
EOF
  chmod +x "$APPDIR/AppRun"
  cat > "$APPDIR/nycdesk.desktop" <<'EOF'
[Desktop Entry]
Name=NYCDesk
Exec=nycdesk_peer
Type=Application
Categories=Network;RemoteAccess;
EOF
  ARCH=x86_64 appimagetool "$APPDIR" "$DIST/nycdesk-$VERSION-x86_64.AppImage"
  sha256sum "$DIST/nycdesk-$VERSION-x86_64.AppImage" > "$DIST/nycdesk-$VERSION-x86_64.AppImage.sha256"
  printf 'appimage=%s\n' "$DIST/nycdesk-$VERSION-x86_64.AppImage"
fi

exit 0

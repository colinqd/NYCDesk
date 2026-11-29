#!/usr/bin/env bash
# 卸载 NYCDesk 被控端（Linux）。等价于 install.sh --uninstall，保留身份与二进制。
#
# 为什么单独一个文件：运维脚本里「卸载」是独立的一步，不该要求人记住
# `install.sh --uninstall` 这种反向参数。两份入口共用同一段实现，避免行为漂移。

set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
exec "${HERE}/install.sh" --uninstall "$@"

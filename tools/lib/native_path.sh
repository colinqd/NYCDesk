#!/usr/bin/env bash
# 原生程序（curl / python / openssl / tar / go / git）不认 MSYS 的 /c/... 路径：
# 不转换的话它们会把它当成「当前盘符下的 c\...」，读不到文件却可能输出看似正常的结果
# （例如 openssl 对空输入算出的 SHA-256 长得完全正常）。
#   * native_path：cygpath -m（C:/Users/... 混合形式），openssl / tar / go / git 用；
#   * native_path_w：cygpath -w（C:\Users\...），curl -o / python 打开文件用。
# Linux 上没有 cygpath，原样返回。
native_path() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

native_path_w() {
  if command -v cygpath >/dev/null 2>&1; then cygpath -w "$1"; else printf '%s' "$1"; fi
}

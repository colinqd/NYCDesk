# 把一个已组好的包目录打成 .7z（LZMA2 固实）。
#
# 为什么不是 Compress-Archive：zip 的 deflate 对这批二进制（flutter_windows.dll /
# app.so / Go exe）只能到 ~42% 压缩率，LZMA2 固实还能再省 ~15%；为什么不是 7z.exe：
# 打包机（含 CI runner）不保证装了 7-Zip，py7zr 走 pip 一条 pin 步就有。
#
# 退出码：0 = 成功；3 = py7zr 未安装（调用方按 WARN 跳过 .7z）；1 = 其它失败。
# 任何失败都保证不留半截 .7z（dest 在开头删，异常时也不会写出完整假包）。
import os
import sys

def main() -> int:
    if len(sys.argv) != 3:
        print('usage: make_7z.py <src_dir> <dest.7z>')
        return 1
    src, dest = sys.argv[1], sys.argv[2]
    try:
        import py7zr
    except ImportError:
        print('NO_PY7ZR: python -m pip install py7zr 后重跑')
        return 3
    if not os.path.isdir(src):
        print('FAIL: src_dir 不存在: %s' % src)
        return 1
    if os.path.exists(dest):
        os.remove(dest)
    # 用 py7zr 的默认配置（整包固实 + LZMA2）。实测（0.6.3 内容，py7zr 1.1.5）：
    # 默认 12,383,827 B，显式 filters=[{LZMA2, 9|EXTREME}] 反而 13,015,981 B——
    # 显式 filters 走的是逐文件流，丢掉固实收益，别自作聪明。
    # 成员名必须相对 src：py7zr 的 writeall 会把绝对路径写进成员名（回环校验实测
    # Bad7zFile "Specified path is bad"），所以自己 os.walk 出相对 arcname 逐个 write。
    try:
        with py7zr.SevenZipFile(dest, 'w') as z:
            for dirpath, dirnames, filenames in os.walk(src):
                dirnames.sort()
                for name in sorted(filenames):
                    full = os.path.join(dirpath, name)
                    rel = os.path.relpath(full, src)
                    z.write(full, rel)
    except Exception as exc:  # noqa: BLE001 - 报告原因后按失败退出，调用方跳过 .7z
        print('FAIL: %s' % exc)
        if os.path.exists(dest):
            os.remove(dest)
        return 1
    print('OK %s' % os.path.getsize(dest))
    return 0

if __name__ == '__main__':
    sys.exit(main())

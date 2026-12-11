#!/usr/bin/env python3
"""把 `build/ci/mingw-toolchain.txt` 里某个包的版本打成一行，供 `ci_step.py --check-versions` 断言。

为什么要有这一层：`--check-versions` 只会跑 argv 再按正则取值，而 UCRT64 的 libstdc++ / libgcc
版本没有「自报版本」的命令行。它们的版本只有 pacman 知道；`pin_mingw_gcc.sh` 在 msys2 shell 里
把 `pacman -Qi` 的结果写进 `build/ci/mingw-toolchain.txt`，这里只做读取与格式化。

文件不在就输出 `MISSING`：那意味着 pin 步骤没跑或失败了 —— `--check-versions` 会据此变红，
而不是因为没有输出而静默通过（CREW 2026-11-26「绿但没跑」）。

用法：python tools/ci/mingw_toolchain_version.py libstdc++
"""

from __future__ import annotations

import sys
from pathlib import Path

DEFAULT_TABLE = Path("build/ci/mingw-toolchain.txt")


def main(argv: list[str]) -> int:
    if len(argv) != 1:
        print("用法：python tools/ci/mingw_toolchain_version.py <包名>", file=sys.stderr)
        return 2
    package = argv[0]
    path = Path(sys.argv[0]).resolve().parents[2] / DEFAULT_TABLE
    if not path.is_file():
        print(f"MINGW-{package} MISSING")
        return 0
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        name, _, version = line.partition("=")
        if name.strip() == package:
            print(f"MINGW-{package} {version.strip() or 'MISSING'}")
            return 0
    print(f"MINGW-{package} MISSING")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

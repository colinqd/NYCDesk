#!/bin/sh
# NYCDesk CI 违规夹具：脚本里起宿主时顺手关掉认证（本文件不执行、不参与构建）。
# 用途：python tools/ci/runall.py --selftest / auth_gate.py --selftest 必须打印 DETECTED。
# 命中形态：--allow-unauthenticated 直接写在命令行上，且不在白名单里。
#
# 这是最容易长出来的一种：为了跑通一次实验，把旗标抄进脚本，然后它就一直是默认值。

exec ./nycdesk_host.exe --bind 127.0.0.1:47800 --echo-only --allow-unauthenticated

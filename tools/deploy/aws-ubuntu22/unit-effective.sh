#!/usr/bin/env bash
# 生效 systemd 配置校验：**模板里有 ≠ 线上跑的是那条**。
#
# 为什么需要这个文件（2026-12-07 线上实测，NYCD-162）：
# 站点常用 drop-in `/etc/systemd/system/<svc>.service.d/*.conf` 叠加自己的参数，
# 写法是「`ExecStart=` 空值 + 整行重写」：
#
#     # /etc/systemd/system/nycdesk-signaling.service.d/relay.conf
#     [Service]
#     ExecStart=
#     ExecStart=/opt/nycdesk/signaling/bin/signaling-linux \
#         -listen 0.0.0.0:8443 ... -relay-addr 127.0.0.1 -relay-port 9444
#
# systemd 的语义是「最后一次赋值生效」：`ExecStart=`（空值）把模板里的**整条**启动行清掉，
# 于是模板里明明有 `-upgrade-dir`，线上进程里却没有 —— 安装脚本"成功"、重启"成功"、
# 日志里没有 `upgrade_dir=`、`/upgrade/` 404，而仓库里每一个 grep 都显示参数在。
# 这是最难查的一类假绿：**检查的对象（模板）与被检查的对象（生效配置）不是同一个**。
#
# 所以：装完/上线前一律问 systemd 本身（`systemctl show -p ExecStart`），而不是 grep 模板。
#
# 被 install-signaling.sh 与 predeploy-check.sh 共用；两个脚本各写一份的话，
# 只有一份会记得「drop-in 覆盖」这件事。

# unit_args_state <service> <arg>...
#   stdout：缺失的参数（空格分隔）
#   返回：0 = 无法评估（没有 systemctl / 单元未安装 / 取不到 ExecStart）
#         1 = 全部命中
#         2 = 有缺失（缺哪些已在 stdout）
unit_args_state() {
  local service="$1"
  shift
  command -v systemctl >/dev/null 2>&1 || return 0
  systemctl cat "$service" >/dev/null 2>&1 || return 0
  local effective
  effective="$(systemctl show -p ExecStart --value "$service" 2>/dev/null || true)"
  [ -n "$effective" ] || return 0
  local missing="" arg
  for arg in "$@"; do
    printf '%s' "$effective" | grep -q -e "$arg" || missing="$missing $arg"
  done
  if [ -z "$missing" ]; then
    return 1
  fi
  printf '%s' "${missing# }"
  return 2
}

# unit_missing_remedy <unit_path> <service> <missing args>
# 打印可照做的处置（含站点自己那份 drop-in 的清单），一律打到 stderr。
unit_missing_remedy() {
  local unit_path="$1" service="$2" missing="$3" dropin
  {
    echo "FAIL: 生效的 ExecStart 里没有：$missing"
    echo "      后果：该功能不会生效（$service 起得来、日志里没有对应参数，症状是 200 变 404）。"
    echo "      最可能的原因：$unit_path.d/ 下有 drop-in 用「ExecStart=（空值）+ 整行重写」覆盖了启动参数。"
    echo "      处置：把缺的参数加进那条 drop-in 的 ExecStart 行（不要只改模板），然后"
    echo "            systemctl daemon-reload && systemctl restart $service"
    dropin="$(ls -1 "$unit_path.d"/*.conf 2>/dev/null || true)"
    if [ -n "$dropin" ]; then
      printf '      当前 drop-in：%s\n' $dropin
    fi
    echo "      当前生效值：$(systemctl show -p ExecStart --value "$service" 2>/dev/null || echo '（取不到）')"
  } >&2
}

# require_unit_args <service> <unit_path> <arg>...
#   0 = 命中，或本机无法评估（打印 WARN，不阻断）
#   1 = 有缺失（已打印处置），调用方应当以非零退出
require_unit_args() {
  local service="$1" unit_path="$2"
  shift 2
  local missing state
  missing="$(unit_args_state "$service" "$@" 2>/dev/null)"
  state=$?
  case "$state" in
    1)
      echo "生效配置确认：$service 的 ExecStart 含 $*"
      return 0
      ;;
    2)
      unit_missing_remedy "$unit_path" "$service" "$missing"
      return 1
      ;;
    *)
      echo "WARN: 本机没有可用的 systemctl/$service 单元，跳过生效配置校验（在目标服务器上重跑一次才算验过）" >&2
      return 0
      ;;
  esac
}

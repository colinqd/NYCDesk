# NYCD-397：setup-java 换发行版，解除 Adoptium API 故障阻塞

## Outcome

已开 PR **colinqd/NYCDesk#190**（base `main`，分支 `fix/NYCD-397-setup-java-microsoft`，代码提交 `8a3c34f0e`，本报告随后提交）。

### 根因

2026-12-24 Eclipse Adoptium 安全事件：`api.adoptium.net` 返回 403「Adoptium API temporarily offline」
（status.adoptium.net 标 Major Outage，无恢复 ETA）。`actions/setup-java` 的 `distribution: temurin`
在装 JDK 阶段就向 `api.adoptium.net` 取包，于是 `android-unit`、`Android debug APK` 等 job 全部红在
装 JDK 这一步，一条测试都没跑；PR #189（NYCD-396）与 NYCD-395 的 CI 因此被卡住。

### 改动

- `.github/workflows/ci.yml:139`、`.github/workflows/lint.yml:33`、`.github/workflows/release.yml:214`：
  `distribution: temurin` → `distribution: microsoft`，`java-version` pin 不变（`17.0.12` / `17`），
  并在 action 上方加注释说明为什么不用 temurin。
- `docs/ci.md:158`、`docs/ci.md:467`、`docs/ci.md:596`：版本 pin 表、本机不可验证清单、外部依赖表同步为
  Microsoft Build of OpenJDK 17.0.12；`docs/ci.md:165` 新增一段记录 Adoptium 故障与换发行版的依据。

### 为什么选 `microsoft` 而不是 `zulu`

- `actions/setup-java` 的 Microsoft 发行版清单在 setup-java 仓库内（经 `api.github.com` 读取），
  17.0.12 的下载地址 `https://aka.ms/download-jdk/microsoft-jdk-17.0.12-linux-x64.tar.gz` 实测
  HTTP 200、`Content-Length: 191741022`，不经过 `api.adoptium.net`；包内顶层目录 `jdk-17.0.12+7`，
  `java -version` 仍报 `17.0.12`，`steps.json` 的 exact pin 不变。
- Zulu 的 17.0.12 在 Azul API 里同时有普通构建与 CRaC 构建，setup-java v5 按 `zuluVersion` 降序
  会选到 `zulu17.52.19-ca-crac-jdk17.0.12-linux_x64.tar.gz`（CRaC 变体），不如 Microsoft 确定。

### 验证数字（本地，最终树）

| 项 | 结果 |
|---|---|
| `python tools/ci/ci_step.py --verify-workflow .github/workflows/ci.yml` | `workflow OK: 10 jobs, 26 steps, 与 steps.json 逐条一致` |
| `python tools/ci/runall.py` | **12/12 PASS**；dup `30212/2031593` ratio `0.014871` cap `30474` **headroom 262**；docs_drift files=17 drifts=0 |
| `python tools/ci/runall.py --selftest` | **82/82 DETECTED -> OK** |
| `python tools/ci/docs_drift.py --json` | `drift_count: 0`（files_checked=17） |
| `python -m ruff check tools/ci` | All checks passed |
| 三个 workflow YAML 解析 | `ci.yml` 10 jobs / `lint.yml` 2 jobs / `release.yml` 3 jobs，均 OK |

### 未验证 / 说明

- 远端 CI 结果以 PR #190 的 checks 为准；本地无法验证 GitHub runner 上 `setup-java` 下载 Microsoft JDK
  与 `android-unit` / `Android debug APK` / `Kotlin detekt + ktlint` 的实际运行。
- 本机到 `raw.githubusercontent.com` 连接被重置、大文件下载会中途断流（range 请求正常），
  所以 setup-java 源码通过 `web_fetch` 读取、Microsoft 清单与 Zulu API 通过 `curl | python` 读取；
  下载地址的 200 与 `Content-Length` 用 `curl -I -L` 实测。

## PR

- **colinqd/NYCDesk#190** `https://github.com/colinqd/NYCDesk/pull/190`（base `main`，分支
  `fix/NYCD-397-setup-java-microsoft`，代码提交 `8a3c34f0e`，本报告随后提交）。
- 仓库报告：`reports/NYCD-397.md`（随 PR 提交）。

## Needs

无阻塞。等 PR #190 的 8 个必需 check 全绿后合并。

## Cost

单线程；约 15 分钟；工具往返约 20 次；临时目录 `D:\tmp\NYCD-397\` 收口时清理；未改业务代码，
未跑三端构建/测试（只改 CI 配置与文档）。

## Lesson

- `actions/setup-java` 的 `microsoft` 发行版清单不在下载站，而在 setup-java 仓库的
  `src/distributions/microsoft/microsoft-openjdk-versions.json`（经 `api.github.com` 读取）；选发行版前
  先确认清单里有没有 pin 的精确版本，再确认下载地址可达。
- Zulu 的 Azul API 同一 `java_version` 会返回多个构建（普通 / CRaC），setup-java v5 按 `zuluVersion`
  降序取第一个，可能拿到 CRaC 变体；不能只看「有 17.0.12」就选 zulu。
- 本机 `curl -o` 下载 191 MB 的 JDK 包返回 0 字节（大文件连接被重置），但 `curl -I -L` 与 range 请求正常；
  验证远端大文件可达性时用 HEAD/range，别把「下载到 0 字节」当成 404。

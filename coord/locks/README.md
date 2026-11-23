# coord/locks — 独占资源锁

命名：`<area>-<machine>.lock`（如 `E6-DHL.lock`、`E7-DHL.lock`）。
内容：owner / machine / purpose / start / expected_end / ports。
规则：跑前创建，结束删除；发现他人锁先排队。详见 `../README.md` §4 与 `../e6-protocol.md`。

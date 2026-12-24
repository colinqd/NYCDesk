# e2e 脚本共用的宿主隔离参数。
#
# 为什么必须隔离：宿主按「身份目录」持有单实例锁（prod 档位），用户机器上正常跑着
# 被控端时，测试起的宿主会被 lock=refused 挡掉（exit 3）—— 脚本全红，看起来像产品
# 回归，其实只是撞了用户正在用的那个实例。--profile test 把锁作用域切到 test|<port>、
# 把设置文件切出生产目录；--instance-dir 把锁元数据写进本次测试自己的目录（test 档位
# 会检查该目录里有没有生产宿主在跑，指到生产目录会让测试台拒绝启动）。
function Get-IsolatedHostArgs {
    param([Parameter(Mandatory = $true)][string]$Root)
    $dir = Join-Path $Root 'host-isolation'
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    return @(
        '--profile', 'test',
        '--instance-dir', (Join-Path $dir 'instance'),
        '--identity-dir', (Join-Path $dir 'identity')
    )
}

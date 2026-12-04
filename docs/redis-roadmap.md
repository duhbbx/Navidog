# Navidog Redis 工作台路线图

首版以「连上实例、找到键、看清数据、确认操作范围」为验收主线。沿用 Navidog 的连接配置、工作区标签和 SSH 隧道，增加专用键浏览器、命令台与诊断视图。

## 仓库基线

| 模块 | 已有能力 | 本轮要补 |
| --- | --- | --- |
| 连接 | hiredis 单端点连接、AUTH/ACL、库编号、连接和读取超时。复用数据库连接的 SSH 隧道 | URI 导入、TLS 校验、连接诊断、独立验证读写超时、Sentinel 与 Cluster |
| 浏览 | 键列表已经使用有界 `SCAN`，支持六种基础类型的限量预览 | 可继续的游标、服务端匹配、前缀树、类型化详情与 TTL |
| 命令台 | 已有参数解析、命令名补全和通用结果表 | 参数提示、Key 补全、会话库编号、可取消的执行与统一的操作策略 |
| 管理 | 可通过普通命令请求操作远端 | 统一保护 UI 编辑、命令台、批量、导入与 AI 的执行入口，增加生产环境标识 |

## 交付顺序

| 阶段 | 交付内容 | 验收条件 |
| --- | --- | --- |
| P0 · 单机浏览与操作保护 | 连接向导支持 `redis://`、`rediss://`、ACL、传统 AUTH、SSH 隧道和超时。新增键列表与前缀树、游标搜索、六类只读详情、TTL、环境标识与工作台只读模式 | 在自建实例上完成连接、搜索、预览和取消。排除认证、证书与隧道错误。只读连接通过界面、命令台和快捷键都无法提交写操作 |
| P1 · 高可用连接与日常编辑 | Sentinel 主节点发现和故障转移，Cluster 槽位路由及拓扑刷新。加入类型化编辑、TTL 批改、按前缀预览后删除、多标签命令台和上下文联动 | 实测主节点切换、槽位迁移和跨槽限制。两标签的库编号互相独立。预览后改值、过期、超时和部分写入时有逐项结果 |
| P2 · 诊断与监控 | 独立性能面板、内存和碎片率、慢日志、客户端列表、集群健康与槽位图、大 Key 排行、热度采样和受限 MONITOR | 在自建负载上核对指标和采样覆盖率。停止后立即停止排队，监控连接可独立断开，后台分析与日常浏览互不阻塞 |
| P3 · 数据交换 | JSON/CSV 导出、带预览的 JSON 导入、离线 RDB 分析及受控恢复 | 二进制与 TTL 可以往返校验。导入冲突、部分失败可追溯 |
| 后续 · AI 只读查询 | 单独规划，0.56.92 暂缓接入 | 查询能预览目标和成本，所有计划走同一权限及预算检查 |

## P0 详细设计

1. **连接向导。** 选择连接模式，展示实际主机、端口、库编号和环境。URI 中的凭据采用现有本地凭据存储流程，日志和历史只保留脱敏地址。TLS 验证证书链和目标主机名，经过 SSH 隧道时仍验证 Redis 目标。连接测试分开报告 DNS、TCP、SSH、TLS 和 AUTH 阶段。读取超时期间，界面仍可取消或切到其他会话。 [Redis CLI 与连接 URI](https://redis.io/docs/latest/develop/tools/cli/) · [Redis TLS](https://redis.io/docs/latest/operate/oss_and_stack/management/security/encryption/)
2. **键列表和前缀树。** 后台按 `SCAN MATCH` 拉取数据，树和列表共用已扫描的键，展开节点时按其前缀继续检索。页大小由客户端控制，返回空批次也可继续，游标归零才显示扫描结束。重复项按原始字节去重。限制每次请求的批数、累计字节和耗时，超出预算显示「继续扫描」。搜索切换后丢弃旧请求的结果，任何浏览入口都使用游标。 [SCAN 的游标语义](https://redis.io/docs/latest/commands/scan/)
3. **类型化详情和 TTL。** String 支持原文、JSON 格式化、显式 Base64 解码及二进制预览。Hash 按字段展示，Set 按成员展示，两者支持游标继续。List 展示元素索引及区间分页。ZSet 展示 Score、区间和排序方向。Stream 以消息 ID 翻页，消费者组和待确认条目按需加载。TTL 按服务器读数区分计时、永久和已消失。 [Streams](https://redis.io/docs/latest/develop/data-types/streams/)
4. **只读与生产环境。** 顶部和确认窗口同时显示环境名、实例与库。生产连接默认只读，界面关闭修改入口，执行层只放行已识别的读命令和受限子命令。禁止直接启动 `FLUSHALL`、`FLUSHDB`、全量 `KEYS` 等常规工作流。脚本、模块命令或命令组合只有在其行为可以可靠判定时才放行。服务端 ACL 仍是权限边界，按需用独立的只读账号。 [Redis ACL](https://redis.io/docs/latest/operate/oss_and_stack/management/security/acl/)

## P1–P3 边界与实现要点

- **高可用。** Sentinel 分开配置哨兵与数据节点凭据，重连时重新发现主节点并验证角色。Cluster 使用槽位路由，分别处理 `MOVED` 和 `ASK`，仅支持 db0。Cluster 扫描按主分片维护游标，在拓扑变化时标记结果可能不完整。通过 SSH、代理或地址映射访问发现节点时，逐节点核验可达性与 TLS 目标。连接断开后，结果未知的写入交由用户核对。 [Sentinel 客户端规范](https://redis.io/docs/latest/develop/reference/sentinel-clients/) · [Redis Cluster 规范](https://redis.io/docs/latest/operate/oss_and_stack/reference/cluster-spec/)
- **编辑与命令会话。** 修改按 Redis 数据类型展示变更预览，默认保留已有 TTL。批量操作先固定经预览的键清单，执行前结合类型或可取得的版本信息校验，按实例、库、键报告结果。跨槽批量操作按节点拆分并明确部分成功。命令台提供高亮、参数提示、Key 补全和慢日志、INFO、客户端快捷入口。Key 建议复用有界扫描缓存，`SELECT` 成功后更新同一标签的库与浏览器。
- **内存与热度。** 大 Key 排行使用有界 `SCAN` 加抽样 `MEMORY USAGE`，展示扫描进度与样本覆盖率，按类型汇总的结果标记为估算。热 Key 先验证实例可用的访问统计，`OBJECT FREQ` 和 `OBJECT IDLETIME` 分别标注策略前提。「24 小时未访问」依赖可用的闲置时间指标，缺少该指标时在查询计划中显示原因。 [MEMORY USAGE](https://redis.io/docs/latest/commands/memory-usage/) · [OBJECT FREQ](https://redis.io/docs/latest/commands/object-freq/) · [OBJECT IDLETIME](https://redis.io/docs/latest/commands/object-idletime/)
- **实时监控。** 面板在可见时低频读取 `INFO`，记录每个节点的命令吞吐、内存、连接数、命中率和网络流量。分清瞬时值与按时间差计算的计数变化。MONITOR 使用独立会话、限时、有界缓冲和立即断开，生产环境默认关闭。客户端限流约束界面开销，服务端执行成本需要独立验收。 [INFO 指标定义](https://redis.io/docs/latest/commands/info/) · [MONITOR 性能成本](https://redis.io/docs/latest/commands/monitor/)
- **数据交换与 AI。** JSON 导出保留原始类型、TTL 和二进制编码，CSV 面向扁平结果。JSON 导入明确同名冲突策略并可预演。RDB 先交付离线预览，恢复需要目标预检及用户确认。AI 先生成可审阅的只读计划，例如按 `user:*` 分页扫描，再在指标可用时筛选闲置时间。发送给模型的数据默认只包含任务描述和获得授权的元数据。

## 验收矩阵

- **连接环境**覆盖项目自建的单机、TLS/ACL、SSH 隧道、Sentinel 和至少三主的 Cluster。测试密码错误、受限角色、证书不匹配、节点故障、取消和重连。
- **数据边界**覆盖百万 Key 测试集、稀疏匹配及空批次、重复扫描结果、二进制键、超长成员、过期竞争、集合变化与不可达分片。以单次响应、缓存和请求时间三类预算约束内存和网络。
- **操作安全**检查浏览时上传给 Redis 的命令，确认没有全量 `KEYS`。对直接执行、批量、快捷键、导入和 AI 重复只读测试。覆盖确认后对象变化、超时状态未知和重复提交。
- **响应性**在同一台机器记录首次连接、首屏和键详情的 P50/P95，以及扫描或诊断期间的峰值内存和界面输入延迟。首版目标为后台任务运行期间界面输入 P95 低于 100 ms，同时记录网络 RTT、实例规模、并发和限额。

桌面版优先复用 C++/Qt 与现有驱动分发。首版完成后以 Windows、macOS、Linux 的安装体积和运行资源为依据评估便携版及 Web 入口。

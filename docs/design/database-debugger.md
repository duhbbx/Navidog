# 数据库调试：分级能力、操作与实现边界

适用版本 0.55.1 及以上。每项能力以实际连接、组件和权限检测结果为准。

## 数据库能力分级

| 数据库 | 初始等级 | 环境就绪后的能力 | 前置条件 / 边界 |
| --- | --- | --- | --- |
| PostgreSQL、PolarDB PostgreSQL | L2 | L1 交互执行控制、标量变量、数组 / JSON 展开、调用栈；存在下述插件限制 | `pldbgapi`、预加载 `plugin_debugger`、上游全局监听 API 所需的 superuser 权限、至少两个可用连接。按精确 OID 区分重载。 |
| Oracle | L2 | L1 DBMS_DEBUG 执行控制、变量读取、调用栈 | Oracle 12c 及以上、DEBUG CONNECT SESSION、目标 DEBUG / EXECUTE 权限、对象已 COMPILE DEBUG。不会自动编译 / 授权。 |
| openGauss、兼容 DBE_PLDEBUGGER 的 GaussDB | L2 | 专用协议的断点、单步、变量、调用栈、附加 | 检测实际 API、调试角色和精确 OID；单机 / 版本约束以服务器返回为准。不会把 PostgreSQL 协议用于 openGauss。 |
| SQL Server | L2（外部调试） | 调用 SQL 导出和 L3 辅助操作 | Navidog 的跨平台 ODBC 连接没有 Windows/DCOM T-SQL 调试协议。可把调用 SQL 放入 Visual Studio；不显示假单步功能。 |
| Azure SQL Database / Managed Instance 等托管 SQL | L3 | 输出、日志和选区执行 | 服务端不支持 T-SQL 交互调试。已知 Azure 版本直接降级；SQL Server 环境检查也识别 EngineEdition。 |
| MySQL、MariaDB、TiDB、OceanBase MySQL 等 | L3 | 输出、日志和选区执行 | 无可用的原生交互调试 API。MySQL 函数禁止产生 SELECT 结果集，选择日志追踪。 |
| 其他数据库 | L3 | 根据 SQL 方言生成辅助 SQL | 不根据兼容方言推断存在调试 API。 |

L1 是交互执行控制等级，并不表示服务端插件能暴露所有数据类型。上游 pldbgapi 不暴露 `record` 字段，且部分类型的 SQL NULL 与文本 `NULL` 使用相同传输表示；界面将这些值明确标为不可用 / 有歧义，禁止用歧义值求值。数组和 JSON 在资源上限内展开。

## 功能与适用等级

| 功能 | 等级 | 操作与行为 |
| --- | --- | --- |
| 环境检查 | L1 / L2 / L3 | 展示通过 / 不通过 / 提示清单及具体修复操作和来源链接。L3 不为重复确认已知限制而建立连接。 |
| 例程入口 | L1 / L2 / L3 | 对象树例程菜单“调试例程”，或已保存例程定义页“调试”。新建、未保存的定义不能直接启动服务端调试。 |
| 普通断点 | L1 / 已就绪 L2 | 调试源码左栏单击添加 / 删除，Shift+单击切换启用。实心 / 空心红点区分状态，悬停显示条件。 |
| 条件与第 N 次命中 | L1 / 已就绪 L2 | 双击断点行编辑布尔表达式与 N（0 表示每次）。计数按本次会话累计，N 只在恰好第 N 次到达时暂停。求值失败保持暂停并报告。 |
| 断点批量操作 | L1 / 已就绪 L2 | 全部启用、全部禁用、全部删除；右键删除多个所选断点。按例程 OID / Schema 维护，不混淆重载或子程序。 |
| Continue / Into / Over / Out / Stop | L1 / 已就绪 L2 | 根据会话状态启用。PostgreSQL 没有原生 Out，按调用深度逐过程推进，同时尊重断点。Stop 后不可继续。 |
| 变量与参数 | L1 / 已就绪 L2 | 表格显示名称、类型、值；变化黄色标记；执行期间旧值标为未更新。Oracle 变量名从参数与词法声明候选发现，未暴露类型不冒充有值。 |
| 监视表达式 | L1 / 已就绪 L2 | 支持手动添加、选区 / 右键添加、删除；每次暂停或切换帧刷新。变量路径使用 API；复合运算将本次变量快照转为有类型的 SQL 值，在控制连接求值。 |
| 调用栈 | L1 / 已就绪 L2 | 当前执行帧加粗；点击父帧查看相应源码和变量。继续前恢复执行帧，查看父帧不会改变执行位置。 |
| 直接启动 | L1 / 已就绪 L2 | 参数表及完整调用 SQL 可编辑。明确执行后才创建目标连接。使用独立目标事务，结束后回滚未提交事务；例程显式提交或 DDL 隐式提交不可撤销。 |
| 上下文启动 | L1 / 已就绪 L2 | PostgreSQL 注册入口监听，可按 PID 限制调用者；Oracle 输入外部会话 INITIALIZE 的 ID；openGauss 输入 turn_on 返回的节点 / 端口。后两者需要原会话配合启用调试，不会偷偷改写其他会话。 |
| 输出插入 | L3，亦适用 L1 / L2 辅助排查 | 参数及光标前声明候选可勾选，可补充变量路径；忽略注释 / 字符串及已关闭的词法块。生成方言对应 SELECT、PRINT、RAISE NOTICE 或 DBMS_OUTPUT。插入后由用户核对并保存定义。 |
| 日志表与写入 | L3，亦适用 L1 / L2 | 在例程所在数据库 / Schema 生成有序号、时间、批次、例程、变量和值的日志表。预览确认后执行建表；写入语句只插入编辑器，不自动保存例程。 |
| 调试轨迹 | L3，亦适用 L1 / L2 | 精确 run_id 隔离批次、按 id 排序、按变量名筛选，最多 1000 行。创建新批次后需重新插入日志语句。日志与例程同事务，回滚后日志可能不可见，不擅自提交业务事务。 |
| 分段执行 | L3，亦适用 L1 / L2 | 定义编辑器选区右键操作，预览后在独立连接执行。不是对暂停例程的手动单步；局部变量、临时表和事务上下文不共享，需在选区中显式准备。 |
| 运行时错误 | L1 / 已就绪 L2 | Oracle 异常事件可停在抛出点；错误显示在源码行内、错误条和调试输出。PostgreSQL 上游在未处理异常时终止目标，展示真实错误和最后位置，标记旧值不可用，不能假装目标仍可继续。 |
| 复制调试上下文 | L1 / L2 / L3 | 复制例程、调用 SQL / 参数、状态、最后执行行、变量和监视快照。仅按用户点击进入剪贴板，不写日志；分享前需自行检查值中的敏感信息。 |
| 三步引导与快捷键 | L1 / L2；L3 有独立说明 | 首次展示可跳过的引导，工具栏可重开；设置 → SQL 编辑器可重播引导并切换 VS Code / 传统 IDE 快捷键。 |
| L3 能力说明 | L3 / 外部 SQL Server | 非模态对话框说明限制，提供输出、建表、写入、轨迹和调用 SQL 入口；“不再提示”默认不勾选，按例程草稿保存选择。 |
| 上下文保持 / 恢复 | L1 / L2 / L3 | 定义与调试源码使用不同文档；普通查询窗口可独立使用，原结果 / 历史不清空。仅保存断点、监视表达式、布局、引导状态和日志批次；不保存调试参数值、变量值、密码或活动会话，不自动恢复连接。 |

表达式中的函数可能有副作用，而且控制连接不共享目标事务、临时对象、包状态和会话变量。工具栏和启动页明确说明这一边界；无法求值时显示错误，不套用旧值。

PolarDB 某些版本限制最多三个调试连接。通用 API 不能准确查询并原子预留厂商调试配额，因此展示配额提示，启动时把服务端拒绝原因原样呈现；不伪造“配额检测通过”。

## 线程、清理与资源约束

- `include/navidog/debugger.hpp` / `src/core/debugger.cpp`：分级、检查、SQL 生成和不依赖 Widgets 的同步协议引擎；可注入驱动工厂验证协议。
- JDBC 调试控制与目标各有独立辅助进程，取消超时不会断开普通查询所用的共享 JDBC 进程。
- `DebugController`：单独 Qt 工作线程持有控制连接，直接调用目标在另一线程创建 / 销毁驱动。取消标志可从 GUI 即时设置。停止 / 退出先释放目标，再关闭页面。
- PostgreSQL 直接调试的全局入口只绑定自己创建的目标 PID，不拦截其他用户调用。上下文监听才允许外部目标。监听断开会清理全局断点。
- 保持普通查询页连接和事务独立；目标连接不继承普通查询窗口中的临时上下文。调试读超时独立于普通 SQL 超时；协议等待有超时和停止入口。Oracle 暂停期间定时 PING。
- 最多 512 断点、128 监视、单表达式 4096 字符、选区 / 调用 256 KiB；行数、单元格及总缓存采用驱动边界；源码、复合展开深度 / 节点数及输出记录均有上限。

## 验证

默认 `ctest` 包含分级、L3 无连接、SQL 转义、批次隔离、变量发现与作用域、协议句柄、命中规则、错误失效、Oracle / openGauss 独立协议以及 UI 草稿 / 源码 / 非模态降级测试。

真实 PostgreSQL：先为隔离 PostgreSQL 服务端安装官方 `pldebugger`，再运行 `scripts/test-debugger-postgres.sh`。脚本新建随机端口临时集群，结束删除；覆盖直接与上下文启动、父 / 子调用、帧切换、Step Out、条件 / 次数断点、正常结束、运行时错误和 Stop。

真实 openGauss：配置官方 JDBC JAR 后运行 `scripts/test-debugger-opengauss.py`。脚本只启动标记为 Navidog 测试用途的新容器，生成内存凭据，结束删除。

真实 Oracle：设置 `NAVIDOG_TEST_ORACLE_IMAGE` 与 `NAVIDOG_TEST_ORACLE_CLIENT_DIR`，运行 `build/navidog-oracle-tests debuggerInteractiveRoutine`。使用现有项目测试夹具创建全新的临时 Oracle 容器与测试用户，凭据只在内存 / 子进程 stdin 中传递。

## 官方接口依据

- [PostgreSQL pldbgapi](https://github.com/EnterpriseDB/pldebugger)：全局监听权限、句柄 / PID、单步 / 变量 / 堆栈及类型边界。
- [Oracle DBMS_DEBUG](https://docs.oracle.com/en/database/oracle/oracle-database/26/arpls/DBMS_DEBUG.html)：同步、执行控制、变量、调用栈和调试编译信息。
- [openGauss DBE_PLDEBUGGER](https://docs.opengauss.org/en/docs/latest/sql_reference/dbe_pldebugger_schema.html)：双会话、角色、专用执行控制和变量接口。
- [Microsoft T-SQL debugger](https://learn.microsoft.com/en-us/sql/ssms/scripting/transact-sql-debugger)：Windows / 外部工具与 Azure 限制。

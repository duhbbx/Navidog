# Navidog 0.57.14

## 程序包、包头与包体

- 为支持程序包的数据库补齐目录、包头与包体节点、新建、源码编辑、保存、编译、属性、删除、搜索和 DDL 导出。包头与包体各自使用独立标签、服务器定义和可恢复草稿。
- 按 23 种数据库类型适配：Oracle、OceanBase Oracle、达梦、MariaDB、Firebird、GaussDB、openGauss、KingbaseES、瀚高、崖山、虚谷、Vastbase、SUNDB、GBase 8s、GBase 8c、OpenTenBase、UXDB、Db2、PolarDB PostgreSQL Oracle 兼容版、GoldenDB Oracle 租户、Inceptor、ArgoDB 和神通。数据库版本、兼容模式、驱动和权限决定可用操作，完整差异见[程序包功能说明](package-objects.md)。
- 保留现有表设计和例程管理能力，源码编辑器中的编译、属性按钮遵循包的能力及本地草稿状态。包编辑器提供成员结构导航。
- 引用包名首尾的空格在保存、包体恢复及工作区草稿中保持完整；Firebird 目录和搜索保留名称开头的空格。

## 保存与恢复保护

- 修改已有定义前重新读取服务器基线，拒绝覆盖并发修改；按数据库还原权限模式、初始化块及创建会话设置。只提交当前包头或包体的一个完整定义。
- 替换包头前完整备份包体。服务器删除实现后，恢复包体草稿并保留已经打开的本地修改；恢复使用 CREATE，避免覆盖其他会话新建的包体。
- 区分事务回滚、提交结果不确定和保存后刷新失败。新建结果不确定时，保留可重试草稿和重新读取入口，相关状态可随工作区恢复。
- 目录达到数量上限时保留可用对象及截断提示；源码必须完整读取。拒绝保存截断、未知包装格式或无法保真还原权限设置的定义。

## 数据库差异

- Oracle 现代 WRAPPED 定义可读取、保存、编译和导出回放；关闭可能破坏编码载荷的 SQL 格式化、转换、优化和结构导航，并随草稿恢复保护状态。MariaDB 保留 SQL 模式、字符集、排序规则及已有包授权；Firebird 使用事务保存并明确提示依赖连接占用。
- PostgreSQL 兼容家族还原包内部目录格式与初始化代码。UXDB 保留 AUTHID 和访问白名单，使用可完整提交 PL/SQL 的 JDBC 查询协议。
- Db2 Oracle 兼容模式读取完整 CLOB 包头与包体，保留编译 Schema 和 SQL PATH，支持事务保存、包体恢复及独立删除包体。
- Inceptor / ArgoDB 从系统包目录读取完整源码及拥有者，按数据库命名空间管理，使用厂商 `DROP PLSQL PACKAGE` 命令，支持 Beeline `plsqlUseSlash` 导出脚本。
- OpenTenBase Oracle 模式保留美元引用源码、初始化代码、权限及 Edition 属性。GBase 8c 保留调用者权限和初始化块；按实测服务器行为及厂商语法提供相应操作，独立删除包体的限制见功能说明。
- 崖山使用整份 CLOB 源码及驱动编译诊断；GBase 8s 保留跨片段中文和空格并校验所属用户；虚谷区分数据库及 Schema，按整包重新编译。
- 神通保留源码行及公开成员权限模式，保存后显式编译；编译失败会保留已保存定义及错误信息，修正后可以继续保存。无法从目录还原原始权限的包头会停止生成定义。

## 验证范围

- 整合现有 0.57.13 功能后，25 项 CTest 回归全部通过，包含包、例程、界面和原有数据库功能。新增包设计与脚本拆分实现另通过 C++17 语法编译检查。
- 使用新建临时实例完成 Oracle、MariaDB 10.6 / 11.4 / 13.0、Firebird 3 / 5、达梦、openGauss、GBase 8s、OpenTenBase、Db2 11.5.9、UXDB、崖山、虚谷和神通的包生命周期验证，包括调用、并发保护、源码搜索、导出与回放。
- MariaDB、openGauss、Db2 另验证包体恢复界面；Oracle 验证 WRAPPED 回放，MariaDB 验证授权和排序规则，UXDB 验证访问白名单，神通验证权限模式切换及编译失败修复。
- OceanBase Oracle、GaussDB、KingbaseES、瀚高、Vastbase、GBase 8c、SUNDB、PolarDB Oracle 兼容版、GoldenDB Oracle 租户、Inceptor 和 ArgoDB 本次有目录及命令回归，尚未运行对应服务器生命周期；各版本要求及保守处理边界见功能说明。
- macOS ARM 完整构建、ZIP / PKG 封装及应用更新验证通过；工作区查询与草稿保留，更新后单实例运行，连接保持手动打开。

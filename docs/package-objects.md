# 程序包、包头与包体

Quesail 在支持程序包的连接下提供“包”目录。可以分别打开包头和包体，也可以将两边放在一个标签中并排编辑。

## 操作入口

1. 展开数据库或 Schema 下的“包”目录，选择“新建包”。
2. 编辑并保存包头中的声明。
3. 右键包对象，选择“新建 / 打开包体”。Quesail 会先检查服务器是否已有包体；读取错误不会被当作不存在。
4. 在包体中实现包头声明的函数和过程，保存后查看服务器返回的诊断信息。
5. 展开包对象，可以分别打开包头和已有的包体。

在包对象、包头或包体上右键选择“并排编辑包头与包体…”，也可以点击已打开编辑器中的“并排编辑”。包头在左，包体在右。拖动中间的分隔线调整宽度。两栏各有自己的保存和重新读取按钮，点击“拆为独立标签”可切回两个标签。切换布局保留本地修改和撤销记录，重开工作区可恢复两份草稿与分栏布局。

如果包体尚不存在，可在右栏修改初始模板，确认后点击右栏的“保存”创建包体。

已有包不能通过修改编辑器的名称字段重命名。新建包体沿用所属包的名称，包括引用名称中首尾的空格；保存与恢复草稿不会裁剪这些字符。包头和包体的草稿可随工作区恢复。

每次修改已有定义前，Quesail 都会重新读取服务器定义。若其他会话已修改该部分，本次保存会停止，避免覆盖其他修改。保存时只提交当前包头或包体的一个完整定义。

事务回滚成功时会明确报告回滚。如果提交确认丢失，或非事务 DDL 执行中被取消，操作结果会标为需要重新核对；不会将后续回滚成功等同于原提交未发生。

新建包结果不确定时，可在原标签中“重新读取”服务器对象，或保留草稿后重试创建；重试不会替换已经存在的包。此状态也会随工作区恢复。

Oracle 的现代 `WRAPPED` 定义可以完整读取、保存、编译和导出回放；编码区域不会被当作普通 PL/SQL 补写 `END` 或分号。编辑器关闭 SQL 格式化、转换、优化和结构导航，工作区恢复后继续保留这项保护。编辑逻辑需要用原始未包装源码替换完整定义；保存为普通源码后重新启用 SQL 工具。Quesail 不解码被包装的程序。未知包装格式会停止保存或导出，并保留已读取文本。

替换包头前会完整备份已有包体，并在提交后检查服务器是否仍保留实现。若服务器移除包体，会将备份恢复为包体草稿；已有包体编辑器中的本地修改仍会保留。草稿使用 `CREATE` 重新创建，不会覆盖其他会话已创建的包体；也可通过“重新读取”核对服务器当前定义。

## 数据库差异

| 数据库 | 目录及完整源码来源 | 独立编译 |
| --- | --- | --- |
| Oracle Database | `ALL_OBJECTS`、`ALL_SOURCE`；读取 `ALL_ERRORS` 的行列诊断 | 可编译整个包、包头或包体，保留编译设置 |
| OceanBase Oracle 租户 | Oracle 兼容目录；需要可用的 Oracle 租户驱动 | 按 Oracle 兼容命令编译 |
| 达梦 DM8 | `ALL_OBJECTS`、`ALL_SOURCE`；编译错误由驱动返回 | 编译整个包；不查询默认安装中不存在的 `ALL_ERRORS` |
| MariaDB | `SHOW PACKAGE STATUS`、`SHOW PACKAGE BODY STATUS`、`SHOW CREATE` | 保存定义时编译 |
| PolarDB for PostgreSQL Oracle 兼容模式 | `ALL_SOURCE` 按 `SCHEMA_NAME` 读取有序源码行；普通 PostgreSQL 模式隐藏包目录 | 保存定义时编译；单独删除包体需相应内核版本 |
| GoldenDB Oracle 兼容租户 | `ALL_SOURCE` 按所选命名空间读取完整源码行；缺少兼容目录时隐藏入口 | 保存定义时编译 |
| 星环 Inceptor / ArgoDB Oracle PL/SQL | `SYSTEM.PACKAGES_V` 的完整 `FULL_TEXT`、`PACKAGE_BODY`，按 `DATABASE_NAME` 定位 | 保存定义时编译；删除使用 `DROP PLSQL PACKAGE`，当前只提供整包删除 |
| IvorySQL 5.6 Oracle 模式 | `PG_CATALOG.PG_PACKAGE`、`PG_PACKAGE_BODY`，保留包头属性和原始源码 | 保存时编译。支持单独删除包体 |
| MogDB 5.0 A 兼容模式 | `PG_CATALOG.GS_PACKAGE`，保留权限模式并合并初始化源码 | 保存时编译。支持整包或单独包体删除 |
| IBM Db2 LUW 11.5 Oracle 兼容模式 | `SYSIBMADM.ALL_SOURCE` 完整 CLOB；按 `SCHEMA` 定位并保留编译 Schema / PATH | 保存定义时编译；可单独删除包体 |
| Firebird 3 / 5 | `RDB$PACKAGES`；保留支持版本中的 `SQL SECURITY` | 保存定义时编译 |
| openGauss / GaussDB | `GS_PACKAGE`；合并声明与实例初始化块，并保留调用者权限 | 保存定义时编译 |
| GBase 8c | `GS_PACKAGE`；保留包头、包体、初始化块及 `AUTHID DEFINER / INVOKER` | 保存时编译，也可在回滚事务内重放包头或包体以验证编译；支持整包删除 |
| OpenTenBase 5 Oracle 模式 | `PG_CATALOG.PG_PACKAGE` 的原始包头、包体及创建属性 | 可编译整个包、包头或包体并保留设置；支持通过安全重建包规范单独删除包体 |
| KingbaseES | `SYS_PACKAGE` 中的包头、包体与初始化代码 | 保存定义时编译 |
| YashanDB | `ALL_OBJECTS`；`ALL_SOURCE.TEXT` 每行完整 CLOB，不按不存在的 `LINE` 排序 | 可编译整个包、包头或包体；错误由驱动返回 |
| 瀚高 HighGo V9.0.5+ Oracle 模式 | `ALL_OBJECTS`、`ALL_SOURCE` | 可编译整个包、包头或包体，保留编译设置 |
| 虚谷 XuguDB V11 / V12 | `ALL_PACKAGES` 的完整 `SPEC`、`BODY`，按当前数据库及 Schema 关联 `ALL_SCHEMAS` | `RECOMPILE` 重新编译整个包，检查包与全部成员有效状态 |
| 海量 Vastbase G100 Oracle 兼容模式 | `GS_PACKAGE`；按包 OID 优先读取 `PG_VASTBASE_SOURCE` 的完整原始定义 | 使用 `COMPILE PACKAGE / SPECIFICATION / BODY`，按 V3.0.8 文档适配 |
| 科蓝 SUNDB | `DICTIONARY_SCHEMA.ALL_OBJECTS`、`DICTIONARY_SCHEMA.ALL_SOURCE`；按 `SCHEMA_NAME` 定位，区分对象拥有者 | 可编译整个包、包头或包体，不使用 `REUSE SETTINGS` |
| 南大通用 GBase 8s V8.8 | `SYSPROCEDURES` 的包类型与 `SYSPROCBODY` 的有序源码片段 | 保存定义时编译 |
| 优炫 UXDB 2.1 兼容模式 | `UX_CATALOG.UX_PKG` 的包头、包体；保留权限模式和 `UX_ACCESSIBLE` 访问白名单 | 保存定义时编译 |
| 神通 OSCAR 7.0.8 | `ALL_OBJECTS`、`ALL_SOURCE`；包体类型为 `PACKAGEBODY`，从公开子程序目录还原权限模式 | 可编译整个包、包头或包体；不使用 `REUSE SETTINGS` |

Db2 需要已启用 PL/SQL 的 Oracle 兼容数据库，本功能不会更改服务器兼容参数。包源码兼容视图每个部分保存一整份 `CREATE` CLOB，没有 `LINE`；包体存在性单独读取源码视图，避免将静态 SQL 绑定包当作程序包。保存前核对模块 ID、拥有者、创建时间及成员编译上下文，并在事务内恢复原编译 Schema 与 SQL PATH。不能统一还原的成员编译设置只允许查看源码。导出脚本包含相应 `SET CURRENT SCHEMA / PATH`，执行后这些设置保留在执行会话中。参考 IBM [PL/SQL 包](https://www.ibm.com/docs/en/db2/11.5.x?topic=support-packages-plsql)与[包头替换规则](https://www.ibm.com/docs/en/db2-warehouse?topic=plsql-creating-package-specifications)。

MariaDB 新建包使用专用会话的 Oracle 模式；修改已有包时恢复该对象记录的 SQL 模式、字符集和连接排序规则。不会更改查询标签的会话设置。

MariaDB 的 `CREATE OR REPLACE PACKAGE` 会删除已有包体。Quesail 在替换包头前完整读取原包体；源码不可读时停止保存。保存包头后自动打开包体恢复草稿，保留已打开包体编辑器中的本地修改。核对新声明后保存包体草稿即可重新创建。恢复草稿保留原 SQL 模式、字符集和排序规则，且使用 `CREATE`，不会覆盖其他会话已经创建的包体。

MariaDB 10.6 / 11.4 / 13.0 另验证包和包体的 `EXECUTE`、`ALTER ROUTINE` 及转授权权限：保存包体、替换包头并恢复包体后，已有授权保持不变。

Firebird 包目录和搜索仅去除固定宽度字段末尾的填充，保留引用名称开头的空格。Firebird 修改包头使用 `ALTER PACKAGE`，修改包体使用事务中的 `RECREATE PACKAGE BODY`。如果其他连接仍使用包中函数或过程，服务器可能拒绝修改元数据。此时操作会回滚；结束相关调用并断开持有该包的连接后可以重试。

openGauss / GaussDB 的 `PACKAGE DECLARE` 和 `INSTANTIATION` 是系统目录内部格式。编辑器将其还原为可执行的包定义，不将内部标记直接提交给服务器。

openGauss 替换包头也会移除原包体，保存后请核对自动恢复的包体草稿，再重新保存包体。

GBase 8c 使用 A 风格包定义；从 `GS_PACKAGE` 读取声明、实现与初始化代码，并显式保留 `AUTHID DEFINER / INVOKER`。厂商当前 `ALTER PACKAGE` 文档仅提供所属者修改，`DROP PACKAGE` 文档仅提供整包删除，因此独立编译通过重放已保存定义并回滚来验证，包体仅能随整包删除。参考厂商[系统表和系统视图](https://www.gbase.cn/docs/gbase-8c/03%20开发者指南/系统表和系统视图/)及 [SQL 语法](https://www.gbase.cn/docs/gbase-8c/04%20参考手册/02%20SQL参考/SQL语法/)。本次有目录、初始化代码、权限模式、菜单及脚本回归，尚未运行对应服务器实例。

OpenTenBase 需要使用 `template0_ora / template1_ora` 创建的 Oracle 模式数据库。保存前读取服务器 `sql_mode`，不自动切换数据库模式。原始源码使用美元引用生成完整可执行定义，保留初始化代码、`AUTHID`、`EDITIONABLE / NONEDITIONABLE`；仅补齐源码末尾缺少的分号，成员结构导航可定位美元引用中的函数和过程。存在未识别的访问限制、排序规则或运行设置时停止还原，系统包仅支持查看；保存会核对包 OID、拥有者及权限上下文。

实测的 OpenTenBase 5.21 社区源码中，`DROP PACKAGE BODY` 会将包的排序规则写为未初始化内容，并更改运行代价字段。为避免破坏目录，本次仅提供整包删除，继续支持独立包体编辑与编译。参考固定提交的[包目录](https://github.com/OpenTenBase/OpenTenBase/blob/b2b129b35b58855ea0017650ab2abce192a4d93c/src/include/catalog/pg_package.h)、[包操作](https://github.com/OpenTenBase/OpenTenBase/blob/b2b129b35b58855ea0017650ab2abce192a4d93c/src/backend/commands/packagecmds.c)及[社区构建说明](https://github.com/OpenTenBase/OpenTenBase/tree/b2b129b35b58855ea0017650ab2abce192a4d93c)。

GBase 8s 包 DDL 不能带 Schema 前缀，只能以所属用户创建、修改和删除；Quesail 在写入前核对服务器当前用户及实际数据库。手工 JDBC URL 需启用 `DELIMIDENT=y`，建议同时设置 `sqlmode=oracle`。保存使用专用会话的 Oracle SQL 模式。源码逐片段去除存储填充，保留中文、空格和换行；替换包头后也会恢复被删除的包体草稿。导出脚本注明所属用户，并将执行会话切换为 Oracle SQL 模式。

UXDB 使用兼容模式的包目录，并通过 JDBC 简单查询协议提交完整 PL/SQL，避免驱动按包内分号拆分语句。包头的 `AUTHID DEFINER / CURRENT_USER` 及五种 `ACCESSIBLE BY` 成员从目录重建，保存和导出均保留。白名单名称含空格时，仅在现有目录能唯一定位其 Schema 与对象名时还原；无法确定的未来对象名称、未知目录格式或无法完整还原的运行设置会停止编辑与导出。修改前还会核对包 OID、拥有者和权限上下文。包体及带引号、分号和中文的绑定参数另经实机验证。

崖山 23.4 的源码目录保存整份 CLOB，没有 Oracle 的 `LINE` 列；该版本也不提供 `ALL_ERRORS`。Quesail 使用完整源码和对象状态，编译错误显示厂商驱动返回的行列及子程序信息。新版厂商 JDBC 要求连接地址以 `/` 结尾，例如 `jdbc:yasdb://host:1688/`。

神通的源码目录按行保存声明内容，Quesail 保留目录行中的换行并补齐可执行的包头与包体。`AUTHID` 从公开子程序的 `PROSECDEF` 还原，并核对包 OID 和拥有者。此版本没有独立的包体状态和 `ALL_ERRORS` 视图；保存后显式编译，错误显示驱动诊断，不使用包头状态替代包体状态。错误定义可能已经保存，修正源码后可继续保存、编译。没有公开子程序、且原始权限声明未保留的包头，以及公开成员权限不一致的包头，会停止还原与导出，避免猜测权限模式；包体仍按其完整目录源码处理。

Vastbase 的包头可能带有独立运行设置。优先读取完整原始语句以保留这些设置；完整语句不可读且目录记录了非空设置时，停止生成定义，避免在保存或导出时丢失设置。不会采用可能包含失败创建记录的 `DBE_PLDEVELOPER.gs_source` 代替当前有效对象。此次本地 Vastbase 镜像的试用许可已过期，未执行服务器生命周期验证，适配采用厂商目录、命令及源码格式回归测试。

IvorySQL 使用 PostgreSQL 协议的 Oracle 模式端口，默认 `1521`。程序包编辑要求 UTF8 数据库和默认 `interchange` 标识符设置，连接验证时会检查会话模式及包目录。选择 PostgreSQL 模式端口时，连接树不显示包目录。包定义保留 `AUTHID`、Edition 属性、默认排序规则、`ACCESSIBLE BY` 和初始化源码。包体保存后，已经调用过旧实现的会话可能收到包状态失效提示，可在新会话中重新调用。参考 [IvorySQL 包语法](https://docs.ivorysql.org/en/ivorysql-doc/master/oracle_compatibility/package) 和 [双模式设计](https://docs.ivorysql.org/en/ivorysql-doc/v5.6/7.4)。

MogDB 连接选择厂商 JDBC JAR 并填写 `jdbc:opengauss://host:5432/database`。程序包入口需要 `DBCOMPATIBILITY='A'`。包定义通过专用会话逐条提交，保存前核对实际数据库、源码和包目录属性。可删除整包，也可只删除包体并保留包头。参考 [MogDB 连接说明](https://docs.mogdb.io/en/mogdb/v5.0/5-connecting-to-a-database/)、[GS_PACKAGE](https://docs.mogdb.io/en/mogdb/v3.1/GS_PACKAGE/)、[删除包](https://docs.mogdb.io/en/mogdb/v5.0/DROP-PACKAGE/)及[事务说明](https://docs.mogdb.io/en/mogdb/v5.0/transaction-auto-commit/)。

## 删除、搜索和导出

- 删除包头或包对象时，服务器同时删除包体及包内子程序。确认窗口会展示此影响及实际 SQL。
- 支持单独删除包体的数据库中，删除包体只删除实现，保留包头。虚谷、GBase 8c、Inceptor 和 ArgoDB 仅提供整包删除，包体菜单不显示单独删除。存在相关未保存草稿时，删除会被拦截；批量删除也遵循此规则。
- 数据库搜索可以查找包名及包头、包体内的代码。搜索结果可定位到包目录。
- 包的属性窗口提供完整 SQL。包对象的 SQL 包含包头和已有包体；包头或包体节点的 SQL 只包含所选部分。
- 同一目录多选包后，可以批量生成或导出对象定义。脚本使用各数据库所需的结束符，兼容源码末尾的行注释；MariaDB 脚本保留定义的连接排序规则，并在执行后恢复原来的会话 SQL 模式和排序规则。

定义必须完整读取后才能编辑。单个定义上限为 4 MiB，单个结果单元格上限为 1 MiB；超过行数、字节数或单元格上限时不会载入截断内容。Firebird 原生驱动目前对提交的单条 SQL 另有 64 KiB 上限。

单次包目录最多返回 1000 个完整名称，达到上限时显示目录截断提示，已返回的对象仍可打开。程序包源码始终要求完整返回；不会把目录分页的宽松规则用于定义文本。

只读连接可查看定义和复制 SQL。保存、创建、编译和删除需要可写的直连或 SSH 连接。

## 开发验证

```sh
cmake --build build --target quesail-package-tests quesail-ui-tests
ctest --test-dir build -R 'quesail-packages|quesail-ui' --output-on-failure
python3 scripts/test-package-objects.py mariadb firebird firebird3 opengauss oracle \
  --opengauss-jar /path/to/official-opengauss-jdbc.jar
python3 scripts/test-package-objects.py ivorysql
python3 scripts/test-package-objects.py mogdb --mogdb-jar /path/to/mogdb-jdbc-og.jar
python3 scripts/test-package-objects.py db2 --ui --db2-jar /path/to/db2jcc4.jar
python3 scripts/test-package-objects.py dameng --dameng-jar /path/to/DmJdbcDriver18.jar
python3 scripts/test-package-objects.py gbase8s --gbase8s-jar /path/to/gbasedbtjdbc.jar
python3 scripts/test-package-objects.py uxdb --uxdb-jar /path/to/uxdbjdbc.jar \
  --uxdb-root /path/to/vendor-linux-runtime
python3 scripts/test-package-objects.py yashandb --yashandb-jar /path/to/yashandb-jdbc.jar
python3 scripts/test-package-objects.py xugudb --xugudb-jar /path/to/xugu-jdbc.jar
# 在环境中提供厂商初始口令，仅用于此脚本新建的神通测试容器，并立即轮换。
python3 scripts/test-package-objects.py oscar --oscar-jar /path/to/oscarJDBC8.jar
docker build -t quesail-package-owned-opentenbase:source -f scripts/fixtures/opentenbase-packages.Dockerfile .
python3 scripts/test-package-objects.py opentenbase
python3 scripts/test-package-objects.py mariadb --mariadb-image mariadb:10.6
python3 scripts/test-package-objects.py mariadb --mariadb-image mariadb:13.0
python3 scripts/test-package-objects.py mariadb --ui
python3 scripts/test-package-objects.py opengauss --ui --opengauss-jar /path/to/official-opengauss-jdbc.jar
```

集成脚本仅新建带测试标签的临时容器。凭据在内存中生成，不读取现有连接配置或现有数据库，结束时删除自己的容器。

OpenTenBase 验证从上述固定提交构建 ARM64 社区版本，在临时集中式实例中创建全新 Oracle 模式数据库。覆盖包头、包体、初始化代码、中文与空格包名、中文长源码、独立编译、并发保护、搜索、导出及回放；对应夹具 Dockerfile 不包含凭据，使用社区文档提供的开源构建选项。

UXDB 验证使用厂商公开的 2.1.2.5B ARM64 软件包，在临时容器中初始化全新兼容模式集群；使用该集群自带的 `UXDB` 数据库和厂商 JDBC 驱动。此夹具为兼容旧版 JRE6 驱动使用 MD5 认证，另验证 JRE8 驱动；不会修改已有服务器的认证配置或许可。覆盖完整生命周期、中文源码搜索、长文本回放、绑定参数、两种权限模式、五种访问白名单以及含空格的现有包名称。

崖山验证使用 `yasdb/yashandb:23.4.7.100` ARM64 镜像和 1.10.7 JDBC 驱动，等待数据库完成打开后创建独立测试账号。虚谷使用 `12.10.13-20260521-aarch64` 镜像和 12.3.9 JDBC，服务器查询版本为 11.0.0；仅在全新测试集群中使用厂商初始账号，并立即将初始口令轮换为内存中的随机值。两者均验证含中文、空格的引用包名及中文长源码的保存和导出回放。

神通验证使用 `shentongdata/shentongdb:7.0.8` ARM64 镜像及随附的 4.1.84 JDBC8 驱动，沿用镜像正常初始化的试用许可。脚本要求通过 `QUESAIL_PACKAGE_OSCAR_BOOTSTRAP_PASSWORD` 环境变量提供厂商初始口令，仅对新建容器连接并立即轮换；不会读取既有数据库或连接配置。覆盖引用包名、中文长源码、权限模式切换、并发保护、编译错误修复、搜索与脚本回放。

已在 14 类数据库的本地临时实例完成生命周期验证：IvorySQL 5.6、MogDB 5.0.0、Oracle、MariaDB 10.6 / 11.4 / 13.0、达梦、openGauss、Firebird 3 / 5、OpenTenBase 5.21、Db2 11.5.9、UXDB 2.1.2.5B、崖山 23.4.7.100、虚谷上述镜像、神通 7.0.8 和 GBase 8s V8.8 3.6.3_3x2_1 ARM64 / 3.6.3_3x4_2 x86_64，覆盖调用返回值、并发修改拦截、搜索、DDL 导出与回放；MariaDB 另验证中文文本与排序规则，GBase 8s 使用 3.6.2_2 JDBC 驱动验证源码跨片段的中文及空格，并覆盖包头替换后的包体恢复。OceanBase Oracle、GaussDB、KingbaseES、瀚高、Vastbase、GBase 8c、SUNDB、PolarDB Oracle 兼容版、GoldenDB Oracle 租户、Inceptor 和 ArgoDB 共 11 类适配另有目录与命令回归，尚未在这次开发中运行相应服务器实例。瀚高需要 V9.0.5 及以后版本的 Oracle 兼容目录，不查询未在其文档中提供的 `ALL_ERRORS`，编译失败信息由驱动返回。瀚高和 Vastbase 的搜索当前补充包目录，其余对象的完整元数据收集仍有提示。

Vastbase 厂商参考：[包目录](https://docs.vastdata.com.cn/zh_CN/VastbaseG100/V3.0.8/1/464754e597774067a7e779ae6b451259)、[原始源码目录](https://docs.vastdata.com.cn/zh_CN/VastbaseG100/V3.0.8/1/db497a798a6f4773a8b4994460c438a3)、[创建包](https://docs.vastdata.com.cn/zh_CN/VastbaseG100/V3.0.8/1/a56185989b9845f383b57f8525a31a6d)、[编译包](https://docs.vastdata.com.cn/zh_CN/VastbaseG100/V3.0.8/1/7c7a47b2ab334d038f6e7ed6df26abc2)。

SUNDB 需要安装数据库随附的字典模式视图，Quesail 不自动创建或修改这些视图。适配参考 [SUNDB 入门指南的字典模式说明](https://www.sundb.com.cn/docs/01-SUNDB数据库管理系统V5.0-入门指南.pdf)，目录字段与包语法另参考底层厂商 GOLDILOCKS 的[数据库信息](https://manual.sunjesoft.co.kr/goldilocks/22c_1/manual/en/cde56a0de7f1ec68)和 [PSM SQL](https://manual.sunjesoft.co.kr/goldilocks/22c_1/manual/en/866ac7ce70382841)；本次有目录和命令回归，尚未运行 SUNDB 实例。

虚谷厂商参考：[包操作](https://help.xugudb.com/content/reference/object/package)、[包目录及完整源码](https://docs.xugudb.com/content/reference/system-view/all/all_packages)、[Schema 目录](https://help.xugudb.com/content/reference/system-view/all/all_schemas)。源码中的 `FORCE` 和 `END schema.package` 会保留，编辑前会核对 JDBC 当前数据库，防止跨库同名对象误操作。

瀚高厂商参考：[包及包体 DDL](https://www.highgo.com/document/v9/zh-cn/compatibility/compOracle11.html)、[Oracle 兼容目录](https://www.highgo.com/document/v9/zh-cn/compatibility/compOracle2.html)。

GBase 8s 厂商参考：[包的创建、引用和删除](https://www.gbase.cn/news/3714)。目录类型、源码分片、当前用户限制和包头替换行为另经上述独立临时实例核实。

崖山厂商参考：[整份 CLOB 源码目录](https://doc.yashandb.com/yashandb/23.4/zh/All-Manuals/Reference-Manual/System-Views/DBA-Views/DBA_SOURCE.html)、[编译选项](https://doc.yashandb.com/yashandb/23.4/zh/All-Manuals/Development-Guide/SQL-Reference-Manual/General-SQL-Syntax/compile_clause.html)。

UXDB 软件与驱动来源：[厂商下载中心](https://www.uxdb.net.cn/download)。目录、包语法和白名单编码另经上述全新临时实例及厂商客户端核实。

相关厂商参考：[Oracle 编译设置](https://docs.oracle.com/en/database/oracle/oracle-database/19/lnpls/COMPILE-clause.html)、[达梦包语法](https://eco.dameng.com/document/dm/zh-cn/pm/package.html)、[MariaDB 程序包](https://mariadb.com/docs/server/reference/sql-statements/data-definition/create/create-package)、[Firebird 包目录](https://www.firebirdsql.org/file/documentation/chunk/en/refdocs/fblangref50/fblangref-appx04-packages.html)、[openGauss 包目录](https://docs.opengauss.org/en/docs/latest/database_reference/gs_package.html)、[KingbaseES 包目录](https://docs.kingbase.com.cn/cn/KES-V9R4C16/reference/database/系统视图/kes_views/metadata_views/sys_package/)、[YashanDB 编译](https://doc.yashandb.com/yashandb/23.5/zh/All-Manuals/Development-Guide/SQL-Reference-Manual/SQL-Statements/ALTER-PACKAGE.html)。

神通机制参考：[厂商包机制专利](https://patents.google.com/patent/CN102054050A/zh)、[发行镜像](https://hub.docker.com/r/shentongdata/shentongdb)。目录字段、源码行格式和编译行为另由上述全新实例核实。

Db2 使用官方 11.5.9.0 临时实例和 JCC 4.33.31 验证，覆盖中文及空格包名、源码搜索、事务失败回滚、包头替换与包体恢复、非默认编译 Schema / PATH、导出回放及恢复界面的保存失败重试。JCC 对以换行开头的包体语句会返回 SQL0198N，提交完整定义时去除首尾空白以确保导出脚本可回放。夹具等待厂商实例初始化完成后再创建 Oracle 兼容数据库，使用独立 IPC 及内存配置，不需要特权容器或宿主机参数修改。

PolarDB 的包适配针对 Oracle 兼容版，不将社区 PostgreSQL 版视作有包能力。通过兼容源码视图区分 Schema 与拥有者，保留源码中的权限声明、初始化代码及成员扩展选项；源码行不连续或拥有者不一致时停止还原。独立删除包体需要厂商支持的版本，例如 Oracle 兼容 2.0 的 `2.0.14.17.34.0` 及以上；旧版本可使用整包删除。参考厂商 [ALL_SOURCE](https://help.aliyun.com/en/polardb/polardb-for-oracle/all-source)、[CREATE PACKAGE BODY](https://help.aliyun.com/en/polardb/polardb-for-oracle/create-package-body) 与 [DROP PACKAGE BODY](https://help.aliyun.com/en/polardb/polardb-for-oracle/drop-package-body)。当前有目录、保存恢复、脚本及界面回归，尚未连接商业 Oracle 兼容服务器。

GoldenDB 需要可通过当前连接协议访问并提供 `ALL_SOURCE` 的 Oracle 兼容租户。包目录位于对应命名空间下，完整源码保持 Oracle 语法，导出使用 MySQL 客户端的 `DELIMITER`，不会切换租户模式。保存前核对源码与拥有者；包名或命名空间含反斜杠时保守停止自动操作，避免未经验证的协议转义差异。厂商 [V6 技术白皮书](https://www.zte.com.cn/content/dam/zte-site/res-www-zte-com-cn/goldendb/260211%E5%86%85%E5%AE%B9%E6%9B%B4%E6%96%B0%E7%B4%A0%E6%9D%90/%E4%B8%AD%E5%85%B4%E9%80%9A%E8%AE%AFGoldenDB%E6%95%B0%E6%8D%AE%E5%BA%93V6%E6%8A%80%E6%9C%AF%E7%99%BD%E7%9A%AE%E4%B9%A6.pdf)说明包、包体与 Oracle 系统视图兼容能力；本次有适配和边界回归，尚未运行对应服务器生命周期。

GreatSQL 社区版 `8.4.4-5` 临时实例中，Oracle SQL 模式仍拒绝 `CREATE PACKAGE`，因此此版本不显示包功能。万里 GreatDB 商业产品的包能力不能直接当作 GreatSQL 社区版能力。

Inceptor / ArgoDB 需要已配置可用的厂商 JDBC 驱动及 Oracle PL/SQL 方言。命名空间从 `SYSTEM.DATABASES_V` 读取，包头与包体从 `SYSTEM.PACKAGES_V` 分别完整读取，保存前核对源码、拥有者、拥有者类型与创建时间。写入使用专用会话的 `USE` 及 `plsql.use.slash` 设置，完整提交一个包定义；不向服务器发送 Beeline 的客户端命令。导出脚本包含 `!set plsqlUseSlash true / false` 和独立的斜杠结束行，Quesail 的脚本拆分也识别这些指令，保留包内分号、除法及字符串中的指令文本。命名空间或包名含反斜杠时停止自动操作。包与成员的具体语言限制由厂商 PL/SQL 引擎执行。

参考厂商[包语法](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--sql-reference--oracle-plsql--plsql-packages)、[PL/SQL 命令及注意事项](https://www.transwarp.cn/doc/argodb/6.0/developer-guide--sql-reference--oracle-plsql--plsql-announcements)、[系统表](https://community.transwarp.cn/article/301)及[完整 JDBC 提交与脚本拆分](https://kbwp.transwarp.cn/?p=11514)。这两类本次有目录、源码、保存恢复、并发保护、属性、删除命令、脚本和界面回归，尚未运行对应服务器生命周期；仅提供已明确适配的整包删除，不显示未确认的独立编译或单独删除包体操作。

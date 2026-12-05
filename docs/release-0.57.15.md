# Navidog 0.57.15

- 新增 IvorySQL 和云和恩墨 MogDB 连接预设。支持列出程序包，在独立标签中创建和编辑包头、包体，查看属性、搜索源码及导出可执行 DDL。
- IvorySQL 5.6 使用 Oracle 模式端口和 UTF8 数据库。从独立的包目录还原权限、Edition、默认排序规则和访问白名单，保留初始化源码，支持单独删除包体。
- MogDB 5.0 使用厂商 JDBC 和 A 兼容模式。保留权限模式及初始化块，保存时核对当前数据库和服务器定义，支持整包或单独包体删除。
- 当前适配 25 类数据库，其中 14 类已使用临时实例完成包生命周期验证。操作细节、连接要求和验证范围见[程序包功能说明](package-objects.md)。

## Sequence objects

- Add independent PolarDB-X Standard Edition, HSQLDB / HyperSQL and Apache Derby connection presets.
- Add Sequence Engine browsing, metadata, CREATE definitions and deletion, retaining NUMBER / TIMESTAMP distinctions without consuming values. Parameter ALTER is unavailable in the verified upstream implementation.
- Add HSQLDB sequence creation, parameter editing and deletion; add Derby creation, metadata and RESTRICT deletion without advertising unsupported ALTER or rename.
- Supply GBase 8a’s official JDBC driver class and MySQL lexical rules. Keep sequences disabled until product-version catalog support can be established; document the official-manual audit separately from GBase 8s / 8c support.

### 中文

- 新增 PolarDB-X 标准版、HSQLDB / HyperSQL、Apache Derby 独立连接和序列对象入口。
- 按厂商实际能力开放新建、属性、定义、修改或删除，读取属性不消耗序列值。
- GBase 8a 单独核验，不混用 GBase 8s / 8c 的目录和语法。

See [sequence objects](sequence-objects.md) for prerequisites and validation evidence.

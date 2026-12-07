# Quesail 0.55.61

## English

- MySQL, MariaDB, TiDB, and OceanBase in MySQL mode support typed ALTER TABLE actions for ordinary index creation, deletion, and renaming. The model preserves uniqueness, prefix length, order, and the engine's supported existence guards.
- Completion offers the target table's fields when creating an index and its index names when deleting or renaming one. It also proposes the dialect's allowed guard clauses.
- TiDB resolves index keys against the input table. The other tested engines can resolve a key against a column added by the same statement. Formatting and same-engine generation preserve these semantics.

## 简体中文

- MySQL、MariaDB、TiDB 和 OceanBase MySQL 模式支持普通索引的新增、删除和重命名。模型保留唯一性、前缀长度、排序和对应引擎支持的存在性保护。
- 新建索引时补全目标表的字段，删除和重命名时补全该表的索引名，并按方言提供存在性保护关键字。
- TiDB 按变更前的表结构解析索引字段。其他已测试引擎可以引用同一条语句新增的字段。格式化和同方言生成保留各引擎用法。

[TiDB ADD INDEX](https://docs.pingcap.com/tidb/stable/sql-statement-add-index/) · [OceanBase MySQL index creation](https://en.oceanbase.com/docs/common-oceanbase-database-10000000000829371)

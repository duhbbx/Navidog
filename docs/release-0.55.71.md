# Navidog 0.55.71

## English

- TiDB index definitions preserve `USING`, comments, visibility and partial-index predicates through parsing, formatting and SQL generation. The editor recognizes the visibility marker in TiDB's native `SHOW CREATE TABLE` output.
- The table designer reads TiDB partial index predicates, displays index visibility and validates predicates against table columns before preparing changes. A visibility-only change uses `ALTER INDEX` without rebuilding the index.

## 简体中文

- TiDB 索引定义在解析、格式化和生成 SQL 时保留索引方法、注释、可见性及条件谓词。编辑器识别 TiDB 原生 `SHOW CREATE TABLE` 输出中的可见性标记。
- 表设计器显示 TiDB 的条件索引和可见性。生成修改语句前会按表字段检查谓词。单独切换可见性时使用 `ALTER INDEX`，省去索引重建。

[TiDB CREATE INDEX](https://docs.pingcap.com/tidb/stable/sql-statement-create-index/) · [TiDB ALTER INDEX](https://docs.pingcap.com/tidb/stable/sql-statement-alter-index/)

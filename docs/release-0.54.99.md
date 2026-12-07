# Quesail 0.54.99

- Data generation samples the declared values of required MySQL-compatible `ENUM` columns that have no explicit default. Preview and writes use current table metadata, including when a saved rule previously selected the database default for such a column.
- The generation grid shows the available enum values. Columns with explicit database defaults still use them by default.

## 简体中文

- 对没有显式默认值的 MySQL 兼容数据库必填 `ENUM` 字段，按当前表定义中的候选值生成数据。预览和写入都支持旧配置中误选数据库默认值的枚举字段。
- 生成规则表显示枚举候选值。有显式默认值的字段仍优先使用数据库默认值。

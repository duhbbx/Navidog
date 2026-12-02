# Navidog 0.55.16

- Parse YugabyteDB table primary key order and composite hash groups. Preserve direction, NULL ordering, and range split tuples in the AST and model.
- Complete local primary key columns and suggest the split clause that matches the key shape. Detect incompatible sharding, duplicate keys, oversized tuples, integer overflow, and split order when fixed bounds can be compared.
- Validate 31 accept or reject cases and compare the tablet and hash-column counts of 14 formatted declarations on YugabyteDB 2026.1.3.0.

## 中文

- 支持 YugabyteDB 表主键的 ASC、DESC、NULLS 排序和复合 HASH 分组，在语法树和模型中保留分割点。
- 补全表内主键字段及匹配主键布局的 SPLIT 子句。检查不匹配的分片方式、重复主键、分割点宽度、整数越界及可确定的分割点顺序。
- 使用 YugabyteDB 2026.1.3.0 对照验证 31 个正反例，并确认 14 条格式化语句的分片数与哈希字段数一致。

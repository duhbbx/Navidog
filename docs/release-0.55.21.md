# Navidog 0.55.21

- Parse and format JSON membership in MySQL and TiDB. Preserve operator precedence, parentheses, and the dialect-specific requirement for `OF`.
- Complete the operator and JSON arguments in context. Check known incompatible right operands and bounded JSON literals.
- Carry the selected or detected MySQL version through query analysis, the editor, and formatting. `MEMBER OF` requires MySQL 8.0.17 or later when the patch level is known. The CLI accepts `--mysql-version`.
- Compare recognition and results on MySQL 8.4.11 and TiDB 8.5.3. Keep operand coercion native to each engine.

## 中文

- 支持 MySQL 和 TiDB 的 JSON 成员谓词，保留运算优先级、括号和各方言对 `OF` 的语法要求。
- 按上下文补全运算符和 JSON 参数，并检查已知类型不匹配的右操作数及一定大小内的非法 JSON 字面量。
- 查询分析、编辑器和格式化使用已选择或检测到的 MySQL 版本。补丁版本已知时，`MEMBER OF` 要求 MySQL 8.0.17 或更高版本。命令行支持 `--mysql-version`。
- 在 MySQL 8.4.11 和 TiDB 8.5.3 上对照语法和执行结果，保留各数据库原生的操作数转换规则。

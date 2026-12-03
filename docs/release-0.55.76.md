# Navidog 0.55.76

## English

- TiDB 8.5 supports RECOMMEND INDEX RUN, SHOW, and SET in the SQL compiler. The editor checks option names, value types, and timeout ranges. Completion includes advisor options and catalog names within quoted SQL passed to FOR.
- TiDB 8.5.3 and 8.5.7 both returned the same recommended indexes for the original, formatted, emitted, and same-dialect converted forms of three queries. SHOW displayed native options and SET preserved compound timeouts. Conversion to other databases reports the missing native workload semantics.

## 简体中文

- TiDB 8.5 的 SQL 编译器增加 RECOMMEND INDEX RUN、SHOW 和 SET。编辑器检查选项名、值类型和超时范围，并在 FOR 的 SQL 字符串内补全表名与字段名。
- 在 TiDB 8.5.3 和 8.5.7 上各验证了三条查询。原始、格式化、IR 生成和同方言转换的 SQL 返回相同的索引建议。SHOW 可读取原生选项，SET 保留复合时长。跨库转换会提示缺少对应的原生工作负载语义。

[TiDB Index Advisor](https://docs.pingcap.com/tidb/stable/index-advisor/)

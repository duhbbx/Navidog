# Navidog 0.55.43

## English

- PostgreSQL analysis recognizes JSON extraction, key lists, containment, key existence, JSON path matching, and path deletion. It preserves PostgreSQL operator precedence and keeps JSON `?` operators distinct from bind parameters.
- The editor suggests keys, array indices, key arrays, or JSON paths where the operator accepts them. The binder infers JSON, JSONB, text, and boolean results and flags incompatible known operand types. JSON path matching requires PostgreSQL 12 or later.
- Formatting and PostgreSQL SQL generation preserve operator semantics and grouping. Conversion to a different dialect reports when an operator needs a target-specific mapping. Local optimization delegates these overloaded operators to the PostgreSQL planner.

## 简体中文

- PostgreSQL SQL 分析支持 JSON 提取、路径数组、包含关系、键存在检查、JSON Path 匹配和路径删除，按 PostgreSQL 运算符优先级解析。JSON 的 `?` 运算符与绑定参数分开识别。
- 编辑器按运算符提供键名、数组下标、键数组和 JSON Path 的输入模板。语义分析推导 JSON、JSONB、文本和布尔结果，并标出已知的操作数类型错误。JSON Path 匹配要求 PostgreSQL 12 或更新版本。
- 格式化和 PostgreSQL SQL 生成保留运算顺序和括号语义。跨方言转换会指出需要目标方言映射的运算符。本地优化将这些重载运算符交给 PostgreSQL 原生执行计划处理。

### 工作区和查询性能

- 查询先显示数据表，打开分析、语法树或规范 SQL 页时才构建对应内容。语法树按展开加载。
- 支持 SQLite、原生 PostgreSQL 和 MySQL 首个 SELECT/WITH 结果的批量预览。等待最终状态后可导出。
- 数据翻页独立调度，短期复用连接与表结构。主键倒序及按其他列排序时可使用稳定游标。
- 原生 PostgreSQL 编辑在更新或删除时同时检查行版本，减少逐行网络往返。冲突仍回滚整个事务。
- 限制闲置查询页缓存占用。多个编辑器工具共享同一文档版本的文本快照。
- 本地元数据读取不再排在服务器刷新之后。工作区草稿复用未变更的文件，大 SQL 文件和草稿在后台编码及写入。

- 将 4278 条 MySQL、Oracle 和 PostgreSQL 导入样例保存在 [方言语料目录](../tests/sql/corpus/imported-dialect-samples)，供后续核对原生诊断和补充本地语法测试。

[PostgreSQL JSON operators](https://www.postgresql.org/docs/18/functions-json.html)

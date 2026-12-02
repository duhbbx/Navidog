# Navidog 0.55.42

- Frontend registration now owns the parser factory, dialect name and compatibility profiles.
- SQL Server JSON constructors and aggregates share version and grammar definitions across parsing, completion and SQL generation. Their parser lives with the SQL Server frontend.
- MySQL row constructors, MySQL and TiDB bounded recursive queries, and QUALIFY clause recognition use shared capability checks.
- SQL conversion accepts independent source and target language options. Target validation checks the selected version and publishes output only after the entire script passes.
- The owning SQL model retains its source extension for backend decisions.

## 中文

- 统一登记基础方言、解析器工厂和兼容扩展。
- SQL Server 的 JSON 构造器和聚合函数由方言前端解析，解析、补全与 SQL 生成共享函数形式和版本规则。
- MySQL 行构造器、MySQL 和 TiDB 的递归上限，以及 QUALIFY 子句使用统一的能力检查。
- SQL 转换支持独立的源端和目标端语言配置。目标端按选定版本重新校验，整批成功后才返回 SQL。
- 统一 SQL Model 保留源方言扩展，后端据此判断执行语义。
